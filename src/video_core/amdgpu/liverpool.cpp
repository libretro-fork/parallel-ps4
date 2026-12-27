// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <math.h>
#include <retro_atomic.h>
#include "common/assert.h"
#include "common/enum_names.h"
#include "common/interval_set.h"
#include "common/published.h"
#include "common/scope_exit.h"
#include "common/thread_name.h"
#include "core/address_space.h"
#include "core/emulator_settings.h"
#include "core/libraries/gnmdriver/gnm_gpu_c.h"
#include "core/libraries/kernel/equeue.h"
#include "core/libraries/kernel/orbis_error.h"
#include "core/libraries/kernel/process.h"
#include "core/libraries/videoout/driver.h"
#include "core/libraries/videoout/videoout_gpu_c.h"
#include "core/memory.h"
#include "core/platform.h"
#include "video_core/amdgpu/depth_stencil.h"
#include "video_core/amdgpu/liverpool.h"
#include "video_core/amdgpu/lod_stats.h"
#include "video_core/amdgpu/pm4_cmds.h"
#include "video_core/gpu_backend.h"
#include "video_core/page_manager.h"
#ifdef _WIN32
#include "libretro/libretro_bridge.h"
#include "shader_recompiler/backend/dxil/dxil_flatten.h"
#include "video_core/renderer_d3d12/d3d12_draws.h"
#include "video_core/renderer_d3d12/liverpool_to_d3d12.h"
#include "video_core/renderer_vulkan/liverpool_to_vk.h"
#include "video_core/renderer_vulkan/vk_pipeline_cache.h"
#include "video_core/texture_cache/image_info.h"
#include "video_core/texture_cache/texture_cache.h"
#endif

namespace {

/// @func inside a scope marker named for the command at @address: @format holds one 0x%llx
/// for it (and before it a %u for @queue). Named only when the renderer's markers are on.
constexpr size_t MarkerBytes = 256;

template <typename Func>
void ScopeMarkerText(gpu_rasterizer* r, char* text, int n, Func&& func) {
    const size_t size = n > 0 ? static_cast<size_t>(n) : 0;
    text[size < MarkerBytes - 1 ? size : MarkerBytes - 1] = '\0';
    gpu_rasterizer_marker_begin(r, text, 0);
    func();
    gpu_rasterizer_marker_end(r, 0);
}

template <typename Func>
void ScopeMarker(gpu_rasterizer* r, const char* format, const void* address, Func&& func) {
    if (r->host_markers) {
        char text[MarkerBytes];
        ScopeMarkerText(
            r, text,
            snprintf(text, sizeof(text), format,
                     static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(address))),
            func);
    } else {
        func();
    }
}

template <typename Func>
void ScopeMarker(gpu_rasterizer* r, const char* format, u32 queue, const void* address,
                 Func&& func) {
    if (r->host_markers) {
        char text[MarkerBytes];
        ScopeMarkerText(
            r, text,
            snprintf(text, sizeof(text), format, queue,
                     static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(address))),
            func);
    } else {
        func();
    }
}

/// A GPU queue's wait that goes on for long in the game's time: said once in the log with what
/// it waits on, to find what a game that stops getting its frames' end events is stuck on
struct StallWatch {
    u64 since = Libraries::Kernel::GameNow();
    bool told = false;
    bool Long() {
        if (told || Libraries::Kernel::GameNow() - since < 5'000'000'000ULL) {
            return false;
        }
        told = true;
        return true;
    }
};

void TellWaitRegMem(const char* queue, u32 id, const AmdGpu::PM4CmdWaitRegMem* w,
                    const u32* regs) {
    const bool memory = w->mem_space.Value() == AmdGpu::PM4CmdWaitRegMem::MemSpace::Memory;
    const u32 value = memory ? *w->Address<u32*>() : regs[w->Reg()];
    LOG_WARNING(Render, "%s %u waits 5 s of the game's time and on: WAIT_REG_MEM %s 0x%" PRIx64
                        ", function %u, reference 0x%x, mask 0x%x, now 0x%x (said once a wait)",
                queue, id, memory ? "at" : "on register",
                memory ? static_cast<u64>(w->Address<VAddr>()) : static_cast<u64>(w->Reg()),
                static_cast<u32>(w->function.Value()), w->ref, w->mask, value);
}

/// A WAIT_REG_MEM on memory met by a label the draw pipe's stage B has yet to write
/// (gpu_rasterizer_pipe_label): what follows the wait runs there after the write, in stream order
bool PendingLabelMeets(const gpu_rasterizer* rasterizer, const AmdGpu::PM4CmdWaitRegMem* w) {
    if (!rasterizer ||
        w->mem_space.Value() != AmdGpu::PM4CmdWaitRegMem::MemSpace::Memory) {
        return false;
    }
    u32 value;
    return gpu_rasterizer_pipe_label(rasterizer, w->Address<VAddr>(), &value) &&
           w->TestValue(value);
}

/// Stage A's note of a WRITE_DATA sent to stage B: its words, any of which may be a label
/// (the first 16; one beyond is not kept, as an older note there would be stale only if a
/// wait looked at it before stage B wrote it)
void NoteWriteDataLabels(gpu_rasterizer* rasterizer, const AmdGpu::PM4CmdWriteData* w) {
    if (!rasterizer) {
        return;
    }
    const u32 words = w->header.count.Value() - 2;
    const VAddr addr = w->Address<VAddr>();
    for (u32 i = 0; i < words && i < 16; ++i) {
        gpu_rasterizer_pipe_note_label(rasterizer, addr + i * 4, w->data[i], sizeof(u32));
    }
}

/// Stage A's note of a fence's label sent to stage B: its value where it is known now
void NoteFenceLabel(gpu_rasterizer* rasterizer, VAddr addr, AmdGpu::DataSelect sel, u32 lo,
                    u64 qword) {
    if (!rasterizer) {
        return;
    }
    if (sel == AmdGpu::DataSelect::Data32Low) {
        gpu_rasterizer_pipe_note_label(rasterizer, addr, lo, sizeof(u32));
    } else if (sel == AmdGpu::DataSelect::Data64) {
        gpu_rasterizer_pipe_note_label(rasterizer, addr, qword, sizeof(u64));
    } else if (sel != AmdGpu::DataSelect::None) {
        gpu_rasterizer_pipe_note_label(rasterizer, addr, 0, 0);
    }
}

void TellSemaphore(const char* queue, u32 id, const AmdGpu::PM4CmdMemSemaphore* m) {
    LOG_WARNING(Render, "%s %u waits 5 s of the game's time and on: MEM_SEMAPHORE at 0x%" PRIx64
                        " (said once a wait)",
                queue, id, static_cast<u64>(m->Address<VAddr>()));
}

} // namespace

#ifdef _WIN32
// The Direct3D 12 renderer's thread that answers occlusion queries is done with the GPU it tells
static void D3D12StopQueries();
#endif

namespace AmdGpu {

#define YIELD_CE()                                                                                 \
    co_yield {}
#define YIELD_GFX()                                                                                \
    co_yield {}
#define YIELD_ASC(id)                                                                              \
    co_yield {}

#define RESUME_CE(task) task.handle.resume()
#define RESUME_GFX(task) task.handle.resume()
#define RESUME_ASC(task, id) task.handle.resume()

u8 Liverpool::ConstantEngine::constants_heap[48_KB];

static Common::Span<const u32> NextPacket(Common::Span<const u32> span, size_t offset) {
    if (offset > span.size()) {
        LOG_ERROR(
            Lib_GnmDriver,
            ": packet length exceeds remaining submission size. Packet dword count=%zu, remaining "
            "submission dwords=%zu",
            offset, span.size());
        // Return empty subspan so check for next packet bails out
        return {};
    }

    return span.subspan(offset);
}

Liverpool::Liverpool() : guest_markers_enabled{emu_settings_get_vkguest_markers()} {
    num_counter_pairs = Libraries::Kernel::sceKernelIsNeoMode() ? 16 : 8;
    mpsc_stack_init(&commands);
    node_pool_init(&free_commands);
    for (Command& command : pool_commands) {
        command.is_pooled = true;
        node_pool_push(&free_commands, &command.free_node);
    }
    retro_eventcount_init(&work_ec);
    retro_eventcount_init(&idle_ec);
    retro_eventcount_init(&command_done_ec);
    retro_eventcount_init(&progress_ec);
    stop_thread_start(
        &process_thread, [](void* self) { static_cast<Liverpool*>(self)->Process(); }, this);
}

Liverpool::~Liverpool() {
    // Asked to stop, then woken wherever it is parked on work_ec
    stop_thread_request(&process_thread);
    retro_eventcount_notify(&work_ec);
    stop_thread_join(&process_thread);
    // ce_submits, then each queue's
    for (u32 q = 0; q <= NumTotalQueues; ++q) {
        TaskQueue& queue = q == 0 ? ce_submits : mapped_queues[q - 1].submits;
        queue.Take();
        while (!queue.Empty()) {
            const Task::Handle task = queue.Front();
            queue.Pop();
            task.destroy();
        }
    }
#ifdef _WIN32
    // The renderer outlives this, and a thread of its own notifies progress_ec
    D3D12StopQueries();
#endif
    cmd_copy_ring_free(copy_ring);
    // Commands nobody will run: only those nobody waits for are left, as a sender that waits
    // for its command does so before the GPU thread is stopped
    for (mpsc_stack_node_t* node = mpsc_stack_drain(&commands); node;) {
        AmdGpu::Liverpool::Command* command = reinterpret_cast<Command*>(node);
        node = node->next;
        if (!command->done) {
            GiveCommand(command);
        }
    }
    retro_eventcount_free(&progress_ec);
    retro_eventcount_free(&command_done_ec);
    retro_eventcount_free(&idle_ec);
    retro_eventcount_free(&work_ec);
}

void Liverpool::SubmitFinished() {
    if (rasterizer && gpu_rasterizer_pipe_on(rasterizer)) {
        // Idle once the draw pipe's second thread has recorded it too
        retro_atomic_fetch_add_int(&pipe_submits, 1);
        InOrder(SubmitRecordedInOrder, nullptr, 0);
    } else {
        Retired();
    }
    if (static_cast<u32>(retro_atomic_fetch_sub_int(&num_submits, 1)) == 1) {
        retro_eventcount_notify(&idle_ec);
    }
}

void Liverpool::SubmitRecordedInOrder(void* ctx, const u32*, u32) {
    Liverpool* const self = static_cast<Liverpool*>(ctx);
    self->Retired();
    if (static_cast<u32>(retro_atomic_fetch_sub_int(&self->pipe_submits, 1)) == 1) {
        retro_eventcount_notify(&self->idle_ec);
    }
}

void Liverpool::GfxFlipInOrder(void*, const u32*, u32) {
    Platform::IrqC::Instance()->Signal(Platform::InterruptId::GfxFlip);
}

void Liverpool::GpuIdleInOrder(void*, const u32*, u32) {
    Platform::IrqC::Instance()->Signal(Platform::InterruptId::GpuIdle);
}

void Liverpool::InOrder(InOrderFn fn, const void* data, u32 words, VAddr write_addr,
                        u64 write_size) {
    if (rasterizer) {
        gpu_rasterizer_in_order(rasterizer, fn, this, data, words, write_addr, write_size);
    } else {
        fn(this, static_cast<const u32*>(data), words);
    }
}

Liverpool::Command* Liverpool::TakeCommand() {
    node_pool_node_t* const node = node_pool_pop(&free_commands);
    Command* const command =
        node
            ? reinterpret_cast<Command*>(reinterpret_cast<u8*>(node) - offsetof(Command, free_node))
            : new Command{};
    command->done = nullptr;
    command->is_flip = false;
    return command;
}

void Liverpool::GiveCommand(Command* command) {
    if (command->is_pooled) {
        node_pool_push(&free_commands, &command->free_node);
    } else {
        delete command;
    }
}

void Liverpool::RunCommand(Command* command) {
    command->func();
    if (retro_atomic_int_t* done = command->done) {
        // The sender's: it may be gone as soon as done is set
        retro_atomic_store_release_int(done, 1);
        retro_eventcount_notify(&command_done_ec);
    } else {
        GiveCommand(command);
    }
}

bool Liverpool::SendToRecorder(Command* command) {
    if (!rasterizer || !gpu_rasterizer_pipe_on_stage_a(rasterizer)) {
        return false;
    }
    InOrder(RunCommandInOrder, &command, sizeof(command) / sizeof(u32));
    return true;
}

void Liverpool::RunCommandInOrder(void* ctx, const u32* data, u32) {
    Command* command;
    memcpy(&command, data, sizeof(command));
    static_cast<Liverpool*>(ctx)->RunCommand(command);
}

void Liverpool::ProcessCeQueue() {
    ce_submits.Take();
    if (ce_submits.Empty()) {
        return;
    }
    const Task::Handle task = ce_submits.Front();
    task.resume();
    if (task.done()) {
        ce_submits.Pop();
        task.destroy();
        if (copy_ring) {
            cmd_copy_ring_ce_finished(copy_ring);
        }
        SubmitFinished();
    }
}

void Liverpool::ProcessCommands() {
    // Process incoming commands with high priority
    while (static_cast<u32>(retro_atomic_load_relaxed_int(&num_commands))) {
        mpsc_stack_node_t* node = mpsc_stack_reverse(mpsc_stack_drain(&commands));
        while (node) {
            AmdGpu::Liverpool::Command* command = reinterpret_cast<Command*>(node);
            node = node->next;
            if (rasterizer && gpu_rasterizer_pipe_on(rasterizer)) {
                // Run by the draw pipe's second thread, in order with the draws before it
                if (command->is_flip) {
                    gpu_rasterizer_on_flip_sent(rasterizer);
                }
                retro_atomic_fetch_sub_int(&num_commands, 1);
                InOrder(RunCommandInOrder, &command, sizeof(command) / sizeof(u32));
                continue;
            }
            command->func();
            retro_atomic_fetch_sub_int(&num_commands, 1);
            if (retro_atomic_int_t* done = command->done) {
                // The sender's: it may be gone as soon as done is set
                retro_atomic_store_release_int(done, 1);
                retro_eventcount_notify(&command_done_ec);
            } else {
                GiveCommand(command);
            }
        }
    }
}

bool Liverpool::HasWork() {
    return static_cast<u32>(retro_atomic_load_seq_cst_int(&num_commands)) ||
           static_cast<u32>(retro_atomic_load_seq_cst_int(&num_submits)) ||
           (retro_atomic_load_acquire_int(&submit_done) != 0) ||
           stop_thread_stopping(&process_thread);
}

void Liverpool::Process() {
    thread_name_set("shadPS4:GpuCommandProcessor");
    gpu_id = sthread_get_current_thread_id();
#ifdef __linux__
    gpu_tid = gettid();
#endif

    while (!stop_thread_stopping(&process_thread)) {
        while (!HasWork()) {
            const int key = retro_eventcount_prepare_wait(&work_ec);
            if (HasWork()) {
                retro_eventcount_cancel_wait(&work_ec);
                break;
            }
            retro_eventcount_commit_wait(&work_ec, key);
        }
        if (stop_thread_stopping(&process_thread)) {
            break;
        }

        curr_qid = -1;

        while ((static_cast<u32>(retro_atomic_load_seq_cst_int(&num_submits)) ||
                static_cast<u32>(retro_atomic_load_seq_cst_int(&num_commands))) &&
               !stop_thread_stopping(&process_thread)) {
            ProcessCommands();
            ProcessCeQueue();

            curr_qid = (curr_qid + 1) %
                       static_cast<u32>(retro_atomic_load_acquire_int(&num_mapped_queues));

            AmdGpu::Liverpool::GpuQueue& queue = mapped_queues[curr_qid];

            queue.submits.Take();
            if (queue.submits.Empty()) {
                continue;
            }
            const Task::Handle task = queue.submits.Front();
            task.resume();

            if (task.done()) {
                queue.submits.Pop();
                task.destroy();
                // Its copies, if any, may be written over from here on
                if (curr_qid == GfxQueueId && copy_ring) {
                    cmd_copy_ring_gfx_finished(copy_ring);
                }
                SubmitFinished();
            }
        }

        if (retro_atomic_exchange_int(&submit_done, 0) != 0) {
            if (rasterizer) {
                gpu_rasterizer_on_submit(rasterizer);
                gpu_rasterizer_flush(rasterizer);
            }
        }

        InOrder(GpuIdleInOrder, nullptr, 0);
    }
}

Liverpool::Task Liverpool::ProcessCeUpdate(Common::Span<const u32> ccb) {

    while (!ccb.empty()) {
        ProcessCommands();

        const AmdGpu::PM4Header* header = reinterpret_cast<const PM4Header*>(ccb.data());
        const u32 type = header->type;
        if (type != 3) {
            // No other types of packets were spotted so far
            UNREACHABLE_MSG("Invalid PM4 type %u", type);
        }

        const PM4ItOpcode opcode = header->type3.opcode;
        const u32* it_body = reinterpret_cast<const u32*>(header) + 1;
        switch (opcode) {
        case PM4ItOpcode::Nop: {
            // const auto* nop = reinterpret_cast<const PM4CmdNop*>(header);
            break;
        }
        case PM4ItOpcode::WriteConstRam: {
            const AmdGpu::PM4WriteConstRam* write_const =
                reinterpret_cast<const PM4WriteConstRam*>(header);
            memcpy(cblock.constants_heap + write_const->Offset(), &write_const->data,
                   write_const->Size());
            break;
        }
        case PM4ItOpcode::DumpConstRam: {
            const AmdGpu::PM4DumpConstRam* dump_const =
                reinterpret_cast<const PM4DumpConstRam*>(header);
            memcpy(dump_const->Address<void*>(), cblock.constants_heap + dump_const->Offset(),
                   dump_const->Size());
            break;
        }
        case PM4ItOpcode::IncrementCeCounter: {
            ++cblock.ce_count;
            break;
        }
        case PM4ItOpcode::WaitOnDeCounterDiff: {
            const u32 diff = it_body[0];
            // By the draws recorded: what it dumps over may still be read by one to come
            StallWatch watch;
            while (cblock.ce_count >= static_cast<u32>(retro_atomic_load_acquire_int(
                                          &cblock.de_count_recorded)) &&
                   (cblock.ce_count - static_cast<u32>(retro_atomic_load_acquire_int(
                                          &cblock.de_count_recorded))) >= diff) {
                if (watch.Long()) {
                    LOG_WARNING(Render,
                                "CE waits 5 s of the game's time on WAIT_ON_DE_COUNTER_DIFF: ce "
                                "%u, de recorded %u, diff %u (said once a wait)",
                                cblock.ce_count,
                                static_cast<u32>(retro_atomic_load_acquire_int(
                                    &cblock.de_count_recorded)),
                                diff);
                }
                YIELD_CE();
            }
            break;
        }
        case PM4ItOpcode::IndirectBufferConst: {
            const AmdGpu::PM4CmdIndirectBuffer* indirect_buffer =
                reinterpret_cast<const PM4CmdIndirectBuffer*>(header);
            Liverpool::Task task =
                ProcessCeUpdate({indirect_buffer->Address<const u32>(), indirect_buffer->ib_size});
            SCOPE_EXIT {
                task.handle.destroy();
            };
            RESUME_CE(task);

            while (!task.handle.done()) {
                YIELD_CE();
                RESUME_CE(task);
            }
            break;
        }
        default:
            const u32 count = header->type3.NumWords();
            UNREACHABLE_MSG("Unknown PM4 type 3 opcode 0x%x with count %u",
                            static_cast<u32>(opcode), count);
        }
        ccb = NextPacket(ccb, header->type3.NumWords() + 1);
    }
}

// A type-0 packet's words, @available of them at @body, written to the registers from its base
// on, those within the register file
void Liverpool::WriteType0(const PM4Header* header, const u32* body, size_t available) {
    const u32 base = header->type0.base.Value();
    u32 count = header->type0.NumWords();
    if (count > available) {
        count = static_cast<u32>(available);
    }
    for (u32 i = 0; i < count && base + i < Regs::NumRegs; ++i) {
        regs.reg_array[base + i] = body[i];
    }
    MarkRegs(base, count);
}

Liverpool::Task Liverpool::ProcessGraphics(Common::Span<const u32> dcb) {

    const uintptr_t base_addr = reinterpret_cast<uintptr_t>(dcb.data());
    while (!dcb.empty()) {
        ProcessCommands();

        const AmdGpu::PM4Header* header = reinterpret_cast<const PM4Header*>(dcb.data());
        const u32 type = header->type;

        switch (type) {
        default:
            UNREACHABLE_MSG("Wrong PM4 type %u", type);
            break;
        case 0: {
            // A type-0 packet writes its words to registers one after another from its base,
            // as the command processor does (Dark Souls III has one, base 1, as it enters an
            // area). It stopped the core with "Unimplemented PM4 type 0".
            WriteType0(header, dcb.data() + 1, dcb.size() - 1);
            dcb = NextPacket(dcb, header->type0.NumWords() + 1);
            continue;
        }
        case 2:
            // Type-2 packet are used for padding purposes
            dcb = NextPacket(dcb, 1);
            continue;
        case 3:
            const u32 count = header->type3.NumWords();
            const PM4ItOpcode opcode = header->type3.opcode;
            // For a stall report: the packet the graphics queue is at
            retro_atomic_store_relaxed_int(&gfx_at, static_cast<int>(opcode));
            switch (opcode) {
            case PM4ItOpcode::Nop: {
                const AmdGpu::PM4CmdNop* nop = reinterpret_cast<const PM4CmdNop*>(header);
                if (nop->header.count.Value() == 0) {
                    break;
                }

                switch (nop->data_block[0]) {
                case PM4CmdNop::PayloadType::PatchedFlip: {
                    // There is no evidence that GPU CP drives flip events by parsing
                    // special NOP packets. For convenience lets assume that it does.
                    // In order with the draws of the frame it flips (the draw pipe's second
                    // thread with it on): the flip's handler reads the buffer's label, which
                    // the frame's end-of-pipe write sets
                    InOrder(GfxFlipInOrder, nullptr, 0);
                    if (rasterizer && gpu_rasterizer_pipe_on(rasterizer)) {
                        gpu_rasterizer_on_flip_sent(rasterizer);
                    }
                    break;
                }
                case PM4CmdNop::PayloadType::DebugMarkerPush: {
                    if (guest_markers_enabled) {
                        // The guest's label, ended by a NUL within its words
                        gpu_rasterizer_marker_begin(
                            rasterizer, reinterpret_cast<const char*>(&nop->data_block[1]), true);
                    }
                    break;
                }
                case PM4CmdNop::PayloadType::DebugColorMarkerPush: {
                    if (guest_markers_enabled) {
                        const u32 marker_sz = nop->header.count.Value() * 2;
                        const char* const label =
                            reinterpret_cast<const char*>(&nop->data_block[1]);
                        const u32 color = *reinterpret_cast<const u32*>(
                            reinterpret_cast<const u8*>(&nop->data_block[1]) + marker_sz);
                        gpu_rasterizer_marker_insert_color(rasterizer, label, color, true);
                    }
                    break;
                }
                case PM4CmdNop::PayloadType::DebugMarkerPop: {
                    if (guest_markers_enabled) {
                        gpu_rasterizer_marker_end(rasterizer, true);
                    }
                    break;
                }
                default:
                    break;
                }
                break;
            }
            case PM4ItOpcode::ContextControl: {
                break;
            }
            case PM4ItOpcode::ClearState: {
                regs.SetDefaults();
                MarkAllRegs();
                break;
            }
            case PM4ItOpcode::SetConfigReg: {
                const AmdGpu::PM4CmdSetData* set_data =
                    reinterpret_cast<const PM4CmdSetData*>(header);
                const unsigned int reg_addr = Regs::ConfigRegWordOffset + set_data->reg_offset;
                const u32* payload = reinterpret_cast<const u32*>(header + 2);
                memcpy(&regs.reg_array[reg_addr], payload, (count - 1) * sizeof(u32));
                MarkRegs(reg_addr, count - 1);
                break;
            }
            case PM4ItOpcode::SetContextReg: {
                const AmdGpu::PM4CmdSetData* set_data =
                    reinterpret_cast<const PM4CmdSetData*>(header);
                const unsigned int reg_addr = Regs::ContextRegWordOffset + set_data->reg_offset;
                const u32* payload = reinterpret_cast<const u32*>(header + 2);

                memcpy(&regs.reg_array[reg_addr], payload, (count - 1) * sizeof(u32));
                MarkRegs(reg_addr, count - 1);

                // In the case of HW, render target memory has alignment as color block operates on
                // tiles. There is no information of actual resource extents stored in CB context
                // regs, so any deduction of it from slices/pitch will lead to a larger surface
                // created. The same applies to the depth targets. Fortunately, the guest always
                // sends a trailing NOP packet right after the context regs setup, so we can use the
                // heuristic below and extract the hint to determine actual resource dims.

                switch (reg_addr) {
                case ContextRegs::CbColor0Base:
                case ContextRegs::CbColor1Base:
                case ContextRegs::CbColor2Base:
                case ContextRegs::CbColor3Base:
                case ContextRegs::CbColor4Base:
                case ContextRegs::CbColor5Base:
                case ContextRegs::CbColor6Base:
                case ContextRegs::CbColor7Base: {
                    const unsigned int col_buf_id =
                        (reg_addr - ContextRegs::CbColor0Base) /
                        (ContextRegs::CbColor1Base - ContextRegs::CbColor0Base);
                    ASSERT(col_buf_id < NUM_COLOR_BUFFERS);

                    const BitField<16, 14, unsigned int> nop_offset = header->type3.count;
                    if (nop_offset == 0x0e || nop_offset == 0x0d || nop_offset == 0x0b) {
                        ASSERT_MSG(payload[nop_offset] == 0xc0001000,
                                   "NOP hint is missing in CB setup sequence");
                        last_cb_extent[col_buf_id].raw = payload[nop_offset + 1];
                    } else {
                        last_cb_extent[col_buf_id].raw = 0;
                    }
                    break;
                }
                case ContextRegs::CbColor0Cmask:
                case ContextRegs::CbColor1Cmask:
                case ContextRegs::CbColor2Cmask:
                case ContextRegs::CbColor3Cmask:
                case ContextRegs::CbColor4Cmask:
                case ContextRegs::CbColor5Cmask:
                case ContextRegs::CbColor6Cmask:
                case ContextRegs::CbColor7Cmask: {
                    const unsigned int col_buf_id =
                        (reg_addr - ContextRegs::CbColor0Cmask) /
                        (ContextRegs::CbColor1Cmask - ContextRegs::CbColor0Cmask);
                    ASSERT(col_buf_id < NUM_COLOR_BUFFERS);

                    const BitField<16, 14, unsigned int> nop_offset = header->type3.count;
                    if (nop_offset == 0x04) {
                        ASSERT_MSG(payload[nop_offset] == 0xc0001000,
                                   "NOP hint is missing in CB setup sequence");
                        last_cb_extent[col_buf_id].raw = payload[nop_offset + 1];
                    }
                    break;
                }
                case ContextRegs::DbZInfo: {
                    if (header->type3.count == 8) {
                        ASSERT_MSG(payload[20] == 0xc0001000,
                                   "NOP hint is missing in DB setup sequence");
                        last_db_extent.raw = payload[21];
                    } else {
                        last_db_extent.raw = 0;
                    }
                    break;
                }
                default:
                    break;
                }
                break;
            }
            case PM4ItOpcode::SetShReg: {
                const AmdGpu::PM4CmdSetData* set_data =
                    reinterpret_cast<const PM4CmdSetData*>(header);
                const size_t set_size = (count - 1) * sizeof(u32);

                if (set_data->reg_offset >= 0x200 &&
                    set_data->reg_offset <= (0x200 + sizeof(ComputeProgram) / 4)) {
                    ASSERT(set_size <= sizeof(ComputeProgram));
                    u32* addr = reinterpret_cast<u32*>(&mapped_queues[GfxQueueId].cs_state) +
                                (set_data->reg_offset - 0x200);
                    memcpy(addr, header + 2, set_size);
                } else {
                    memcpy(&regs.reg_array[Regs::ShRegWordOffset + set_data->reg_offset],
                           header + 2, set_size);
                    MarkRegs(Regs::ShRegWordOffset + set_data->reg_offset,
                             static_cast<u32>(set_size / sizeof(u32)));
                }
                break;
            }
            case PM4ItOpcode::SetUconfigReg: {
                const AmdGpu::PM4CmdSetData* set_data =
                    reinterpret_cast<const PM4CmdSetData*>(header);
                memcpy(&regs.reg_array[Regs::UconfigRegWordOffset + set_data->reg_offset],
                       header + 2, (count - 1) * sizeof(u32));
                MarkRegs(Regs::UconfigRegWordOffset + set_data->reg_offset, count - 1);
                break;
            }
            case PM4ItOpcode::SetPredication: {
                // Said once: a game sends it every frame
                static retro_atomic_int_t said{0};
                if (retro_atomic_exchange_int(&said, 1) == 0) {
                    LOG_WARNING(Render, "Unimplemented IT_SET_PREDICATION (said once)");
                }
                break;
            }
            case PM4ItOpcode::IndexType: {
                const AmdGpu::PM4CmdDrawIndexType* index_type =
                    reinterpret_cast<const PM4CmdDrawIndexType*>(header);
                regs.index_buffer_type.raw = index_type->raw;
                MarkField(regs.index_buffer_type);
                break;
            }
            case PM4ItOpcode::DrawIndex2: {
                const AmdGpu::PM4CmdDrawIndex2* draw_index =
                    reinterpret_cast<const PM4CmdDrawIndex2*>(header);
                regs.max_index_size = draw_index->max_size;
                MarkField(regs.max_index_size);
                regs.index_base_address.base_addr_lo = draw_index->index_base_lo;
                MarkField(regs.index_base_address);
                regs.index_base_address.base_addr_hi = draw_index->index_base_hi;
                MarkField(regs.index_base_address);
                regs.num_indices = draw_index->index_count;
                MarkField(regs.num_indices);
                regs.draw_initiator = draw_index->draw_initiator;
                MarkField(regs.draw_initiator);
                if (!rasterizer) {
                    break;
                }
                const void* const cmd_address = reinterpret_cast<const void*>(header);
                ScopeMarker(rasterizer, "gfx:0x%llx:DrawIndex2", cmd_address,
                            [&] { gpu_rasterizer_draw(rasterizer, true, 0); });
                break;
            }
            case PM4ItOpcode::DrawIndexMultiInst: {
                // An indexed draw that carries its own number of instances: the game's
                // NUM_INSTANCES is put back after it, as it was
                const AmdGpu::PM4CmdDrawIndexMultiInst* draw_index =
                    reinterpret_cast<const PM4CmdDrawIndexMultiInst*>(header);
                const u32 instances_before = regs.num_instances.num_instances;
                regs.num_instances.num_instances = draw_index->instance_count;
                MarkField(regs.num_instances);
                regs.max_index_size = draw_index->max_size;
                MarkField(regs.max_index_size);
                regs.index_base_address.base_addr_lo = draw_index->index_base_lo;
                MarkField(regs.index_base_address);
                regs.index_base_address.base_addr_hi = draw_index->index_base_hi;
                MarkField(regs.index_base_address);
                regs.num_indices = draw_index->index_count;
                MarkField(regs.num_indices);
                regs.draw_initiator = draw_index->draw_initiator;
                MarkField(regs.draw_initiator);
                if (rasterizer) {
                    const void* const cmd_address = reinterpret_cast<const void*>(header);
                    ScopeMarker(rasterizer, "gfx:0x%llx:DrawIndexMultiInst", cmd_address,
                                [&] { gpu_rasterizer_draw(rasterizer, true, 0); });
                }
                regs.num_instances.num_instances = instances_before;
                MarkField(regs.num_instances);
                break;
            }
            case PM4ItOpcode::DrawIndexOffset2: {
                const AmdGpu::PM4CmdDrawIndexOffset2* draw_index_off =
                    reinterpret_cast<const PM4CmdDrawIndexOffset2*>(header);
                regs.max_index_size = draw_index_off->max_size;
                MarkField(regs.max_index_size);
                regs.num_indices = draw_index_off->index_count;
                MarkField(regs.num_indices);
                regs.draw_initiator = draw_index_off->draw_initiator;
                MarkField(regs.draw_initiator);
                if (!rasterizer) {
                    break;
                }
                const void* const cmd_address = reinterpret_cast<const void*>(header);
                ScopeMarker(rasterizer, "gfx:0x%llx:DrawIndexOffset2", cmd_address, [&] {
                    gpu_rasterizer_draw(rasterizer, true, draw_index_off->index_offset);
                });
                break;
            }
            case PM4ItOpcode::DrawIndexAuto: {
                const AmdGpu::PM4CmdDrawIndexAuto* draw_index =
                    reinterpret_cast<const PM4CmdDrawIndexAuto*>(header);
                regs.num_indices = draw_index->index_count;
                MarkField(regs.num_indices);
                regs.draw_initiator = draw_index->draw_initiator;
                MarkField(regs.draw_initiator);
                if (!rasterizer) {
                    break;
                }
                const void* const cmd_address = reinterpret_cast<const void*>(header);
                ScopeMarker(rasterizer, "gfx:0x%llx:DrawIndexAuto", cmd_address,
                            [&] { gpu_rasterizer_draw(rasterizer, false, 0); });
                break;
            }
            case PM4ItOpcode::DrawIndirect: {
                const AmdGpu::PM4CmdDrawIndirect* draw_indirect =
                    reinterpret_cast<const PM4CmdDrawIndirect*>(header);
                const u32 offset = draw_indirect->data_offset;
                const size_t stride = sizeof(DrawIndirectArgs);
                if (!rasterizer) {
                    break;
                }
                const void* const cmd_address = reinterpret_cast<const void*>(header);
                ScopeMarker(rasterizer, "gfx:0x%llx:DrawIndirect", cmd_address, [&] {
                    gpu_rasterizer_draw_indirect(rasterizer, false, indirect_args_addr, offset,
                                                 stride, 1, 0, draw_indirect->base_vtx_loc,
                                                 draw_indirect->start_inst_loc);
                });
                break;
            }
            case PM4ItOpcode::DrawIndirectCountMulti: {
                const AmdGpu::PM4CmdDrawIndirectCountMulti* draw_indirect =
                    reinterpret_cast<const PM4CmdDrawIndirectCountMulti*>(header);
                const u32 offset = draw_indirect->data_offset;
                const size_t stride = sizeof(DrawIndirectArgs);
                if (!rasterizer) {
                    break;
                }
                const void* const cmd_address = reinterpret_cast<const void*>(header);
                ScopeMarker(rasterizer, "gfx:0x%llx:DrawIndirectCountMulti", cmd_address, [&] {
                    gpu_rasterizer_draw_indirect(
                        rasterizer, false, indirect_args_addr, offset, draw_indirect->stride,
                        draw_indirect->count, draw_indirect->count_addr,
                        draw_indirect->base_vtx_loc, draw_indirect->start_inst_loc);
                });
                break;
            }
            case PM4ItOpcode::DrawIndirectMulti: {
                const AmdGpu::PM4CmdDrawIndirectMulti* draw_indirect =
                    reinterpret_cast<const PM4CmdDrawIndirectMulti*>(header);
                const u32 offset = draw_indirect->data_offset;
                if (!rasterizer) {
                    break;
                }
                const void* const cmd_address = reinterpret_cast<const void*>(header);
                ScopeMarker(rasterizer, "gfx:0x%llx:DrawIndirectMulti", cmd_address, [&] {
                    gpu_rasterizer_draw_indirect(rasterizer, false, indirect_args_addr, offset,
                                                 draw_indirect->stride, draw_indirect->count, 0,
                                                 draw_indirect->base_vtx_loc,
                                                 draw_indirect->start_inst_loc);
                });
                break;
            }
            case PM4ItOpcode::DrawIndexIndirect: {
                const AmdGpu::PM4CmdDrawIndexIndirect* draw_index_indirect =
                    reinterpret_cast<const PM4CmdDrawIndexIndirect*>(header);
                const u32 offset = draw_index_indirect->data_offset;
                const size_t stride = sizeof(DrawIndexedIndirectArgs);
                regs.max_index_size = index_buffer_num_indices;
                MarkField(regs.max_index_size);
                if (!rasterizer) {
                    break;
                }
                const void* const cmd_address = reinterpret_cast<const void*>(header);
                ScopeMarker(rasterizer, "gfx:0x%llx:DrawIndexIndirect", cmd_address, [&] {
                    gpu_rasterizer_draw_indirect(rasterizer, true, indirect_args_addr, offset,
                                                 stride, 1, 0, draw_index_indirect->base_vtx_loc,
                                                 draw_index_indirect->start_inst_loc);
                });
                break;
            }
            case PM4ItOpcode::DrawIndexIndirectMulti: {
                const AmdGpu::PM4CmdDrawIndexIndirectMulti* draw_index_indirect =
                    reinterpret_cast<const PM4CmdDrawIndexIndirectMulti*>(header);
                const u32 offset = draw_index_indirect->data_offset;
                regs.max_index_size = index_buffer_num_indices;
                MarkField(regs.max_index_size);
                if (!rasterizer) {
                    break;
                }
                const void* const cmd_address = reinterpret_cast<const void*>(header);
                ScopeMarker(rasterizer, "gfx:0x%llx:DrawIndexIndirectMulti", cmd_address, [&] {
                    gpu_rasterizer_draw_indirect(
                        rasterizer, true, indirect_args_addr, offset, draw_index_indirect->stride,
                        draw_index_indirect->count, 0, draw_index_indirect->base_vtx_loc,
                        draw_index_indirect->start_inst_loc);
                });
                break;
            }
            case PM4ItOpcode::DrawIndexIndirectCountMulti: {
                const AmdGpu::PM4CmdDrawIndexIndirectCountMulti* draw_index_indirect =
                    reinterpret_cast<const PM4CmdDrawIndexIndirectCountMulti*>(header);
                const u32 offset = draw_index_indirect->data_offset;
                regs.max_index_size = index_buffer_num_indices;
                MarkField(regs.max_index_size);
                if (!rasterizer) {
                    break;
                }
                const void* const cmd_address = reinterpret_cast<const void*>(header);
                ScopeMarker(rasterizer, "gfx:0x%llx:DrawIndexIndirectCountMulti", cmd_address, [&] {
                    gpu_rasterizer_draw_indirect(
                        rasterizer, true, indirect_args_addr, offset, draw_index_indirect->stride,
                        draw_index_indirect->count,
                        draw_index_indirect->count_indirect_enable.Value()
                            ? draw_index_indirect->count_addr
                            : 0,
                        draw_index_indirect->base_vtx_loc, draw_index_indirect->start_inst_loc);
                });
                break;
            }
            case PM4ItOpcode::DispatchDirect: {
                const AmdGpu::PM4CmdDispatchDirect* dispatch_direct =
                    reinterpret_cast<const PM4CmdDispatchDirect*>(header);
                AmdGpu::ComputeProgram& cs_program = GetCsRegs();
                cs_program.dim_x = dispatch_direct->dim_x;
                cs_program.dim_y = dispatch_direct->dim_y;
                cs_program.dim_z = dispatch_direct->dim_z;
                cs_program.dispatch_initiator = dispatch_direct->dispatch_initiator;
                if (!rasterizer || (cs_program.dispatch_initiator & 1) == 0) {
                    break;
                }
                const void* const cmd_address = reinterpret_cast<const void*>(header);
                ScopeMarker(rasterizer, "gfx:0x%llx:DispatchDirect", cmd_address,
                            [&] { gpu_rasterizer_dispatch_direct(rasterizer); });
                break;
            }
            case PM4ItOpcode::DispatchIndirect: {
                const AmdGpu::PM4CmdDispatchIndirect* dispatch_indirect =
                    reinterpret_cast<const PM4CmdDispatchIndirect*>(header);
                AmdGpu::ComputeProgram& cs_program = GetCsRegs();
                const u32 offset = dispatch_indirect->data_offset;
                const size_t size = sizeof(PM4CmdDispatchIndirect::GroupDimensions);
                if (!rasterizer || (cs_program.dispatch_initiator & 1) == 0) {
                    break;
                }
                const void* const cmd_address = reinterpret_cast<const void*>(header);
                ScopeMarker(rasterizer, "gfx:0x%llx:DispatchIndirect", cmd_address, [&] {
                    gpu_rasterizer_dispatch_indirect(rasterizer, indirect_args_addr, offset, size);
                });
                break;
            }
            case PM4ItOpcode::NumInstances: {
                const AmdGpu::PM4CmdDrawNumInstances* num_instances =
                    reinterpret_cast<const PM4CmdDrawNumInstances*>(header);
                regs.num_instances.num_instances = num_instances->num_instances;
                MarkField(regs.num_instances);
                break;
            }
            case PM4ItOpcode::IndexBase: {
                const AmdGpu::PM4CmdDrawIndexBase* index_base =
                    reinterpret_cast<const PM4CmdDrawIndexBase*>(header);
                regs.index_base_address.base_addr_lo = index_base->addr_lo;
                MarkField(regs.index_base_address);
                regs.index_base_address.base_addr_hi = index_base->addr_hi;
                MarkField(regs.index_base_address);
                break;
            }
            case PM4ItOpcode::IndexBufferSize: {
                const AmdGpu::PM4CmdDrawIndexBufferSize* index_size =
                    reinterpret_cast<const PM4CmdDrawIndexBufferSize*>(header);
                index_buffer_num_indices = index_size->num_indices;
                break;
            }
            case PM4ItOpcode::SetBase: {
                const AmdGpu::PM4CmdSetBase* set_base =
                    reinterpret_cast<const PM4CmdSetBase*>(header);
                ASSERT(set_base->base_index == PM4CmdSetBase::BaseIndex::DrawIndexIndirPatchTable);
                indirect_args_addr = set_base->Address<u64>();
                break;
            }
            case PM4ItOpcode::EventWrite: {
                const AmdGpu::PM4CmdEventWrite* event =
                    reinterpret_cast<const PM4CmdEventWrite*>(header);
                LOG_DEBUG(Render, "Encountered EventWrite: event_type = %s, event_index = %s",
                          enum_name(&enum_names_AmdGpu_EventType,
                                    static_cast<s64>(event->event_type.Value())),
                          enum_name(&enum_names_AmdGpu_EventIndex,
                                    static_cast<s64>(event->event_index.Value())));
                if (event->event_type.Value() == EventType::SoVgtStreamoutFlush) {
                    // TODO: handle proper synchronization, for now signal that update is done
                    // immediately
                    regs.cp_strmout_cntl.offset_update_done = 1;
                    MarkField(regs.cp_strmout_cntl);
                } else if (event->event_index.Value() == EventIndex::ZpassDone) {
                    if (event->event_type.Value() == EventType::PixelPipeStatDump) {
                        static constexpr u64 OcclusionCounterStep = 0x2FFFFFFULL;
                        const u64 occlusion[3] = {event->Address<u64>(), pixel_counter,
                                                  u64{num_counter_pairs}};
                        InOrder(OcclusionInOrder, occlusion, sizeof(occlusion) / (sizeof(u32)),
                                occlusion[0], u64{num_counter_pairs} * 16);
                        pixel_counter += OcclusionCounterStep;
                    }
                }
                break;
            }
            case PM4ItOpcode::EventWriteEos: {
                const auto* eos = reinterpret_cast<const PM4CmdEventWriteEos*>(header);
                const VAddr addr = reinterpret_cast<VAddr>(eos->Address());
                InOrder(EventEosInOrder, header, sizeof(PM4CmdEventWriteEos) / sizeof(u32), addr,
                        sizeof(u64));
                if (rasterizer) {
                    const bool fence =
                        eos->command.Value() == PM4CmdEventWriteEos::Command::SignalFence;
                    gpu_rasterizer_pipe_note_label(rasterizer, addr, fence ? eos->DataDWord() : 0,
                                                   fence ? sizeof(u32) : 0);
                }
                break;
            }
            case PM4ItOpcode::EventWriteEop: {
                const auto* eop = reinterpret_cast<const PM4CmdEventWriteEop*>(header);
                const VAddr addr = reinterpret_cast<VAddr>(eop->Address<u32>());
                InOrder(EventEopInOrder, header, sizeof(PM4CmdEventWriteEop) / sizeof(u32), addr,
                        sizeof(u64));
                NoteFenceLabel(rasterizer, addr, eop->data_sel.Value(), eop->DataDWord(),
                               eop->DataQWord());
                break;
            }
            case PM4ItOpcode::DmaData: {
                const AmdGpu::PM4DmaData* dma_data = reinterpret_cast<const PM4DmaData*>(header);
                if (dma_data->dst_addr_lo == 0x3022C || !rasterizer) {
                    break;
                }
                ASSERT(dma_data->command.das == 0);
                if (dma_data->src_sel == DmaDataSrc::Data && dma_data->dst_sel == DmaDataDst::Gds) {
                    gpu_rasterizer_fill_buffer(rasterizer, dma_data->dst_addr_lo,
                                               dma_data->NumBytes(), dma_data->data, true);
                } else if ((dma_data->src_sel == DmaDataSrc::Memory ||
                            dma_data->src_sel == DmaDataSrc::MemoryUsingL2) &&
                           dma_data->dst_sel == DmaDataDst::Gds) {
                    gpu_rasterizer_copy_buffer(rasterizer, dma_data->dst_addr_lo,
                                               dma_data->SrcAddress<VAddr>(), dma_data->NumBytes(),
                                               true, false);
                } else if (dma_data->src_sel == DmaDataSrc::Data &&
                           (dma_data->dst_sel == DmaDataDst::Memory ||
                            dma_data->dst_sel == DmaDataDst::MemoryUsingL2)) {
                    gpu_rasterizer_fill_buffer(rasterizer, dma_data->DstAddress<VAddr>(),
                                               dma_data->NumBytes(), dma_data->data, false);
                } else if (dma_data->src_sel == DmaDataSrc::Gds &&
                           (dma_data->dst_sel == DmaDataDst::Memory ||
                            dma_data->dst_sel == DmaDataDst::MemoryUsingL2)) {
                    gpu_rasterizer_copy_buffer(rasterizer, dma_data->DstAddress<VAddr>(),
                                               dma_data->src_addr_lo, dma_data->NumBytes(), false,
                                               true);
                } else if ((dma_data->src_sel == DmaDataSrc::Memory ||
                            dma_data->src_sel == DmaDataSrc::MemoryUsingL2) &&
                           (dma_data->dst_sel == DmaDataDst::Memory ||
                            dma_data->dst_sel == DmaDataDst::MemoryUsingL2)) {
                    gpu_rasterizer_copy_buffer(rasterizer, dma_data->DstAddress<VAddr>(),
                                               dma_data->SrcAddress<VAddr>(), dma_data->NumBytes(),
                                               false, false);
                } else {
                    UNREACHABLE_MSG("WriteData src_sel = %u, dst_sel = %u", u32(dma_data->src_sel),
                                    u32(dma_data->dst_sel));
                }
                break;
            }
            case PM4ItOpcode::WriteData: {
                const AmdGpu::PM4CmdWriteData* write_data =
                    reinterpret_cast<const PM4CmdWriteData*>(header);
                ASSERT(write_data->dst_sel.Value() == 2 || write_data->dst_sel.Value() == 5);
                if (write_data->wr_one_addr.Value()) {
                    UNREACHABLE();
                }
                InOrder(WriteDataInOrder, header, header->type3.NumWords() + 1,
                        write_data->Address<VAddr>(), (header->type3.count.Value() - 2) * 4u);
                NoteWriteDataLabels(rasterizer, write_data);
                break;
            }
            case PM4ItOpcode::CopyData: {
                const AmdGpu::PM4CmdCopyData* copy_data =
                    reinterpret_cast<const PM4CmdCopyData*>(header);
                LOG_WARNING(Render,
                            "unhandled IT_COPY_DATA src_sel = %u, dst_sel = %u, "
                            "count_sel = %u, wr_confirm = %u, engine_sel = %u",
                            u32(copy_data->src_sel.Value()), u32(copy_data->dst_sel.Value()),
                            copy_data->count_sel.Value(), copy_data->wr_confirm.Value(),
                            u32(copy_data->engine_sel.Value()));
                break;
            }
            case PM4ItOpcode::MemSemaphore: {
                const AmdGpu::PM4CmdMemSemaphore* mem_semaphore =
                    reinterpret_cast<const PM4CmdMemSemaphore*>(header);
                if (mem_semaphore->IsSignaling()) {
                    InOrder(SemaphoreSignalInOrder, header,
                            sizeof(PM4CmdMemSemaphore) / sizeof(u32),
                            mem_semaphore->Address<VAddr>(), sizeof(u64));
                } else {
                    if (!mem_semaphore->Signaled()) {
                        GameWaitBegin();
                        StallWatch watch;
                        while (!mem_semaphore->Signaled()) {
                            if (watch.Long()) {
                                TellSemaphore("GFX", 0, mem_semaphore);
                            }
                            YIELD_GFX();
                        }
                        GameWaitEnd();
                    }
                    mem_semaphore->Decrement();
                }
                break;
            }
            case PM4ItOpcode::AcquireMem: {
                // const auto* acquire_mem = reinterpret_cast<PM4CmdAcquireMem*>(header);
                break;
            }
            case PM4ItOpcode::Rewind: {
                if (!rasterizer) {
                    break;
                }
                const PM4CmdRewind* rewind = reinterpret_cast<const PM4CmdRewind*>(header);
                if (!rewind->Valid()) {
                    GameWaitBegin();
                    while (!rewind->Valid()) {
                        YIELD_GFX();
                    }
                    GameWaitEnd();
                }
                break;
            }
            case PM4ItOpcode::WaitRegMem: {
                const AmdGpu::PM4CmdWaitRegMem* wait_reg_mem =
                    reinterpret_cast<const PM4CmdWaitRegMem*>(header);
                // ASSERT(wait_reg_mem->engine.Value() == PM4CmdWaitRegMem::Engine::Me);
                // Optimization: VO label waits are special because the emulator
                // will write to the label when presentation is finished. So if
                // there are no other submits to yield to we can sleep the thread
                // instead and allow other tasks to run.
                const u64* wait_addr = wait_reg_mem->Address<u64*>();
                if (videoout_port_is_vo_label(vo_port, wait_addr) && [this] {
                        // Everything submitted so far is in the GFX queue
                        TaskQueue& gfx_submits = mapped_queues[GfxQueueId].submits;
                        gfx_submits.Take();
                        return static_cast<u32>(retro_atomic_load_seq_cst_int(&num_submits)) ==
                               gfx_submits.size;
                    }()) {
                    struct LabelWait {
                        const PM4CmdWaitRegMem* wait_reg_mem;
                        const u32* reg_array;
                    } label_wait{wait_reg_mem, regs.reg_array};
                    GameWaitBegin();
                    videoout_port_wait_vo_label(
                        vo_port,
                        [](void* ctx) -> int {
                            const auto* w = static_cast<const LabelWait*>(ctx);
                            return w->wait_reg_mem->Test(w->reg_array) ? 1 : 0;
                        },
                        &label_wait);
                    GameWaitEnd();
                    break;
                }
                if (!wait_reg_mem->Test(regs.reg_array) &&
                    !PendingLabelMeets(rasterizer, wait_reg_mem)) {
                    GameWaitBegin();
                    StallWatch watch;
                    while (!wait_reg_mem->Test(regs.reg_array)) {
                        if (watch.Long()) {
                            TellWaitRegMem("GFX", 0, wait_reg_mem, regs.reg_array);
                        }
                        YIELD_GFX();
                    }
                    GameWaitEnd();
                }
                break;
            }
            case PM4ItOpcode::IndirectBuffer: {
                const AmdGpu::PM4CmdIndirectBuffer* indirect_buffer =
                    reinterpret_cast<const PM4CmdIndirectBuffer*>(header);
                Liverpool::Task task = ProcessGraphics(
                    {indirect_buffer->Address<const u32>(), indirect_buffer->ib_size});
                SCOPE_EXIT {
                    task.handle.destroy();
                };
                RESUME_GFX(task);

                while (!task.handle.done()) {
                    YIELD_GFX();
                    RESUME_GFX(task);
                }
                break;
            }
            case PM4ItOpcode::IncrementDeCounter: {
                ++cblock.de_count;
                InOrder(DeCounterInOrder, nullptr, 0);
                break;
            }
            case PM4ItOpcode::WaitOnCeCounter: {
                StallWatch watch;
                while (cblock.ce_count <= cblock.de_count) {
                    if (watch.Long()) {
                        LOG_WARNING(Render,
                                    "GFX waits 5 s of the game's time on WAIT_ON_CE_COUNTER: ce "
                                    "%u, de %u (said once a wait)",
                                    cblock.ce_count, cblock.de_count);
                    }
                    YIELD_GFX();
                }
                break;
            }
            case PM4ItOpcode::PfpSyncMe: {
                break;
            }
            case PM4ItOpcode::StrmoutBufferUpdate: {
                const AmdGpu::PM4CmdStrmoutBufferUpdate* strmout =
                    reinterpret_cast<const PM4CmdStrmoutBufferUpdate*>(header);
                LOG_WARNING(Render_Vulkan,
                            "Unimplemented IT_STRMOUT_BUFFER_UPDATE, update_memory = %u, "
                            "source_select = %s, buffer_select = %u",
                            strmout->update_memory.Value(),
                            enum_name(&enum_names_AmdGpu_SourceSelect,
                                      static_cast<s64>(strmout->source_select.Value())),
                            strmout->buffer_select.Value());
                break;
            }
            case PM4ItOpcode::GetLodStats: {
                // The texture detail statistics a game streams its textures by (lod_stats.h)
                if (count < 3) {
                    LOG_WARNING(Render_Vulkan, "IT_GET_LOD_STATS of %u words", count);
                    break;
                }
                InOrder(LodStatsInOrder, header, header->type3.NumWords() + 1, 0, ~u64{0});
                break;
            }
            case PM4ItOpcode::CondExec: {
                const AmdGpu::PM4CmdCondExec* cond_exec =
                    reinterpret_cast<const PM4CmdCondExec*>(header);
                if (cond_exec->command.Value() != 0) {
                    LOG_WARNING(Render, "IT_COND_EXEC used a reserved command");
                }
                if (rasterizer) {
                    gpu_rasterizer_before_memory_read(rasterizer);
                }
                const bool skip = *cond_exec->Address() == false;
                if (skip) {
                    dcb = NextPacket(dcb,
                                     header->type3.NumWords() + 1 + cond_exec->exec_count.Value());
                    continue;
                }
                break;
            }
            default:
                UNREACHABLE_MSG("Unknown PM4 type 3 opcode 0x%x with count %u",
                                static_cast<u32>(opcode), count);
            }
            dcb = NextPacket(dcb, header->type3.NumWords() + 1);
            break;
        }
    }
}

template <bool is_indirect>
Liverpool::Task Liverpool::ProcessCompute(Common::Span<const u32> acb, u32 vqid) {
    AmdGpu::Liverpool::AscQueueInfo& queue = asc_queues[{vqid}];

    struct IndirectPatch {
        const PM4Header* header;
        VAddr indirect_addr;
    };
    Common::SmallVector<IndirectPatch, 4> indirect_patches;

    VAddr base_addr = reinterpret_cast<VAddr>(acb.data());
    size_t acb_size = acb.size_bytes();
    while (!acb.empty()) {
        ProcessCommands();

        const AmdGpu::PM4Header* header = reinterpret_cast<const PM4Header*>(acb.data());
        u32 next_dw_off = header->type3.NumWords() + 1;

        // If we have a buffered packet, use it.
        if (queue.tmp_dwords > 0) [[unlikely]] {
            header = reinterpret_cast<const PM4Header*>(queue.tmp_packet);
            next_dw_off = header->type3.NumWords() + 1 - queue.tmp_dwords;
            memcpy(queue.tmp_packet + queue.tmp_dwords, acb.data(), next_dw_off * sizeof(u32));
            queue.tmp_dwords = 0;
        }

        // If the packet is split across ring boundary, buffer until next submission
        if (next_dw_off > acb.size()) [[unlikely]] {
            memcpy(queue.tmp_packet, acb.data(), acb.size_bytes());
            queue.tmp_dwords = acb.size();
            if constexpr (!is_indirect) {
                *queue.read_addr += acb.size();
                *queue.read_addr %= queue.ring_size_dw;
            }
            break;
        }

        if (header->type == 2) {
            // Type-2 packet are used for padding purposes
            next_dw_off = 1;
            acb = NextPacket(acb, next_dw_off);
            if constexpr (!is_indirect) {
                *queue.read_addr += next_dw_off;
                *queue.read_addr %= queue.ring_size_dw;
            }
            continue;
        }

        if (header->type == 0) {
            // Registers written one after another, as in the graphics queue
            WriteType0(header, reinterpret_cast<const u32*>(header) + 1, next_dw_off - 1);
            acb = NextPacket(acb, next_dw_off);
            if constexpr (!is_indirect) {
                *queue.read_addr += next_dw_off;
                *queue.read_addr %= queue.ring_size_dw;
            }
            continue;
        }

        if (header->type != 3) {
            // No other types of packets were spotted so far
            UNREACHABLE_MSG("Invalid PM4 type %u", header->type.Value());
        }

        const PM4ItOpcode opcode = header->type3.opcode;
        // For a stall report: the packet this compute queue is at
        retro_atomic_store_relaxed_int(&asc_at, static_cast<int>(vqid << 8 | u32(opcode)));

        const u32* it_body = reinterpret_cast<const u32*>(header) + 1;
        switch (opcode) {
        case PM4ItOpcode::Nop: {
            const AmdGpu::PM4CmdNop* nop = reinterpret_cast<const PM4CmdNop*>(header);
            break;
        }
        case PM4ItOpcode::IndirectBuffer: {
            const AmdGpu::PM4CmdIndirectBuffer* indirect_buffer =
                reinterpret_cast<const PM4CmdIndirectBuffer*>(header);
            Liverpool::Task task = ProcessCompute<true>(
                {indirect_buffer->Address<const u32>(), indirect_buffer->ib_size}, vqid);
            SCOPE_EXIT {
                task.handle.destroy();
            };
            RESUME_ASC(task, vqid);

            while (!task.handle.done()) {
                YIELD_ASC(vqid);
                RESUME_ASC(task, vqid);
            }
            break;
        }
        case PM4ItOpcode::DmaData: {
            const AmdGpu::PM4DmaData* dma_data = reinterpret_cast<const PM4DmaData*>(header);
            if (dma_data->dst_addr_lo == 0x3022C || !rasterizer) {
                break;
            }
            ASSERT(dma_data->command.das == 0);
            if (dma_data->src_sel == DmaDataSrc::Data && dma_data->dst_sel == DmaDataDst::Gds) {
                gpu_rasterizer_fill_buffer(rasterizer, dma_data->dst_addr_lo, dma_data->NumBytes(),
                                           dma_data->data, true);
            } else if ((dma_data->src_sel == DmaDataSrc::Memory ||
                        dma_data->src_sel == DmaDataSrc::MemoryUsingL2) &&
                       dma_data->dst_sel == DmaDataDst::Gds) {
                gpu_rasterizer_copy_buffer(rasterizer, dma_data->dst_addr_lo,
                                           dma_data->SrcAddress<VAddr>(), dma_data->NumBytes(),
                                           true, false);
            } else if (dma_data->src_sel == DmaDataSrc::Data &&
                       (dma_data->dst_sel == DmaDataDst::Memory ||
                        dma_data->dst_sel == DmaDataDst::MemoryUsingL2)) {
                gpu_rasterizer_fill_buffer(rasterizer, dma_data->DstAddress<VAddr>(),
                                           dma_data->NumBytes(), dma_data->data, false);
            } else if (dma_data->src_sel == DmaDataSrc::Gds &&
                       (dma_data->dst_sel == DmaDataDst::Memory ||
                        dma_data->dst_sel == DmaDataDst::MemoryUsingL2)) {
                gpu_rasterizer_copy_buffer(rasterizer, dma_data->DstAddress<VAddr>(),
                                           dma_data->src_addr_lo, dma_data->NumBytes(), false,
                                           true);
            } else if ((dma_data->src_sel == DmaDataSrc::Memory ||
                        dma_data->src_sel == DmaDataSrc::MemoryUsingL2) &&
                       (dma_data->dst_sel == DmaDataDst::Memory ||
                        dma_data->dst_sel == DmaDataDst::MemoryUsingL2)) {
                const u32 num_bytes = dma_data->NumBytes();
                const VAddr src_addr = dma_data->SrcAddress<VAddr>();
                const VAddr dst_addr = dma_data->DstAddress<VAddr>();
                const PM4Header* header =
                    reinterpret_cast<const PM4Header*>(dst_addr - sizeof(PM4Header));
                if (dst_addr >= base_addr && dst_addr < base_addr + acb_size &&
                    num_bytes == sizeof(PM4CmdDispatchIndirect::GroupDimensions) &&
                    header->type == 3 && header->type3.opcode == PM4ItOpcode::DispatchDirect) {
                    indirect_patches.emplace_back(header, src_addr);
                } else {
                    gpu_rasterizer_copy_buffer(rasterizer, dst_addr, src_addr, num_bytes, false,
                                               false);
                }
            } else {
                UNREACHABLE_MSG("WriteData src_sel = %u, dst_sel = %u", u32(dma_data->src_sel),
                                u32(dma_data->dst_sel));
            }
            break;
        }
        case PM4ItOpcode::AcquireMem: {
            break;
        }
        case PM4ItOpcode::Rewind: {
            if (!rasterizer) {
                break;
            }
            const PM4CmdRewind* rewind = reinterpret_cast<const PM4CmdRewind*>(header);
            if (!rewind->Valid()) {
                GameWaitBegin();
                while (!rewind->Valid()) {
                    YIELD_ASC(vqid);
                }
                GameWaitEnd();
            }
            break;
        }
        case PM4ItOpcode::SetShReg: {
            const AmdGpu::PM4CmdSetData* set_data = reinterpret_cast<const PM4CmdSetData*>(header);
            const size_t set_size = (header->type3.NumWords() - 1) * sizeof(u32);

            if (set_data->reg_offset >= 0x200 &&
                set_data->reg_offset <= (0x200 + sizeof(ComputeProgram) / 4)) {
                ASSERT(set_size <= sizeof(ComputeProgram));
                u32* addr = reinterpret_cast<u32*>(&mapped_queues[vqid + 1].cs_state) +
                            (set_data->reg_offset - 0x200);
                memcpy(addr, header + 2, set_size);
            } else {
                memcpy(&regs.reg_array[Regs::ShRegWordOffset + set_data->reg_offset], header + 2,
                       set_size);
                MarkRegs(Regs::ShRegWordOffset + set_data->reg_offset,
                         static_cast<u32>(set_size / sizeof(u32)));
            }
            break;
        }
        case PM4ItOpcode::SetQueueReg: {
            const AmdGpu::PM4CmdSetQueueReg* set_data =
                reinterpret_cast<const PM4CmdSetQueueReg*>(header);
            LOG_WARNING(Render, "Encountered compute SetQueueReg: vqid = %u, reg_offset = 0x%x",
                        set_data->vqid.Value(), set_data->reg_offset.Value());
            break;
        }
        case PM4ItOpcode::DispatchDirect: {
            const AmdGpu::PM4CmdDispatchDirect* dispatch_direct =
                reinterpret_cast<const PM4CmdDispatchDirect*>(header);
            const IndirectPatch* patch = nullptr;
            for (const IndirectPatch& candidate : indirect_patches) {
                if (candidate.header == header) {
                    patch = &candidate;
                    break;
                }
            }
            if (patch) {
                const size_t size = sizeof(PM4CmdDispatchIndirect::GroupDimensions);
                gpu_rasterizer_dispatch_indirect(rasterizer, patch->indirect_addr, 0, size);
                break;
            }
            AmdGpu::ComputeProgram& cs_program = GetCsRegs();
            cs_program.dim_x = dispatch_direct->dim_x;
            cs_program.dim_y = dispatch_direct->dim_y;
            cs_program.dim_z = dispatch_direct->dim_z;
            cs_program.dispatch_initiator = dispatch_direct->dispatch_initiator;
            if (!rasterizer || (cs_program.dispatch_initiator & 1) == 0) {
                break;
            }
            const void* const cmd_address = reinterpret_cast<const void*>(header);
            ScopeMarker(rasterizer, "asc[%u]:0x%llx:DispatchDirect", vqid, cmd_address,
                        [&] { gpu_rasterizer_dispatch_direct(rasterizer); });
            break;
        }
        case PM4ItOpcode::DispatchIndirect: {
            const AmdGpu::PM4CmdDispatchIndirectMec* dispatch_indirect =
                reinterpret_cast<const PM4CmdDispatchIndirectMec*>(header);
            AmdGpu::ComputeProgram& cs_program = GetCsRegs();
            const VAddr ib_address = dispatch_indirect->Address<VAddr>();
            const size_t size = sizeof(PM4CmdDispatchIndirect::GroupDimensions);
            if (!rasterizer || (cs_program.dispatch_initiator & 1) == 0) {
                break;
            }
            const void* const cmd_address = reinterpret_cast<const void*>(header);
            ScopeMarker(rasterizer, "asc[%u]:0x%llx:DispatchIndirect", vqid, cmd_address,
                        [&] { gpu_rasterizer_dispatch_indirect(rasterizer, ib_address, 0, size); });
            break;
        }
        case PM4ItOpcode::WriteData: {
            const AmdGpu::PM4CmdWriteData* write_data =
                reinterpret_cast<const PM4CmdWriteData*>(header);
            ASSERT(write_data->dst_sel.Value() == 2 || write_data->dst_sel.Value() == 5);
            if (write_data->wr_one_addr.Value()) {
                UNREACHABLE();
            }
            InOrder(WriteDataInOrder, header, header->type3.NumWords() + 1,
                    write_data->Address<VAddr>(), (header->type3.count.Value() - 2) * 4u);
            NoteWriteDataLabels(rasterizer, write_data);
            break;
        }
        case PM4ItOpcode::MemSemaphore: {
            const AmdGpu::PM4CmdMemSemaphore* mem_semaphore =
                reinterpret_cast<const PM4CmdMemSemaphore*>(header);
            if (mem_semaphore->IsSignaling()) {
                InOrder(SemaphoreSignalInOrder, header, sizeof(PM4CmdMemSemaphore) / sizeof(u32),
                        mem_semaphore->Address<VAddr>(), sizeof(u64));
            } else {
                if (!mem_semaphore->Signaled()) {
                    GameWaitBegin();
                    StallWatch watch;
                    while (!mem_semaphore->Signaled()) {
                        if (watch.Long()) {
                            TellSemaphore("ASC", vqid, mem_semaphore);
                        }
                        YIELD_ASC(vqid);
                    }
                    GameWaitEnd();
                }
                mem_semaphore->Decrement();
            }
            break;
        }
        case PM4ItOpcode::WaitRegMem: {
            const AmdGpu::PM4CmdWaitRegMem* wait_reg_mem =
                reinterpret_cast<const PM4CmdWaitRegMem*>(header);
            ASSERT(wait_reg_mem->engine.Value() == PM4CmdWaitRegMem::Engine::Me);
            if (!wait_reg_mem->Test(regs.reg_array) &&
                !PendingLabelMeets(rasterizer, wait_reg_mem)) {
                GameWaitBegin();
                StallWatch watch;
                while (!wait_reg_mem->Test(regs.reg_array)) {
                    if (watch.Long()) {
                        TellWaitRegMem("ASC", vqid, wait_reg_mem, regs.reg_array);
                    }
                    YIELD_ASC(vqid);
                }
                GameWaitEnd();
            }
            break;
        }
        case PM4ItOpcode::ReleaseMem: {
            // The queue's pipe, then the packet
            u32 release[1 + sizeof(PM4CmdReleaseMem) / sizeof(u32)];
            release[0] = queue.pipe_id;
            memcpy(release + 1, header, sizeof(PM4CmdReleaseMem));
            // The fence, or as much as a GDS copy can write
            const auto* rel = reinterpret_cast<const PM4CmdReleaseMem*>(header);
            InOrder(ReleaseMemInOrder, release, sizeof(release) / sizeof(u32),
                    rel->Address<VAddr>(), 256_KB);
            NoteFenceLabel(rasterizer, rel->Address<VAddr>(), rel->data_sel.Value(),
                           rel->DataDWord(), rel->DataQWord());
            break;
        }
        case PM4ItOpcode::EventWrite: {
            // const auto* event = reinterpret_cast<const PM4CmdEventWrite*>(header);
            break;
        }
        default:
            UNREACHABLE_MSG("Unknown PM4 type 3 opcode 0x%x with count %u",
                            static_cast<u32>(opcode), header->type3.NumWords());
        }

        acb = NextPacket(acb, next_dw_off);

        if constexpr (!is_indirect) {
            *queue.read_addr += next_dw_off;
            *queue.read_addr %= queue.ring_size_dw;
        }
    }
}

void Liverpool::EventEosInOrder(void* ctx, const u32* data, u32) {
    Liverpool* const self = static_cast<Liverpool*>(ctx);
    const PM4CmdEventWriteEos* event_eos = reinterpret_cast<const PM4CmdEventWriteEos*>(data);
    if (self->rasterizer) {
        gpu_rasterizer_on_fence(self->rasterizer);
    }
    event_eos->SignalFence([](void* address, u64 value, u32 num_bytes) {
        Core::MemoryManager* memory = Core::Memory::Instance();
        ASSERT(memory->TryWriteBacking(address, &value, num_bytes));
    });
    if (event_eos->command == PM4CmdEventWriteEos::Command::GdsStore) {
        ASSERT(event_eos->size == 1);
        if (self->rasterizer) {
            gpu_rasterizer_finish(self->rasterizer);
            const u32 value =
                gpu_rasterizer_read_data_from_gds(self->rasterizer, event_eos->gds_index);
            *event_eos->Address() = value;
        }
    }
}

void Liverpool::EventEopInOrder(void* ctx, const u32* data, u32) {
    Liverpool* const self = static_cast<Liverpool*>(ctx);
    const PM4CmdEventWriteEop* event_eop = reinterpret_cast<const PM4CmdEventWriteEop*>(data);
    if (self->rasterizer) {
        gpu_rasterizer_on_fence(self->rasterizer);
    }
    event_eop->SignalFence(
        [](void* address, u64 value, u32 num_bytes) {
            Core::MemoryManager* memory = Core::Memory::Instance();
            ASSERT(memory->TryWriteBacking(address, &value, num_bytes));
        },
        [] { Platform::IrqC::Instance()->Signal(Platform::InterruptId::GfxEop); });
}

void Liverpool::WriteDataInOrder(void* ctx, const u32* data, u32) {
    Liverpool* const self = static_cast<Liverpool*>(ctx);
    const PM4CmdWriteData* write_data = reinterpret_cast<const PM4CmdWriteData*>(data);
    const PM4Header* header = reinterpret_cast<const PM4Header*>(data);
    const u32 data_size = (header->type3.count.Value() - 2) * 4;
    if (self->rasterizer) {
        gpu_rasterizer_on_fence(self->rasterizer);
    }
    memcpy(write_data->Address<void*>(), write_data->data, data_size);
}

void Liverpool::SemaphoreSignalInOrder(void*, const u32* data, u32) {
    reinterpret_cast<const PM4CmdMemSemaphore*>(data)->Signal();
}

void Liverpool::LodStatsInOrder(void*, const u32* data, u32) {
    u64 address = 0;
    const unsigned reports = lod_stats_packet(data + 1, &address);
    u64 entries[LOD_STATS_BANKS];
    lod_stats_collect(entries);
    // Through the backing: the buffer may be on pages the GPU's tracking protects
    Core::MemoryManager* memory = Core::Memory::Instance();
    bool written = reports != 0;
    for (unsigned i = 0; written && i < reports; i++) {
        written = memory->TryWriteBacking(
            reinterpret_cast<void*>(address + LOD_STATS_REPORT_OFFSET +
                                    u64{i} * LOD_STATS_REPORT_BYTES),
            entries, sizeof(entries));
    }
    if (!written) {
        LOG_WARNING(Render_Vulkan, "IT_GET_LOD_STATS: no room at 0x%" PRIx64, address);
    }
}

void Liverpool::OcclusionInOrder(void* ctx, const u32* data, u32) {
    static constexpr u64 OcclusionCounterValidMask = 0x8000000000000000ULL;
    Liverpool* const self = static_cast<Liverpool*>(ctx);
    u64 occlusion[3];
    memcpy(occlusion, data, sizeof(occlusion));
    // The host's occlusion queries, where it has them: the pixels the draws let through
    if (self->rasterizer && gpu_rasterizer_occlusion_dump(self->rasterizer, occlusion[0],
                                                          static_cast<u32>(occlusion[2]))) {
        return;
    }
    u64* results = reinterpret_cast<u64*>(occlusion[0]);
    for (u64 i = 0; i < occlusion[2]; ++i, results += 2) {
        *results = occlusion[1] | OcclusionCounterValidMask;
    }
}

void Liverpool::ReleaseMemInOrder(void* ctx, const u32* data, u32) {
    Liverpool* const self = static_cast<Liverpool*>(ctx);
    const u32 pipe_id = data[0];
    const PM4CmdReleaseMem* release_mem = reinterpret_cast<const PM4CmdReleaseMem*>(data + 1);
    if (self->rasterizer) {
        gpu_rasterizer_on_fence(self->rasterizer);
    }
    release_mem->SignalFence(
        [pipe_id] {
            Platform::IrqC::Instance()->Signal(static_cast<Platform::InterruptId>(pipe_id));
        },
        [self](VAddr dst, u16 gds_index, u16 num_dwords) {
            gpu_rasterizer_copy_buffer(self->rasterizer, dst, gds_index, num_dwords * sizeof(u32),
                                       false, true);
        });
}

void Liverpool::DeCounterInOrder(void* ctx, const u32*, u32) {
    retro_atomic_fetch_add_int(&static_cast<Liverpool*>(ctx)->cblock.de_count_recorded, 1);
}

Liverpool::CmdBuffer Liverpool::CopyCmdBuffers(Common::Span<const u32> dcb,
                                               Common::Span<const u32> ccb) {
    // Into room the GPU thread is done with; with none free, read where the game has them, as
    // with the copying off (cmd_copy_ring.h)
    const u32* dcb_copy = nullptr;
    const u32* ccb_copy = nullptr;
    if (!copy_ring || !cmd_copy_ring_copy(copy_ring, dcb.data(), dcb.size(), ccb.data(), ccb.size(),
                                          &dcb_copy, &ccb_copy)) {
        return CmdBuffer{dcb, ccb};
    }
    return CmdBuffer{Common::Span<const u32>{dcb_copy, dcb.size()},
                     Common::Span<const u32>{ccb_copy, ccb.size()}};
}

void Liverpool::SubmitGfx(Common::Span<const u32> dcb, Common::Span<const u32> ccb) {
    AmdGpu::Liverpool::GpuQueue& queue = mapped_queues[GfxQueueId];

    if (emu_settings_get_copy_gpu_buffers()) {
        const CmdBuffer copied = CopyCmdBuffers(dcb, ccb);
        dcb = copied.dcb;
        ccb = copied.ccb;
    }

    Liverpool::Task task = ProcessGraphics(dcb);
    // Counted before the GPU thread can finish it, as everything below is
    if (copy_ring) {
        cmd_copy_ring_submitted(copy_ring, !ccb.empty());
    }
    // Counted before it is visible, so the GPU thread never takes num_submits below zero
    if (!ccb.empty()) {
        retro_atomic_fetch_add_int(&submit_seq, 1);
        retro_atomic_fetch_add_int(&num_submits, 1);
        ce_submits.Push(ProcessCeUpdate(ccb).handle);
    }
    retro_atomic_fetch_add_int(&submit_seq, 1);
    retro_atomic_fetch_add_int(&num_submits, 1);
    queue.submits.Push(task.handle);
    retro_eventcount_notify(&work_ec);
}

void Liverpool::SubmitAsc(u32 gnm_vqid, Common::Span<const u32> acb) {
    ASSERT_MSG(gnm_vqid > 0 && gnm_vqid < NumTotalQueues, "Invalid virtual ASC queue index");
    AmdGpu::Liverpool::GpuQueue& queue = mapped_queues[gnm_vqid];

    const u32 vqid = gnm_vqid - 1;
    const Liverpool::Task& task = ProcessCompute(acb, vqid);
    u32 mapped = static_cast<u32>(retro_atomic_load_relaxed_int(&num_mapped_queues));
    while (mapped < gnm_vqid + 1 &&
           !(retro_atomic_cas_int(&num_mapped_queues, mapped, gnm_vqid + 1) ||
             ((mapped = static_cast<u32>(retro_atomic_load_acquire_int(&num_mapped_queues))),
              false))) {
    }
    retro_atomic_fetch_add_int(&submit_seq, 1);
    retro_atomic_fetch_add_int(&num_submits, 1);
    queue.submits.Push(task.handle);
    retro_eventcount_notify(&work_ec);
}

} // namespace AmdGpu

// The GPU and the presenter, made as libSceGnmDriver is registered (gnm_gpu_create)
// The renderer, through the seam (video_core/gpu_backend.h): gone with the core, after the GPU
// it was made for, as it always was
static struct PresenterHolder {
    gpu_presenter* gpu{};
    ~PresenterHolder() {
        if (gpu) {
            gpu_presenter_destroy(gpu);
        }
    }
} presenter;
static std::unique_ptr<AmdGpu::Liverpool> liverpool;

static_assert(GNM_GPU_NUM_COMPUTE_PIPES == AmdGpu::Liverpool::NumComputePipes);
static_assert(GNM_GPU_NUM_QUEUES_PER_PIPE == AmdGpu::Liverpool::NumQueuesPerPipe);
static_assert(GNM_GPU_NUM_COMPUTE_RINGS == AmdGpu::Liverpool::NumComputeRings);

// The GPU's side of libSceGnmDriver (gnm_gpu_c.h)

#ifdef _WIN32
// What the Direct3D 12 renderer needs of the core (gpu_d3d12_host_t): its C names none of this
static int D3D12TakeGameSize(uint32_t* width, uint32_t* height) {
    u32 game_width;
    u32 game_height;
    if (!Libretro::TakeGameSize(game_width, game_height)) {
        return 0;
    }
    *width = game_width;
    *height = game_height;
    return 1;
}

static void D3D12DefaultSize(uint32_t* width, uint32_t* height) {
    *width = emu_settings_get_window_width();
    *height = emu_settings_get_window_height();
}

static void D3D12SetGameSize(uint32_t width, uint32_t height) {
    Libretro::SetGameSize(width, height);
}

static uint8_t* D3D12AcquireFrameSlot(uint32_t* slot) {
    u32 taken = 0;
    uint8_t* const place = Libretro::AcquireFrameSlot(taken);
    *slot = taken;
    return place;
}

static void D3D12PublishFrameSlot(uint32_t slot, uint32_t width, uint32_t height) {
    Libretro::PublishFrameSlot(slot, width, height);
}

static void D3D12ReleaseFrameSlot(uint32_t slot) {
    Libretro::ReleaseFrameSlot(slot);
}

static void D3D12PushFrame(const void* pixels, uint32_t width, uint32_t height) {
    Libretro::PushFrame(pixels, width, height, false);
}

static void D3D12FramesNotShared(const char* why) {
    // Only where the frontend asked for the picture on the GPU, and has not been told yet
    if (Libretro::GpuFramesWanted() && !Libretro::GpuFramesActive()) {
        Libretro::GpuFramesFailed(why);
    }
}

static void D3D12Trouble(const char* text) {
    LOG_ERROR(Render, "Direct3D 12: %s", text);
}

static int D3D12FramesWanted(void) {
    return Libretro::GpuFramesWantedDirect3D12();
}

static int D3D12FrontendAdapter(uint8_t* luid) {
    return Libretro::FrontendAdapter(luid);
}

static int D3D12GameSizePending(void) {
    return Libretro::GameSizePending();
}

static uint32_t D3D12FrameImages(void) {
    return Libretro::GpuFrameImages();
}

static int D3D12ShareImages(const uint64_t* handles, uint32_t count, uint32_t width,
                            uint32_t height, uint32_t format, uint32_t depth_format,
                            uint32_t motion_format, const uint8_t* adapter_luid) {
    return Libretro::ShareImagesDirect3D12(handles, count, width, height, format, adapter_luid,
                                           depth_format, motion_format);
}

static int D3D12FramesShared(void) {
    return Libretro::GpuFramesActive();
}

static uint32_t D3D12AcquireImage(int* generation) {
    return Libretro::AcquireImage(*generation);
}

static void D3D12PushImage(uint32_t image, int generation, uint32_t width, uint32_t height,
                           const gpu_d3d12_frame_inputs_t* inputs) {
    Libretro::PushImage(image, generation, width, height,
                        {inputs->written, inputs->motion_scale_x, inputs->motion_scale_y});
}

static int D3D12UpscalerPicture(void) {
    return Libretro::UpscalerPicture();
}

static void D3D12UpscalerReady(int is_ready) {
    Libretro::UpscalerReady(is_ready != 0, true);
}

static int D3D12FramesRestart(void) {
    return Libretro::GpuFramesRestart();
}

static void D3D12RetryGameSize(void) {
    Libretro::RetryGameSize();
}

// The game's draws described for the Direct3D 12 renderer (d3d12_draws.h): the shader front is
// the Vulkan renderer's (PipelineCache), made without a Vulkan device and with modules that
// are DXIL; the rest is the registers'

/// The stages a draw can have
static constexpr u32 D3D12FrontStages = 5;
/// The buffers a stage can have (dxil_emit.h)
static constexpr u32 D3D12StageBuffers = 64;
static constexpr u32 D3D12StageImages = DXIL_EMIT_IMAGES_MAX;
static constexpr u32 D3D12StageSamplers = DXIL_EMIT_SAMPLERS_MAX;

static struct D3D12Front {
    gpu_presenter* presenter; ///< of this renderer, until its GPU is gone
    AmdGpu::Liverpool* gpu{};
    std::unique_ptr<Vulkan::PipelineCache> cache;
    bool leaves_out{}; ///< a draw whose shader is being translated is left out, not waited for
    bool takes_stencil{}; ///< the device takes the stencil's value from a pixel shader
    d3d12_draw_buffer_t buffers[D3D12FrontStages][D3D12StageBuffers];
    d3d12_draw_image_t images[D3D12FrontStages][D3D12StageImages];
    d3d12_draw_sampler_t samplers[D3D12FrontStages][D3D12StageSamplers];
    d3d12_vertex_attribute_t attributes[D3D12_PIPELINE_VERTEX_INPUTS];
    float window[4]; ///< x's scale and offset, and y's (DXIL_IR_POSITION_WINDOW)
    /// Modules the front let go of: a pipeline may be in the making of one, so they stay until
    /// none is made any more
    std::vector<d3d12_shader_t*> let_go;
} d3d12_front;

static void D3D12StopQueries() {
    if (d3d12_front.presenter) {
        gpu_d3d12_presenter_stop_queries(d3d12_front.presenter);
        d3d12_front.presenter = nullptr;
    }
}

static Vulkan::ShaderModuleHandle D3D12ShaderHandle(d3d12_shader_t* shader) {
    static_assert(sizeof(Vulkan::ShaderModuleHandle) == sizeof(shader));
    return reinterpret_cast<Vulkan::ShaderModuleHandle>(shader);
}

static Vulkan::ShaderModuleHandle D3D12MakeShader(void*, const Shader::Info& info,
                                                  const Shader::RuntimeInfo& runtime_info,
                                                  const gcn_program_t& program, size_t) {
    ir_inst_pool_t* const pool = program.blocks[0]->pool;
    dxil_ir_program_t flat;
    gcn_flatten_program(&flat, &program, &runtime_info);
    if (!d3d12_front.takes_stencil) {
        flat.pixel_ways |= DXIL_IR_PIXEL_NO_STENCIL;
    }
    dxil_translation_t translation;
    d3d12_shader_t* const shader =
        dxil_translate(&translation, &flat, pool)
            ? d3d12_shader_create(translation.container, translation.container_size,
                                  translation.result)
            : nullptr;
    ir_scratch_reset(pool);
    if (!shader) {
        LOG_WARNING(Render, "Direct3D 12: %s shader 0x%" PRIx64 " is not translated",
                    Shader::NameOf(info.hw_stage), info.pgm_hash);
    }
    return D3D12ShaderHandle(shader);
}

// The pipelines kept between runs (d3d12_kept.h), in a file of the game's cache of their own,
// with the shaders the front keeps there

static void D3D12KeepRecord(uint64_t key_hash, int is_compute, void* record, size_t size) {
    char name[32];
    snprintf(name, sizeof(name), "%c_0x%016" PRIx64, is_compute ? 'c' : 'g', key_hash);
    Storage::DataBase::Instance().Save(Storage::BlobType::PipelineKey, name, record, size);
}

static void D3D12EachRecord(void (*fn)(void* ctx, const void* record, size_t size), void* ctx) {
    struct Walk {
        void (*fn)(void* ctx, const void* record, size_t size);
        void* ctx;
    } walk{fn, ctx};
    if (!Storage::DataBase::Instance().IsOpened()) {
        return;
    }
    Storage::DataBase::Instance().ForEachBlob(
        Storage::BlobType::PipelineKey,
        [](void* user, Common::Span<const u8> data) {
            const Walk& to = *static_cast<const Walk*>(user);
            to.fn(to.ctx, data.data(), data.size());
        },
        &walk);
}

static const d3d12_shader_t* D3D12KeptShader(uint64_t stage_hash) {
    return reinterpret_cast<const d3d12_shader_t*>(d3d12_front.cache->LoadKeptStage(stage_hash));
}

static const d3d12_kept_host_t* D3D12KeepsPipelines(void) {
    static const d3d12_kept_host_t kept = {D3D12KeepRecord, D3D12EachRecord, D3D12KeptShader};
    return Storage::DataBase::Instance().IsOpened() ? &kept : nullptr;
}

static void D3D12PipelinesReady(uint32_t records, uint32_t made, uint32_t from_driver) {
    LOG_INFO(Render, "Preloaded %u pipelines (the driver had %u of them compiled)", made,
             from_driver);
    if (records > made) {
        LOG_WARNING(Render, "%u kept pipelines were not made: they are when a draw needs them",
                    records - made);
    }
}

static int D3D12DrawsStart(const d3d12_device* device) {
    const d3d12_device_caps_t& caps = device->caps;
    Vulkan::ShaderFrontDevice front{};
    front.vertex_input_dynamic = true;
    front.geometry_stage = true;
    front.tessellation = true;
    front.stages_meet = true;
    front.viewport_y_up = true;
    front.free_module = [](void*, void* module) {
        if (module) {
            d3d12_front.let_go.push_back(static_cast<d3d12_shader_t*>(module));
        }
    };
    front.drop_module = [](void*, Vulkan::ShaderModuleHandle module) {
        d3d12_shader_free(reinterpret_cast<d3d12_shader_t*>(module));
    };
    front.module_from_program = D3D12MakeShader;
    front.pack_module = [](void*, Vulkan::ShaderModuleHandle module, void* out) {
        return d3d12_shader_pack(reinterpret_cast<const d3d12_shader_t*>(module), out);
    };
    front.unpack_module = [](void*, const void* data, size_t size) {
        return D3D12ShaderHandle(d3d12_shader_unpack(data, size));
    };
    front.is_packed = [](void*, Vulkan::ShaderModuleHandle module, const void* data, size_t size) {
        return d3d12_shader_is_packed(reinterpret_cast<const d3d12_shader_t*>(module), data,
                                      size) != 0;
    };
    front.pack_name = Storage::DataBase::Direct3D12Pack;
    // What the translator writes for, which is what every Direct3D 12 device taken has
    // (d3d12_device_create), and of the rest what this one says
    Shader::Profile profile{};
    profile.max_viewport_width = D3D12_VIEWPORT_BOUNDS_MAX;
    profile.max_viewport_height = D3D12_VIEWPORT_BOUNDS_MAX;
    profile.max_shared_memory_size = D3D12_CS_TGSM_REGISTER_COUNT * sizeof(u32);
    profile.subgroup_size = caps.wave_lanes_min != 0 ? caps.wave_lanes_min : 64;
    profile.support_int64 = caps.int64_ops != 0;
    profile.support_float64 = caps.doubles != 0;
    // Weights read and the attributes mixed by the shader, as the console's shader does it
    profile.supports_fragment_shader_barycentric = caps.barycentrics != 0;
    profile.needs_manual_interpolation = caps.barycentrics != 0;
    profile.fast_shader_math = emu_settings_get_fast_shader_math();
    profile.numbers_from_draw_start = true;
    profile.supports_shader_stencil_export = caps.stencil_from_shader != 0;
    d3d12_front.takes_stencil = caps.stencil_from_shader != 0;
    d3d12_front.leaves_out = emu_settings_get_async_shaders();
    d3d12_front.cache = std::make_unique<Vulkan::PipelineCache>(front, profile, d3d12_front.gpu);
    // What the front would have deferred on a scheduler only puts a module on the list
    d3d12_front.cache->SetDeferSink(
        [](void*, Vulkan::PipelineCache::DeferFn fn, void* a, void* b) { fn(a, b); }, nullptr);
    return 1;
}

static void D3D12DrawsStop(void) {
    d3d12_front.cache.reset();
    for (d3d12_shader_t* const shader : d3d12_front.let_go) {
        d3d12_shader_free(shader);
    }
    d3d12_front.let_go.clear();
}

static int D3D12WaitsForShaders(void) {
    return !d3d12_front.leaves_out;
}

static void D3D12ReadMemory(void* to, uint64_t address, uint64_t size) {
    // A descriptor can name an address no game has
    if (((address + size) >> Core::AddressSpace::Traits::ADDRESS_SPACE_BITS) != 0) {
        memset(to, 0, size);
        return;
    }
    Core::Memory::Instance()->CopySparseMemory(address, static_cast<u8*>(to), size);
}

/// How @info has its image in the game's memory, for the untiler; its format is the caller's
static void D3D12LayTexture(const VideoCore::ImageInfo& info, u32 levels,
                            d3d12_texture_desc_t* desc) {
    desc->address = info.guest_address;
    desc->bytes = info.guest_size;
    desc->texel_bits = info.num_bits;
    desc->is_tiled = info.props.is_tiled;
    desc->is_macro_tiled = info.props.is_tiled && amdgpu_tile_mode(info.tile_mode)->is_macro;
    desc->is_block = info.props.is_block;
    desc->bank_swizzle = info.bank_swizzle;
    desc->micro_tiled_levels = info.micro_tiled_mips;
    if (info.props.is_tiled) {
        image_layout_tiling(info.tile_mode, info.num_bits, info.num_samples, 0, desc->tiling);
    }
    for (u32 mip = 0; mip < levels; ++mip) {
        const VideoCore::MipInfo& from = info.mips_layout[mip];
        const u32 dim = info.props.is_block ? 4 : 1;
        desc->levels[mip].pitch = std::max<u32>((from.pitch + dim - 1) / dim, 1);
        desc->levels[mip].height = std::max<u32>((from.height + dim - 1) / dim, 1);
        desc->levels[mip].offset = from.offset;
        desc->levels[mip].layer_bytes =
            info.props.is_volume ? 0 : from.size / std::max<u32>(info.resources.layers, 1);
    }
    desc->image.dimensions = info.props.is_volume ? 3 : 2;
    desc->image.sample_count = 1;
    desc->image.mip_count = static_cast<u8>(levels);
    desc->image.width = info.size.width;
    desc->image.height = info.size.height;
    desc->image.depth_or_layers =
        static_cast<u16>(info.props.is_volume ? info.size.depth : info.resources.layers);
}

/// Only the slices from @first on: what is drawn into begins there (D3D12DescribeColour). False
/// where slices do not lie one after the other.
static bool D3D12LaySlicesFrom(u32 first, d3d12_texture_desc_t* desc) {
    const u32 bytes = desc->levels[0].layer_bytes;
    if (first == 0) {
        return true;
    }
    if (first >= desc->image.depth_or_layers || bytes == 0) {
        return false;
    }
    desc->address += u64(first) * bytes;
    desc->bytes -= first * bytes;
    desc->image.depth_or_layers -= static_cast<u16>(first);
    desc->first_layer = first;
    return true;
}

/// How the game's memory has the draw's depth, or its colour target @slot (from 1), from the first
/// slice that is drawn into
static int D3D12DescribeTargetMemory(uint32_t slot, d3d12_texture_desc_t* desc) {
    if (slot == D3D12_DRAW_SLOT_DEPTH) {
        // The depth; its stencil is in memory of its own, and is not read
        const AmdGpu::Regs& regs = d3d12_front.gpu->regs;
        const AmdGpu::DepthBuffer& db = regs.depth_buffer;
        const u32 first = regs.depth_view.slice_start & 0xffu;
        const u32 slices = std::max<u32>(regs.depth_view.NumSlices(), first + 1);
        if (!db.DepthValid() || db.NumSamples() != 1) {
            return 0;
        }
        const VideoCore::ImageInfo info{db, slices, 0, d3d12_front.gpu->last_db_extent, false};
        if (info.guest_size == 0 ||
            (slices > 1 && amdgpu_tile_mode(info.tile_mode)->thickness > 1)) {
            return 0;
        }
        D3D12LayTexture(info, 1, desc);
        desc->image.format = info.num_bits == 16 ? DXGI_FORMAT_R16_UNORM : DXGI_FORMAT_R32_FLOAT;
        return D3D12LaySlicesFrom(first, desc);
    }
    const AmdGpu::ColorBuffer& col_buf = d3d12_front.gpu->regs.color_buffers[slot - 1];
    liverpool_d3d12_format_t format;
    if (!col_buf || col_buf.NumSamples() != 1 ||
        !liverpool_d3d12_surface_format(static_cast<u32>(col_buf.GetDataFmt()),
                                        static_cast<u32>(col_buf.GetNumberFmt()), &format)) {
        return 0;
    }
    const VideoCore::ImageInfo info{col_buf, d3d12_front.gpu->last_cb_extent[slot - 1]};
    if (info.guest_size == 0 || info.resources.layers == 0 ||
        (info.resources.layers > 1 && amdgpu_tile_mode(info.tile_mode)->thickness > 1)) {
        return 0;
    }
    D3D12LayTexture(info, 1, desc);
    desc->image.format = static_cast<u16>(format.format);
    desc->is_turned = format.is_turned;
    return D3D12LaySlicesFrom(col_buf.BaseSlice(), desc);
}

/// And of the picture it shows from @address
static int D3D12DescribeShownMemory(const void* group, uint64_t address,
                                    d3d12_texture_desc_t* desc) {
    const auto& shown = *static_cast<const BufferAttributeGroup*>(group);
    bool is_ten_bit = false;
    switch (shown.attrib.pixel_format) {
    case VIDEO_OUT_PIXEL_FORMAT_A8B8G8R8_SRGB:
    case VIDEO_OUT_PIXEL_FORMAT_A8R8G8B8_SRGB:
        break;
    case VIDEO_OUT_PIXEL_FORMAT_A2R10G10B10:
    case VIDEO_OUT_PIXEL_FORMAT_A2R10G10B10_SRGB:
    case VIDEO_OUT_PIXEL_FORMAT_A2R10G10B10_BT2020_PQ:
        is_ten_bit = true;
        break;
    default:
        return 0;
    }
    if (shown.attrib.width == 0 || shown.attrib.height == 0) {
        return 0;
    }
    const VideoCore::ImageInfo info{shown, address};
    D3D12LayTexture(info, 1, desc);
    desc->image.format =
        is_ten_bit ? DXGI_FORMAT_R10G10B10A2_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    return 1;
}

/// The image a texture's descriptor describes, laid out as the Vulkan renderer has it
/// (VideoCore::ImageInfo)
static int D3D12DescribeTexture(const uint64_t words[4], d3d12_texture_desc_t* desc) {
    AmdGpu::Image image;
    static_assert(sizeof(image) == 4 * sizeof(words[0]));
    memcpy(&image, words, sizeof(image));
    liverpool_d3d12_format_t format;
    // More than one sample is only ever drawn into, and a linear general image has no pitch
    // the layout knows of
    if (!image.Valid() || image.NumSamples() != 1 ||
        image.GetTileMode() == AMDGPU_TILE_DISPLAY_LINEAR_GENERAL ||
        !liverpool_d3d12_surface_format(static_cast<u32>(image.GetDataFmt()),
                                        static_cast<u32>(image.GetNumberFmt()), &format)) {
        return 0;
    }
    const VideoCore::ImageInfo info{image, Shader::ImageResource{}};
    if (info.resources.levels > D3D12_TEXTURES_LEVELS || info.guest_size == 0) {
        return 0;
    }
    // No more levels than halve it to one texel
    u32 largest = std::max({info.size.width, info.size.height, info.size.depth});
    u32 levels = 1;
    while (largest >>= 1) {
        ++levels;
    }
    D3D12LayTexture(info, std::min<u32>(levels, info.resources.levels), desc);
    // A line of texels is read as a picture one high, as the shaders have it
    // (program_dump.c: flat_image)
    desc->image.format = static_cast<u16>(format.format);
    desc->is_turned = format.is_turned;
    return 1;
}

/// The game's memory where it lies: in the backing, where it is one run there, which the game
/// cannot take away or protect while it is read; else through the game's own addresses
static const void* D3D12LendMemory(uint64_t address, uint64_t size, uint64_t* there) {
    const Core::MemoryManager* const memory = Core::Memory::Instance();
    u64 offset = 0;
    u64 run = memory->BackingRun(address, size, &offset);
    *there = run;
    if (run == 0 || offset == ~u64{0}) {
        *there = 0;
        return nullptr;
    }
    const u8* const place = memory->BackingBase() + offset;
    bool whole = true;
    while (*there < size) {
        run = memory->BackingRun(address + *there, size - *there, &offset);
        if (run == 0 || offset == ~u64{0}) {
            break;
        }
        *there += run;
        whole = false;
    }
    return whole ? place : reinterpret_cast<const void*>(address);
}

/// The game's memory that is the GPU's, and its pages watched for writes: what the Vulkan
/// rasterizer has as its own (mapped_ranges, page_manager)
static struct D3D12Memory {
    Common::Published<IntervalList<>> mapped;
    VideoCore::PageManager* pages{};
    gpu_rasterizer* rasterizer{}; ///< whose they are: another when the renderer is made anew
} d3d12_memory;

static int D3D12MemoryIsMapped(uint64_t address, uint64_t size) {
    return size != 0 && address <= ~u64{0} - size &&
           d3d12_memory.mapped.Read([&](const IntervalList<>& ranges) {
               return ranges.Contains(address, address + size);
           });
}

static int D3D12MemoryTouchesMapped(uint64_t address, uint64_t size) {
    return size != 0 && address <= ~u64{0} - size &&
           d3d12_memory.mapped.Read([&](const IntervalList<>& ranges) {
               return ranges.Overlaps(address, address + size);
           });
}

static void D3D12WatchMemory(uint64_t address, uint64_t size, int on) {
    // Memory that is not the GPU's is not watched: a write to it would be nobody's to serve
    if (d3d12_memory.pages && D3D12MemoryIsMapped(address, size)) {
        d3d12_memory.pages->UpdatePageWatchers(
            address, size, on ? VideoCore::PageOp::Watch : VideoCore::PageOp::Unwatch);
    }
}

static int D3D12IsWatchable(uint64_t address, uint64_t size) {
    return d3d12_memory.pages && D3D12MemoryIsMapped(address, size);
}

static void D3D12WatchReads(uint64_t address, uint64_t size, int on) {
    if (d3d12_memory.pages && D3D12MemoryIsMapped(address, size)) {
        d3d12_memory.pages->UpdatePageWatchers(address, size, VideoCore::PageOp::None,
                                               on ? VideoCore::PageOp::Watch
                                                  : VideoCore::PageOp::Unwatch);
    }
}

static void D3D12LandMemory(uint64_t address, const void* from, uint64_t size) {
    Core::Memory::Instance()->TryWriteBacking(reinterpret_cast<void*>(address), from, size);
}

/// What the GPU Readbacks option asks for: relaxed, what the GPU wrote is brought back where the
/// game writes; precise, where it reads too
static const d3d12_landing_host_t* D3D12Readbacks(void) {
    static const d3d12_landing_host_t relaxed = {D3D12LandMemory, nullptr};
    static const d3d12_landing_host_t precise = {D3D12LandMemory, D3D12WatchReads};
    switch (emu_settings_get_readbacks_mode()) {
    case EMU_READBACKS_RELAXED:
        return &relaxed;
    case EMU_READBACKS_PRECISE:
        return &precise;
    default:
        return nullptr;
    }
}

static int D3D12ResultsAreAll(void) {
    return emu_settings_get_readback_linear_images_enabled();
}

static void D3D12RunWithDraws(void (*fn)(void* ctx), void* ctx) {
    AmdGpu::Liverpool* const gpu = d3d12_front.gpu;
    if (sthread_get_current_thread_id() == gpu->GetGpuCommandProcessorThread()) {
        fn(ctx);
    } else {
        gpu->SendCommand<true>([fn, ctx] { fn(ctx); });
    }
}

static void D3D12MemoryChanges(gpu_rasterizer* rasterizer, uint64_t address, uint64_t size,
                               int what) {
    switch (what) {
    case GPU_D3D12_MEMORY_REGISTERED:
        if (!d3d12_memory.pages || d3d12_memory.rasterizer != rasterizer) {
            delete d3d12_memory.pages;
            d3d12_memory.pages = new VideoCore::PageManager(rasterizer);
            d3d12_memory.rasterizer = rasterizer;
        }
        d3d12_memory.pages->OnGpuMap(address, size);
        break;
    case GPU_D3D12_MEMORY_MAPPED:
        d3d12_memory.mapped.Update(
            [&](IntervalList<>& ranges) { ranges.Add(Interval{address, address + size}); });
        break;
    default:
        D3D12WatchMemory(address, size, 0);
        D3D12WatchReads(address, size, 0);
        d3d12_memory.mapped.Update(
            [&](IntervalList<>& ranges) { ranges.Subtract(address, address + size); });
        break;
    }
}

static const d3d12_textures_host_t d3d12_textures_host = {
    D3D12DescribeTexture, D3D12LendMemory,           D3D12WatchMemory,
    D3D12IsWatchable,     D3D12DescribeTargetMemory, D3D12DescribeShownMemory,
};

/// The buffers of a stage, by the program's own numbers for them. False if it has too many.
static bool D3D12StageResources(const AmdGpu::Regs& regs, const Shader::Info& info,
                                d3d12_draw_buffer_t* buffers, d3d12_draw_stage_t* stage) {
    Core::MemoryManager* const memory = Core::Memory::Instance();
    if (info.buffer_count > D3D12StageBuffers) {
        return false;
    }
    u32 count = 0;
    for (const Shader::BufferResource& desc : info.Buffers()) {
        d3d12_draw_buffer_t& out = buffers[count++];
        out = {};
        if (desc.buffer_kind == GCN_BUFFER_USER_DATA) {
            out.data = info.FlatBuf();
            out.bytes = static_cast<u32>(info.FlatSize() * sizeof(u32));
            out.is_host = 1;
        } else if (desc.buffer_kind == GCN_BUFFER_CLIP_PLANES) {
            if (regs.clipper_control.user_clip_plane_enable != 0) {
                out.data = regs.clip_user_data;
                out.bytes = sizeof(AmdGpu::ClipUserData) * AmdGpu::NUM_CLIP_PLANES;
                out.is_host = 1;
            }
        } else if (desc.buffer_kind == GCN_BUFFER_GLOBAL_SHARE) {
            out.bytes = 64_KB;
            out.is_gds = 1;
        } else if (desc.buffer_kind == GCN_BUFFER_DRAW_START) {
            out.bytes = 2 * sizeof(u32);
            out.is_draw_start = 1;
        } else if (!desc.IsSpecial()) {
            const AmdGpu::Buffer vsharp = desc.GetSharp(info);
            if (vsharp.base_address != 0 && vsharp.GetSize() != 0) {
                out.data = reinterpret_cast<const void*>(vsharp.base_address);
                out.bytes =
                    static_cast<u32>(memory->ClampRangeSize(vsharp.base_address, vsharp.GetSize()));
            }
        }
    }
    stage->buffers = buffers;
    stage->buffer_count = count;
    return true;
}

/// How much smaller the frame is drawn, behind all the others: read by a shader that counts in
/// pixels, when it is (gcn_flatten_program's scale_buffer)
static void D3D12AddScale(d3d12_draw_buffer_t* buffers, d3d12_draw_stage_t* stage) {
    if (stage->buffer_count < D3D12StageBuffers) {
        d3d12_draw_buffer_t& out = buffers[stage->buffer_count++];
        out = {};
        out.is_scale = 1;
    }
}

/// How wide the next frame is drawn (gpu_d3d12_host_t). What is asked for is taken a frame late:
/// by then the shaders that count in its pixels are ones that know, which do at the game's own
/// size too.
static uint32_t D3D12RenderWidth(uint32_t frame_width) {
    static uint32_t announced = 0;
    const auto smaller = [frame_width](uint32_t width) {
        return width != 0 && width < frame_width;
    };
    const uint32_t now = announced;
    announced = static_cast<uint32_t>(retro_atomic_load_seq_cst_int(&VideoCore::render_width));
    d3d12_front.cache->SetDrawsSmaller(smaller(now) || smaller(announced));
    return smaller(now) ? now : 0;
}

static void D3D12PositionsFor(uint64_t depth_address) {
    d3d12_front.cache->StorePositionsFor(depth_address);
}

/// The textures and samplers of a stage, by the program's own numbers for them. False if it has
/// too many.
static bool D3D12StageTextures(const AmdGpu::Regs& regs, const Shader::Info& info,
                               d3d12_draw_image_t* images, d3d12_draw_sampler_t* samplers,
                               d3d12_draw_stage_t* stage) {
    if (info.image_count > D3D12StageImages || info.sampler_count > D3D12StageSamplers) {
        return false;
    }
    u32 count = 0;
    for (const Shader::ImageResource& desc : info.Images()) {
        d3d12_draw_image_t& out = images[count++];
        out = {};
        const AmdGpu::Image tsharp = desc.GetSharp(info);
        liverpool_d3d12_format_t format;
        if (tsharp.Address() == 0 ||
            !liverpool_d3d12_surface_format(static_cast<u32>(tsharp.GetDataFmt()),
                                            static_cast<u32>(tsharp.GetNumberFmt()), &format)) {
            continue;
        }
        const AmdGpu::CompMapping select = tsharp.DstSelect();
        static_assert(sizeof(tsharp) == sizeof(out.words));
        memcpy(out.words, &tsharp, sizeof(out.words));
        out.first_mip = static_cast<u8>(tsharp.base_level);
        out.mip_count = static_cast<u8>(tsharp.NumViewLevels(desc.is_array));
        out.first_layer = static_cast<u16>(tsharp.base_array);
        out.layer_count = static_cast<u16>(tsharp.NumViewLayers(desc.is_array));
        out.address = tsharp.Address();
        if (desc.is_written && desc.level_binding == GCN_LEVEL_CONSTANT) {
            out.first_mip = static_cast<u8>(out.first_mip + desc.constant_level);
        }
        out.is_plain = tsharp.NumLevels() == 1 && tsharp.NumLayers() == 1 &&
                       tsharp.GetBaseType() != AmdGpu::ImageType::Color3D;
        out.width = static_cast<u32>(tsharp.width) + 1;
        out.height = static_cast<u32>(tsharp.height) + 1;
        out.format = static_cast<u16>(format.format);
        out.number_format = static_cast<u8>(tsharp.GetNumberFmt());
        out.swizzle[0] = static_cast<u8>(select.r);
        out.swizzle[1] = static_cast<u8>(select.g);
        out.swizzle[2] = static_cast<u8>(select.b);
        out.swizzle[3] = static_cast<u8>(select.a);
    }
    stage->images = images;
    stage->image_count = count;
    count = 0;
    const float more_bias = info.sampler_count != 0 ? Libretro::UpscalerLodBias() : 0.f;
    for (const Shader::SamplerResource& desc : info.Samplers()) {
        d3d12_draw_sampler_t& out = samplers[count++];
        out = {};
        // The detail of the size shown, where the level is the hardware's to pick
        out.more_bias = desc.level_kind == GCN_LEVEL_AUTOMATIC ? more_bias : 0.f;
        const AmdGpu::Sampler ssharp = desc.GetSharp(info);
        static_assert(sizeof(ssharp) == sizeof(out.words));
        memcpy(out.words, &ssharp, sizeof(out.words));
        if (ssharp.border_color_type == AmdGpu::BorderColor::Custom) {
            const VAddr table = regs.ta_bc_base.Address<VAddr>();
            if (table != 0) {
                D3D12ReadMemory(out.border,
                                table + u64(ssharp.border_color_ptr.Value()) * sizeof(out.border),
                                sizeof(out.border));
            }
        }
    }
    stage->samplers = samplers;
    stage->sampler_count = count;
    return true;
}

/// Where colour target @cb is and what it is, into the draw's target and its key. Returns false
/// for a format there is none of.
static bool D3D12DescribeColour(const AmdGpu::Regs& regs, u32 cb, d3d12_draw_t* draw) {
    const AmdGpu::ColorBuffer& col_buf = regs.color_buffers[cb];
    liverpool_d3d12_format_t format;
    if (!liverpool_d3d12_surface_format(static_cast<u32>(col_buf.GetDataFmt()),
                                        static_cast<u32>(col_buf.GetNumberFmt()), &format)) {
        return false;
    }
    draw->key.target_formats[cb] = static_cast<u16>(format.format);
    draw->key.target_number_formats[cb] = static_cast<u8>(col_buf.GetNumberFmt());
    d3d12_draw_target_t& target = draw->targets[cb];
    const AmdGpu::CbDbExtent hint = d3d12_front.gpu->last_cb_extent[cb];
    // Each slice of an array is a target of its own
    target.address = col_buf.Address() + u64(col_buf.BaseSlice()) * col_buf.GetColorSliceSize();
    // As many as the view has, for a shader that says which it draws into
    target.layer_bytes = col_buf.GetColorSliceSize();
    target.layers = !col_buf.info.linear_general && col_buf.NumSlices() > col_buf.BaseSlice()
                        ? col_buf.NumSlices() - col_buf.BaseSlice()
                        : 1;
    target.is_of_several = !col_buf.info.linear_general && col_buf.NumSlices() > 1;
    target.meta_address = col_buf.info.fast_clear ? col_buf.CmaskAddress() : 0;
    target.width = hint.Valid() ? hint.width : col_buf.Pitch();
    target.height = hint.Valid() ? hint.height : col_buf.Height();
    target.memory_slot = cb + 1;
    const VkClearValue clear = Vulkan::LiverpoolToVK::ColorBufferClearValue(col_buf);
    memcpy(target.clear_colour, clear.color.float32, sizeof(target.clear_colour));
    return true;
}

/// Where the depth target is, that is read (or, @is_written, the one that is written, where a
/// game has the two apart)
static void D3D12DescribeDepth(const AmdGpu::Regs& regs, bool is_written,
                               d3d12_draw_target_t* target) {
    const AmdGpu::DepthBuffer& db = regs.depth_buffer;
    const VAddr depth = is_written ? db.DepthWriteAddress() : db.DepthAddress();
    const VAddr stencil = is_written ? db.StencilWriteAddress() : db.StencilAddress();
    const AmdGpu::CbDbExtent hint = d3d12_front.gpu->last_db_extent;
    target->address = db.DepthValid() ? depth : stencil;
    // A slice of a depth array too: its own number in the address's low bits, which are nought
    const u32 first = regs.depth_view.slice_start & 0xffu;
    target->address |= first;
    target->layer_bytes = 1;
    target->is_of_several = regs.depth_view.NumSlices() > 1;
    target->layers = regs.depth_view.NumSlices() > first
                         ? std::min<u32>(regs.depth_view.NumSlices() - first, 0x100u - first)
                         : 1;
    target->memory_slot = is_written ? 0 : D3D12_DRAW_SLOT_DEPTH;
    target->stencil_address = db.StencilValid() ? stencil : 0;
    target->meta_address =
        db.z_info.tile_surface_enable ? regs.depth_htile_data_base.GetAddress() : 0;
    target->width = hint.Valid() ? hint.width : db.Pitch();
    target->height = hint.Valid() ? hint.height : db.Height();
}

/// The console's own passes over its targets, asked for as draws that draw nothing of the
/// game's (Rasterizer::ClassifyDraw and FilterDraw): the draw is described as one of
/// D3D12_DRAW_PASS_*. Returns D3D12_DRAWN, or why there is nothing to do for it.
static int D3D12DescribePass(const AmdGpu::Regs& regs, d3d12_draw_t* draw) {
    using Mode = AmdGpu::ColorControl::OperationMode;
    const Mode mode = regs.color_control.mode;
    const AmdGpu::DepthRenderControl& db_control = regs.depth_render_control;
    const AmdGpu::DepthBuffer& db = regs.depth_buffer;
    const AmdGpu::ColorBuffer& first = regs.color_buffers[0];
    draw->pass = D3D12_DRAW_PASS_NONE;
    if (mode == Mode::EliminateFastClear || mode == Mode::FmaskDecompress) {
        if (!first || !D3D12DescribeColour(regs, 0, draw)) {
            return D3D12_DRAW_NOTHING;
        }
        draw->pass = D3D12_DRAW_PASS_CLEAR;
        draw->key.sample_count = static_cast<u8>(first.NumSamples());
        return D3D12_DRAWN;
    }
    if (mode == Mode::Resolve) {
        if (!first || !regs.color_buffers[1] || !D3D12DescribeColour(regs, 0, draw) ||
            !D3D12DescribeColour(regs, 1, draw)) {
            return D3D12_DRAW_NOTHING;
        }
        draw->pass = D3D12_DRAW_PASS_RESOLVE;
        return D3D12_DRAWN;
    }
    if (regs.primitive_type == AmdGpu::PrimitiveType::None) {
        return D3D12_DRAW_SPECIAL;
    }
    if ((db_control.depth_copy || db_control.stencil_copy) && first && db.NumSamples() > 1) {
        // Depth is the colour's red and stencil its green, and the target's mask says which of
        // the two the game is after
        const u32 mask = regs.color_target_mask.GetMask(0);
        const bool want_depth = db_control.depth_copy && (mask & 1);
        const bool want_stencil = db_control.stencil_copy && (mask & 2);
        if (!(want_depth ? db.DepthValid() : want_stencil && db.StencilValid()) ||
            !D3D12DescribeColour(regs, 0, draw)) {
            return D3D12_DRAW_NOTHING;
        }
        D3D12DescribeDepth(regs, false, &draw->depth);
        draw->key.target_write_masks[0] = static_cast<u8>(first.Swizzle().ApplyMask(mask));
        draw->pass_sample = db_control.copy_sample;
        draw->pass_stencil = !want_depth;
        draw->pass = D3D12_DRAW_PASS_DEPTH_TO_COLOUR;
        return D3D12_DRAWN;
    }
    const AmdGpu::DepthRenderOverride& forced = regs.depth_render_override;
    if (mode == Mode::Disable &&
        ((forced.force_z_dirty && forced.force_z_valid && db.DepthValid() && db.DepthWriteValid() &&
          db.DepthAddress() != db.DepthWriteAddress()) ||
         (forced.force_stencil_dirty && forced.force_stencil_valid && db.StencilValid() &&
          db.StencilWriteValid() && db.StencilAddress() != db.StencilWriteAddress()))) {
        D3D12DescribeDepth(regs, false, &draw->depth);
        D3D12DescribeDepth(regs, true, &draw->depth_to);
        draw->depth_clear_value = regs.depth_clear;
        draw->pass = D3D12_DRAW_PASS_DEPTH_COPY;
    }
    return D3D12_DRAWN;
}

/// The colour and depth targets, and what of the pipeline's key they are
static void D3D12DescribeTargets(const AmdGpu::Regs& regs, const Vulkan::GraphicsPipelineKey& from,
                                 d3d12_draw_t* draw) {
    d3d12_pipeline_key_t& key = draw->key;
    const bool colour_off = regs.color_control.mode == AmdGpu::ColorControl::OperationMode::Disable;
    key.logic_op = static_cast<u8>(from.logic_op);
    key.sample_count = from.num_samples;
    for (u32 cb = 0; cb < from.num_color_attachments && !colour_off; ++cb) {
        const AmdGpu::ColorBuffer& col_buf = regs.color_buffers[cb];
        if (!col_buf || !regs.color_target_mask.GetMask(cb) || !(from.mrt_mask & (1u << cb))) {
            continue;
        }
        if (!D3D12DescribeColour(regs, cb, draw)) {
            continue;
        }
        key.target_count = static_cast<u8>(cb + 1);
        key.target_write_masks[cb] = static_cast<u8>(from.write_masks[cb]);
        static_assert(sizeof(from.blend_controls[cb]) == sizeof(key.blend_controls[cb]));
        memcpy(&key.blend_controls[cb], &from.blend_controls[cb], sizeof(u32));
        if (!(from.cb_shader_mask.GetMask(cb) & AmdGpu::ColorBufferMask::ComponentA)) {
            key.targets_alpha_masked_out |= static_cast<u8>(1u << cb);
        }
        if (from.color_buffers[cb].blend_self_scale) {
            key.targets_self_scale |= static_cast<u8>(1u << cb);
        }
    }

    const AmdGpu::DepthBuffer& db = regs.depth_buffer;
    const bool depth = db.DepthValid();
    const bool stencil = db.StencilValid();
    if (!((regs.depth_control.depth_enable || regs.depth_control.depth_bounds_enable) && depth) &&
        !(regs.depth_control.stencil_enable && stencil)) {
        return;
    }
    D3D12DescribeDepth(regs, false, &draw->depth);
    key.depth_format = static_cast<u16>(
        liverpool_d3d12_depth_format(depth ? static_cast<u32>(db.z_info.format) : 0,
                                     stencil ? static_cast<u32>(db.stencil_info.format) : 0));
    key.depth_present = depth;
    key.stencil_present = stencil;
    draw->depth_bounds[0] = regs.depth_bounds_min;
    draw->depth_bounds[1] = regs.depth_bounds_max;
    draw->depth_clear_value = regs.depth_clear;
    draw->stencil_clear_value = regs.stencil_clear;
    memcpy(&key.depth_control, &regs.depth_control, sizeof(u32));
    if (regs.depth_render_control.depth_clear_enable) {
        if (regs.depth_control.depth_enable && regs.depth_control.depth_write_enable) {
            draw->depth_clears |= D3D12_DRAW_CLEAR_DEPTH;
        }
        key.depth_control &= ~4u; // not written by the draw that clears it
    }
    if (regs.depth_render_control.stencil_clear_enable) {
        draw->depth_clears |= D3D12_DRAW_CLEAR_STENCIL;
    }
    if (!regs.depth_control.stencil_enable || !stencil) {
        return;
    }
    u32 words[4];
    static_assert(sizeof(regs.stencil_control) == sizeof(u32) &&
                  sizeof(regs.stencil_ref_front) == sizeof(u32));
    memcpy(&words[0], &regs.depth_control, sizeof(u32));
    memcpy(&words[1], &regs.stencil_control, sizeof(u32));
    memcpy(&words[2], &regs.stencil_ref_front, sizeof(u32));
    memcpy(&words[3], &regs.stencil_ref_back, sizeof(u32));
    amdgpu_stencil_face_t faces[2];
    amdgpu_stencil_faces(words[0], words[1], words[2], words[3],
                         regs.depth_render_control.stencil_clear_enable, depth, faces);
    // One value and one pair of masks for both faces: those of the one that is drawn
    const amdgpu_stencil_face_t& face =
        faces[regs.polygon_control.cull_front && !regs.polygon_control.cull_back &&
              Vulkan::LiverpoolToVK::IsPrimitiveCulled(regs.primitive_type)];
    for (u32 i = 0; i < 2; ++i) {
        key.stencil_control |= (faces[i].fail | faces[i].pass << 4 | faces[i].depth_fail << 8)
                               << (12 * i);
    }
    draw->stencil_ref = face.reference;
    // What is in the pipeline is not in the reference, which is set beside it
    key.stencil_ref_mask_front = face.compare_mask << 8 | face.write_mask << 16;
}

static int D3D12DescribeDraw(d3d12_draw* draw, int is_indexed, uint32_t index_offset,
                             int is_indirect, uint16_t vertex_sgpr_offset,
                             uint16_t instance_sgpr_offset) {
    Vulkan::PipelineCache& front = *d3d12_front.cache;
    const AmdGpu::Regs& regs = d3d12_front.gpu->regs;
    Core::MemoryManager* const memory = Core::Memory::Instance();
    if (const int result = D3D12DescribePass(regs, draw);
        result != D3D12_DRAWN || draw->pass != D3D12_DRAW_PASS_NONE) {
        return result;
    }
    if (regs.clipper_control.dx_rasterization_kill) {
        return D3D12_DRAW_NOTHING;
    }
    const Vulkan::DrawIndirectParams params = {vertex_sgpr_offset, instance_sgpr_offset,
                                               is_indirect != 0};
    // Into the depth target the frontend's upscaler gets motion vectors of: with the shader that
    // stores where its vertices land, unless that is still to be made
    bool positions = !draw->without_positions && front.WantsPositions(params);
    while (!front.RefreshStages(params, positions)) {
        if (positions) {
            positions = false;
            continue;
        }
        if (!front.StagePending()) {
            return D3D12_DRAW_STAGES;
        }
        if (d3d12_front.leaves_out) {
            return D3D12_DRAW_SHADER_WAITED;
        }
        front.WaitForStages();
    }

    static constexpr struct {
        Shader::SwStage from;
        u32 to;
    } stages[D3D12FrontStages] = {{Shader::SwStage::Vertex, D3D12_PIPELINE_STAGE_VERTEX},
                                  {Shader::SwStage::TessellationControl, D3D12_PIPELINE_STAGE_HULL},
                                  {Shader::SwStage::TessellationEval, D3D12_PIPELINE_STAGE_DOMAIN},
                                  {Shader::SwStage::Geometry, D3D12_PIPELINE_STAGE_GEOMETRY},
                                  {Shader::SwStage::Fragment, D3D12_PIPELINE_STAGE_PIXEL}};
    draw->stores_positions = positions;
    d3d12_pipeline_key_t& key = draw->key;
    for (u32 i = 0; i < D3D12FrontStages; ++i) {
        const u32 from = static_cast<u32>(stages[i].from);
        const Shader::Info* const info = front.StageInfo(from);
        if (!info) {
            continue;
        }
        d3d12_draw_stage_t& stage = draw->stages[stages[i].to];
        stage.shader = reinterpret_cast<const d3d12_shader_t*>(front.StageModule(from));
        if (!stage.shader) {
            return D3D12_DRAW_SHADER_REFUSED;
        }
        if (!D3D12StageResources(regs, *info, d3d12_front.buffers[i], &stage) ||
            !D3D12StageTextures(regs, *info, d3d12_front.images[i], d3d12_front.samplers[i],
                                &stage)) {
            return D3D12_DRAW_SHADER_REFUSED;
        }
        key.stage_hashes[stages[i].to] = front.StageHash(from);
    }
    const Shader::Info* const vs_info = front.StageInfo(static_cast<u32>(Shader::SwStage::Vertex));
    if (!vs_info) {
        return D3D12_DRAW_NOTHING;
    }
    // The last stage before the rasterizer, which has the position
    const bool has_geometry = front.StageInfo(static_cast<u32>(Shader::SwStage::Geometry));
    const bool has_domain = front.StageInfo(static_cast<u32>(Shader::SwStage::TessellationEval));
    const u32 last = has_geometry ? 3 : has_domain ? 2 : 0;
    const Shader::RuntimeInfo& last_runtime =
        front.StageRuntimeInfo(static_cast<u32>(stages[last].from));
    const bool clip_disable =
        has_geometry ? last_runtime.hw.gs.clip_disable : last_runtime.hw.vs.clip_disable;
    draw->turns_y = has_geometry ? last_runtime.hw.gs.turn_y : last_runtime.hw.vs.turn_y;
    if (clip_disable) {
        // Pixels to the clip space of the whole window, which is then the viewport
        // (amdgpu_viewports): the Vulkan renderer's push constants, in a buffer
        d3d12_draw_stage_t& stage = draw->stages[stages[last].to];
        if (stage.buffer_count == D3D12StageBuffers) {
            return D3D12_DRAW_SHADER_REFUSED;
        }
        static constexpr float half_window = 8192.f;
        const AmdGpu::ViewportControl& control = regs.viewport_control;
        const auto& viewport = regs.viewports[0];
        float* const window = d3d12_front.window;
        window[0] = (control.xscale_enable ? viewport.xscale : 1.f) / half_window;
        window[1] = (control.xoffset_enable ? viewport.xoffset : 0.f) / half_window - 1.f;
        window[2] = (control.yscale_enable ? viewport.yscale : 1.f) / half_window;
        window[3] = (control.yoffset_enable ? viewport.yoffset : 0.f) / half_window - 1.f;
        d3d12_front.buffers[last][stage.buffer_count++] = {window, sizeof(d3d12_front.window), 1};
    }
    for (u32 i = 0; i < D3D12FrontStages; ++i) {
        if (draw->stages[stages[i].to].shader) {
            D3D12AddScale(d3d12_front.buffers[i], &draw->stages[stages[i].to]);
        }
    }
    if (positions) {
        // Behind that (gcn_flatten_program's position_run)
        d3d12_draw_stage_t& stage = draw->stages[D3D12_PIPELINE_STAGE_VERTEX];
        if (stage.buffer_count == D3D12StageBuffers) {
            return D3D12_DRAW_SHADER_REFUSED;
        }
        d3d12_draw_buffer_t& out = d3d12_front.buffers[0][stage.buffer_count++];
        out = {};
        out.is_positions = 1;
    }

    D3D12DescribeTargets(regs, front.GraphicsKey(), draw);
    key.primitive_type = static_cast<u8>(regs.primitive_type);
    key.patch_control_points =
        has_domain ? static_cast<u8>(regs.ls_hs_config.hs_input_control_points) : 0;
    key.depth_clip_enable = regs.clipper_control.ZclipEnable();
    memcpy(&key.polygon_control, &regs.polygon_control, sizeof(u32));
    if (regs.polygon_control.NeedsBias()) {
        u32 control = key.polygon_control;
        if (!Vulkan::LiverpoolToVK::IsPrimitiveCulled(regs.primitive_type)) {
            control &= ~3u; // it has no face to be culled
        }
        const u32 host_bits = key.depth_format == DXGI_FORMAT_D16_UNORM ? 16
                              : key.depth_format == DXGI_FORMAT_D24_UNORM_S8_UINT
                                  ? 24
                                  : AMDGPU_DEPTH_IS_FLOAT;
        amdgpu_depth_bias_t bias;
        if (amdgpu_depth_bias(control, regs.poly_offset_db_fmt_cntl, &regs.poly_offset.depth_bias,
                              host_bits, &bias)) {
            const float most = 1073741824.f; // (of what a whole number holds)
            key.depth_bias = static_cast<s32>(lrintf(bias.constant > most    ? most
                                                     : bias.constant < -most ? -most
                                                                             : bias.constant));
            key.depth_bias_clamp = bias.clamp;
            key.depth_bias_slope = bias.slope;
        }
    }
    memcpy(draw->blend_constants, regs.blend_constants, sizeof(draw->blend_constants));

    // Vertices: the fetch shader's attributes, and where the draw starts in them
    draw->vertex_offset = is_indirect ? 0 : regs.index_offset;
    if (const Shader::Gcn::FetchShaderData* const fetch = front.FetchShader();
        fetch && !fetch->Empty()) {
        if (fetch->num_attributes > D3D12_PIPELINE_VERTEX_INPUTS) {
            return D3D12_DRAW_SHADER_REFUSED;
        }
        for (const Shader::Gcn::VertexAttribute& attrib : fetch->Attributes()) {
            const AmdGpu::Buffer buffer = attrib.GetSharp(*vs_info);
            d3d12_vertex_attribute_t& out = d3d12_front.attributes[draw->attribute_count++];
            out = {};
            out.address = buffer.base_address;
            out.size = buffer.base_address != 0 && buffer.GetSize() != 0
                           ? static_cast<u32>(
                                 memory->ClampRangeSize(buffer.base_address, buffer.GetSize()))
                           : 0;
            out.stride = buffer.GetStride();
            out.data_format = static_cast<u8>(buffer.GetDataFmt());
            out.number_format = static_cast<u8>(buffer.GetNumberFmt());
            out.step = static_cast<u8>(attrib.GetStepRate());
        }
        draw->attributes = d3d12_front.attributes;
        // An indirect draw has its own, among its arguments
        if (!is_indirect && draw->vertex_offset == 0 && fetch->vertex_offset_sgpr != -1) {
            draw->vertex_offset = vs_info->UserData()[fetch->vertex_offset_sgpr];
        }
        if (!is_indirect && fetch->instance_offset_sgpr != -1) {
            draw->first_instance = vs_info->UserData()[fetch->instance_offset_sgpr];
        }
    }
    draw->step_rate_0 = regs.vgt_instance_step_rate_0;
    draw->step_rate_1 = regs.vgt_instance_step_rate_1;
    draw->vertex_count = is_indirect ? 0 : regs.num_indices;
    draw->instance_count = is_indirect ? 0 : regs.num_instances.NumInstances();
    if (is_indexed) {
        const bool is_16bit = regs.index_buffer_type.index_type == AmdGpu::IndexType::Index16;
        const u32 index_size = is_16bit ? 2 : 4;
        const VAddr base = regs.index_base_address.Address<VAddr>();
        const VAddr address = base + u64(index_offset) * index_size;
        // All of them, for a draw that says elsewhere which it takes
        const u32 index_count =
            is_indirect ? regs.max_index_size : Common::Min(regs.num_indices, regs.max_index_size);
        const u64 wanted = u64(index_count) * index_size;
        // As far as there is memory: the indices are read where they are
        u64 there = 0;
        while (there < wanted) {
            u64 backing = 0;
            const u64 run = memory->BackingRun(address + there, wanted - there, &backing);
            if (backing == ~u64{0} || run == 0) {
                break;
            }
            there += run;
        }
        draw->indices = reinterpret_cast<const void*>(address);
        draw->index_size = index_size;
        draw->vertex_count = static_cast<u32>(there / index_size);
        if ((regs.enable_primitive_restart & 1) != 0) {
            key.strip_cut = is_16bit ? D3D12_PIPELINE_STRIP_CUT_16 : D3D12_PIPELINE_STRIP_CUT_32;
        }
    }

    amdgpu_viewport_regs_t viewports;
    regs.DescribeViewports(&viewports);
    viewports.max_viewport_width = D3D12_VIEWPORT_BOUNDS_MAX;
    viewports.max_viewport_height = D3D12_VIEWPORT_BOUNDS_MAX;
    draw->viewport_count = amdgpu_viewports(&viewports, draw->viewports);
    if (clip_disable && draw->viewport_count > 1) {
        // One window's scale is what the shader has: as the Vulkan renderer's
        draw->viewport_count = 1;
    }
    if (draw->depth_clears != 0) {
        switch (regs.ClearedArea(draw->viewports, draw->viewport_count, draw->depth.width,
                                 draw->depth.height, &draw->clear_area)) {
        case AMDGPU_CLEAR_NOTHING:
            draw->depth_clears = 0;
            break;
        case AMDGPU_CLEAR_PART:
            draw->clears_part = 1;
            break;
        default:
            break;
        }
    }
    return D3D12_DRAWN;
}

static int D3D12DescribeDispatch(d3d12_dispatch* dispatch) {
    Vulkan::PipelineCache& front = *d3d12_front.cache;
    while (!front.RefreshComputeStage()) {
        if (!front.StagePending()) {
            return D3D12_DRAW_STAGES;
        }
        front.WaitForStages();
    }
    const Shader::Info& info = *front.StageInfo(0);
    const AmdGpu::Regs& regs = d3d12_front.gpu->regs;
    const AmdGpu::ComputeProgram& program = d3d12_front.gpu->GetCsRegs();
    // (first: a fill of what is beside a target is done also when the shader cannot be run)
    const u32 threads[3] = {program.num_thread_x.full, program.num_thread_y.full,
                            program.num_thread_z.full};
    dispatch->groups[0] = program.dim_x;
    dispatch->groups[1] = program.dim_y;
    dispatch->groups[2] = program.dim_z;
    amdgpu_known_init(&dispatch->known, dispatch->groups, threads, info.has_bitwise_xor);
    for (const Shader::BufferResource& desc : info.Buffers()) {
        u32 words[4]{};
        if (!desc.IsSpecial()) {
            const AmdGpu::Buffer sharp = desc.GetSharp(info);
            memcpy(words, &sharp, sizeof(words));
        }
        amdgpu_known_add_buffer(&dispatch->known, &desc, words);
    }
    for (const Shader::ImageResource& desc : info.Images()) {
        amdgpu_known_add_image(&dispatch->known, desc.is_written);
    }
    d3d12_draw_stage_t& stage = dispatch->stage;
    stage.shader = reinterpret_cast<const d3d12_shader_t*>(front.StageModule(0));
    if (!stage.shader || !D3D12StageResources(regs, info, d3d12_front.buffers[0], &stage) ||
        !D3D12StageTextures(regs, info, d3d12_front.images[0], d3d12_front.samplers[0], &stage)) {
        return D3D12_DRAW_SHADER_REFUSED;
    }
    D3D12AddScale(d3d12_front.buffers[0], &stage);
    dispatch->shader_hash = front.ComputeStageHash();
    return D3D12_DRAWN;
}

/// An occlusion result in the game's memory is progress a thread of it may wait for (gnm_gpu_busy)
static void D3D12QueryAnswered(void) {
    retro_eventcount_notify(&d3d12_front.gpu->progress_ec);
}

static const gpu_d3d12_host_t d3d12_host = {
    D3D12TakeGameSize,     D3D12DefaultSize,         D3D12SetGameSize,     D3D12AcquireFrameSlot,
    D3D12PublishFrameSlot, D3D12ReleaseFrameSlot,    D3D12PushFrame,       D3D12FramesNotShared,
    D3D12FramesWanted,     D3D12FrontendAdapter,     D3D12GameSizePending, D3D12FrameImages,
    D3D12ShareImages,      D3D12FramesShared,        D3D12AcquireImage,    D3D12PushImage,
    D3D12DrawsStart,       D3D12DrawsStop,           D3D12DescribeDraw,    D3D12DescribeDispatch,
    D3D12ReadMemory,       D3D12WaitsForShaders,     &d3d12_textures_host, D3D12MemoryChanges,
    D3D12MemoryIsMapped,   D3D12MemoryTouchesMapped, D3D12Readbacks,       D3D12RunWithDraws,
    D3D12KeepsPipelines,   D3D12PipelinesReady,      D3D12Trouble,         D3D12RenderWidth,
    D3D12UpscalerPicture,  D3D12UpscalerReady,       D3D12FramesRestart,   D3D12RetryGameSize,
    D3D12PositionsFor,     D3D12QueryAnswered,       D3D12LandMemory,      D3D12ResultsAreAll,
};

// The Direct3D 12 renderer, when the Renderer option asks for it and there is a device for
// it; its rasterizer bound where the Vulkan one binds itself
static gpu_presenter* CreateD3D12Renderer(AmdGpu::Liverpool* gpu) {
    char why[128]{};
    d3d12_front.gpu = gpu;
    gpu_presenter* const made = gpu_d3d12_presenter_create(&d3d12_host, why, sizeof(why));
    if (!made) {
        LOG_ERROR(Render, "No Direct3D 12 renderer, Vulkan is used: %s", why);
        return nullptr;
    }
    d3d12_front.presenter = made;
    gpu_rasterizer* const rasterizer = gpu_d3d12_presenter_rasterizer(made);
    gpu->BindRasterizer(rasterizer);
    Core::Memory::Instance()->SetRasterizer(rasterizer);
    LOG_INFO(Render, "%s",
             gpu_d3d12_presenter_draws(made)
                 ? "The Direct3D 12 renderer: some effects are not drawn yet"
                 : "The Direct3D 12 renderer: it cannot draw here, the picture is black");
    return made;
}
#endif

extern "C" void gnm_gpu_create(void) {
    liverpool = std::make_unique<AmdGpu::Liverpool>();
    // The renderer the Renderer option names, where there is more than one (Windows)
    gpu_presenter* const before = presenter.gpu;
    presenter.gpu = nullptr;
#ifdef _WIN32
    if (emu_settings_get_renderer() == EMU_RENDERER_D3D12) {
        presenter.gpu = CreateD3D12Renderer(liverpool.get());
    }
#endif
    if (!presenter.gpu) {
        presenter.gpu = gpu_vk_presenter_create(liverpool.get());
    }
    if (before) {
        gpu_presenter_destroy(before);
    }
}

extern "C" void gnm_gpu_reserve_copy_buffer_space(void) {
    liverpool->ReserveCopyBufferSpace();
}

extern "C" void gnm_gpu_on_idle(void (*on_idle)(void)) {
    Platform::IrqC::Instance()->Register(
        Platform::InterruptId::GpuIdle, [on_idle](Platform::InterruptId) { on_idle(); }, nullptr);
}

extern "C" u32 gnm_gpu_submitted(void) {
    return liverpool ? static_cast<u32>(retro_atomic_load_acquire_int(&liverpool->submit_seq)) : 0;
}

extern "C" bool gnm_gpu_caught_up(u32 stamp) {
    return !liverpool || liverpool->CaughtUp(stamp);
}

extern "C" bool gnm_gpu_busy(u32* progress, u32* submitted) {
    *progress = 0;
    *submitted = 0;
    return liverpool && liverpool->Busy(progress, submitted);
}

bool AmdGpu::Liverpool::Busy(u32* progress, u32* submitted) const {
    const u32 made = static_cast<u32>(retro_atomic_load_acquire_int(&submit_seq));
    const u32 done = static_cast<u32>(retro_atomic_load_acquire_int(&retire_seq));
    const int results = rasterizer ? gpu_rasterizer_occlusion_pending(rasterizer) : 0;
    *progress = done + (rasterizer ? gpu_rasterizer_occlusion_done(rasterizer) : 0);
    *submitted = made;
    // A queue waiting on the game's memory needs the game: not work that goes on by itself
    if (retro_atomic_load_acquire_int(&game_waits) > 0) {
        return false;
    }
    return made != done || results > 0;
}

extern "C" retro_eventcount_t* gnm_gpu_progress_ec(void) {
    return liverpool ? &liverpool->progress_ec : nullptr;
}

extern "C" bool gnm_gpu_wait_caught_up(u32 stamp, retro_atomic_int_t* stop) {
    if (!liverpool) {
        return true;
    }
    for (;;) {
        const int key = retro_eventcount_prepare_wait(&liverpool->progress_ec);
        if (retro_atomic_load_acquire_int(stop) != 0) {
            retro_eventcount_cancel_wait(&liverpool->progress_ec);
            return false;
        }
        if (liverpool->CaughtUp(stamp)) {
            retro_eventcount_cancel_wait(&liverpool->progress_ec);
            return true;
        }
        retro_eventcount_commit_wait(&liverpool->progress_ec, key);
    }
}

void AmdGpu::Liverpool::Describe(char* buf, size_t size) const {
    char raster[256] = "";
    if (rasterizer) {
        gpu_rasterizer_describe_progress(rasterizer, raster, sizeof(raster));
    }
    const u32 asc = static_cast<u32>(retro_atomic_load_relaxed_int(&asc_at));
    snprintf(buf, size,
             "submitted %u, retired %u, queues waiting on the game %d, submits queued %d, on the "
             "pipe %d; graphics at packet 0x%x, compute queue %u at packet 0x%x; %s",
             static_cast<u32>(retro_atomic_load_relaxed_int(&submit_seq)),
             static_cast<u32>(retro_atomic_load_relaxed_int(&retire_seq)),
             retro_atomic_load_relaxed_int(&game_waits),
             retro_atomic_load_relaxed_int(&num_submits),
             retro_atomic_load_relaxed_int(&pipe_submits),
             static_cast<u32>(retro_atomic_load_relaxed_int(&gfx_at)), asc >> 8, asc & 0xff,
             raster);
}

extern "C" void gnm_gpu_display_wait(int begin) {
    if (!liverpool) {
        return;
    }
    if (begin) {
        liverpool->DisplayWaitBegin();
    } else {
        liverpool->DisplayWaitEnd();
    }
}

extern "C" void gnm_gpu_describe(char* buf, size_t size) {
    if (!liverpool) {
        snprintf(buf, size, "not made");
        return;
    }
    liverpool->Describe(buf, size);
}

extern "C" void gnm_gpu_wake_progress_waits(void) {
    if (liverpool) {
        retro_eventcount_notify(&liverpool->progress_ec);
    }
}

extern "C" bool gnm_gpu_is_idle(void) {
    return liverpool->IsGpuIdle();
}

extern "C" void gnm_gpu_submit_gfx(const u32* dcb, u32 dcb_dw, const u32* ccb, u32 ccb_dw) {
    liverpool->SubmitGfx({dcb, dcb_dw}, {ccb, ccb_dw});
}

extern "C" void gnm_gpu_submit_asc(u32 gnm_vqid, const u32* acb, u32 acb_dw) {
    liverpool->SubmitAsc(gnm_vqid, {acb, acb_dw});
}

extern "C" void gnm_gpu_submit_done(void) {
    liverpool->SubmitDone();
}

extern "C" u32 gnm_gpu_asc_map(uintptr_t ring_base_addr, u32* read_ptr_addr, u32 ring_size_dw,
                               u32 pipe_id) {
    return liverpool->asc_queues.Insert(VAddr(ring_base_addr), read_ptr_addr, ring_size_dw, pipe_id)
        .index;
}

extern "C" void gnm_gpu_asc_unmap(u32 index) {
    liverpool->asc_queues.Erase(Common::SlotId{index});
}

extern "C" void gnm_gpu_asc_queue(u32 index, const u32** map_addr, u32* ring_size_dw) {
    const auto& queue = liverpool->asc_queues[{index}];
    *map_addr = reinterpret_cast<const u32*>(queue.map_addr);
    *ring_size_dw = queue.ring_size_dw;
}

extern "C" void gnm_gpu_set_gs_ring_sizes(u32 esgs, u32 gsvs) {
    if (liverpool) {
        liverpool->regs.vgt_esgs_ring_size = esgs;
        liverpool->regs.vgt_gsvs_ring_size = gsvs;
        // Marked by the draw pipe's first thread, which keeps the registers
        retro_atomic_store_release_int(&liverpool->gs_rings_written, 1);
    }
}

extern "C" uintptr_t gnm_gpu_tessellation_ring_base(void) {
    auto& address_space = Core::Memory::Instance()->GetAddressSpace();
    return address_space.SystemReservedVirtualBase() + address_space.SystemReservedVirtualSize() -
           0x10000000;
}

static bool IsValidEventType(Platform::InterruptId id) {
    return (static_cast<u32>(id) >= static_cast<u32>(Platform::InterruptId::Compute0RelMem) &&
            static_cast<u32>(id) <= static_cast<u32>(Platform::InterruptId::Compute6RelMem)) ||
           static_cast<u32>(id) == static_cast<u32>(Platform::InterruptId::GfxEop);
}

extern "C" s32 gnm_eq_event_add(s64 eq, u64 id, void* udata) {
    using namespace Libraries::Kernel;
    auto equeue = GetEqueue(eq);
    if (!equeue) {
        return ORBIS_KERNEL_ERROR_EBADF;
    }

    EqueueEvent kernel_event{};
    kernel_event.event.ident = id;
    kernel_event.event.filter = OrbisKernelEvent::Filter::GraphicsCore;
    kernel_event.event.flags = OrbisKernelEvent::Flags::Add;
    kernel_event.event.fflags = 0;
    kernel_event.event.data = id;
    kernel_event.event.udata = udata;

    equeue->AddEvent(kernel_event);

    Platform::IrqC::Instance()->Register(
        static_cast<Platform::InterruptId>(id),
        [=](Platform::InterruptId irq) {
            ASSERT_MSG(irq == static_cast<Platform::InterruptId>(id), "An unexpected IRQ occured");

            // We need to convert IRQ# to event id
            if (!IsValidEventType(irq))
                return;

            // Event data is expected to be an event type as per sceGnmGetEqEventType: the
            // interrupt's own number
            equeue->TriggerEvent(id, OrbisKernelEvent::Filter::GraphicsCore,
                                 reinterpret_cast<void*>(id));
        },
        equeue);
    return ORBIS_OK;
}

extern "C" s32 gnm_eq_event_delete(s64 eq, u64 id) {
    using namespace Libraries::Kernel;
    auto equeue = GetEqueue(eq);
    if (!equeue) {
        return ORBIS_KERNEL_ERROR_EBADF;
    }

    equeue->RemoveEvent(id, OrbisKernelEvent::Filter::GraphicsCore);

    Platform::IrqC::Instance()->Unregister(static_cast<Platform::InterruptId>(id), equeue);
    return ORBIS_OK;
}

// The GPU's side of libSceVideoOut (videoout_gpu_c.h), on the presenter and GPU held here
extern "C" void videoout_gpu_register_surface(const BufferAttributeGroup* group,
                                              uintptr_t address) {
    gpu_presenter_register_surface(presenter.gpu, group, address);
}

extern "C" videoout_frame* videoout_gpu_prepare_frame(const BufferAttributeGroup* group,
                                                      uintptr_t address, bool game_hdr) {
    return gpu_presenter_prepare_frame(presenter.gpu, group, address, game_hdr);
}

extern "C" videoout_frame* videoout_gpu_prepare_blank_frame(bool present_thread) {
    return gpu_presenter_prepare_blank_frame(presenter.gpu, present_thread);
}

extern "C" videoout_frame* videoout_gpu_prepare_last_frame(void) {
    return gpu_presenter_prepare_last_frame(presenter.gpu);
}

extern "C" void videoout_gpu_present(videoout_frame* frame, bool is_reusing_frame,
                                     bool is_game_frame) {
    gpu_presenter_present(presenter.gpu, frame, is_reusing_frame, is_game_frame);
}

extern "C" bool videoout_gpu_is_hdr_supported(void) {
    return gpu_presenter_is_hdr_supported(presenter.gpu) != 0;
}

extern "C" void videoout_gpu_set_gamma(float gamma) {
    gpu_presenter_set_gamma(presenter.gpu, gamma);
}

extern "C" void videoout_gpu_set_vo_port(VideoOutPort* port) {
    liverpool->SetVoPort(port);
}

extern "C" void videoout_gpu_send_flip(videoout_flip_fn fn, VideoOutPort* port, s32 index,
                                       s64 flip_arg, bool is_eop) {
    liverpool->SendFlipCommand([=] { fn(port, index, flip_arg, is_eop); });
}

extern "C" void videoout_gpu_on_flip_irq(videoout_flip_irq_fn fn, VideoOutPort* port, u32 buf_id,
                                         s64 flip_arg) {
    Platform::IrqC::Instance()->RegisterOnce(
        Platform::InterruptId::GfxFlip, [=](Platform::InterruptId irq) {
            ASSERT_MSG(irq == Platform::InterruptId::GfxFlip, "An unexpected IRQ occured");
            fn(port, buf_id, flip_arg);
        });
}
