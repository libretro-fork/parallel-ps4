// SPDX-FileCopyrightText: Copyright 2025 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <new>
#include <string.h>

#include <queues/mpsc_stack.h>
#include <retro_atomic.h>
#include <rthreads/retro_eventcount.h>

#include "common/combiner.h"
#include "common/interval_set.h"
#include "common/node_pool.h"
#include "common/stop_thread.h"
#include "common/unique_function.h"
#include "video_core/amdgpu/regs_color.h"
#include "video_core/amdgpu/regs_primitive.h"
#include "video_core/renderer_vulkan/vk_draw_state.h"
#include "video_core/renderer_vulkan/vk_resource_pool.h"
#include "video_core/renderer_vulkan/vk_semaphore.h"

namespace Vulkan {

class Instance;

struct RenderAttachment {
    VkImageView image_view;
    VkImageLayout image_layout;
    u32 clear_value[4];
    union {
        u32 is_clear;
        struct {
            bool has_depth;
            bool depth_clear;
            bool has_stencil;
            bool stencil_clear;
        };
    };
};
static_assert(__has_unique_object_representations(RenderAttachment));

struct RenderState {
    static constexpr u32 MaxColorAttachments = 8;
    RenderAttachment color_attachments[MaxColorAttachments];
    RenderAttachment depth_stencil_attachment;
    u16 width;
    u16 height;
    u16 num_layers;
    u16 num_color_attachments;

    bool operator==(const RenderState& other) const noexcept {
        return memcmp(this, &other, sizeof(RenderState)) == 0;
    }
};
static_assert(__has_unique_object_representations(RenderState));

struct SubmitInfo {
    static constexpr u32 MaxSemaphores = 4;
    VkSemaphore wait_semas[MaxSemaphores];
    u64 wait_ticks[MaxSemaphores];
    VkSemaphore signal_semas[MaxSemaphores];
    u64 signal_ticks[MaxSemaphores];
    VkFence fence;
    u32 num_wait_semas;
    u32 num_signal_semas;

    void AddWait(VkSemaphore semaphore, u64 tick = 1) {
        wait_semas[num_wait_semas] = semaphore;
        wait_ticks[num_wait_semas++] = tick;
    }

    void AddSignal(VkSemaphore semaphore, u64 tick = 1) {
        signal_semas[num_signal_semas] = semaphore;
        signal_ticks[num_signal_semas++] = tick;
    }

    void AddSignal(VkFence fence_) {
        fence = fence_;
    }
};

using SessionFunc = Common::UniqueFunction<void>;
using SubmitFunc = Common::UniqueFunction<void, SubmitInfo&>;

class Scheduler {
public:
    explicit Scheduler(const Instance& instance);
    ~Scheduler();

    /// Sends the current execution context to the GPU
    /// and increments the scheduler timeline semaphore.
    void Flush(SubmitInfo& info);

    /// Sends the current execution context to the GPU
    /// and increments the scheduler timeline semaphore.
    void Flush();

    /// Sends the current execution context to the GPU and waits for it to complete.
    void Finish();

    /// Waits for the given tick to trigger on the GPU.
    void Wait(u64 tick);

    /// Attempts to execute operations whose tick the GPU has caught up with.
    void PopPendingOperations();

    /// Starts a new rendering scope with provided state.
    void BeginRendering(const RenderState& new_state);

    /// Ends current rendering scope.
    void EndRendering();

    /// Starts a new session.
    void BeginSession();

    /// Returns the current command buffer used for uploads.
    VkCommandBuffer UploadCommandBuffer();

    /// Sets a function to be called on every session finalization.
    void SetSessionCallback(SessionFunc&& on_session) {
        this->on_session = static_cast<SessionFunc&&>(on_session);
    }

    /// Sets a function to be called on every scheduler submission.
    void SetSubmitCallback(SubmitFunc&& on_submit) {
        this->on_submit = static_cast<SubmitFunc&&>(on_submit);
    }

    /// Returns the current render state.
    const RenderState& GetRenderState() const {
        return render_state;
    }

    /// Whether a pass is open (render_state is the one it was begun with)
    bool IsRendering() const {
        return is_rendering;
    }

    /// Returns the current pipeline dynamic state tracking.
    /// What the command buffer has set for draws
    vk_draw_states_t& DrawStates() {
        return draw_states;
    }

    /// Returns the current command buffer.
    VkCommandBuffer CommandBuffer() const {
        return sessions[num_sessions - 1].primary;
    }

    /// Returns the current command buffer tick.
    [[nodiscard]] u64 CurrentTick() const noexcept {
        return work_semaphore.CurrentTick();
    }

    /// Returns true when a tick has been triggered by the GPU.
    [[nodiscard]] bool IsFree(u64 tick) noexcept {
        if (work_semaphore.IsFree(tick)) {
            return true;
        }
        work_semaphore.Refresh();
        return work_semaphore.IsFree(tick);
    }

    /// Returns the scheduler timeline semaphore.
    [[nodiscard]] Semaphore* GetWorkSemaphore() noexcept {
        return &work_semaphore;
    }

    /// Defers an operation until the gpu has reached the current cpu tick.
    /// Will be run when submitting or calling PopPendingOperations.
    template <typename Func>
    void DeferOperation(Func func) {
        pending_ops.Push(MakeOp(func));
    }

    /// Defers an operation until the gpu has reached the current cpu tick.
    /// Runs as soon as possible in another thread.
    template <typename Func>
    void DeferPriorityOperation(Func func) {
        priority_pending_ops.Push(MakeOp(func));
        retro_eventcount_notify(&priority_pending_ops_ec);
    }

    /// The submissions to the device's queue, which Vulkan has used by one thread at a time,
    /// run one at a time here, from every scheduler.
    static Common::Combiner submit_combiner;

private:
    void EndSession();

    void SubmitExecution(SubmitInfo& info);

    void PriorityPendingOpsThread();
    void RunPendingOperations();

private:
    const Instance& instance;
    Semaphore work_semaphore;
    CommandPool command_pool;
    vk_draw_states_t draw_states;
    SessionFunc on_session{};
    SubmitFunc on_submit{};
    struct Session {
        VkCommandBuffer upload{VK_NULL_HANDLE};
        VkCommandBuffer primary{VK_NULL_HANDLE};
    };
    /// The sessions of the submission being recorded, the last the current one: room made up
    /// front, doubled past it
    Session* sessions{};
    u32 num_sessions{};
    u32 session_capacity{};
    /// The command buffers of a submission, two a session, with the sessions' room
    VkCommandBuffer* submit_buffers{};

public:
    /// Room for an operation's captures, kept in the operation itself
    static constexpr size_t PendingOpBytes = 224;
    /// A deferred operation: the function made in place in it, run and destroyed through
    /// two pointers. Taken from a pool made up front (AcquireOp, ReleaseOp in
    /// vk_scheduler.cpp), so deferring an operation does not allocate.
    struct PendingOp {
        mpsc_stack_node_t node;     // first: the stack links operations through it
        node_pool_node_t free_link; // in the pool while free
        u64 gpu_tick;
        void (*invoke)(void* storage);
        void (*destroy)(void* storage);
        alignas(16) unsigned char storage[PendingOpBytes];

        void Run() {
            invoke(storage);
        }
    };

private:
    static PendingOp* AcquireOp();
    /// Destroys the function and gives the operation back to the pool
    static void ReleaseOp(PendingOp* op);

    /// @func is moved into the operation's own storage
    template <typename F>
    PendingOp* MakeOp(F& func) {
        static_assert(sizeof(F) <= PendingOpBytes, "the operation's captures do not fit");
        static_assert(alignof(F) <= 16, "the operation's captures are aligned past 16");
        PendingOp* op = AcquireOp();
        new (op->storage) F(static_cast<F&&>(func));
        op->invoke = [](void* storage) { (*static_cast<F*>(storage))(); };
        op->destroy = [](void* storage) { static_cast<F*>(storage)->~F(); };
        op->gpu_tick = CurrentTick();
        return op;
    }
    /// Operations in order: pushed by any thread onto a lock-free stack, taken oldest first
    /// into a list that only the one running them touches.
    struct PendingOps {
        mpsc_stack_t incoming{};
        PendingOp* head{};
        PendingOp* tail{};

        PendingOps() {
            mpsc_stack_init(&incoming);
        }
        ~PendingOps() {
            Take();
            while (PendingOp* op = Pop()) {
                ReleaseOp(op);
            }
        }
        void Push(PendingOp* op) {
            mpsc_stack_push(&incoming, &op->node);
        }
        void Take() {
            mpsc_stack_node_t* node = mpsc_stack_reverse(mpsc_stack_drain(&incoming));
            if (!node) {
                return;
            }
            if (tail) {
                tail->node.next = node;
            } else {
                head = reinterpret_cast<PendingOp*>(node);
            }
            for (; node; node = node->next) {
                tail = reinterpret_cast<PendingOp*>(node);
            }
        }
        PendingOp* Front() const {
            return head;
        }
        PendingOp* Pop() {
            PendingOp* op = head;
            if (op) {
                head = reinterpret_cast<PendingOp*>(op->node.next);
                if (!head) {
                    tail = nullptr;
                }
            }
            return op;
        }
    };
    /// PopPendingOperations runs one at a time, in pending_combiner; an operation that calls it
    /// again runs it there and then, as the recursive mutex allowed.
    PendingOps pending_ops;
    Common::Combiner pending_combiner;
    /// The thread running the pending operations, while it does: its ThisThread()
    retro_atomic_ptr_t pending_runner{};
    static void* ThisThread() {
        static thread_local char tag;
        return &tag;
    }
    PendingOps priority_pending_ops;
    retro_eventcount_t priority_pending_ops_ec{};
    stop_thread_t priority_pending_ops_thread = STOP_THREAD_INIT;
    RenderState render_state;
    bool is_rendering = false;
};

} // namespace Vulkan
