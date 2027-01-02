// SPDX-FileCopyrightText: Copyright 2025 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <cstddef>
#include <cstdlib>
#include <functional>

#include "common/assert.h"
#include "common/thread_name.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"

namespace Vulkan {

Common::Combiner Scheduler::submit_combiner;

namespace {

// The deferred operations of every scheduler, made when the first scheduler is: a game keeps
// at most a few hundred in flight. The free ones are a lock-free pool (common/node_pool.h).
// Should they all be in flight, one more is made, and kept in the pool once given back.
constexpr size_t OpPoolSize = 4096;

struct OpPool {
    node_pool_t free_ops;

    OpPool() {
        node_pool_init(&free_ops);
        Scheduler::PendingOp* const block = new Scheduler::PendingOp[OpPoolSize];
        for (size_t i = 0; i < OpPoolSize; ++i) {
            node_pool_push(&free_ops, &block[i].free_link);
        }
    }
};

OpPool& Pool() {
    static OpPool pool;
    return pool;
}

} // Anonymous namespace

Scheduler::PendingOp* Scheduler::AcquireOp() {
    if (node_pool_node_t* const link = node_pool_pop(&Pool().free_ops)) {
        return reinterpret_cast<PendingOp*>(reinterpret_cast<char*>(link) -
                                            offsetof(PendingOp, free_link));
    }
    return new PendingOp;
}

void Scheduler::ReleaseOp(PendingOp* op) {
    op->destroy(op->storage);
    node_pool_push(&Pool().free_ops, &op->free_link);
}

Scheduler::Scheduler(const Instance& instance)
    : instance{instance}, work_semaphore{instance}, command_pool{instance, &work_semaphore} {
    retro_eventcount_init(&priority_pending_ops_ec);
    vk_draw_states_init(&draw_states, instance.IsDepthBoundsSupported(),
                        instance.IsDynamicColorWriteMaskSupported(),
                        instance.IsDynamicColorBlendSupported(),
                        instance.IsAttachmentFeedbackLoopLayoutSupported());
    // Made here, not in play: the pool, and room for the sessions of a submission
    (void)Pool();
    submit_fns.begin = vkBeginCommandBuffer;
    submit_fns.end = vkEndCommandBuffer;
    submit_fns.submit = vkQueueSubmit;
    const bool made = vk_sessions_init(&sessions, 64);
    ASSERT_MSG(made, "Out of memory making the scheduler");
    BeginSession();
    stop_thread_start(
        &priority_pending_ops_thread,
        [](void* self) { static_cast<Scheduler*>(self)->PriorityPendingOpsThread(); }, this);
}

Scheduler::~Scheduler() {
    // Asked to stop, then woken where it waits for an operation
    stop_thread_request(&priority_pending_ops_thread);
    retro_eventcount_notify(&priority_pending_ops_ec);
    stop_thread_join(&priority_pending_ops_thread);
    retro_eventcount_free(&priority_pending_ops_ec);
    vk_sessions_free(&sessions);
}

void Scheduler::BeginRendering(const vk_pass_t& pass) {
    if (is_rendering && vk_pass_same(&open_pass, &pass)) {
        return;
    }
    EndRendering();
    is_rendering = true;

    static_assert(__has_unique_object_representations(vk_pass_t));
    vk_pass_info_t info;
    vk_pass_describe(&pass, &info);
    instance.Mark(CommandBuffer(), "render pass: w, h, colours|depth<<8|stencil<<9, layers",
                  pass.width, pass.height,
                  u64(pass.colour_count) | u64(pass.depth.has_depth) << 8 |
                      u64(pass.depth.has_stencil) << 9,
                  pass.layer_count);
    vkCmdBeginRendering(vk_sessions_current(&sessions)->primary, &info.info);
    open_pass = pass;
    vk_pass_begun(&open_pass);
}

void Scheduler::EndRendering() {
    if (!is_rendering) {
        return;
    }
    is_rendering = false;
    vkCmdEndRendering(vk_sessions_current(&sessions)->primary);
}

VkCommandBuffer Scheduler::UploadCommandBuffer() {
    VkCommandBuffer& upload_cmdbuf = vk_sessions_current(&sessions)->upload;
    if (upload_cmdbuf) {
        return upload_cmdbuf;
    }
    upload_cmdbuf = command_pool.Commit();
    Begin(upload_cmdbuf);
    return upload_cmdbuf;
}

void Scheduler::Flush(SubmitInfo& info) {
    // When flushing, we only send data to the driver; no waiting is necessary.
    SubmitExecution(info);
}

void Scheduler::Flush() {
    SubmitInfo info{};
    Flush(info);
}

void Scheduler::Finish() {
    // When finishing, we need to wait for the submission to have executed on the device.
    const u64 presubmit_tick = CurrentTick();
    SubmitInfo info{};
    SubmitExecution(info);
    Wait(presubmit_tick);
}

void Scheduler::Wait(u64 tick) {
    if (tick >= work_semaphore.CurrentTick()) {
        // Make sure we are not waiting for the current tick without signalling
        SubmitInfo info{};
        Flush(info);
    }
    work_semaphore.Wait(tick);
}

void Scheduler::PopPendingOperations() {
    if (retro_atomic_load_relaxed_ptr(&pending_runner) == ThisThread()) {
        // From an operation being run
        RunPendingOperations();
        return;
    }
    pending_combiner.Run([this] {
        retro_atomic_store_relaxed_ptr(&pending_runner, ThisThread());
        RunPendingOperations();
        retro_atomic_store_relaxed_ptr(&pending_runner, nullptr);
    });
}

void Scheduler::RunPendingOperations() {
    work_semaphore.Refresh();
    pending_ops.Take();
    while (PendingOp* op = pending_ops.Front()) {
        if (!work_semaphore.IsFree(op->gpu_tick)) {
            break;
        }
        // Off the list before it runs, in case it runs the list again
        pending_ops.Pop();
        op->Run();
        ReleaseOp(op);
        pending_ops.Take();
    }
}

void Scheduler::BeginSession() {
    EndSession();

    vk_session_t* const session = vk_sessions_add(&sessions);
    ASSERT_MSG(session, "Out of memory growing the scheduler's sessions");
    session->primary = command_pool.Commit();
    Begin(session->primary);

    // Nothing is set in the new command buffer
    vk_draw_states_forget(&draw_states);
}

void Scheduler::EndSession() {
    const vk_session_t* const session = vk_sessions_current(&sessions);
    if (!session) {
        return;
    }

    if (on_session) {
        on_session();
    }

    EndRendering();
    const VkResult result = vk_submit_end(&submit_fns, session);
    ASSERT_MSG(result == VK_SUCCESS, "Failed to end a command buffer: %s", ResultName(result));
}

void Scheduler::Begin(VkCommandBuffer cmdbuf) {
    const VkResult result = vk_submit_begin(&submit_fns, cmdbuf);
    ASSERT_MSG(result == VK_SUCCESS, "Failed to begin a command buffer: %s", ResultName(result));
}

void Scheduler::SubmitExecution(SubmitInfo& info) {
    submit_combiner.Run([&] {
        const u64 signal_value = work_semaphore.NextTick();

        if (on_submit) {
            on_submit(info);
        }

        EndSession();

        // Into room kept for them, so a submission does not allocate
        const u32 num_cmd_buffers = vk_sessions_gather(&sessions);

        info.AddSignal(work_semaphore.Handle(), signal_value);

        const VkResult submit_result = vk_submit_queue(&submit_fns, instance.GetGraphicsQueue(),
                                                       &info, sessions.buffers, num_cmd_buffers);
        if (submit_result == VK_ERROR_DEVICE_LOST) {
            instance.ReportDeviceLost();
        }
        ASSERT_MSG(submit_result != VK_ERROR_DEVICE_LOST, "Device lost during submit");

        work_semaphore.Refresh();
        BeginSession();

        // Apply pending operations
        PopPendingOperations();
    });
}

void Scheduler::PriorityPendingOpsThread() {
    thread_name_set("shadPS4:GpuSchedPriorityPendingOpsRunner");

    while (!stop_thread_stopping(&priority_pending_ops_thread)) {
        priority_pending_ops.Take();
        PendingOp* op = priority_pending_ops.Pop();
        if (!op) {
            const int key = retro_eventcount_prepare_wait(&priority_pending_ops_ec);
            if (!mpsc_stack_empty(&priority_pending_ops.incoming) ||
                stop_thread_stopping(&priority_pending_ops_thread)) {
                retro_eventcount_cancel_wait(&priority_pending_ops_ec);
                continue;
            }
            retro_eventcount_commit_wait(&priority_pending_ops_ec, key);
            continue;
        }

        work_semaphore.Wait(op->gpu_tick);
        if (stop_thread_stopping(&priority_pending_ops_thread)) {
            ReleaseOp(op);
            break;
        }

        op->Run();
        ReleaseOp(op);
    }
}

} // namespace Vulkan
