// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <coroutine>
#include <cstddef>
#include <exception>
#include <span>
#include <vector>

#include <queues/mpsc_stack.h>
#include <rthreads/retro_eventcount.h>

#include <retro_atomic.h>
#include "common/assert.h"
#include "common/block_pool.h"
#include "common/node_pool.h"
#include "common/slot_vector.h"
#include "common/stop_thread.h"
#include "common/types.h"
#include "common/unique_function.h"
#include "video_core/amdgpu/cb_db_extent.h"
#include "video_core/amdgpu/cmd_copy_ring.h"
#include "video_core/amdgpu/reg_blocks.h"
#include "video_core/amdgpu/regs.h"

struct gpu_rasterizer;

struct VideoOutPort;

namespace AmdGpu {

union PM4Header;

struct Liverpool {
    static constexpr u32 GfxQueueId = 0u;
    static constexpr u32 NumGfxRings = 1u;     // actually 2, but HP is reserved by system software
    static constexpr u32 NumComputePipes = 7u; // actually 8, but #7 is reserved by system software
    static constexpr u32 NumQueuesPerPipe = 8u;
    static constexpr u32 NumComputeRings = NumComputePipes * NumQueuesPerPipe;
    static constexpr u32 NumTotalQueues = NumGfxRings + NumComputeRings;
    static_assert(NumTotalQueues < 64u); // need to fit into u64 bitmap for ffs

    enum ContextRegs : u32 {
        DbZInfo = 0xA010,
        CbColor0Base = 0xA318,
        CbColor1Base = 0xA327,
        CbColor2Base = 0xA336,
        CbColor3Base = 0xA345,
        CbColor4Base = 0xA354,
        CbColor5Base = 0xA363,
        CbColor6Base = 0xA372,
        CbColor7Base = 0xA381,
        CbColor0Cmask = 0xA31F,
        CbColor1Cmask = 0xA32E,
        CbColor2Cmask = 0xA33D,
        CbColor3Cmask = 0xA34C,
        CbColor4Cmask = 0xA35B,
        CbColor5Cmask = 0xA36A,
        CbColor6Cmask = 0xA379,
        CbColor7Cmask = 0xA388,
    };

    Regs regs{};
    u32 index_buffer_num_indices{};
    CbDbExtent last_cb_extent[NUM_COLOR_BUFFERS]{};
    CbDbExtent last_db_extent{};
    // The register blocks written since the draw pipe last took them (docs/draw_pipe.md);
    // marked only while it runs (track_reg_writes)
    reg_blocks_t reg_writes{};
    bool track_reg_writes{};
    /// The game's thread wrote the GS ring sizes (sceGnmSetGsRingSizes) into the registers
    retro_atomic_int_t gs_rings_written{};
    static_assert(Regs::NumRegs == REG_BLOCKS_NUM_REGS);

    /// The @words registers from @first on were written
    void MarkRegs(u32 first, u32 words) {
        if (track_reg_writes) {
            reg_blocks_mark(&reg_writes, first, words);
        }
    }
    /// The register (field of Regs) @field was written
    template <typename T>
    void MarkField(const T& field) {
        MarkRegs(static_cast<u32>(reinterpret_cast<const u32*>(&field) - regs.reg_array),
                 static_cast<u32>((sizeof(T) + sizeof(u32) - 1) / sizeof(u32)));
    }
    /// The whole register file was written (a clear state)
    void MarkAllRegs() {
        if (track_reg_writes) {
            reg_blocks_mark_all(&reg_writes);
        }
    }

public:
    explicit Liverpool();
    ~Liverpool();

    void SubmitGfx(Common::Span<const u32> dcb, Common::Span<const u32> ccb);
    void SubmitAsc(u32 gnm_vqid, Common::Span<const u32> acb);

    void SubmitDone() noexcept {
        if (copy_ring) {
            cmd_copy_ring_frame_done(copy_ring);
        }
        retro_atomic_store_release_int(&submit_done, 1);
        retro_eventcount_notify(&work_ec);
    }

    void WaitGpuIdle() noexcept {
        for (;;) {
            const int key = retro_eventcount_prepare_wait(&idle_ec);
            if (IsGpuIdle()) {
                retro_eventcount_cancel_wait(&idle_ec);
                return;
            }
            retro_eventcount_commit_wait(&idle_ec, key);
        }
    }

    /// No submission left, nor one the draw pipe's second thread has still to record
    bool IsGpuIdle() const {
        return static_cast<u32>(retro_atomic_load_seq_cst_int(&num_submits)) == 0 &&
               static_cast<u32>(retro_atomic_load_seq_cst_int(&pipe_submits)) == 0;
    }

    void SetVoPort(VideoOutPort* port) {
        vo_port = port;
    }

    /// The GPU's work waits on the display (a free presentation frame, room in the flip ring),
    /// which the vblanks free: counted as a wait on the game (CaughtUp), so the game's time,
    /// and the vblanks that follow it, go on meanwhile
    void DisplayWaitBegin() {
        GameWaitBegin();
    }
    void DisplayWaitEnd() {
        GameWaitEnd();
    }

    /// What the GPU is at, as text for a stall report (gnm_gpu_describe)
    void Describe(char* buf, size_t size) const;

    void BindRasterizer(gpu_rasterizer* rasterizer_) {
        rasterizer = rasterizer_;
    }

    /// Runs @func on the GPU thread, before its next submission; with @wait_done, waits until
    /// it has run. Any thread; pushed onto a lock-free stack.
    template <bool wait_done = false, typename F>
    void SendCommand(F&& func) {
        if constexpr (wait_done) {
            // On this thread's stack until it has run
            retro_atomic_int_t done{0};
            Command command{};
            command.func = Common::InlineFunction<>{[&func] { func(); }};
            command.done = &done;
            if (!SendToRecorder(&command)) {
                PushCommand(&command);
            }
            for (;;) {
                const int key = retro_eventcount_prepare_wait(&command_done_ec);
                if (retro_atomic_load_acquire_int(&done) != 0) {
                    retro_eventcount_cancel_wait(&command_done_ec);
                    break;
                }
                retro_eventcount_commit_wait(&command_done_ec, key);
            }
        } else {
            Command* const command = TakeCommand();
            command->func = Common::InlineFunction<>{func};
            PushCommand(command);
        }
    }

    /// SendCommand for a flip of the game's: the draw pipe's first thread counts the frames
    /// by them (common/target_addrs.h)
    template <typename F>
    void SendFlipCommand(F&& func) {
        Command* const command = TakeCommand();
        command->func = Common::InlineFunction<>{func};
        command->is_flip = true;
        PushCommand(command);
    }

    void ReserveCopyBufferSpace() {
        // In words, a frame's worth each, three frames' room: the game can be two frames
        // ahead of the GPU thread before a submission goes uncopied (cmd_copy_ring.h). 2 MiB
        // was less than Sekiro submits in a frame after a cutscene.
        constexpr size_t DcbWords = 16_MB >> 2;
        constexpr size_t CcbWords = 4_MB >> 2;
        copy_ring = cmd_copy_ring_new(DcbWords, CcbWords, 3);
    }

    inline amdgpu_compute_regs_t& GetCsRegs() {
        return mapped_queues[curr_qid].cs_state;
    }

    struct AscQueueInfo {
        static constexpr size_t Pm4BufferSize = 1024;
        VAddr map_addr;
        u32* read_addr;
        u32 ring_size_dw;
        u32 pipe_id;
        u32 tmp_packet[Pm4BufferSize];
        u32 tmp_dwords;
    };
    Common::SlotVector<AscQueueInfo> asc_queues{64};

    /// The GPU command processor's thread, as sthread_get_current_thread_id gives it
    uintptr_t GetGpuCommandProcessorThread() {
        return gpu_id;
    }

#ifdef __linux__
    u32 GetGpuCommandProcessorThreadId() {
        return gpu_tid;
    }
#endif

private:
    /// The frames of the tasks: the program's, as a task can outlive the GPU it was made for
    static block_pool_t* TaskMemory() {
        static struct Frames {
            block_pool_t pool;
            Frames() {
                block_pool_init(&pool);
            }
        } frames;
        return &frames.pool;
    }

    struct Task {
        struct promise_type {
            // Links the task into a queue's lock-free stack (TaskQueue)
            mpsc_stack_node_t node{};

            // A task is made for every command buffer the game submits, and for every one those
            // call: its frame is one of an earlier task's
            static void* operator new(size_t size) {
                void* const frame = block_pool_take(TaskMemory(), size);
                ASSERT_MSG(frame, "Out of memory");
                return frame;
            }
            static void operator delete(void* frame) {
                block_pool_give(TaskMemory(), frame);
            }

            Task get_return_object() {
                Task task{};
                task.handle = std::coroutine_handle<promise_type>::from_promise(*this);
                return task;
            }
            static constexpr std::suspend_always initial_suspend() noexcept {
                // We want the task to be suspended at start
                return {};
            }
            static constexpr std::suspend_always final_suspend() noexcept {
                return {};
            }
            void unhandled_exception() {
                try {
                    std::rethrow_exception(std::current_exception());
                } catch (const std::exception& e) {
                    UNREACHABLE_MSG("Unhandled exception: %s", e.what());
                }
            }
            void return_void() {}
            struct empty {};
            std::suspend_always yield_value(empty&&) {
                return {};
            }
        };

        using Handle = std::coroutine_handle<promise_type>;
        Handle handle;
    };

    /// A submission's draw and constant command buffers
    struct CmdBuffer {
        Common::Span<const u32> dcb;
        Common::Span<const u32> ccb;
    };
    CmdBuffer CopyCmdBuffers(Common::Span<const u32> dcb, Common::Span<const u32> ccb);
    void WriteType0(const PM4Header* header, const u32* body, size_t available);
    Task ProcessGraphics(Common::Span<const u32> dcb);
    Task ProcessCeUpdate(Common::Span<const u32> ccb);
    template <bool is_indirect = false>
    Task ProcessCompute(Common::Span<const u32> acb, u32 vqid);

    void ProcessCommands();
    void ProcessCeQueue();
    /// One submission fewer; the last wakes WaitGpuIdle.
    void SubmitFinished();
    void Process();
    /// Whether the command processor has anything to do (or is to stop)
    bool HasWork();

    /// Submissions in order: pushed by any thread onto a lock-free stack, and taken by the GPU
    /// thread into a list of its own, oldest first, which only it touches.
    struct TaskQueue {
        mpsc_stack_t incoming{};
        mpsc_stack_node_t* head{};
        mpsc_stack_node_t* tail{};
        size_t size{};

        TaskQueue() {
            mpsc_stack_init(&incoming);
        }
        void Push(Task::Handle handle) {
            mpsc_stack_push(&incoming, &handle.promise().node);
        }
        /// GPU thread: what was pushed since, onto the end of its list.
        void Take() {
            mpsc_stack_node_t* node = mpsc_stack_drain(&incoming);
            if (!node) {
                return;
            }
            node = mpsc_stack_reverse(node);
            if (tail) {
                tail->next = node;
            } else {
                head = node;
            }
            for (; node; node = node->next) {
                tail = node;
                ++size;
            }
        }
        bool Empty() const {
            return head == nullptr;
        }
        Task::Handle Front() const {
            Task::promise_type* promise = reinterpret_cast<Task::promise_type*>(
                reinterpret_cast<char*>(head) - offsetof(Task::promise_type, node));
            return Task::Handle::from_promise(*promise);
        }
        void Pop() {
            head = head->next;
            if (!head) {
                tail = nullptr;
            }
            --size;
        }
    };

    struct GpuQueue {
        TaskQueue submits{};
        amdgpu_compute_regs_t cs_state{};
    };
    GpuQueue mapped_queues[NumTotalQueues]{};
    TaskQueue ce_submits;
    /// Copies of the game's graphics command buffers, with Copy GPU Buffers on
    cmd_copy_ring_t* copy_ring{};
    retro_atomic_int_t num_mapped_queues{static_cast<int>(1u)}; // GFX is always available

    /// A function for the GPU thread to run (SendCommand)
    struct Command {
        mpsc_stack_node_t node; // first: the stack links commands through it
        node_pool_node_t free_node;
        Common::InlineFunction<> func;
        /// Set once it has run, where the sender waits; else the command goes back to where it
        /// came from (TakeCommand) once it has run.
        retro_atomic_int_t* done;
        /// A flip of the game's (SendFlipCommand)
        bool is_flip;
        /// One of pool_commands, not allocated
        bool is_pooled;
    };
    /// The commands nobody waits for: more than a game can have flips waiting (17, driver.c),
    /// so that sending one allocates nothing
    static constexpr u32 NumPoolCommands = 32;
    Command pool_commands[NumPoolCommands]{};
    node_pool_t free_commands{};
    /// A command to fill in and push; any thread
    Command* TakeCommand();
    /// It has run, or never will
    void GiveCommand(Command* command);
    /// A command taken from the stack runs, and its sender is told (or it is given back)
    void RunCommand(Command* command);
    /// The same on the thread that records, in order (gpu_rasterizer_in_order): *@data the
    /// Command*
    static void RunCommandInOrder(void* ctx, const u32* data, u32 words);

    /// @fn(this, @data, @words) on the thread that records, in order with the draws before
    /// it: the draw pipe's second thread when it runs (with a copy of @data), else here and
    /// now. What the game or the GPU can see is written so (docs/draw_pipe.md).
    using InOrderFn = void (*)(void* ctx, const u32* data, u32 words);
    /// @write_addr, @write_size: what it writes of the game's memory (~0 size: not known)
    void InOrder(InOrderFn fn, const void* data, u32 words, VAddr write_addr = 0,
                 u64 write_size = 0);
    /// The packets so written (@data a copy of the PM4 packet; the occlusion results' own)
    static void EventEosInOrder(void* ctx, const u32* data, u32 words);
    static void EventEopInOrder(void* ctx, const u32* data, u32 words);
    static void WriteDataInOrder(void* ctx, const u32* data, u32 words);
    static void SemaphoreSignalInOrder(void* ctx, const u32* data, u32 words);
    static void LodStatsInOrder(void* ctx, const u32* data, u32 words);
    static void OcclusionInOrder(void* ctx, const u32* data, u32 words);
    static void ReleaseMemInOrder(void* ctx, const u32* data, u32 words);
    static void DeCounterInOrder(void* ctx, const u32* data, u32 words);
    static void SubmitRecordedInOrder(void* ctx, const u32* data, u32 words);
    static void GpuIdleInOrder(void* ctx, const u32* data, u32 words);
    static void GfxFlipInOrder(void* ctx, const u32* data, u32 words);
    /// Sent from this thread itself (a fault of its own while it reads or writes the game's
    /// memory) with the draw pipe on: the command would wait for this thread to pass it on, so
    /// it goes straight to the draw pipe's second thread, which runs it in order. False: not so.
    bool SendToRecorder(Command* command);

    void PushCommand(Command* command) {
        retro_atomic_fetch_add_int(&num_commands, 1);
        mpsc_stack_push(&commands, &command->node);
        retro_eventcount_notify(&work_ec);
    }

    VAddr indirect_args_addr{};
    u32 num_counter_pairs{};
    u64 pixel_counter{};

    struct ConstantEngine {
        [[nodiscard]] u32 Diff() const {
            ASSERT_MSG(ce_count >= de_count, "DE counter is ahead of CE");
            return ce_count - de_count;
        }

        u32 ce_count{};
        u32 de_count{};
        /// de_count as the draws are recorded: the constant engine waits on it before it
        /// dumps over constants (the draw pipe's second thread counts it, else it is de_count)
        retro_atomic_int_t de_count_recorded{};
        static u8 constants_heap[48_KB];
    } cblock{};

    gpu_rasterizer* rasterizer{};
    VideoOutPort* vo_port{};
    const bool guest_markers_enabled;
    stop_thread_t process_thread = STOP_THREAD_INIT;
    retro_atomic_int_t num_submits{};
    /// Submissions this thread is done with that the draw pipe's second thread has still to
    /// record (counted down there, in order)
    retro_atomic_int_t pipe_submits{};

public:
    /// The GPU's progress, for the game's time (libretro/host.cpp's frame thread: no frame is
    /// handed to the game while the work submitted some frames before is not done): the
    /// submissions made and those done (recorded, with the draw pipe), counts that wrap, and
    /// how many queues wait on the game's memory (WaitRegMem, a semaphore, a rewind, the
    /// video out's label), which may need the game's time to go on
    retro_atomic_int_t submit_seq{};
    retro_atomic_int_t retire_seq{};
    retro_atomic_int_t game_waits{};
    /// The packet the graphics queue is at, and the last compute queue's (queue << 8 | packet),
    /// for a stall report (gnm_gpu_describe)
    retro_atomic_int_t gfx_at{};
    retro_atomic_int_t asc_at{};
    retro_eventcount_t progress_ec{};
    /// Whether the submissions up to @stamp (submit_seq then) are done, or a queue waits on
    /// the game
    bool CaughtUp(u32 stamp) const {
        if (retro_atomic_load_acquire_int(&game_waits) > 0) {
            return true;
        }
        const u32 done = static_cast<u32>(retro_atomic_load_acquire_int(&retire_seq));
        return static_cast<s32>(done - stamp) >= 0;
    }
    /// Whether there is work in hand that goes on with nothing from the game, and the counts
    /// a thread waiting on it goes by (gnm_gpu_busy)
    bool Busy(u32* progress, u32* submitted) const;

private:
    void Retired() {
        retro_atomic_fetch_add_int(&retire_seq, 1);
        retro_eventcount_notify(&progress_ec);
    }
    void GameWaitBegin() {
        retro_atomic_fetch_add_int(&game_waits, 1);
        retro_eventcount_notify(&progress_ec);
    }
    void GameWaitEnd() {
        retro_atomic_fetch_sub_int(&game_waits, 1);
    }
    retro_atomic_int_t num_commands{};
    retro_atomic_int_t submit_done{};
    mpsc_stack_t commands{};
    /// The GPU thread parks on work_ec until there is something to do; WaitGpuIdle on
    /// idle_ec until num_submits is 0; SendCommand<true> on command_done_ec until it has run.
    retro_eventcount_t work_ec{};
    retro_eventcount_t idle_ec{};
    retro_eventcount_t command_done_ec{};
    uintptr_t gpu_id{};
#ifdef __linux__
    u32 gpu_tid;
#endif
    s32 curr_qid{-1};
};

} // namespace AmdGpu
