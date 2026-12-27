// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#ifdef __linux__
#include <unistd.h>
#endif

#include <retro_atomic.h>
#include <rthreads/rthreads.h>
#include "common/enum_names.h"
#include "common/thread_name.h"
#include "core/emulator_settings.h"
#include "core/memory.h"
#include "libretro/libretro_bridge.h"
#include "shader_recompiler/backend/spirv/spv_positions.h"
#include "shader_recompiler/resource.h"
#include "shader_recompiler/runtime_info.h"
#include "video_core/amdgpu/liverpool.h"
#include "video_core/amdgpu/lod_stats.h"
#include "video_core/amdgpu/sample_locs.h"
#include "video_core/amdgpu/stencil_fill.h"
#include "video_core/amdgpu/vertex_ranges.h"
#include "video_core/amdgpu/viewports.h"
#include "video_core/buffer_cache/buffer.h"
#include "video_core/buffer_cache/buffer_cache.h"
#include "video_core/renderer_vulkan/frame_notes.h"
#include "video_core/renderer_vulkan/liverpool_to_vk.h"
#include "video_core/renderer_vulkan/vk_device_fault.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_pipeline_cache.h"
#include "video_core/renderer_vulkan/vk_rasterizer.h"
#include "video_core/renderer_vulkan/vk_runtime.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/renderer_vulkan/vk_shader_hle.h"
#include "video_core/renderer_vulkan/vk_vertex_capture.h"
#include "video_core/texture_cache/image_view.h"
#include "video_core/texture_cache/texture_cache.h"

namespace Vulkan {

namespace {
/// Each page of [@p, @p + @bytes) read once, before a packet is begun with it: a fault of
/// the GPU thread's on the game's memory (with readbacks, a page the GPU wrote) may send a
/// packet of its own, which it must not do with one begun
void PipeTouch(const void* p, size_t bytes) {
    if (!p || bytes == 0) {
        return;
    }
    const uintptr_t start = reinterpret_cast<uintptr_t>(p);
    const uintptr_t end = start + bytes;
    for (uintptr_t page = start & ~uintptr_t{4095}; page < end; page += 4096) {
        const uintptr_t at = page < start ? start : page;
        (void)*reinterpret_cast<const volatile u8*>(at);
    }
}
} // namespace

static Shader::PushData MakeUserData(const AmdGpu::Regs& regs) {
    // TODO(roamic): Add support for multiple viewports and geometry shaders when ViewportIndex
    // is encountered and implemented in the recompiler.
    Shader::PushData push_data{};
    push_data.xoffset = regs.viewport_control.xoffset_enable ? regs.viewports[0].xoffset : 0.f;
    push_data.xscale = regs.viewport_control.xscale_enable ? regs.viewports[0].xscale : 1.f;
    push_data.yoffset = regs.viewport_control.yoffset_enable ? regs.viewports[0].yoffset : 0.f;
    push_data.yscale = regs.viewport_control.yscale_enable ? regs.viewports[0].yscale : 1.f;
    return push_data;
}

Rasterizer::Rasterizer(const Instance& instance_, Scheduler& scheduler_, Runtime& runtime_,
                       AmdGpu::Liverpool* liverpool_)
    : instance{instance_}, scheduler{scheduler_}, runtime{runtime_}, page_manager{&gpu},
      buffer_cache{instance, scheduler, runtime, liverpool_, texture_cache, page_manager},
      texture_cache{instance, scheduler, runtime, liverpool_, buffer_cache, page_manager},
      liverpool{liverpool_}, memory{Core::Memory::Instance()},
      pipeline_cache{instance, scheduler, liverpool, buffer_cache.GetSparsePageShift()},
      host_markers_enabled{emu_settings_get_vkhost_markers()},
      guest_markers_enabled{emu_settings_get_vkguest_markers()},
      early_flush{emu_settings_get_readbacks_mode() == EMU_READBACKS_PRECISE &&
                  instance_.GetDriverID() == VK_DRIVER_ID_NVIDIA_PROPRIETARY} {
    pipeline_cache.WarmHelpers(&runtime.Helpers());
    gpu.pipe_frame = 1;
    gpu.host_markers = host_markers_enabled;
    regs_view = &liverpool->regs;
    cb_extent_view = liverpool->last_cb_extent;
    db_extent_view = &liverpool->last_db_extent;
    OcclusionStart();
    // The frontend's temporal upscaler can be fed: what it asks for is passed on from here on
    if (instance.IsVertexAddressStoreSupported()) {
        Libretro::UpscalerReady(true);
    }
    if (!emu_settings_get_null_gpu()) {
        if (emu_settings_get_draw_pipe()) {
            PipeStart();
        }
        liverpool->BindRasterizer(&gpu);
    }
    memory->SetRasterizer(&gpu);

    scheduler.SetSubmitCallback([this](Vulkan::SubmitInfo& info) {
        runtime.FlushBarriers();
        buffer_cache.SubmitPendingArenaBinds(info);
    });
}

Rasterizer::~Rasterizer() {
    PipeStop();
    OcclusionStop();
    // The pipeline cache goes with this
    runtime.Helpers().driver_cache = VK_NULL_HANDLE;
    vk_motion_destroy(&motion);
    draw_match_destroy(&motion_match);
    index_range_destroy(&motion_ranges);
    delete motion_positions;
}

namespace {
/// The host's query slots for the game's occlusion queries (occlusion_book.h)
constexpr u32 OcclusionSlots = 16384;
/// A counter's valid bit; what a window's pixels read as when not known (made up, as before
/// the host's queries: many pixels passed)
constexpr u64 OcclusionValid = 0x8000000000000000ULL;
constexpr u64 OcclusionUnknown = 0x2FFFFFFULL;
} // namespace

void Rasterizer::OcclusionStart() {
    retro_atomic_int_init(&gpu.occlusion_pending, 0);
    retro_atomic_int_init(&gpu.occlusion_done, 0);
    if (emu_settings_get_null_gpu() || !instance.IsHostQueryResetSupported()) {
        return;
    }
    VkQueryPoolCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
    info.queryType = VK_QUERY_TYPE_OCCLUSION;
    info.queryCount = OcclusionSlots;
    if (vkCreateQueryPool(instance.GetDevice(), &info, nullptr, &occlusion_pool) != VK_SUCCESS) {
        occlusion_pool = VK_NULL_HANDLE;
        return;
    }
    vkResetQueryPool(instance.GetDevice(), occlusion_pool, 0, OcclusionSlots);
    retro_eventcount_init(&occlusion_ec);
    occlusion_book = new occ_book_t;
    occ_book_init(occlusion_book, OcclusionSlots);
    occlusion_precise = instance.IsOcclusionQueryPreciseSupported();
}

void Rasterizer::OcclusionStop() {
    if (!occlusion_pool) {
        return;
    }
    // The results still to come are written first (the scheduler's thread, once the GPU is
    // done): they read the pool
    for (;;) {
        const int key = retro_eventcount_prepare_wait(&occlusion_ec);
        if (retro_atomic_load_acquire_int(&gpu.occlusion_pending) == 0) {
            retro_eventcount_cancel_wait(&occlusion_ec);
            break;
        }
        retro_eventcount_commit_wait(&occlusion_ec, key);
    }
    vkDestroyQueryPool(instance.GetDevice(), occlusion_pool, nullptr);
    occlusion_pool = VK_NULL_HANDLE;
    retro_eventcount_free(&occlusion_ec);
    delete occlusion_book;
    occlusion_book = nullptr;
}

bool Rasterizer::OcclusionBegin(VkCommandBuffer cmdbuf, u32* slot) {
    if (!occlusion_book || !occ_book_draw(occlusion_book, slot)) {
        return false;
    }
    vkCmdBeginQuery(cmdbuf, occlusion_pool, *slot,
                    occlusion_precise ? VK_QUERY_CONTROL_PRECISE_BIT : 0);
    return true;
}

void Rasterizer::OcclusionMissed() {
    if (occlusion_book) {
        occ_book_missed(occlusion_book);
    }
}

void Rasterizer::OcclusionEnd(VkCommandBuffer cmdbuf, bool counted, u32 slot) {
    if (counted) {
        vkCmdEndQuery(cmdbuf, occlusion_pool, slot);
    }
}

bool Rasterizer::OcclusionDump(VAddr addr, u32 pairs) {
    if (!occlusion_book) {
        return false;
    }
    u64* const counters = reinterpret_cast<u64*>(addr);
    u32 first = 0;
    u32 end = 0;
    u32 bound = 0;
    int overflow = 0;
    if (occ_book_dump(occlusion_book, addr, &first, &end, &bound, &overflow) == 1) {
        // A query's start: every counter at 0, valid; the pixels go in the end's first
        for (u32 i = 0; i < pairs; ++i) {
            counters[i * 2] = OcclusionValid;
        }
        return true;
    }
    // Its end: not ready (the valid bits clear, as Gnm's isReady reads them) until the GPU is
    // done with its draws; then their pixels, written from the scheduler's thread
    for (u32 i = 0; i < pairs; ++i) {
        counters[i * 2] = 0;
    }
    retro_atomic_fetch_add_int(&gpu.occlusion_pending, 1);
    scheduler.DeferPriorityOperation([this, addr, pairs, first, end, bound, overflow] {
        OcclusionResult(addr, pairs, first, end, bound, overflow != 0);
    });
    return true;
}

void Rasterizer::OcclusionResult(VAddr end_addr, u32 pairs, u32 first, u32 end, u32 bound,
                                 bool overflow) {
    const VkDevice device = instance.GetDevice();
    u64 pixels = 0;
    // The diagnostics option answers every query as visible
    bool known = !overflow && !occ_book_all_visible();
    // The window's slots, in turn round the ring: each its count and whether it is there
    for (u32 count = first; known && count != end;) {
        const u32 at = count & (OcclusionSlots - 1);
        const u32 left = end - count;
        u32 n = OcclusionSlots - at < left ? OcclusionSlots - at : left;
        if (n > 64) {
            n = 64;
        }
        u64 values[64 * 2];
        const VkResult r = vkGetQueryPoolResults(
            device, occlusion_pool, at, n, sizeof(values), values, sizeof(u64) * 2,
            VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
        if (r != VK_SUCCESS && r != VK_NOT_READY) {
            known = false;
            break;
        }
        for (u32 i = 0; i < n; ++i) {
            if (values[i * 2 + 1] == 0) {
                known = false;
                break;
            }
            pixels += values[i * 2];
        }
        count += n;
    }
    // The counters' ends: the pixels in the first, the others none; the first last, as the
    // game may look at it first
    u64* const counters = reinterpret_cast<u64*>(end_addr);
    for (u32 i = 1; i < pairs; ++i) {
        counters[i * 2] = OcclusionValid;
    }
    counters[0] = (known ? pixels : OcclusionUnknown) | OcclusionValid;
    // The slots no window needs any more, free again
    const u32 freed = occ_book_freed(occlusion_book);
    if (static_cast<s32>(bound - freed) > 0) {
        for (u32 count = freed; count != bound;) {
            const u32 at = count & (OcclusionSlots - 1);
            const u32 left = bound - count;
            const u32 n = OcclusionSlots - at < left ? OcclusionSlots - at : left;
            vkResetQueryPool(device, occlusion_pool, at, n);
            count += n;
        }
        occ_book_set_freed(occlusion_book, bound);
    }
    retro_atomic_fetch_add_int(&gpu.occlusion_done, 1);
    retro_atomic_fetch_sub_int(&gpu.occlusion_pending, 1);
    retro_eventcount_notify(&occlusion_ec);
    // A result in the game's memory is progress a game's thread may be waiting for
    // (gnm_gpu_busy)
    retro_eventcount_notify(&liverpool->progress_ec);
}

void Rasterizer::DescribeProgress(char* buf, size_t size) const {
    snprintf(buf, size,
             "draw pipe sent %u, done %u; read backs landing %d; occlusion results pending %d",
             pipe_sent, static_cast<u32>(retro_atomic_load_relaxed_int(&pipe_done)),
             buffer_cache.WritebacksLive(), retro_atomic_load_relaxed_int(&gpu.occlusion_pending));
}

void Rasterizer::OnFlip() {
    texture_cache.NextDrawFrame();
    texture_cache.RescaleTargets();
    pipeline_cache.SetDrawsSmaller(texture_cache.WillDrawSmaller());
    lod_bias = Libretro::UpscalerLodBias();
    // The frontend's temporal upscaler: which depth target was the picture's this frame
    if (depth_counting) {
        const VideoCore::Extent3D frame = texture_cache.FrameExtent();
        const u64 noted_for = frame_depth_address;
        frame_depth_address = depth_pick_frame(&depth_pick, frame.width, frame.height, nullptr);
        motion_usable = noted_for != 0 && noted_for == frame_depth_address;
    }
    const bool counting = Libretro::UpscalerPicture();
    if (counting != depth_counting) {
        depth_counting = counting;
        depth_pick_init(&depth_pick);
        bound_depth_address = 0;
        frame_depth_address = 0;
        // The pass kept for the next draw was begun without its depth target noted
        target_memo.valid = false;
        motion_usable = false;
        if (counting) {
            MotionStart();
        }
    }
    pipeline_cache.StorePositionsFor(motion_positions ? frame_depth_address : 0);
}

void Rasterizer::MotionStart() {
    if (motion_positions || motion_failed) {
        return;
    }
    if (!instance.IsVertexAddressStoreSupported() ||
        !vk_motion_create(&motion, instance.GetDevice(), instance.IsDepthClipControlSupported(),
                          instance.IsDepthClipEnableSupported(), MotionDraws) ||
        !draw_match_create(&motion_match, MotionDraws, MotionPositions) ||
        !index_range_create(&motion_ranges, MotionRanges)) {
        LOG_WARNING(Render_Vulkan, "No motion vectors for the frontend's upscaler");
        motion_failed = true;
        return;
    }
    // A place in front of the two frames' for the draws that keep none
    motion_positions = new VideoCore::Buffer(instance, 0, (2ull * MotionPositions + 1) * 16,
                                             VideoCore::MemoryType::DeviceLocal, "Positions");
}

bool Rasterizer::DrawMotion(VideoCore::Image* depth, VkImage image, VkImageView view) {
    if (!motion_positions) {
        return false;
    }
    bool drawn = false;
    if (depth && image && motion_usable && depth->backing->num_samples == 1) {
        runtime.DrawMotion(&motion, depth, image, view);
        // In the first frame nothing has a frame before to be compared with, nor after a cut to
        // a scene of which nothing was there: that nothing moved would be a guess
        drawn =
            motion_match.has_before != 0 && (motion.num_draws == 0 || motion_match.matched != 0);
    }
    const bool follows = motion_usable;
    vk_motion_clear(&motion);
    index_range_frame(&motion_ranges);
    draw_match_frame(&motion_match);
    if (!follows) {
        draw_match_reset(&motion_match);
    }
    return drawn;
}

/// Where a draw's indices are read (index_range_source_t): from the memory behind the game's
/// addresses. At those themselves they may be gone by the time the draw is recorded (a game
/// frees a level's meshes as it loads another), which was a fault on the thread that records;
/// or watched for reads, whose handler waits for that very thread.
static const void* IndexMemory(void* ctx, u64 address, u64 size, u64* run) {
    const auto* const memory = static_cast<const Core::MemoryManager*>(ctx);
    u64 offset = 0;
    *run = memory->BackingRun(address, size, &offset);
    return offset != ~u64{0} ? memory->BackingBase() + offset : nullptr;
}

void Rasterizer::StorePositions(const GraphicsPipeline* pipeline, bool is_indexed, u32 index_offset,
                                u32 vertex_offset, u32 instance_offset) {
    const AmdGpu::Regs& regs = Regs();
    const VkDeviceAddress places = motion_positions->BufferDeviceAddress();
    // Told a count of none, every vertex goes to the run's spare place: the buffer's first
    spv_positions_push_t push{};
    push.run = places;
    push.base_vertex = vertex_offset;
    push.base_instance = instance_offset;

    const u32 instances = regs.num_instances.NumInstances();
    u32 count = regs.num_indices;
    u32 lowest = 0;
    u32 vertices = count;
    VAddr index_address = 0;
    // The pipeline was picked for the target chosen then; another may have been since
    bool noted = depth_counting && frame_depth_address != 0 &&
                 bound_depth_address == frame_depth_address && count != 0;
    const bool is_index16 = regs.index_buffer_type.index_type == AmdGpu::IndexType::Index16;
    if (noted && is_indexed) {
        const u32 index_size = is_index16 ? sizeof(u16) : sizeof(u32);
        index_address = regs.index_base_address.Address<VAddr>() + u64(index_offset) * index_size;
        // Indices the GPU wrote are not in the game's memory to be looked at
        const u32 readable = Common::Min(count, bound_index_bytes / index_size);
        noted = readable != 0 &&
                !buffer_cache.IsRegionGpuModified(index_address, u64(readable) * index_size) &&
                index_range_of(&motion_ranges, IndexMemory, memory, index_address, readable,
                               !is_index16, &lowest, &vertices) != 0;
        count = readable;
    }
    if (noted) {
        const u64 wanted = SPV_POSITIONS_PLACES(vertices, instances);
        const Shader::Info& vs_info = pipeline->GetStage(Shader::SwStage::Vertex);
        const Shader::Gcn::FetchShaderData& fetch = pipeline->GetFetchShader();
        const u64 vertex_buffer = fetch.num_attributes == 0
                                      ? 0
                                      : u64(fetch.Attributes()[0].GetSharp(vs_info).base_address);
        // Which mesh it is: its buffers and where in them it starts
        const u64 mesh = draw_match_signature(vertex_buffer, index_address,
                                              u64(vertex_offset) << 32 | lowest, vertices, 0);
        const u64 signature =
            draw_match_signature(vs_info.pgm_hash, pipeline->StageHash(Shader::SwStage::Fragment),
                                 mesh, count, instances);
        draw_match_run_t now{};
        draw_match_run_t before{};
        if (wanted <= MotionPositions &&
            draw_match_draw(&motion_match, signature, static_cast<u32>(wanted), &now, &before)) {
            push.run = places + (1ull + now.first) * 16;
            push.base_vertex = vertex_offset + lowest;
            push.count = vertices;
            if (vk_motion_draw_t* const draw = vk_motion_add(&motion)) {
                const GraphicsPipelineKey& key = pipeline->GetGraphicsKey();
                const DynamicState& state = scheduler.GetDynamicState();
                draw->push.now = push.run;
                draw->push.before =
                    before.count != 0 ? places + (1ull + before.first) * 16 : push.run;
                draw->push.count = vertices;
                draw->viewport = state.viewports[0];
                draw->scissor = state.scissors[0];
                if (is_indexed) {
                    draw->index_buffer = bound_index_buffer;
                    draw->index_offset = bound_index_offset;
                    draw->index_type = is_index16 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32;
                    draw->lowest_index = lowest;
                }
                draw->count = count;
                draw->instances = instances;
                draw->bias = state.depth_bias_enabled;
                draw->bias_constant = state.depth_bias_constant;
                draw->bias_clamp = state.depth_bias_clamp;
                draw->bias_slope = state.depth_bias_slope;
                draw->topology = static_cast<u8>(LiverpoolToVK::PrimitiveType(regs.primitive_type));
                draw->cull_mode = static_cast<u8>(state.cull_mode);
                draw->front_face = static_cast<u8>(state.front_face);
                draw->restart = state.primitive_restart_enable;
                draw->clip_minus_w_to_w = instance.IsDepthClipControlSupported() &&
                                          key.clip_space == AmdGpu::ClipSpace::MinusWToW;
                // As the game's pipeline has them (GraphicsPipeline)
                draw->depth_clip = key.depth_clip_enable;
                draw->depth_clamp =
                    key.depth_clamp_enable &&
                    (!key.depth_clip_enable || instance.IsDepthClipEnableSupported());
            }
        }
    }
    vkCmdPushConstants(scheduler.CommandBuffer(), pipeline->GetLayout(), AllGraphicsStageBits,
                       SPV_POSITIONS_PUSH_OFFSET, sizeof(push), &push);
}

void Rasterizer::CountDepthDraw() {
    const AmdGpu::Regs& regs = Regs();
    if (bound_depth_address == 0 || !regs.depth_control.depth_enable ||
        !regs.depth_control.depth_write_enable) {
        return;
    }
    u32 order = DEPTH_PICK_ORDER_NONE;
    switch (regs.depth_control.depth_func) {
    case AmdGpu::CompareFunc::Less:
    case AmdGpu::CompareFunc::LessEqual:
        order = DEPTH_PICK_ORDER_LESS;
        break;
    case AmdGpu::CompareFunc::Greater:
    case AmdGpu::CompareFunc::GreaterEqual:
        order = DEPTH_PICK_ORDER_GREATER;
        break;
    default:
        break;
    }
    depth_pick_draw(&depth_pick, bound_depth_address, bound_depth_width, bound_depth_height, order);
}

bool Rasterizer::TargetsDrawnLastFrame() {
    // A draw is left out while its pipeline is made only if the game drew into every image
    // it draws into the frame before (common/target_frames.h): an image it draws once is
    // never made again, and one it has just started on holds nothing yet
    const AmdGpu::Regs& regs = Regs();
    bool any = false;
    bool all = true;
    if (regs.color_control.mode != AmdGpu::ColorControl::OperationMode::Disable) {
        for (s32 cb = 0; cb < AmdGpu::NUM_COLOR_BUFFERS; ++cb) {
            const AmdGpu::ColorBuffer& col_buf = regs.color_buffers[cb];
            if (col_buf && regs.color_target_mask.GetMask(cb)) {
                any = true;
                // Every one is asked, and so noted: no stopping at the first that says no
                all &= texture_cache.DrawnLastFrame(col_buf.Address());
            }
        }
    }
    if (regs.depth_buffer.DepthValid()) {
        any = true;
        all &= texture_cache.DrawnLastFrame(regs.depth_buffer.DepthAddress());
    } else if (regs.depth_buffer.StencilValid()) {
        any = true;
        all &= texture_cache.DrawnLastFrame(regs.depth_buffer.StencilAddress());
    }
    return any && all;
}

const GraphicsPipeline* Rasterizer::DrawPipeline(const DrawIndirectParams params) {
    if (pipe_has_picked) {
        return static_cast<const GraphicsPipeline*>(pipe_picked);
    }
    return pipeline_cache.GetGraphicsPipeline(
        params, [](void* self) { return static_cast<Rasterizer*>(self)->TargetsDrawnLastFrame(); },
        this);
}

/// While a frame's notes are being written out: the images the draw or dispatch being set up
/// reads as textures, whose pixels are read back once it is recorded
static Common::StaticVector<u32, 64> capture_textures;

/// The 32 bits of a register
template <typename T>
static u32 Raw(const T& reg) {
    u32 raw;
    static_assert(sizeof(T) == sizeof(raw));
    memcpy(&raw, &reg, sizeof(raw));
    return raw;
}

/// While a frame's notes are being written out: the registers a draw is asked with that
/// changed since the draw before (all that are not zero, for the first), four to a note
static void NoteRegisters(const Instance& instance, const AmdGpu::Regs& regs) {
    static constexpr u32 Ranges[][2] = {
        {AmdGpu::Regs::ContextRegWordOffset, 0x400},
        {AmdGpu::Regs::UconfigRegWordOffset, 0x400},
    };
    static u32 seen[2][0x400];
    static bool sinking;
    if (!vk_device_fault_sinking()) {
        sinking = false;
        return;
    }
    if (!sinking) {
        sinking = true;
        memset(seen, 0, sizeof(seen));
    }
    u64 pairs[4];
    u32 num = 0;
    for (u32 r = 0; r < 2; ++r) {
        for (u32 i = 0; i < Ranges[r][1]; ++i) {
            const u32 index = Ranges[r][0] + i;
            const u32 value = regs.reg_array[index];
            if (value == seen[r][i]) {
                continue;
            }
            seen[r][i] = value;
            pairs[num++] = u64(index) | u64(value) << 32;
            if (num == 4) {
                instance.Note("registers: index|value<<32, four of them", pairs[0], pairs[1],
                              pairs[2], pairs[3]);
                num = 0;
            }
        }
    }
    if (num) {
        for (u32 i = num; i < 4; ++i) {
            pairs[i] = 0;
        }
        instance.Note("registers: index|value<<32, four of them", pairs[0], pairs[1], pairs[2],
                      pairs[3]);
    }
}

bool Rasterizer::FilterDraw() {
    const AmdGpu::Regs& regs = Regs();
    frame_notes_draw();
    NoteRegisters(instance, regs);
    // Every draw the game asks for, before anything is made of it
    instance.Note("draw asked: vertex shader|pixel shader<<32, db render control|db "
                  "eqaa<<32, aa config|colour control<<32, depth control|ps input ena<<40|ps "
                  "input addr<<52",
                  u64(regs.vs_program.Address<VAddr>() & 0xffffffffu) |
                      u64(regs.ps_program.Address<VAddr>() & 0xffffffffu) << 32,
                  u64(Raw(regs.depth_render_control)) | u64(regs.db_eqaa) << 32,
                  u64(Raw(regs.aa_config)) | u64(Raw(regs.color_control)) << 32,
                  u64(Raw(regs.depth_control)) | u64(Raw(regs.ps_input_ena) & 0xfff) << 40 |
                      u64(Raw(regs.ps_input_addr) & 0xfff) << 52);
    instance.Note("draw asked 2: aa mask 0|1<<32, sample positions X0Y0|X0Y1<<32, target "
                  "mask|shader mask<<32, indices|primitive<<32",
                  u64(regs.aa_mask[0]) | u64(regs.aa_mask[1]) << 32,
                  u64(regs.aa_sample_locs[0]) | u64(regs.aa_sample_locs[8]) << 32,
                  u64(Raw(regs.color_target_mask)) | u64(Raw(regs.color_shader_mask)) << 32,
                  u64(regs.num_indices) | u64(regs.primitive_type) << 32);
    switch (ClassifyDraw(regs)) {
    case SpecialDraw::None:
        return true;
    case SpecialDraw::EliminateFastClear:
        // Clears the render target if FCE is launched before any draws
        EliminateFastClear();
        return false;
    case SpecialDraw::FmaskDecompress:
        // TODO: check for a valid MRT1 to promote the draw to the resolve pass.
        LOG_TRACE(Render_Vulkan, "FMask decompression pass skipped");
        ScopedMarkerInsert("FmaskDecompress");
        EliminateFastClear();
        return false;
    case SpecialDraw::Resolve:
        LOG_TRACE(Render_Vulkan, "Resolve pass");
        Resolve();
        return false;
    case SpecialDraw::NoPrimitive:
        LOG_TRACE(Render_Vulkan, "Primitive type 'None' skipped");
        ScopedMarkerInsert("PrimitiveTypeNone");
        return false;
    case SpecialDraw::DepthToColor: {
        // The depth block writes what it reads to the first colour target in place of the
        // pixel shader's colour: how a game turns one sample of a multisampled depth buffer
        // into a texture it can read. Depth is the colour's red and stencil its green, and
        // the target's write mask says which of the two the game is after; nothing but the
        // channels in the mask is written. A depth buffer of one sample is left as it was
        // before this was known (the draw runs with its own shader): Sekiro on a base PS4
        // lost its picture with the copy done there, for a reason not yet found.
        const AmdGpu::DepthRenderControl& db_control = regs.depth_render_control;
        const u32 mask = regs.color_target_mask.GetMask(0);
        const bool want_depth = db_control.depth_copy && (mask & 1);
        const bool want_stencil = db_control.stencil_copy && (mask & 2);
        if (want_depth ? regs.depth_buffer.DepthValid()
                       : want_stencil && regs.depth_buffer.StencilValid()) {
            DepthToColor(!want_depth, db_control.copy_sample);
        }
        return false;
    }
    case SpecialDraw::DepthStencilCopy: {
        // Games may disable color buffer and enable force depth/stencil dirty and valid to
        // do a copy from one depth-stencil surface to another, without a pixel shader.
        // We need to detect this case and perform the copy, otherwise it will have no effect.
        const bool depth_copy =
            regs.depth_render_override.force_z_dirty && regs.depth_render_override.force_z_valid &&
            regs.depth_buffer.DepthValid() && regs.depth_buffer.DepthWriteValid() &&
            regs.depth_buffer.DepthAddress() != regs.depth_buffer.DepthWriteAddress();
        const bool stencil_copy =
            regs.depth_render_override.force_stencil_dirty &&
            regs.depth_render_override.force_stencil_valid && regs.depth_buffer.StencilValid() &&
            regs.depth_buffer.StencilWriteValid() &&
            regs.depth_buffer.StencilAddress() != regs.depth_buffer.StencilWriteAddress();
        LOG_TRACE(Render_Vulkan, "Performing depth-stencil override copy");
        DepthStencilCopy(depth_copy, stencil_copy);
        return false;
    }
    }
    return true;
}

Rasterizer::SpecialDraw Rasterizer::ClassifyDraw(const AmdGpu::Regs& regs) {
    using Mode = AmdGpu::ColorControl::OperationMode;
    if (regs.color_control.mode == Mode::EliminateFastClear) {
        return SpecialDraw::EliminateFastClear;
    }
    if (regs.color_control.mode == Mode::FmaskDecompress) {
        return SpecialDraw::FmaskDecompress;
    }
    if (regs.color_control.mode == Mode::Resolve) {
        return SpecialDraw::Resolve;
    }
    if (regs.primitive_type == AmdGpu::PrimitiveType::None) {
        return SpecialDraw::NoPrimitive;
    }
    const AmdGpu::DepthRenderControl& db_control = regs.depth_render_control;
    if ((db_control.depth_copy || db_control.stencil_copy) && regs.color_buffers[0] &&
        regs.depth_buffer.NumSamples() > 1) {
        return SpecialDraw::DepthToColor;
    }
    const bool cb_disabled = regs.color_control.mode == Mode::Disable;
    const bool depth_copy =
        regs.depth_render_override.force_z_dirty && regs.depth_render_override.force_z_valid &&
        regs.depth_buffer.DepthValid() && regs.depth_buffer.DepthWriteValid() &&
        regs.depth_buffer.DepthAddress() != regs.depth_buffer.DepthWriteAddress();
    const bool stencil_copy =
        regs.depth_render_override.force_stencil_dirty &&
        regs.depth_render_override.force_stencil_valid && regs.depth_buffer.StencilValid() &&
        regs.depth_buffer.StencilWriteValid() &&
        regs.depth_buffer.StencilAddress() != regs.depth_buffer.StencilWriteAddress();
    if (cb_disabled && (depth_copy || stencil_copy)) {
        return SpecialDraw::DepthStencilCopy;
    }
    return SpecialDraw::None;
}

void Rasterizer::BuildTargetKey(const GraphicsPipeline* pipeline) {
    const Vulkan::GraphicsPipelineKey& key = pipeline->GetGraphicsKey();
    const AmdGpu::Regs& regs = Regs();
    TargetKey& k = target_key;
    // Byte for byte: what is not set is zero
    memset(&k, 0, sizeof(k));
    const u32 num_cbs = Common::BitWidth(key.mrt_mask);
    for (u32 cb = 0; cb < num_cbs && cb < AmdGpu::NUM_COLOR_BUFFERS; ++cb) {
        memcpy(&k.color_buffers[cb], &regs.color_buffers[cb], sizeof(k.color_buffers[cb]));
        memcpy(&k.cb_extent[cb], &CbExtent()[cb], sizeof(k.cb_extent[cb]));
        k.color_samples[cb] = key.color_samples[cb];
    }
    memcpy(&k.depth_buffer, &regs.depth_buffer, sizeof(k.depth_buffer));
    memcpy(&k.depth_view, &regs.depth_view, sizeof(k.depth_view));
    memcpy(&k.depth_control, &regs.depth_control, sizeof(k.depth_control));
    memcpy(&k.depth_render_control, &regs.depth_render_control, sizeof(k.depth_render_control));
    memcpy(&k.db_extent, &DbExtent(), sizeof(k.db_extent));
    k.htile_address = regs.depth_htile_data_base.GetAddress();
    memcpy(k.aa_sample_locs, regs.aa_sample_locs, sizeof(k.aa_sample_locs));
    static_assert(sizeof(regs.color_control) == 4 && sizeof(regs.color_target_mask) == 4);
    memcpy(&k.color_control, &regs.color_control, 4);
    memcpy(&k.color_target_mask, &regs.color_target_mask, 4);
    k.stencil_clear = regs.stencil_clear;
    memcpy(&k.depth_clear, &regs.depth_clear, 4);
    k.mrt_mask = key.mrt_mask;
    k.num_samples = key.num_samples;
    k.sample_locations = key.sample_locations;
}

bool Rasterizer::TargetMemoImagesCurrent() {
    for (u32 i = 0; i <= AmdGpu::NUM_COLOR_BUFFERS; ++i) {
        const VideoCore::ImageId image_id =
            i == AmdGpu::NUM_COLOR_BUFFERS ? target_memo.db_id : target_memo.cb_ids[i];
        if (image_id && texture_cache.GetImage(image_id).binding.needs_rebind) {
            return false;
        }
    }
    return true;
}

void Rasterizer::PrepareRenderState(const GraphicsPipeline* pipeline) {
    // Prefetch render targets to handle overlaps with bound textures (e.g. mipgen)
    const Vulkan::GraphicsPipelineKey& key = pipeline->GetGraphicsKey();
    const AmdGpu::Regs& regs = Regs();

    // The last draw's targets, when nothing they came from changed and its pass is still open
    BuildTargetKey(pipeline);
    target_memo_hit = false;
    if (target_memo.valid && target_memo.generation == texture_cache.ImageGeneration() &&
        scheduler.IsRendering() && scheduler.GetRenderState() == target_memo.state &&
        memcmp(&target_memo.key, &target_key, sizeof(target_key)) == 0 &&
        TargetMemoImagesCurrent()) {
        const u64 tick = scheduler.CurrentTick();
        for (u32 cb = 0; cb < AmdGpu::NUM_COLOR_BUFFERS; ++cb) {
            const VideoCore::ImageId image_id = target_memo.cb_ids[cb];
            cb_descs[cb].image_id = image_id;
            if (image_id) {
                VideoCore::Image& image = texture_cache.GetImage(bound_images.emplace_back(image_id));
                image.binding.is_target = 1u;
                image.tick_accessed_last = tick;
            }
        }
        db_desc.image_id = target_memo.db_id;
        if (target_memo.db_id) {
            VideoCore::Image& image =
                texture_cache.GetImage(bound_images.emplace_back(target_memo.db_id));
            image.binding.is_target = 1u;
            image.tick_accessed_last = tick;
        }
        target_memo_hit = true;
        return;
    }
    target_memo.valid = false;
    if (regs.color_control.degamma_enable) {
        LOG_WARNING(Render_Vulkan, "Color buffers require gamma correction");
    }

    const bool skip_cb_binding =
        regs.color_control.mode == AmdGpu::ColorControl::OperationMode::Disable;
    for (s32 cb = 0; cb < static_cast<s32>(Common::BitWidth(key.mrt_mask)); ++cb) {
        VideoCore::ImageId& image_id = cb_descs[cb].image_id;
        VideoCore::TextureCache::ImageDesc& desc = cb_descs[cb].desc;
        const AmdGpu::ColorBuffer& col_buf = regs.color_buffers[cb];
        const u32 target_mask = regs.color_target_mask.GetMask(cb);
        if (skip_cb_binding || !col_buf || !target_mask || (key.mrt_mask & (1 << cb)) == 0) {
            image_id = {};
            continue;
        }
        const AmdGpu::CbDbExtent& hint = CbExtent()[cb];
        new (&desc) VideoCore::TextureCache::ImageDesc(col_buf, hint);
        image_id = bound_images.emplace_back(texture_cache.FindImage(desc));
        VideoCore::Image& image = texture_cache.GetImage(image_id);
        image.binding.is_target = 1u;
    }

    if ((regs.depth_control.depth_enable && regs.depth_buffer.DepthValid()) ||
        (regs.depth_control.stencil_enable && regs.depth_buffer.StencilValid())) {
        const VAddr htile_address = regs.depth_htile_data_base.GetAddress();
        const AmdGpu::CbDbExtent& hint = DbExtent();
        VideoCore::ImageId& image_id = db_desc.image_id;
        VideoCore::TextureCache::ImageDesc& desc = db_desc.desc;
        new (&desc) VideoCore::TextureCache::ImageDesc(regs.depth_buffer, regs.depth_view,
                                                       regs.depth_control, htile_address, hint);
        image_id = bound_images.emplace_back(texture_cache.FindImage(desc));
        VideoCore::Image& image = texture_cache.GetImage(image_id);
        image.binding.is_target = 1u;
    } else {
        db_desc.image_id = {};
    }
}

/// The draw's first vertex and first instance, into *@out_vertex_offset and *@out_instance_offset
static void GetDrawOffsets(const AmdGpu::Regs& regs, const Shader::Info& info,
                           const Shader::Gcn::FetchShaderData& fetch_shader, u32* out_vertex_offset,
                           u32* out_instance_offset) {
    u32 vertex_offset = regs.index_offset;
    u32 instance_offset = 0;
    if (!fetch_shader.Empty()) {
        if (vertex_offset == 0 && fetch_shader.vertex_offset_sgpr != -1) {
            vertex_offset = info.UserData()[fetch_shader.vertex_offset_sgpr];
        }
        if (fetch_shader.instance_offset_sgpr != -1) {
            instance_offset = info.UserData()[fetch_shader.instance_offset_sgpr];
        }
    }
    *out_vertex_offset = vertex_offset;
    *out_instance_offset = instance_offset;
}

void Rasterizer::EliminateFastClear() {
    const AmdGpu::ColorBuffer& col_buf = Regs().color_buffers[0];
    if (!col_buf || !col_buf.info.fast_clear) {
        return;
    }
    VideoCore::TextureCache::ImageDesc desc(col_buf, CbExtent()[0]);
    const VideoCore::ImageId image_id = texture_cache.FindImage(desc);
    const VideoCore::ImageView& image_view = texture_cache.FindRenderTarget(image_id, desc);
    // The layers of it that were cleared, and no other: those have a picture
    VideoCore::Image& image = texture_cache.GetImage(image_id);
    const VkClearValue clear_value = LiverpoolToVK::ColorBufferClearValue(col_buf);
    const u32 first_slice = col_buf.view.slice_start;
    const u32 end_slice = col_buf.view.slice_max + 1;
    view_shape_range_t range = desc.view_info.range;
    const u32 first_layer = range.base.layer;
    if (image.info.props.is_volume) {
        // Vulkan clears all slices of a volume or none
        for (u32 slice = first_slice; slice < end_slice; ++slice) {
            if (!texture_cache.IsMetaCleared(col_buf.CmaskAddress(), slice)) {
                return;
            }
        }
        if (end_slice - first_slice < Common::Max(image.info.size.depth >> range.base.level, 1u)) {
            return;
        }
    }
    HostMarkerBegin("EliminateFastClear:MRT=0x%" PRIx64 ":M=0x%" PRIxPTR, col_buf.Address(),
                    col_buf.CmaskAddress());
    for (u32 slice = first_slice; slice < end_slice;) {
        u32 end = slice;
        while (end < end_slice && texture_cache.IsMetaCleared(col_buf.CmaskAddress(), end)) {
            texture_cache.TouchMeta(col_buf.CmaskAddress(), end, false);
            ++end;
        }
        if (end == slice) {
            ++slice;
            continue;
        }
        range.base.layer = static_cast<u16>(first_layer + (slice - first_slice));
        range.extent.layers = static_cast<u16>(end - slice);
        if (image.info.props.is_volume) {
            range.base.layer = 0;
            range.extent.layers = 1;
        }
        runtime.ClearImage(&image, range, clear_value);
        slice = end;
    }
    ScopeMarkerEnd();
}

void Rasterizer::Draw(bool is_indexed, u32 index_offset) {
    if (OnStageA()) {
        PipeWork(PipeWorkKind::Draw, is_indexed, index_offset, 0, 0, 0, 0, 0, 0, 0);
        return;
    }

    scheduler.PopPendingOperations();
    texture_cache.DropUnmapped();

    if (!FilterDraw()) {
        return;
    }

    const AmdGpu::Regs& regs = Regs();
    const GraphicsPipeline* pipeline = DrawPipeline();
    if (!pipeline) {
        OcclusionMissed();
        return;
    }

    PrepareRenderState(pipeline);
    if (!BindResources(pipeline)) {
        instance.Note("draw left out: reason (3 resources not bound)", 3);
        OcclusionMissed();
        return;
    }
    const Vulkan::RenderState state = BeginRendering(pipeline);
    if (depth_counting) [[unlikely]] {
        CountDepthDraw();
    }

    if (VertexCapture::Active()) [[unlikely]] {
        CaptureDrawVertices(pipeline, is_indexed, index_offset);
    }
    BindVertexBuffers(pipeline);
    if (is_indexed) {
        BindIndexBuffer(index_offset);
    }

    if (needs_barrier) {
        runtime.FlushBarriers();
    }

    pipeline->BindResources(set_writes.data(), static_cast<u32>(set_writes.size()), push_data);
    if (pipeline->KnowsScale()) [[unlikely]] {
        PushScale(pipeline);
    }
    UpdateDynamicState(pipeline, is_indexed);
    scheduler.BeginRendering(state);
    if (depth_area_clear.aspects != 0) [[unlikely]] {
        ClearDepthArea(state);
    }

    const Shader::Info& vs_info = pipeline->GetStage(Shader::SwStage::Vertex);
    const Shader::Gcn::FetchShaderData& fetch_shader = pipeline->GetFetchShader();
    u32 vertex_offset;
    u32 instance_offset;
    GetDrawOffsets(regs, vs_info, fetch_shader, &vertex_offset, &instance_offset);
    if (pipeline->StoresPositions()) [[unlikely]] {
        StorePositions(pipeline, is_indexed, index_offset, vertex_offset, instance_offset);
    }

    const VkCommandBuffer cmdbuf = scheduler.CommandBuffer();
    if (scheduler.GetDynamicState().PipelineChanged(pipeline->Handle())) {
        vkCmdBindPipeline(cmdbuf, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline->Handle());
    }
    instance.Note("draw: vertex shader, fragment shader, indices|indexed<<32, instances",
                  vs_info.pgm_hash, pipeline->StageHash(Shader::SwStage::Fragment),
                  u64(regs.num_indices) | u64(is_indexed) << 32, regs.num_instances.NumInstances());

    u32 occlusion_slot = 0;
    const bool occlusion_counted = OcclusionBegin(cmdbuf, &occlusion_slot);
    if (is_indexed) {
        vkCmdDrawIndexed(cmdbuf, regs.num_indices, regs.num_instances.NumInstances(), 0,
                         s32(vertex_offset), instance_offset);
    } else {
        vkCmdDraw(cmdbuf, regs.num_indices, regs.num_instances.NumInstances(), vertex_offset,
                  instance_offset);
    }
    OcclusionEnd(cmdbuf, occlusion_counted, occlusion_slot);

    ResetBindings(false);
    if (early_flush) {
        CountCommand();
    }
    if (!capture_textures.empty()) [[unlikely]] {
        DumpCapturedTextures();
    }
}

void Rasterizer::DrawIndirect(bool is_indexed, VAddr arg_address, u32 offset, u32 stride,
                              u32 max_count, VAddr count_address, u16 vertex_sgpr_offset,
                              u16 instance_sgpr_offset) {
    if (OnStageA()) {
        PipeWork(PipeWorkKind::DrawIndirect, is_indexed, 0, arg_address, offset, stride,
                 max_count, count_address, vertex_sgpr_offset, instance_sgpr_offset);
        return;
    }

    scheduler.PopPendingOperations();
    texture_cache.DropUnmapped();

    if (!FilterDraw()) {
        return;
    }

    const DrawIndirectParams params = {
        .vertex_sgpr_offset = vertex_sgpr_offset,
        .instance_sgpr_offset = instance_sgpr_offset,
        .is_indirect = true,
    };
    const GraphicsPipeline* pipeline = DrawPipeline(params);
    if (!pipeline) {
        OcclusionMissed();
        return;
    }

    PrepareRenderState(pipeline);
    if (!BindResources(pipeline)) {
        instance.Note("draw left out: reason (3 resources not bound)", 3);
        OcclusionMissed();
        return;
    }
    const Vulkan::RenderState state = BeginRendering(pipeline);
    if (depth_counting) [[unlikely]] {
        CountDepthDraw();
    }

    BindVertexBuffers(pipeline);
    if (is_indexed) {
        BindIndexBuffer(0, true);
    }

    const u32 size = stride * max_count;
    u64 base = 0;
    const VideoCore::Buffer* buffer = buffer_cache.ObtainBuffer(arg_address + offset, size, &base);
    needs_barrier |= runtime.IsBufferAccessed(buffer, base, size);
    bound_buffers.emplace_back(buffer, base, size, VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT);

    const VideoCore::Buffer* count_buffer;
    u64 count_offset;
    if (count_address != 0) {
        count_buffer = buffer_cache.ObtainBuffer(count_address, 4, &count_offset);
        needs_barrier |= runtime.IsBufferAccessed(count_buffer, count_offset, 4);
        bound_buffers.emplace_back(count_buffer, count_offset, 4,
                                   VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT);
    }

    if (needs_barrier) {
        runtime.FlushBarriers();
    }

    pipeline->BindResources(set_writes.data(), static_cast<u32>(set_writes.size()), push_data);
    if (pipeline->KnowsScale()) [[unlikely]] {
        PushScale(pipeline);
    }
    UpdateDynamicState(pipeline, is_indexed);
    scheduler.BeginRendering(state);
    if (depth_area_clear.aspects != 0) [[unlikely]] {
        ClearDepthArea(state);
    }

    const VkCommandBuffer cmdbuf = scheduler.CommandBuffer();
    if (scheduler.GetDynamicState().PipelineChanged(pipeline->Handle())) {
        vkCmdBindPipeline(cmdbuf, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline->Handle());
    }
    instance.Note("indirect draw: vertex shader, fragment shader, arguments at, count",
                  pipeline->StageHash(Shader::SwStage::Vertex),
                  pipeline->StageHash(Shader::SwStage::Fragment), arg_address + offset, max_count);

    u32 occlusion_slot = 0;
    const bool occlusion_counted = OcclusionBegin(cmdbuf, &occlusion_slot);
    if (is_indexed) {
        ASSERT(sizeof(VkDrawIndexedIndirectCommand) == stride);

        if (count_address != 0) {
            vkCmdDrawIndexedIndirectCount(cmdbuf, buffer->Handle(), base, count_buffer->Handle(),
                                          count_offset, max_count, stride);
        } else {
            vkCmdDrawIndexedIndirect(cmdbuf, buffer->Handle(), base, max_count, stride);
        }
    } else {
        ASSERT(sizeof(VkDrawIndirectCommand) == stride);

        if (count_address != 0) {
            vkCmdDrawIndirectCount(cmdbuf, buffer->Handle(), base, count_buffer->Handle(),
                                   count_offset, max_count, stride);
        } else {
            vkCmdDrawIndirect(cmdbuf, buffer->Handle(), base, max_count, stride);
        }
    }
    OcclusionEnd(cmdbuf, occlusion_counted, occlusion_slot);

    ResetBindings(false);
    if (early_flush) {
        CountCommand();
    }
    if (!capture_textures.empty()) [[unlikely]] {
        DumpCapturedTextures();
    }
}

void Rasterizer::DispatchDirect() {
    if (OnStageA()) {
        PipeWork(PipeWorkKind::Dispatch, false, 0, 0, 0, 0, 0, 0, 0, 0);
        return;
    }

    scheduler.PopPendingOperations();
    texture_cache.DropUnmapped();
    if (early_flush) {
        FlushEarly();
    }

    const AmdGpu::ComputeProgram& cs_program = CsRegs();
    const ComputePipeline* pipeline = DispatchPipeline();
    if (!pipeline) {
        return;
    }

    const Shader::Info& cs = pipeline->GetStage(Shader::SwStage::Compute);
    if (ExecuteShaderHLE(cs, Regs(), cs_program, *this)) {
        return;
    }

    if (!BindResources(pipeline)) {
        return;
    }

    if (needs_barrier) {
        runtime.FlushBarriers();
    }

    scheduler.EndRendering();
    pipeline->BindResources(set_writes.data(), static_cast<u32>(set_writes.size()), push_data);
    if (pipeline->KnowsScale()) [[unlikely]] {
        PushScale(pipeline);
    }

    const VkCommandBuffer cmdbuf = scheduler.CommandBuffer();
    vkCmdBindPipeline(cmdbuf, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline->Handle());
    instance.Mark(cmdbuf, "dispatch: shader, x, y, z", cs.pgm_hash, cs_program.dim_x,
                  cs_program.dim_y, cs_program.dim_z);
    vkCmdDispatch(cmdbuf, cs_program.dim_x, cs_program.dim_y, cs_program.dim_z);

    ResetBindings(true);
    if (!capture_textures.empty()) [[unlikely]] {
        DumpCapturedTextures();
    }
}

void Rasterizer::DispatchIndirect(VAddr address, u32 offset, u32 size) {
    if (OnStageA()) {
        PipeWork(PipeWorkKind::DispatchIndirect, false, 0, address, offset, size, 0, 0, 0, 0);
        return;
    }

    scheduler.PopPendingOperations();
    texture_cache.DropUnmapped();
    if (early_flush) {
        FlushEarly();
    }

    const AmdGpu::ComputeProgram& cs_program = CsRegs();
    const ComputePipeline* pipeline = DispatchPipeline();
    if (!pipeline) {
        return;
    }

    if (!BindResources(pipeline)) {
        return;
    }

    u64 base = 0;
    const VideoCore::Buffer* buffer = buffer_cache.ObtainBuffer(address + offset, size, &base);
    needs_barrier |= runtime.IsBufferAccessed(buffer, base, size);
    bound_buffers.emplace_back(buffer, base, size, VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT);

    if (needs_barrier) {
        runtime.FlushBarriers();
    }

    scheduler.EndRendering();
    pipeline->BindResources(set_writes.data(), static_cast<u32>(set_writes.size()), push_data);
    if (pipeline->KnowsScale()) [[unlikely]] {
        PushScale(pipeline);
    }

    const VkCommandBuffer cmdbuf = scheduler.CommandBuffer();
    vkCmdBindPipeline(cmdbuf, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline->Handle());
    instance.Mark(cmdbuf, "indirect dispatch: shader, arguments at",
                  pipeline->GetStage(Shader::SwStage::Compute).pgm_hash, address + offset);
    vkCmdDispatchIndirect(cmdbuf, buffer->Handle(), base);

    ResetBindings(true);
    if (!capture_textures.empty()) [[unlikely]] {
        DumpCapturedTextures();
    }
}

u32 Rasterizer::CountCommand() {
    const u64 tick = scheduler.CurrentTick();
    if (tick != commands_tick) {
        commands_tick = tick;
        commands_since_submit = 0;
    }
    return ++commands_since_submit;
}

void Rasterizer::FlushEarly() {
    // A precise readback waits for all the GPU has been given. Between readbacks the GPU only got
    // work when one submitted, and sat idle while the command processor recorded; then the next
    // readback waited for all of that at once. Handing it over as it is recorded lets the GPU
    // work meanwhile, so the wait is shorter. Only at a dispatch, where no pass is open: a
    // submit inside a pass would cut it in two. On NVIDIA only, where the Shadow of the Colossus
    // PC port measured it; it is not known to help elsewhere.
    if (CountCommand() < EarlyFlushCommands) {
        return;
    }
    scheduler.EndRendering();
    scheduler.Flush();
}

u64 Rasterizer::Flush() {
    if (OnStageA()) {
        if (PipeBegin([](Rasterizer* self, const u32*, u32) { self->Flush(); }, 0)) {
            PipeEnd();
        }
        return 0;
    }
    const u64 current_tick = scheduler.CurrentTick();
    SubmitInfo info{};
    scheduler.Flush(info);
    return current_tick;
}

void Rasterizer::Finish() {
    if (OnStageA()) {
        if (PipeBegin([](Rasterizer* self, const u32*, u32) { self->Finish(); }, 0)) {
            PipeEnd();
        }
        return;
    }
    scheduler.Finish();
}

void Rasterizer::OnSubmit() {
    if (OnStageA()) {
        if (PipeBegin([](Rasterizer* self, const u32*, u32) { self->OnSubmit(); }, 0)) {
            PipeEnd();
        }
        return;
    }
    VertexCapture::OnSubmit();
    buffer_cache.TickFrame();
    texture_cache.ProcessDownloadImages();
    texture_cache.RunGarbageCollector();
    runtime.TickFrame();
}

void Rasterizer::OnFence() {
    if (OnStageA()) {
        if (PipeBegin([](Rasterizer* self, const u32*, u32) { self->OnFence(); }, 0)) {
            PipeEnd();
        }
        return;
    }
    texture_cache.ProcessDownloadImages();
}

bool Rasterizer::BindResources(const Pipeline* pipeline) {
    if (IsComputeImageCopy(pipeline) || IsComputeMetaClear(pipeline) ||
        IsComputeImageClear(pipeline) || IsComputeStencilClear(pipeline)) {
        return false;
    }

    set_write_index = 0;
    set_writes.clear();
    buffer_infos.clear();
    image_infos.clear();

    bool uses_dma = false;

    // Bind resource buffers and textures.
    gcn_bindings_t binding{};
    push_data = MakeUserData(Regs());
    const float render_scale = texture_cache.RenderScale();
    scale_push = {};
    scale_push.image_scale = render_scale;
    scale_push.image_unscale = 1.0f / render_scale;
    const Shader::Info* const* stages = nullptr;
    const u32 num_stages = pipeline->GetStages(&stages);
    for (u32 i = 0; i < num_stages; ++i) {
        const Shader::Info* const stage = stages[i];
        if (!stage) {
            continue;
        }
        set_writes.resize(set_writes.size() + stage->buffer_count + stage->image_count +
                              stage->sampler_count,
                          VkWriteDescriptorSet{.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET});
        BindBuffers(*stage, binding, push_data);
        BindTextures(*stage, binding);
        uses_dma |= stage->uses_dma;
    }

    if (uses_dma) {
        buffer_cache.SynchronizeDmaBuffers();
        needs_barrier |= runtime.IsAnythingWritten();
        runtime.MarkAllUsed();
    }

    return true;
}

void Rasterizer::PushScale(const Pipeline* pipeline) {
    scale_push.pixel_unscale = pipeline->IsCompute() ? 1.0f
                                                     : static_cast<float>(target_scale_den) /
                                                           static_cast<float>(target_scale_num);
    pipeline->PushScale(scale_push);
}

void Rasterizer::CaptureDrawVertices(const GraphicsPipeline* pipeline, bool is_indexed,
                                     u32 index_offset) {
    // For a vertex capture: which vertices of its inputs this draw reads. The bytes bound
    // after them are another mesh's.
    const AmdGpu::Regs& regs = Regs();
    u32 vertex_offset;
    u32 instance_offset;
    GetDrawOffsets(regs, pipeline->GetStage(Shader::SwStage::Vertex), pipeline->GetFetchShader(),
                   &vertex_offset, &instance_offset);
    capture_first_vertex = vertex_offset;
    capture_num_vertices = regs.num_indices;
    if (!is_indexed) {
        return;
    }
    const bool is_index16 = regs.index_buffer_type.index_type == AmdGpu::IndexType::Index16;
    const u32 index_size = is_index16 ? sizeof(u16) : sizeof(u32);
    const VAddr base_address = regs.index_base_address.Address<VAddr>();
    const VAddr address = base_address + u64(index_offset) * index_size;
    const u64 wanted = u64(Common::Min(regs.num_indices, regs.max_index_size)) * index_size;
    const u64 size = base_address != 0 ? memory->ClampRangeSize(address, wanted) : 0;
    capture_num_vertices = 0;
    if (size < index_size) {
        return;
    }
    capture_indices.resize(size);
    memory->CopySparseMemory(address, capture_indices.data(), size);
    u32 lowest = UINT32_MAX, highest = 0;
    for (u64 at = 0; at + index_size <= size; at += index_size) {
        u32 index = 0;
        memcpy(&index, capture_indices.data() + at, index_size);
        // The index that restarts a strip names no vertex
        if (index == (is_index16 ? 0xFFFFu : 0xFFFFFFFFu)) {
            continue;
        }
        lowest = Common::Min(lowest, index);
        highest = Common::Max(highest, index);
    }
    if (lowest <= highest) {
        capture_first_vertex = vertex_offset + lowest;
        capture_num_vertices = highest - lowest + 1;
    }
}

static_assert(DynamicState::MaxVertexInputs == MaxVertexBufferCount);

void Rasterizer::BindVertexBuffers(const GraphicsPipeline* pipeline) {
    const AmdGpu::Regs& regs = Regs();
    VertexInputs<VkVertexInputAttributeDescription2EXT> attributes;
    VertexInputs<VkVertexInputBindingDescription2EXT> bindings;
    VertexInputs<VkVertexInputBindingDivisorDescriptionEXT> divisors;
    VertexInputs<AmdGpu::Buffer> guest_buffers;
    pipeline->GetVertexInputs(attributes, bindings, divisors, guest_buffers,
                              regs.vgt_instance_step_rate_0, regs.vgt_instance_step_rate_1);

    if (instance.IsVertexInputDynamicState() &&
        scheduler.GetDynamicState().VertexInputsChanged(bindings.data(), attributes.data(),
                                                        static_cast<u32>(bindings.size()))) {
        // Other than the command buffer has them: most draws follow one of the same layout
        vkCmdSetVertexInputEXT(scheduler.CommandBuffer(), static_cast<u32>(bindings.size()),
                               bindings.data(), static_cast<u32>(attributes.size()),
                               attributes.data());
    }

    if (bindings.empty()) {
        // If there are no bindings, there is nothing further to do.
        return;
    }

    // Where the attributes are in the game's memory, and each stretch of it where the GPU reads it
    const u32 num_buffers = static_cast<u32>(guest_buffers.size());
    u64 addresses[MaxVertexBufferCount];
    u32 sizes[MaxVertexBufferCount];
    for (u32 i = 0; i < num_buffers; ++i) {
        addresses[i] = guest_buffers[i].base_address;
        sizes[i] = guest_buffers[i].GetSize();
    }
    static_assert(MaxVertexBufferCount <= VERTEX_RANGES_MAX);
    vertex_ranges_t ranges;
    vertex_ranges_make(&ranges, addresses, sizes, num_buffers);

    const VideoCore::Buffer* range_buffers[VERTEX_RANGES_MAX];
    u64 range_offsets[VERTEX_RANGES_MAX];
    u32 range_sizes[VERTEX_RANGES_MAX];
    for (u32 i = 0; i < ranges.range_count; ++i) {
        const VAddr begin = ranges.ranges[i].begin;
        const u32 size =
            static_cast<u32>(memory->ClampRangeSize(begin, ranges.ranges[i].end - begin));
        range_sizes[i] = size;
        range_buffers[i] = buffer_cache.ObtainBuffer(begin, size, &range_offsets[i]);
        needs_barrier |= runtime.IsBufferAccessed(range_buffers[i], range_offsets[i], size);
        bound_buffers.emplace_back(range_buffers[i], range_offsets[i], size,
                                   VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT);
    }

    VkBuffer host_buffers[MaxVertexBufferCount];
    VkDeviceSize host_offsets[MaxVertexBufferCount];
    VkDeviceSize host_sizes[MaxVertexBufferCount];
    VkDeviceSize host_strides[MaxVertexBufferCount];
    for (u32 i = 0; i < num_buffers; ++i) {
        const u32 range = ranges.range_of[i];
        host_strides[i] = guest_buffers[i].GetStride();
        if (range == VERTEX_RANGES_NONE) {
            host_buffers[i] = VK_NULL_HANDLE;
            host_offsets[i] = 0;
            host_sizes[i] = 0;
            continue;
        }
        // As far as there is memory of the game's
        const u64 delta = addresses[i] - ranges.ranges[range].begin;
        host_buffers[i] = range_buffers[range]->Handle();
        host_offsets[i] = range_offsets[range] + delta;
        host_sizes[i] =
            delta < range_sizes[range] ? Common::Min<u64>(sizes[i], range_sizes[range] - delta) : 0;
    }

    if (VertexCapture::Active()) [[unlikely]] {
        // Asked for from the core's options: what this draw's vertex inputs hold, in the
        // game's memory and as the GPU is given them (vk_vertex_capture.h)
        VertexInputs<VertexCapture::Binding> captured;
        for (u32 i = 0; i < guest_buffers.size(); ++i) {
            const AmdGpu::Buffer& buffer = guest_buffers[i];
            const bool present = buffer.base_address != 0 && buffer.GetSize() > 0;
            u32 flags = bindings[i].inputRate == VK_VERTEX_INPUT_RATE_INSTANCE
                            ? VertexCapture::BindingPerInstance
                            : 0;
            if (present && buffer_cache.IsRangeGpuWritten(buffer.base_address, buffer.GetSize())) {
                flags |= VertexCapture::BindingGpuWritten;
            }
            if (present && host_buffers[i] == buffer_cache.GetStreamBuffer().Handle()) {
                flags |= VertexCapture::BindingStreamBuffer;
            }
            captured.push_back({attributes[i].location, static_cast<u32>(attributes[i].format),
                                buffer.GetStride(), flags, buffer.base_address, buffer.GetSize()});
        }
        const u32 draw = VertexCapture::Draw(static_cast<u32>(regs.primitive_type),
                                             regs.num_indices, regs.num_instances.NumInstances(),
                                             capture_first_vertex, capture_num_vertices, captured);
        capture_num_vertices = 0;
        Vulkan::StagingBufferPool& staging_pool = runtime.GetStagingPool();
        for (u32 i = 0; i < ranges.range_count; ++i) {
            const VAddr base_address = ranges.ranges[i].begin;
            const u64 size = range_sizes[i];
            if (size == 0 || size > 64_MB ||
                !VertexCapture::Wants(base_address, size,
                                      buffer_cache.IsRangeGpuWritten(base_address, size))) {
                continue;
            }
            // The GPU's copy first: read back from where the draw reads it, once the GPU has
            // got this far
            const Vulkan::StagingBufferRef readback =
                staging_pool.Request(size, VideoCore::MemoryType::HostCached, 16, true);
            const VkBufferCopy copy{range_offsets[i], readback.offset, size};
            runtime.CopyBuffer(range_buffers[i], readback.buffer, &copy, 1);
            VertexCapture::HostPending();
            scheduler.DeferOperation([&staging_pool, readback, draw, address = base_address, size] {
                readback.Invalidate();
                VertexCapture::Host(draw, address, readback.mapped, size);
                staging_pool.FreeDeferred(readback);
            });
            const Vulkan::StagingBufferRef guest =
                staging_pool.Request(size, VideoCore::MemoryType::HostCached);
            memory->CopySparseMemory(base_address, guest.mapped, size);
            VertexCapture::Guest(draw, base_address, guest.mapped, size);
        }
    }

    const VkCommandBuffer cmdbuf = scheduler.CommandBuffer();
    if (!instance.IsVertexInputDynamicState()) {
        // (its strides are the command buffer's too)
        vkCmdBindVertexBuffers2(cmdbuf, 0, num_buffers, host_buffers, host_offsets, host_sizes,
                                host_strides);
    } else if (scheduler.GetDynamicState().VertexBuffersChanged(host_buffers, host_offsets,
                                                                num_buffers)) {
        vkCmdBindVertexBuffers(cmdbuf, 0, num_buffers, host_buffers, host_offsets);
    }
}

void Rasterizer::BindIndexBuffer(u32 index_offset, bool is_indirect) {
    const AmdGpu::Regs& regs = Regs();

    // Figure out index type and size.
    const bool is_index16 = regs.index_buffer_type.index_type == AmdGpu::IndexType::Index16;
    const VkIndexType index_type = is_index16 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32;
    const u32 index_size = is_index16 ? sizeof(u16) : sizeof(u32);
    const VAddr base_address = regs.index_base_address.Address<VAddr>();
    const VAddr index_address = base_address + u64(index_offset) * index_size;

    // Bind index buffer.
    const u32 num_indices =
        is_indirect ? regs.max_index_size : Common::Min(regs.num_indices, regs.max_index_size);
    const u64 requested_size = u64(num_indices) * index_size;
    const u64 mapped_size =
        base_address != 0 ? memory->ClampRangeSize(index_address, requested_size) : 0;
    u32 index_buffer_size = static_cast<u32>(Common::AlignDown(mapped_size, index_size));
    VkBuffer index_buffer{};
    u64 buffer_offset{};
    if (index_buffer_size != 0) {
        u64 offset = 0;
        const VideoCore::Buffer* buffer =
            buffer_cache.ObtainBuffer(index_address, index_buffer_size, &offset);
        needs_barrier |= runtime.IsBufferAccessed(buffer, offset, index_buffer_size);
        bound_buffers.emplace_back(buffer, offset, index_buffer_size, VK_ACCESS_2_INDEX_READ_BIT);
        index_buffer = buffer->Handle();
        buffer_offset = offset;
    } else if (!instance.IsMaintenance6Supported()) {
        const VideoCore::Buffer* null_buffer = buffer_cache.GetNullIndexBuffer();
        index_buffer_size = static_cast<u32>(null_buffer->SizeBytes());
        needs_barrier |= runtime.IsBufferAccessed(null_buffer, 0, index_buffer_size);
        bound_buffers.emplace_back(null_buffer, 0, index_buffer_size, VK_ACCESS_2_INDEX_READ_BIT);
        index_buffer = null_buffer->Handle();
    }

    bound_index_buffer = index_buffer;
    bound_index_offset = buffer_offset;
    bound_index_bytes = mapped_size != 0 ? index_buffer_size : 0;

    if (!scheduler.GetDynamicState().IndexBufferChanged(index_buffer, buffer_offset,
                                                        index_buffer_size, index_type)) {
        return;
    }
    const VkCommandBuffer cmdbuf = scheduler.CommandBuffer();
    if (instance.IsMaintenance5Supported()) {
        vkCmdBindIndexBuffer2KHR(cmdbuf, index_buffer, buffer_offset, index_buffer_size,
                                 index_type);
    } else {
        vkCmdBindIndexBuffer(cmdbuf, index_buffer, buffer_offset, index_type);
    }
}

void Rasterizer::DumpCapturedTextures() {
    // Each image once in a frame, as it is when a shader first reads it
    static constexpr u32 MaxSeen = 512;
    static u32 seen[MaxSeen];
    static u32 num_seen;
    static unsigned long frame;
    const unsigned long now = frame_notes_frame();
    if (now != frame) {
        frame = now;
        num_seen = 0;
    }
    for (const u32 index : capture_textures) {
        if (now == 0 || num_seen == MaxSeen) {
            continue;
        }
        bool was_seen = false;
        for (u32 i = 0; i < num_seen; ++i) {
            was_seen |= seen[i] == index;
        }
        if (was_seen) {
            continue;
        }
        const VideoCore::ImageId image_id{index};
        if (texture_cache.DumpImagePixels(image_id, num_seen)) {
            // Only images read back count against the room: a busy frame reads more than it
            // has of textures loaded from the game's files, which have nothing to show
            seen[num_seen] = index;
            const VideoCore::Image& image = texture_cache.GetImage(image_id);
            instance.Note("pixels written: image at, number in the file's name, format, "
                          "w|h<<16",
                          image.info.guest_address, num_seen, u64(image.info.pixel_format),
                          u64(image.HostSize().width) | u64(image.HostSize().height) << 16);
            ++num_seen;
        }
    }
    capture_textures.clear();
}

void Rasterizer::ResetBindings(bool is_compute) {
    for (const VideoCore::ImageId& image_id : bound_images) {
        texture_cache.GetImage(image_id).binding = {};
    }
    const VkPipelineStageFlags2 dst_stage =
        is_compute ? VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT : VK_PIPELINE_STAGE_2_ALL_GRAPHICS_BIT;
    for (const BoundBuffer& bound : bound_buffers) {
        runtime.AccessBuffer(bound.buffer, bound.offset, bound.size, dst_stage, bound.src_access);
    }
    bound_images.clear();
    bound_buffers.clear();
    needs_barrier = false;
}

bool Rasterizer::IsComputeMetaClear(const Pipeline* pipeline) {
    if (!pipeline->IsCompute()) {
        return false;
    }

    // Most of the time when a metadata is updated with a shader it gets cleared. It means
    // we can skip the whole dispatch and update the tracked state instead. Also, it is not
    // intended to be consumed and in such rare cases (e.g. HTile introspection, CRAA) we
    // will need its full emulation anyways.
    const Shader::Info& info = pipeline->GetStage(Shader::SwStage::Compute);

    // Assume if a shader reads metadata, it is a copy shader.
    for (const Shader::BufferResource& desc : info.Buffers()) {
        const VAddr address = desc.GetSharp(info).base_address;
        if (!desc.IsSpecial() && !desc.is_written && texture_cache.IsMeta(address)) {
            return false;
        }
    }

    // Metadata surfaces are tiled and thus need address calculation to be written properly.
    // If a shader wants to encode HTILE, for example, from a depth image it will have to compute
    // proper tile address from dispatch invocation id. This address calculation contains an xor
    // operation so use it as a heuristic for metadata writes that are probably not clears.
    if (!info.has_bitwise_xor) {
        // Assume if a shader writes metadata without address calculation, it is a clear shader.
        for (const Shader::BufferResource& desc : info.Buffers()) {
            const VAddr address = desc.GetSharp(info).base_address;
            if (!desc.IsSpecial() && desc.is_written && texture_cache.ClearMeta(address)) {
                // Assume all slices were updates
                LOG_TRACE(Render_Vulkan, "Metadata update skipped");
                return true;
            }
        }
    }
    return false;
}

bool Rasterizer::IsComputeImageCopy(const Pipeline* pipeline) {
    if (!pipeline->IsCompute()) {
        return false;
    }

    // Ensure shader only has 2 bound buffers
    const AmdGpu::ComputeProgram& cs_pgm = CsRegs();
    const Shader::Info& info = pipeline->GetStage(Shader::SwStage::Compute);
    if (cs_pgm.num_thread_x.full != 64 || info.buffer_count < 2 || info.buffer_count > 3 ||
        info.image_count != 0) {
        return false;
    }

    // Those 2 buffers must both be formatted. One must be source and another destination.
    const Shader::BufferResource& desc0 = info.Buffers()[0];
    const Shader::BufferResource& desc1 = info.Buffers()[1];
    if (!desc0.is_formatted || !desc1.is_formatted || desc0.is_written == desc1.is_written) {
        return false;
    }
    if (info.buffer_count == 3 && info.buffers[2].buffer_kind != GCN_BUFFER_USER_DATA) {
        return false;
    }

    // Buffers must have the same size and each thread of the dispatch must copy 1 dword of data
    const AmdGpu::Buffer buf0 = desc0.GetSharp(info);
    const AmdGpu::Buffer buf1 = desc1.GetSharp(info);
    if (buf0.GetSize() != buf1.GetSize() || cs_pgm.dim_x != (buf0.GetSize() / 256)) {
        return false;
    }

    // Find images the buffer alias
    const VideoCore::ImageId image0_id =
        texture_cache.FindImageFromRange(buf0.base_address, buf0.GetSize());
    if (!image0_id) {
        return false;
    }
    const VideoCore::ImageId image1_id =
        texture_cache.FindImageFromRange(buf1.base_address, buf1.GetSize(), false);
    if (!image1_id) {
        return false;
    }

    // Image copy must be valid
    VideoCore::Image& image0 = texture_cache.GetImage(image0_id);
    VideoCore::Image& image1 = texture_cache.GetImage(image1_id);
    if (image0.info.guest_size != image1.info.guest_size ||
        image0.info.pitch != image1.info.pitch || image0.info.guest_size != buf0.GetSize() ||
        image0.info.num_bits != image1.info.num_bits) {
        return false;
    }

    // Perform image copy
    VideoCore::Image& src_image = desc0.is_written ? image1 : image0;
    VideoCore::Image& dst_image = desc0.is_written ? image0 : image1;
    runtime.CopyColorAndDepth(&src_image, &dst_image);
    return true;
}

bool Rasterizer::IsComputeStencilClear(const Pipeline* pipeline) {
    if (!pipeline->IsCompute()) {
        return false;
    }

    // The fill: the word and how many of them, and the buffer they are stored into
    // (stencil_fill.h)
    const AmdGpu::ComputeProgram& cs_pgm = CsRegs();
    const Shader::Info& info = pipeline->GetStage(Shader::SwStage::Compute);
    if (info.image_count != 0 || info.has_bitwise_xor) {
        return false;
    }
    // Two buffers of the game's: the one read, then the one written. The shader's own
    // (the copy of its user data, which a count read from a register brings in) are not
    // the game's and do not count
    const Shader::BufferResource* descs[2]{};
    u32 num_descs = 0;
    for (const Shader::BufferResource& desc : info.Buffers()) {
        if (desc.IsSpecial()) {
            continue;
        }
        if (num_descs == 2) {
            return false;
        }
        descs[num_descs++] = &desc;
    }
    if (num_descs != 2 || descs[0]->is_written || !descs[1]->is_written) {
        return false;
    }
    const AmdGpu::Buffer buf0 = descs[0]->GetSharp(info);
    const AmdGpu::Buffer buf1 = descs[1]->GetSharp(info);
    if (buf0.GetSize() != 16 || buf1.base_address == 0) {
        return false;
    }

    // The memory is the stencil plane of a depth image
    VideoCore::ImageId plane_id{};
    texture_cache.ForEachImageWithAddress(
        buf1.base_address, [&](VideoCore::ImageId image_id, VideoCore::Image& image) {
            if (image.depth_id) {
                plane_id = image_id;
            }
        });
    if (!plane_id) {
        return false;
    }
    VideoCore::Image& plane = texture_cache.GetImage(plane_id);
    const VideoCore::ImageId depth_id = texture_cache.GetAssociatedDepth(plane);
    if (!depth_id) {
        return false;
    }
    VideoCore::Image& depth = texture_cache.GetImage(depth_id);
    if (!depth.backing || (depth.aspect_mask & VK_IMAGE_ASPECT_STENCIL_BIT) == 0 ||
        depth.info.stencil_addr != buf1.base_address) {
        return false;
    }

    u32 words[2]{};
    memory->CopySparseMemory(buf0.base_address, reinterpret_cast<u8*>(words), sizeof(words));
    // A count of threads left at nothing in an axis the shader does not use is one
    const u64 threads = u64(cs_pgm.dim_x) * Common::Max<u32>(cs_pgm.dim_y, 1) *
                        Common::Max<u32>(cs_pgm.dim_z, 1) *
                        Common::Max<u32>(cs_pgm.num_thread_x.full, 1) *
                        Common::Max<u32>(cs_pgm.num_thread_y.full, 1) *
                        Common::Max<u32>(cs_pgm.num_thread_z.full, 1);
    const int byte = stencil_fill_byte(words[0], words[1], threads, buf1.GetSize(),
                                       depth.info.stencil_size);
    if (byte < 0) {
        return false;
    }

    VideoCore::SubresourceRange range{};
    range.extent = depth.info.resources;
    runtime.ClearStencil(&depth, range, static_cast<u32>(byte));
    return true;
}

bool Rasterizer::IsComputeImageClear(const Pipeline* pipeline) {
    if (!pipeline->IsCompute()) {
        return false;
    }

    // Ensure shader only has 2 bound buffers
    const AmdGpu::ComputeProgram& cs_pgm = CsRegs();
    const Shader::Info& info = pipeline->GetStage(Shader::SwStage::Compute);
    if (cs_pgm.num_thread_x.full != 64 || info.buffer_count < 2 || info.buffer_count > 3 ||
        info.image_count != 0) {
        return false;
    }

    // From those 2 buffers, first must hold the clear vector and second the image being cleared
    const Shader::BufferResource& desc0 = info.Buffers()[0];
    const Shader::BufferResource& desc1 = info.Buffers()[1];
    if (desc0.is_formatted || !desc1.is_formatted || desc0.is_written || !desc1.is_written) {
        return false;
    }
    if (info.buffer_count == 3 && info.buffers[2].buffer_kind != GCN_BUFFER_USER_DATA) {
        return false;
    }

    // First buffer must have size of vec4 and second the size of a single layer
    const AmdGpu::Buffer buf0 = desc0.GetSharp(info);
    const AmdGpu::Buffer buf1 = desc1.GetSharp(info);
    const u32 buf1_bpp = AmdGpu::NumBitsPerBlock(buf1.GetDataFmt());
    if (buf0.GetSize() != 16 || (cs_pgm.dim_x * 128ULL * (buf1_bpp / 8)) != buf1.GetSize()) {
        return false;
    }

    // Find image the buffer alias
    const VideoCore::ImageId image1_id =
        texture_cache.FindImageFromRange(buf1.base_address, buf1.GetSize(), false);
    if (!image1_id) {
        return false;
    }

    // Image clear must be valid
    VideoCore::Image& image1 = texture_cache.GetImage(image1_id);
    if (image1.info.guest_size != buf1.GetSize() || image1.info.num_bits != buf1_bpp ||
        image1.info.props.is_depth) {
        return false;
    }

    // Perform image clear
    if (buffer_cache.IsRegionGpuModified(buf0.base_address, buf0.GetSize())) {
        // Only the GPU knows what to
        return false;
    }
    float values[4];
    memory->CopySparseMemory(buf0.base_address, reinterpret_cast<u8*>(values), sizeof(values));
    VkClearValue clear;
    clear.color.float32[0] = values[0];
    clear.color.float32[1] = values[1];
    clear.color.float32[2] = values[2];
    clear.color.float32[3] = values[3];
    const view_shape_range_t range = {
        .base =
            {
                .level = 0,
                .layer = 0,
            },
        .extent = image1.info.resources,
    };
    runtime.ClearImage(&image1, range, clear);
    return true;
}

void Rasterizer::NoteBufferWords(const Shader::Info& stage, u32 index, VAddr address, u64 size,
                                 const u8* words, bool from_pipe) {
    // A frame's notes: what a shader's small buffers hold as it is given them, the first
    // NoteWords words; one already noted in the frame with the same words is only named
    static constexpr u32 NoteWords = 96;
    static constexpr u32 MaxSeen = 256;
    struct Seen {
        VAddr address;
        u64 sum;
    };
    static Seen seen[MaxSeen];
    static u32 num_seen;
    static unsigned long frame;
    const unsigned long now = frame_notes_frame();
    if (now == 0) {
        return;
    }
    if (now != frame) {
        frame = now;
        num_seen = 0;
    }
    const u32 num_words =
        static_cast<u32>(size / 4 < NoteWords ? size / 4 : static_cast<u64>(NoteWords));
    u32 w[NoteWords]{};
    memcpy(w, words, num_words * sizeof(u32));
    u64 sum = size;
    for (u32 i = 0; i < num_words; ++i) {
        sum = (sum ^ w[i]) * 0x100000001b3ull;
    }
    bool known = false;
    for (u32 i = 0; i < num_seen; ++i) {
        known |= seen[i].address == address && seen[i].sum == sum;
    }
    instance.Note("buffer: stage|shader<<32, index|from the pipe's copy<<32|words noted<<40, "
                  "address, size|same words as noted before<<32",
                  static_cast<u64>(stage.sw_stage) | (stage.pgm_hash & 0xffffffffu) << 32,
                  u64(index) | u64(from_pipe) << 32 | u64(known ? 0 : num_words) << 40, address,
                  size | u64(known) << 32);
    if (known) {
        return;
    }
    seen[num_seen % MaxSeen] = Seen{address, sum};
    num_seen = num_seen < MaxSeen ? num_seen + 1 : MaxSeen;
    for (u32 i = 0; i < num_words; i += 8) {
        instance.Note("buffer words: eight, the first in the low half of the first",
                      u64(w[i]) | u64(w[i + 1]) << 32, u64(w[i + 2]) | u64(w[i + 3]) << 32,
                      u64(w[i + 4]) | u64(w[i + 5]) << 32, u64(w[i + 6]) | u64(w[i + 7]) << 32);
    }
}

void Rasterizer::BindBuffers(const Shader::Info& stage, gcn_bindings_t& binding,
                             Shader::PushData& push_data) {
    const u64 alignment = instance.StorageMinAlignment();
    // Where the draw pipe's first thread put the stage's small read-only buffers, if it did
    const u32* const const_offsets = stage.ConstOffsets();
    u32 buffer_index = 0;
    for (const Shader::BufferResource& desc : stage.Buffers()) {
        const u32 const_offset = const_offsets ? const_offsets[buffer_index] : ~0u;
        ++buffer_index;
        const VkAccessFlags2 src_access =
            VK_ACCESS_2_SHADER_READ_BIT |
            (desc.is_written ? VK_ACCESS_2_SHADER_WRITE_BIT : VK_ACCESS_2_NONE);
        if (desc.IsSpecial()) {
            if (desc.buffer_kind == GCN_BUFFER_GLOBAL_SHARE) {
                const VideoCore::Buffer* gds_buf = buffer_cache.GetGdsBuffer();
                buffer_infos.emplace_back(gds_buf->Handle(), 0, gds_buf->SizeBytes());
                needs_barrier |=
                    runtime.IsBufferAccessed(gds_buf, 0, gds_buf->SizeBytes(), desc.is_written);
                bound_buffers.emplace_back(gds_buf, 0, gds_buf->SizeBytes(), src_access);
            } else if (desc.buffer_kind == GCN_BUFFER_USER_DATA) {
                VideoCore::StreamBuffer& vk_buffer = buffer_cache.GetStreamBuffer();
                const u32 ubo_size = static_cast<u32>(stage.FlatSize() * sizeof(u32));
                const u64 offset = vk_buffer.Copy(stage.FlatBuf(), ubo_size, alignment);
                buffer_infos.emplace_back(vk_buffer.Handle(), offset, ubo_size);
            } else if (desc.buffer_kind == GCN_BUFFER_CLIP_PLANES) {
                // Permutations compiled without enabled planes never read the buffer, so the
                // declared binding is satisfied with a null descriptor instead of a copy.
                if (Regs().clipper_control.user_clip_plane_enable == 0) {
                    buffer_infos.emplace_back(VK_NULL_HANDLE, 0, VK_WHOLE_SIZE);
                } else {
                    // The planes straight from the registers into the stream buffer: x, y, z
                    // and w of each, the bits of the floats the shader reads
                    static_assert(sizeof(AmdGpu::ClipUserData) == 4 * sizeof(u32));
                    VideoCore::StreamBuffer& vk_buffer = buffer_cache.GetStreamBuffer();
                    const u32 ubo_size =
                        static_cast<u32>(sizeof(AmdGpu::ClipUserData) * AmdGpu::NUM_CLIP_PLANES);
                    const u64 offset = vk_buffer.Copy(Regs().clip_user_data, ubo_size, alignment);
                    buffer_infos.emplace_back(vk_buffer.Handle(), offset, ubo_size);
                }
            } else if (desc.buffer_kind == GCN_BUFFER_PAGE_TABLE) {
                const VideoCore::Buffer* bda_buffer = buffer_cache.GetBdaPageTableBuffer();
                buffer_infos.emplace_back(bda_buffer->Handle(), 0, bda_buffer->SizeBytes());
            } else if (desc.buffer_kind == GCN_BUFFER_FAULTS) {
                const VideoCore::Buffer* fault_buffer = buffer_cache.GetFaultBuffer();
                buffer_infos.emplace_back(fault_buffer->Handle(), 0, fault_buffer->SizeBytes());
            } else if (desc.buffer_kind == GCN_BUFFER_SHARED_MEMORY) {
                const AmdGpu::ComputeProgram& cs_program = CsRegs();
                const u64 lds_size = Common::AlignUp(
                    u64(cs_program.SharedMemSize()) * cs_program.NumWorkgroups(), u64{4});
                if (lds_size == 0) {
                    buffer_infos.emplace_back(VK_NULL_HANDLE, 0, VK_WHOLE_SIZE);
                } else if (lds_size > 64_KB) {
                    // Filled by the GPU, in memory of its own: a dispatch over a whole picture has
                    // hundreds of megabytes of it, more than the CPU has a buffer to write
                    const Vulkan::StagingBufferRef lds = runtime.GetStagingPool().Request(
                        lds_size, VideoCore::MemoryType::DeviceLocal,
                        Common::Max<u64>(alignment, 256));
                    runtime.FillBuffer(lds.buffer, lds.offset, lds_size, 0);
                    needs_barrier = true;
                    buffer_infos.emplace_back(lds.buffer->Handle(), lds.offset, lds_size);
                    bound_buffers.emplace_back(lds.buffer, lds.offset, static_cast<u32>(lds_size),
                                               src_access);
                } else {
                    VideoCore::StreamBuffer& lds_buffer = buffer_cache.GetStreamBuffer();
                    u64 offset = 0;
                    u8* const data = lds_buffer.Map(lds_size, &offset, alignment);
                    memset(data, 0, lds_size);
                    lds_buffer.Commit();
                    buffer_infos.emplace_back(lds_buffer.Handle(), offset, lds_size);
                }
            } else {
                UNREACHABLE_MSG("Unexpected buffer type %u", u32(desc.buffer_kind));
            }
        } else {
            const AmdGpu::Buffer vsharp = desc.GetSharp(stage);
            if (vsharp.base_address == 0 ||
                memory->ClampRangeSize(vsharp.base_address, vsharp.GetSize()) == 0) {
                buffer_infos.emplace_back(VK_NULL_HANDLE, 0, VK_WHOLE_SIZE);
            } else if (const_offset != ~0u) {
                // Copied as the draw was picked, as the buffer cache would copy it now
                const u64 size = memory->ClampRangeSize(vsharp.base_address, vsharp.GetSize());
                push_data.AddOffset(binding.buffer, 0);
                buffer_infos.emplace_back(pipe_consts_buffer->Handle(), const_offset, size);
                if (vk_device_fault_sinking()) {
                    NoteBufferWords(stage, buffer_index - 1, vsharp.base_address, size,
                                    pipe_consts_buffer->mapped_data + const_offset, true);
                }
            } else {
                const u64 size = memory->ClampRangeSize(vsharp.base_address, vsharp.GetSize());
                if (size != vsharp.GetSize()) {
                    // Said a few times, not at every bind: a game that binds "all of memory"
                    // does it thousands of times a frame, and each line is written at once
                    static retro_atomic_int_t said{0};
                    if (retro_atomic_load_relaxed_int(&said) < 16 &&
                        retro_atomic_fetch_add_int(&said, 1) < 16) {
                        LOG_ERROR(Render,
                                  "Clamped size from %u to %" PRIu64 " for stage 0x%" PRIx64,
                                  vsharp.GetSize(), size, stage.pgm_hash);
                    }
                }
                VideoCore::ObtainBufferFlags flags = {};
                if (desc.is_written) {
                    flags |= VideoCore::ObtainBufferFlags::IsWritten;
                }
                if (desc.is_formatted) {
                    flags |= VideoCore::ObtainBufferFlags::IsTexelBuffer;
                }
                u64 offset = 0;
                const VideoCore::Buffer* buffer =
                    buffer_cache.ObtainBuffer(vsharp.base_address, size, &offset, flags);
                if (vk_device_fault_sinking() && !desc.is_written && size <= 16_KB) {
                    // What the game's memory holds now; the GPU's copy is this unless the
                    // GPU wrote the buffer itself
                    u8 now[96 * sizeof(u32)]{};
                    memory->CopySparseMemory(vsharp.base_address, now,
                                             size < sizeof(now) ? size : sizeof(now));
                    NoteBufferWords(stage, buffer_index - 1, vsharp.base_address, size, now, false);
                }
                const u64 offset_aligned = Common::AlignDown(offset, alignment);
                const u64 adjust = offset - offset_aligned;
                if (adjust % 4 != 0) {
                    LOG_WARNING(Render_Vulkan,
                                "Buffer binding in shader 0x%" PRIx64 " isn't dword aligned",
                                stage.pgm_hash);
                }
                push_data.AddOffset(binding.buffer, adjust);
                buffer_infos.emplace_back(buffer->Handle(), offset_aligned, size + adjust);
                bound_buffers.emplace_back(buffer, offset, size, src_access);
                if (desc.is_written) {
                    // Raw storage-buffer writes can also make an aliased cached image stale.
                    texture_cache.InvalidateMemoryFromGPU(vsharp.base_address, size);
                }
                needs_barrier |= runtime.IsBufferAccessed(buffer, offset, size, desc.is_written);
            }
        }

        VkWriteDescriptorSet& set_write = set_writes[set_write_index++];
        set_write.dstSet = VK_NULL_HANDLE;
        set_write.dstBinding = binding.unified++;
        set_write.dstArrayElement = 0;
        set_write.descriptorCount = 1;
        set_write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        set_write.pBufferInfo = &buffer_infos.back();
        ++binding.buffer;
    }
}

bool Rasterizer::BindTexturesFromMemo(TextureSetMemo& m, const Shader::Info& stage,
                                      const AmdGpu::Image* sharps, u32 num_resources,
                                      u32& num_images, Common::SmallVector<u32, 8>& array_sizes) {
    if (!m.valid || m.stage != &stage || m.pgm_hash != stage.pgm_hash ||
        m.num_resources != num_resources ||
        m.generation != texture_cache.ImageGeneration() ||
        memcmp(m.sharps, sharps, num_resources * sizeof(AmdGpu::Image)) != 0) {
        return false;
    }
    // Each image still the one its T# found, before anything is done
    for (u32 i = 0; i < m.num_images; ++i) {
        const TextureSetMemo::Binding& b = m.bindings[i];
        if (!b.image_id) {
            continue;
        }
        const VideoCore::ImageId depth_id =
            texture_cache.GetAssociatedDepth(texture_cache.GetImage(b.found_id));
        if ((depth_id ? depth_id : b.found_id) != b.image_id) {
            return false;
        }
        const VideoCore::Image& image = texture_cache.GetImage(b.image_id);
        if (image.binding.needs_rebind || static_cast<const void*>(image.backing) != b.backing ||
            (image.backing->num_samples > 1) != (image.info.num_samples > 1)) {
            return false;
        }
    }

    // The first pass: found, and bound
    const u64 tick = scheduler.CurrentTick();
    for (u32 i = 0; i < m.num_images; ++i) {
        const TextureSetMemo::Binding& b = m.bindings[i];
        image_bindings[i].image_id = b.image_id;
        image_bindings[i].desc.type = VideoCore::TextureCache::BindingType::Texture;
        if (!b.image_id) {
            continue;
        }
        // (a stencil read through its depth image is kept as recently used too)
        texture_cache.GetImage(b.found_id).tick_accessed_last = tick;
        texture_cache.GetImage(b.image_id).binding.is_bound = 1u;
    }

    // The second pass: as BindTextures' (no storage images here)
    bool still_holds = true;
    for (u32 i = 0; i < m.num_images; ++i) {
        const TextureSetMemo::Binding& b = m.bindings[i];
        if (!b.image_id) {
            image_infos.emplace_back(VK_NULL_HANDLE, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_GENERAL);
            continue;
        }
        bound_images.emplace_back(b.image_id);
        VideoCore::Image& image = texture_cache.GetImage(b.image_id);
        // What the CPU wrote is uploaded; should that change the image's memory, its view is
        // found as BindTextures finds it
        texture_cache.UpdateImage(b.image_id);
        VkImageView view = b.view;
        if (static_cast<const void*>(image.backing) != b.backing) {
            view = texture_cache
                       .FindTexture(b.image_id, b.view_info,
                                    VideoCore::TextureCache::BindingType::Texture)
                       .Handle();
            still_holds = false;
        }
        const bool was_general = image.binding.force_general;
        const bool was_target = image.binding.is_target;
        if ((was_general || was_target) && !image.info.props.is_depth) {
            if (instance.IsAttachmentFeedbackLoopLayoutSupported() && image.binding.is_target) {
                needs_barrier |= runtime.Transit(
                    &image, VK_IMAGE_LAYOUT_ATTACHMENT_FEEDBACK_LOOP_OPTIMAL_EXT,
                    VK_PIPELINE_STAGE_2_ALL_GRAPHICS_BIT, VK_ACCESS_2_SHADER_READ_BIT);
            } else {
                needs_barrier |= runtime.Transit(
                    &image, VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                    VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT, &b.view_info.range);
            }
        } else {
            const VkImageLayout new_layout = image.info.props.is_depth
                                                 ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL
                                                 : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            needs_barrier |=
                runtime.Transit(&image, new_layout, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                                VK_ACCESS_2_SHADER_READ_BIT, &b.view_info.range);
        }
        image.usage.texture |= 1u;
        image_infos.emplace_back(VK_NULL_HANDLE, view,
                                 static_cast<VkImageLayout>(image.backing->states.whole.layout));
    }
    m.valid = still_holds;

    num_images = m.num_images;
    for (u32 a = 0; a < m.num_arrays; ++a) {
        array_sizes.push_back(m.array_sizes[a]);
    }
    return true;
}

void Rasterizer::BindTextures(const Shader::Info& stage, gcn_bindings_t& binding) {
    const u32 first_image_idx = image_infos.size();
    // To emulate storing to explicit mip levels, build a descriptor array with each mip level.
    Common::SmallVector<u32, 8> image_descriptor_array_sizes;

    u32 num_images{};

    // The stage's T#s, read once; with them the textures of the last draw of this stage may
    // be taken as they were (texture_set_memo)
    const u32 num_resources = stage.image_count;
    TextureSetMemo* const memo =
        num_resources <= TextureSetMemo::MaxResources && !vk_device_fault_sinking()
            ? &texture_set_memo[TextureSetSlot(&stage)]
            : nullptr;
    AmdGpu::Image sharps[TextureSetMemo::MaxResources];
    bool memo_hit = false;
    if (memo) {
        for (u32 r = 0; r < num_resources; ++r) {
            sharps[r] = stage.Images()[r].GetSharp(stage);
            if (sharps[r].lod_hw_cnt_en) {
                // Counted for the game's texture streaming (IT_GET_LOD_STATS)
                lod_stats_mark(static_cast<unsigned>(sharps[r].counter_bank_id));
            }
        }
        memo_hit = BindTexturesFromMemo(*memo, stage, sharps, num_resources, num_images,
                                        image_descriptor_array_sizes);
    }
    // What this draw found, for the memo: kept unless a T# was rejected, an image is written
    // (storage) or one was found again
    bool memo_store = memo != nullptr && !memo_hit;
    VideoCore::ImageId found_ids[Shader::NUM_IMAGES];
    VkImageView views[Shader::NUM_IMAGES];
    const void* backings[Shader::NUM_IMAGES];

    if (!memo_hit) {
        texture_cache.BeginTextureDescs();
    }
    u32 resource_index = 0;
    for (const Shader::ImageResource& image_desc : stage.Images()) {
        if (memo_hit) {
            break;
        }
        const AmdGpu::Image tsharp = memo ? sharps[resource_index] : image_desc.GetSharp(stage);
        ++resource_index;
        if (!memo && tsharp.lod_hw_cnt_en) {
            // Counted for the game's texture streaming (IT_GET_LOD_STATS)
            lod_stats_mark(static_cast<unsigned>(tsharp.counter_bank_id));
        }
        memo_store &= !image_desc.is_written;
        // What the shader has there, with no image too: the pipeline was made for it
        const auto image_type = image_desc.is_written
                                    ? VideoCore::TextureCache::BindingType::Storage
                                    : VideoCore::TextureCache::BindingType::Texture;
        const AmdGpu::DataFormat data_fmt = tsharp.GetDataFmt();
        const AmdGpu::NumberFormat num_fmt = tsharp.GetNumberFmt();
        if (tsharp.Address() == 0 || data_fmt == AmdGpu::DataFormat::FormatInvalid) {
            image_bindings[num_images].desc.type = image_type;
            image_bindings[num_images++].image_id = {};
            image_descriptor_array_sizes.push_back(1);
            continue;
        }

        if (!memory->IsValidGpuMapping(tsharp.Address(), 0) ||
            !enum_name_exists(&enum_names_AmdGpu_DataFormat, static_cast<s64>(data_fmt)) ||
            !enum_name_exists(&enum_names_AmdGpu_NumberFormat, static_cast<s64>(num_fmt))) {
            LOG_WARNING(Render_Vulkan,
                        "Rejecting invalid T# address=0x%" PRIxPTR ", pitch=%llu, width=%llu, "
                        "data_format=%u, num_format=%u",
                        tsharp.Address(), static_cast<unsigned long long>(tsharp.pitch),
                        static_cast<unsigned long long>(tsharp.width), static_cast<u32>(data_fmt),
                        static_cast<u32>(num_fmt));
            memo_store = false;
            image_bindings[num_images].desc.type = image_type;
            image_bindings[num_images++].image_id = {};
            image_descriptor_array_sizes.push_back(1);
            continue;
        }

        const u32 level_binding = image_desc.level_binding;
        const u32 num_bindings = image_desc.NumBindings(stage);

        for (u32 i = 0; i < num_bindings; i++) {
            VideoCore::ImageId& image_id = image_bindings[num_images].image_id;
            VideoCore::TextureCache::TextureDesc& desc = image_bindings[num_images].desc;
            ++num_images;
            texture_cache.MakeTextureDesc(desc, tsharp, image_desc);

            if (level_binding == GCN_LEVEL_CONSTANT) {
                ASSERT(num_bindings == 1);
                desc.view_info.range.base.level += image_desc.constant_level;
                desc.view_info.range.extent.levels = 1;
            } else if (level_binding == GCN_LEVELS_ARRAY) {
                desc.view_info.range.base.level += i;
                desc.view_info.range.extent.levels = 1;
            }

            image_id = texture_cache.FindImage(desc);
            const VideoCore::ImageId found_id = image_id;
            found_ids[num_images - 1] = found_id;
            VideoCore::Image* image = &texture_cache.GetImage(image_id);
            if (VideoCore::ImageId depth_image_id = texture_cache.GetAssociatedDepth(*image)) {
                // If this image has an associated depth image, it's a stencil attachment.
                // Redirect the access to the actual depth-stencil buffer.
                image_id = depth_image_id;
                image = &texture_cache.GetImage(image_id);
            }
            if (image->binding.is_bound) {
                // The image is already bound. In case if it is about to be used as storage we
                // need to force general layout on it.
                image->binding.force_general |= image_desc.is_written;
            }
            image->binding.is_bound = 1u;
            if (vk_device_fault_sinking() &&
                capture_textures.size() < capture_textures.capacity()) {
                capture_textures.push_back(image_id.index);
            }
            instance.Note("texture: asked at, format|samples<<16|type<<20|storage<<24|levels<<28|"
                          "w<<32|h<<48, bound image at, format|samples<<16|backing samples<<20|is "
                          "the depth buffer of its stencil<<24|flags<<32",
                          desc.info->guest_address,
                          u64(desc.info->pixel_format) | u64(desc.info->num_samples) << 16 |
                              u64(desc.view_info.view_type) << 20 |
                              u64(image_desc.is_written) << 24 |
                              u64(desc.info->resources.levels) << 28 |
                              u64(desc.info->size.width) << 32 | u64(desc.info->size.height) << 48,
                          image->info.guest_address,
                          u64(image->info.pixel_format) | u64(image->info.num_samples) << 16 |
                              u64(image->backing ? image->backing->num_samples : 0) << 20 |
                              u64(image_id != found_id) << 24 | u64(image->flags) << 32);
            instance.Note(
                "texture 2: stage|shader<<32, image number|number found<<32, w|h<<16|levels<<32|"
                "layers<<40, size in the game's memory|asked size<<32",
                static_cast<u64>(stage.sw_stage) | (stage.pgm_hash & 0xffffffffu) << 32,
                u64(image_id.index) | u64(found_id.index) << 32,
                u64(image->info.size.width) | u64(image->info.size.height) << 16 |
                    u64(image->info.resources.levels) << 32 |
                    u64(image->info.resources.layers) << 40,
                u64(image->info.guest_size) | u64(desc.info->guest_size) << 32);
        }

        image_descriptor_array_sizes.push_back(num_bindings);
    }

    // Second pass to re-bind images that were updated after binding
    for (u32 i = 0; i < (memo_hit ? 0u : num_images); ++i) {
        VideoCore::ImageId& image_id = image_bindings[i].image_id;
        VideoCore::TextureCache::TextureDesc& desc = image_bindings[i].desc;
        const bool is_storage = desc.type == VideoCore::TextureCache::BindingType::Storage;
        if (!image_id) {
            image_infos.emplace_back(VK_NULL_HANDLE, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_GENERAL);
        } else {
            if (VideoCore::Image& old_image = texture_cache.GetImage(image_id);
                old_image.binding.needs_rebind) {
                // (it keeps the mark: a target or another texture of this draw can have it too)
                image_id = texture_cache.FindImage(desc);
                VideoCore::Image& new_image = texture_cache.GetImage(image_id);
                if (new_image.binding.is_bound) {
                    new_image.binding.force_general |=
                        desc.type == VideoCore::TextureCache::BindingType::Storage;
                }
                new_image.binding.is_bound = 1u;
                memo_store = false;
            }

            bound_images.emplace_back(image_id);

            VideoCore::Image& image = texture_cache.GetImage(image_id);
            VideoCore::ImageView& image_view =
                texture_cache.FindTexture(image_id, desc.view_info, desc.type);
            // As the image was bound before this one changes it
            const bool was_general = image.binding.force_general;
            const bool was_target = image.binding.is_target;

            // The image is either bound as storage in a separate descriptor or bound as render
            // target in feedback loop. Depth images are excluded because they can't be bound as
            // storage and feedback loop doesn't make sense for them
            if ((was_general || was_target) && !image.info.props.is_depth) {
                if (instance.IsAttachmentFeedbackLoopLayoutSupported() && image.binding.is_target) {
                    needs_barrier |= runtime.Transit(
                        &image, VK_IMAGE_LAYOUT_ATTACHMENT_FEEDBACK_LOOP_OPTIMAL_EXT,
                        VK_PIPELINE_STAGE_2_ALL_GRAPHICS_BIT, VK_ACCESS_2_SHADER_READ_BIT);
                } else {
                    needs_barrier |= runtime.Transit(
                        &image, VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                        VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT,
                        &desc.view_info.range);
                }
            } else {
                if (is_storage) {
                    needs_barrier |= runtime.Transit(
                        &image, VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                        VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT,
                        &desc.view_info.range);
                } else {
                    const VkImageLayout new_layout =
                        image.info.props.is_depth ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL
                                                  : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
                    needs_barrier |=
                        runtime.Transit(&image, new_layout, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                                        VK_ACCESS_2_SHADER_READ_BIT, &desc.view_info.range);
                }
            }
            image.usage.storage |= is_storage;
            image.usage.texture |= !is_storage;

            image_infos.emplace_back(
                VK_NULL_HANDLE, image_view.Handle(),
                static_cast<VkImageLayout>(image.backing->states.whole.layout));
            views[i] = image_view.Handle();
            backings[i] = image.backing;
        }
    }

    if (memo_store && num_images <= TextureSetMemo::MaxBindings &&
        image_descriptor_array_sizes.size() <= TextureSetMemo::MaxResources) {
        TextureSetMemo& m = *memo;
        m.stage = &stage;
        m.pgm_hash = stage.pgm_hash;
        m.generation = texture_cache.ImageGeneration();
        m.num_resources = num_resources;
        memcpy(m.sharps, sharps, num_resources * sizeof(AmdGpu::Image));
        m.num_images = num_images;
        for (u32 i = 0; i < num_images; ++i) {
            TextureSetMemo::Binding& b = m.bindings[i];
            b.image_id = image_bindings[i].image_id;
            b.found_id = b.image_id ? found_ids[i] : VideoCore::ImageId{};
            if (b.image_id) {
                b.view_info = image_bindings[i].desc.view_info;
                b.view = views[i];
                b.backing = backings[i];
            }
        }
        m.num_arrays = static_cast<u32>(image_descriptor_array_sizes.size());
        for (u32 a = 0; a < m.num_arrays; ++a) {
            m.array_sizes[a] = image_descriptor_array_sizes[a];
        }
        m.valid = true;
    } else if (memo && !memo_hit) {
        memo->valid = false;
    }

    u32 image_info_idx = first_image_idx;
    u32 image_binding_idx = 0;
    for (u32 array_size : image_descriptor_array_sizes) {
        const VideoCore::TextureCache::TextureDesc& desc = image_bindings[image_binding_idx].desc;
        const bool is_storage = desc.type == VideoCore::TextureCache::BindingType::Storage;
        VkWriteDescriptorSet& set_write = set_writes[set_write_index++];
        set_write.dstSet = VK_NULL_HANDLE;
        set_write.dstBinding = binding.unified;
        set_write.dstArrayElement = 0;
        set_write.descriptorCount = array_size;
        set_write.descriptorType =
            is_storage ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
        set_write.pImageInfo = &image_infos[image_info_idx];

        if (texture_cache.DrawsSmaller()) [[unlikely]] {
            const VideoCore::ImageId image_id = image_bindings[image_binding_idx].image_id;
            if (image_id && texture_cache.GetImage(image_id).IsScaled()) {
                spirv_scale_note_image(&scale_push, binding.unified);
            }
        }

        image_info_idx += array_size;
        image_binding_idx += array_size;
        binding.unified += array_size;
    }

    for (const Shader::SamplerResource& sampler : stage.Samplers()) {
        AmdGpu::Sampler ssharp = sampler.GetSharp(stage);
        if (!ssharp.Valid() || (ssharp.border_color_type.Value() == AmdGpu::BorderColor::Custom &&
                                Regs().ta_bc_base.Address() == 0)) {
            LOG_WARNING(Render_Vulkan,
                        "Rejecting invalid S# max_aniso=%u, filter_mode=%u, mip_filter=%u, "
                        "border_color_type=%u, border_color_base=0x%llx",
                        static_cast<u32>(ssharp.max_aniso.Value()),
                        static_cast<u32>(ssharp.filter_mode.Value()),
                        static_cast<u32>(ssharp.mip_filter.Value()),
                        static_cast<u32>(ssharp.border_color_type.Value()),
                        static_cast<unsigned long long>(Regs().ta_bc_base.Address()));
            ssharp = AmdGpu::Sampler{};
        }
        VkSampler_T* const vk_sampler =
            texture_cache.GetSampler(ssharp, Regs().ta_bc_base, sampler.is_depth,
                                     sampler.level_kind == GCN_LEVEL_AUTOMATIC ? lod_bias : 0.0f);
        image_infos.emplace_back(vk_sampler, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_GENERAL);
        VkWriteDescriptorSet& set_write = set_writes[set_write_index++];
        set_write.dstSet = VK_NULL_HANDLE;
        set_write.dstBinding = binding.unified++;
        set_write.dstArrayElement = 0;
        set_write.descriptorCount = 1;
        set_write.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
        set_write.pImageInfo = &image_infos.back();
    }
}

bool Rasterizer::BeginRenderingFromMemo(RenderState& state) {
    for (u32 i = 0; i <= AmdGpu::NUM_COLOR_BUFFERS; ++i) {
        const bool is_depth = i == AmdGpu::NUM_COLOR_BUFFERS;
        const VideoCore::ImageId image_id = is_depth ? target_memo.db_id : target_memo.cb_ids[i];
        if (!image_id) {
            continue;
        }
        // Uploads what the CPU wrote, if anything (which ends the pass: then not the memo's)
        texture_cache.UpdateImage(image_id);
        const VideoCore::Image& image = texture_cache.GetImage(image_id);
        if (image.binding.is_bound || image.binding.needs_rebind ||
            static_cast<const void*>(image.backing) != target_memo.backings[i] ||
            static_cast<u32>(image.backing->states.whole.layout) != target_memo.layouts[i]) {
            return false;
        }
        // A fast clear since: the pass begins again with it
        if (texture_cache.IsMetaCleared(target_memo.metas[i], target_memo.slices[i])) {
            return false;
        }
    }
    if (!scheduler.IsRendering() || !(scheduler.GetRenderState() == target_memo.state)) {
        return false;
    }
    attachment_feedback_loop = false;
    target_scale_num = target_memo.scale_num;
    target_scale_den = target_memo.scale_den;
    state = target_memo.state;
    return true;
}

RenderState Rasterizer::BeginRendering(const GraphicsPipeline* pipeline) {
    if (target_memo_hit) {
        target_memo_hit = false;
        RenderState memo_state;
        if (BeginRenderingFromMemo(memo_state)) {
            return memo_state;
        }
        target_memo.valid = false;
    }
    attachment_feedback_loop = false;
    target_scale_num = 1;
    target_scale_den = 1;
    depth_area_clear.aspects = 0;
    const AmdGpu::Regs& regs = Regs();
    const Vulkan::GraphicsPipelineKey& key = pipeline->GetGraphicsKey();
    RenderState state;
    state.width = instance.GetMaxFramebufferWidth();
    state.height = instance.GetMaxFramebufferHeight();
    state.num_layers = 0xffff;
    state.num_color_attachments = Common::BitWidth(key.mrt_mask);
    // For target_memo: each target's metadata and slice
    VAddr metas[AmdGpu::NUM_COLOR_BUFFERS + 1]{};
    u16 slices[AmdGpu::NUM_COLOR_BUFFERS + 1]{};
    for (u32 cb = 0u; cb < state.num_color_attachments; ++cb) {
        VideoCore::ImageId& image_id = cb_descs[cb].image_id;
        VideoCore::TextureCache::ImageDesc& desc = cb_descs[cb].desc;
        if (!image_id) {
            state.color_attachments[cb] = {};
            continue;
        }
        VideoCore::Image* image = &texture_cache.GetImage(image_id);
        if (image->binding.needs_rebind) {
            image_id = bound_images.emplace_back(texture_cache.FindImage(desc));
            image = &texture_cache.GetImage(image_id);
            image->binding.is_target = 1u;
        }
        texture_cache.UpdateImage(image_id);
        runtime.SetBackingSamples(image, key.color_samples[cb]);
        const VideoCore::ImageView& image_view = texture_cache.FindRenderTarget(image_id, desc);
        const u16 slice = image_view.info.range.base.layer;
        const u16 mip = image_view.info.range.base.level;

        const AmdGpu::ColorBuffer& col_buf = regs.color_buffers[cb];
        metas[cb] = col_buf.CmaskAddress();
        slices[cb] = slice;
        const bool is_clear = texture_cache.IsMetaCleared(col_buf.CmaskAddress(), slice);
        texture_cache.TouchMeta(col_buf.CmaskAddress(), slice, false);

        if (image->binding.is_bound) {
            ASSERT_MSG(!image->binding.force_general,
                       "Having image both as storage and render target is unsupported");
            runtime.FlushBarriers();
            needs_barrier |= runtime.Transit(
                image,
                instance.IsAttachmentFeedbackLoopLayoutSupported()
                    ? VK_IMAGE_LAYOUT_ATTACHMENT_FEEDBACK_LOOP_OPTIMAL_EXT
                    : VK_IMAGE_LAYOUT_GENERAL,
                VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT);
            attachment_feedback_loop = true;
        } else {
            needs_barrier |= runtime.Transit(image, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                             VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                                             VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT |
                                                 VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT,
                                             &desc.view_info.range);
        }

        state.width =
            Common::Min<u32>(state.width, Common::Max(image->HostSize().width >> mip, 1u));
        state.height =
            Common::Min<u32>(state.height, Common::Max(image->HostSize().height >> mip, 1u));
        if (image->IsScaled()) {
            // (of targets that are not all the frame's: at the scale of those that are)
            target_scale_num = image->scale_num;
            target_scale_den = image->scale_den;
        }
        state.num_layers = Common::Min<u32>(state.num_layers, image_view.info.range.extent.layers);

        const VkClearValue clear_value =
            is_clear ? LiverpoolToVK::ColorBufferClearValue(col_buf) : VkClearValue{};
        Vulkan::RenderAttachment& attachment = state.color_attachments[cb];
        attachment.image_view = image_view.Handle();
        attachment.image_layout = static_cast<VkImageLayout>(image->backing->states.whole.layout);
        memcpy(attachment.clear_value, clear_value.color.uint32, sizeof(attachment.clear_value));
        attachment.is_clear = is_clear;

        image->usage.render_target = 1u;
        instance.Note("colour target: index, image at, format|samples<<16|layout<<32, w|h<<16", cb,
                      image->info.guest_address,
                      u64(image->info.pixel_format) | u64(image->backing->num_samples) << 16 |
                          u64(attachment.image_layout) << 32,
                      u64(image->HostSize().width) | u64(image->HostSize().height) << 16);
        instance.Note("colour target 2: index, attributes|image number<<32, cmask at, fmask at", cb,
                      u64(col_buf.attrib.raw) | u64(image_id.index) << 32, col_buf.CmaskAddress(),
                      col_buf.FmaskAddress());
    }
    for (u32 cb = state.num_color_attachments; cb < RenderState::MaxColorAttachments; ++cb) {
        state.color_attachments[cb] = {};
    }

    if (VideoCore::ImageId image_id = db_desc.image_id; image_id) {
        VideoCore::TextureCache::ImageDesc& desc = db_desc.desc;
        const VAddr htile_address = regs.depth_htile_data_base.GetAddress();
        if (texture_cache.GetImage(image_id).binding.needs_rebind) {
            db_desc.image_id = image_id = bound_images.emplace_back(texture_cache.FindImage(desc));
            texture_cache.GetImage(image_id).binding.is_target = 1u;
        }
        const VideoCore::ImageView& image_view = texture_cache.FindDepthTarget(image_id, desc);
        VideoCore::Image& image = texture_cache.GetImage(image_id);
        // What the samples' positions are from here on goes with the buffer's layout changes
        image.sample_locs_grid = 0;
        if (key.sample_locations) {
            image.sample_locs_grid = static_cast<u8>(amdgpu_sample_locs(
                regs.aa_sample_locs, key.num_samples, instance.SampleLocationGrid(key.num_samples),
                image.sample_locs));
            image.sample_locs_samples = key.num_samples;
        }

        const u16 slice = image_view.info.range.base.layer;
        metas[AmdGpu::NUM_COLOR_BUFFERS] = htile_address;
        slices[AmdGpu::NUM_COLOR_BUFFERS] = slice;
        bool is_depth_clear = regs.depth_render_control.depth_clear_enable &&
                              regs.depth_control.depth_enable &&
                              regs.depth_control.depth_write_enable;
        bool is_stencil_clear = regs.depth_render_control.stencil_clear_enable;
        if (is_depth_clear || is_stencil_clear) {
            // What the draw covers: with less than all of it, by itself in the pass
            amdgpu_viewport_t viewports[AMDGPU_VIEWPORTS_MAX];
            const u32 num_viewports = DescribeViewports(viewports, 1, 1);
            const int cleared = regs.ClearedArea(viewports, num_viewports, image.info.size.width,
                                                 image.info.size.height, &depth_area_clear.area);
            if (cleared == AMDGPU_CLEAR_PART) {
                depth_area_clear.aspects = (is_depth_clear ? VK_IMAGE_ASPECT_DEPTH_BIT : 0) |
                                           (is_stencil_clear ? VK_IMAGE_ASPECT_STENCIL_BIT : 0);
                depth_area_clear.value = {regs.depth_clear, regs.stencil_clear};
                if (image.IsScaled()) {
                    amdgpu_area_scale(&depth_area_clear.area, image.scale_num, image.scale_den);
                }
            }
            is_depth_clear &= cleared == AMDGPU_CLEAR_WHOLE;
            is_stencil_clear &= cleared == AMDGPU_CLEAR_WHOLE;
        }
        is_depth_clear |= texture_cache.IsMetaCleared(htile_address, slice);
        texture_cache.TouchMeta(htile_address, slice, false);
        ASSERT(desc.view_info.range.extent.levels == 1);

        const bool has_stencil = image.info.props.has_stencil;
        // Stencil writes can be enabled while depth writes are off.
        const bool stencil_write =
            has_stencil && regs.depth_control.stencil_enable && !desc.view_info.is_storage;
        const VkImageLayout new_layout =
            desc.view_info.is_storage ? has_stencil
                                            ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL
                                            : VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL
            : stencil_write           ? VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_STENCIL_ATTACHMENT_OPTIMAL
            : has_stencil             ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL
                                      : VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_OPTIMAL;
        needs_barrier |= runtime.Transit(&image, new_layout,
                                         VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT |
                                             VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
                                         VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT |
                                             VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT,
                                         &desc.view_info.range);

        state.width = Common::Min<u32>(state.width, image.HostSize().width);
        state.height = Common::Min<u32>(state.height, image.HostSize().height);
        if (image.IsScaled()) {
            target_scale_num = image.scale_num;
            target_scale_den = image.scale_den;
        }
        state.num_layers = Common::Min<u32>(state.num_layers, image_view.info.range.extent.layers);

        Vulkan::RenderAttachment& attachment = state.depth_stencil_attachment;
        attachment.image_view = image_view.Handle();
        attachment.image_layout = static_cast<VkImageLayout>(image.backing->states.whole.layout);
        memset(attachment.clear_value, 0, sizeof(attachment.clear_value));
        attachment.is_clear = 0;
        instance.Note("depth target 2: z info|stencil info<<32, depth read at, stencil read at, "
                      "image number|htile at<<32",
                      u64(Raw(regs.depth_buffer.z_info)) | u64(Raw(regs.depth_buffer.stencil_info))
                                                               << 32,
                      regs.depth_buffer.DepthAddress(), regs.depth_buffer.StencilAddress(),
                      u64(image_id.index) | u64(htile_address) << 32);

        // Only the planes the image has: the game may name a stencil format for a depth buffer
        // made without one (and the other way round), and a pass that wrote to a plane that is
        // not there lost the GPU device with a write to address nothing
        const bool image_has_depth = (image.aspect_mask & VK_IMAGE_ASPECT_DEPTH_BIT) != 0;
        const bool image_has_stencil = (image.aspect_mask & VK_IMAGE_ASPECT_STENCIL_BIT) != 0;
        instance.Note("depth target: image at, format|samples<<16|layout<<32, w|h<<16, asked "
                      "depth|stencil<<1|has depth<<2|has stencil<<3",
                      image.info.guest_address,
                      u64(image.info.pixel_format) | u64(image.backing->num_samples) << 16 |
                          u64(attachment.image_layout) << 32,
                      u64(image.HostSize().width) | u64(image.HostSize().height) << 16,
                      u64(regs.depth_buffer.DepthValid()) |
                          u64(regs.depth_buffer.StencilValid()) << 1 | u64(image_has_depth) << 2 |
                          u64(image_has_stencil) << 3);
        if (regs.depth_buffer.DepthValid() && image_has_depth) {
            attachment.clear_value[0] =
                is_depth_clear ? Common::BitCast<u32>(regs.depth_clear) : 0u;
            attachment.has_depth = true;
            attachment.depth_clear = is_depth_clear;
        }
        if (regs.depth_buffer.StencilValid() && image_has_stencil) {
            attachment.clear_value[1] = is_stencil_clear ? regs.stencil_clear : 0u;
            attachment.has_stencil = true;
            attachment.stencil_clear = is_stencil_clear;
        }
        depth_area_clear.aspects &= (attachment.has_depth ? VK_IMAGE_ASPECT_DEPTH_BIT : 0) |
                                    (attachment.has_stencil ? VK_IMAGE_ASPECT_STENCIL_BIT : 0);

        image.usage.depth_target = true;
        if (depth_counting) [[unlikely]] {
            bound_depth_address = image.info.guest_address;
            bound_depth_width = image.info.size.width;
            bound_depth_height = image.info.size.height;
        }
    } else {
        state.depth_stencil_attachment = {};
        if (depth_counting) [[unlikely]] {
            bound_depth_address = 0;
        }
    }

    if (state.num_layers == 0xffff) {
        state.num_layers = 1;
    }

    // Remembered for the next draw, unless the pass begins with a clear (the next draw's does
    // not) or a target is also sampled
    bool rememberable = !attachment_feedback_loop && depth_area_clear.aspects == 0 &&
                        !state.depth_stencil_attachment.depth_clear &&
                        !state.depth_stencil_attachment.stencil_clear;
    for (u32 cb = 0u; cb < state.num_color_attachments; ++cb) {
        rememberable &= !state.color_attachments[cb].is_clear;
    }
    target_memo.valid = false;
    if (rememberable) {
        TargetMemo& m = target_memo;
        for (u32 i = 0; i <= AmdGpu::NUM_COLOR_BUFFERS; ++i) {
            const bool is_depth = i == AmdGpu::NUM_COLOR_BUFFERS;
            const VideoCore::ImageId image_id =
                is_depth ? db_desc.image_id
                         : (i < state.num_color_attachments ? cb_descs[i].image_id
                                                            : VideoCore::ImageId{});
            if (is_depth) {
                m.db_id = image_id;
            } else {
                m.cb_ids[i] = image_id;
            }
            m.backings[i] = nullptr;
            m.layouts[i] = 0;
            m.metas[i] = metas[i];
            m.slices[i] = slices[i];
            if (image_id) {
                const VideoCore::Image& image = texture_cache.GetImage(image_id);
                m.backings[i] = image.backing;
                m.layouts[i] = static_cast<u32>(image.backing->states.whole.layout);
            }
        }
        memcpy(&m.key, &target_key, sizeof(m.key));
        m.generation = texture_cache.ImageGeneration();
        m.scale_num = target_scale_num;
        m.scale_den = target_scale_den;
        m.state = state;
        m.valid = true;
    }

    return state;
}

void Rasterizer::Resolve() {
    const AmdGpu::CbDbExtent& mrt0_hint = CbExtent()[0];
    const AmdGpu::CbDbExtent& mrt1_hint = CbExtent()[1];
    VideoCore::TextureCache::ImageDesc mrt0_desc{Regs().color_buffers[0], mrt0_hint};
    VideoCore::TextureCache::ImageDesc mrt1_desc{Regs().color_buffers[1], mrt1_hint};
    VideoCore::Image& mrt0_image = texture_cache.GetImage(texture_cache.FindImage(mrt0_desc, true));
    VideoCore::Image& mrt1_image = texture_cache.GetImage(texture_cache.FindImage(mrt1_desc, true));

    HostMarkerBegin("Resolve:MRT0=0x%" PRIx64 ":MRT1=0x%" PRIx64,
                    Regs().color_buffers[0].Address(),
                    Regs().color_buffers[1].Address());
    runtime.ResolveImage(&mrt0_image, &mrt1_image, mrt0_desc.view_info.range,
                         mrt1_desc.view_info.range);
    ScopeMarkerEnd();
}

void Rasterizer::DepthStencilCopy(bool is_depth, bool is_stencil) {
    const AmdGpu::Regs& regs = Regs();

    VideoCore::TextureCache::ImageDesc read_desc = VideoCore::TextureCache::ImageDesc(
        regs.depth_buffer, regs.depth_view, regs.depth_control,
        regs.depth_htile_data_base.GetAddress(), DbExtent(), false);
    VideoCore::TextureCache::ImageDesc write_desc = VideoCore::TextureCache::ImageDesc(
        regs.depth_buffer, regs.depth_view, regs.depth_control,
        regs.depth_htile_data_base.GetAddress(), DbExtent(), true);

    VideoCore::Image& read_image = texture_cache.GetImage(texture_cache.FindImage(read_desc));
    const VideoCore::ImageId write_id = texture_cache.FindImage(write_desc);
    VideoCore::Image& write_image = texture_cache.GetImage(write_id);
    // The copy destination is never bound as a target, so its stencil plane is linked here.
    texture_cache.AssociateStencil(write_id, write_desc.info);

    VideoCore::SubresourceRange sub_range;
    sub_range.base.layer = Regs().depth_view.slice_start;
    sub_range.extent.layers = Regs().depth_view.NumSlices() - sub_range.base.layer;

    HostMarkerBegin("DepthStencilCopy:DR=0x%" PRIx64 ":SR=0x%" PRIx64 ":DW=0x%" PRIx64
                    ":SW=0x%" PRIx64,
                    regs.depth_buffer.DepthAddress(), regs.depth_buffer.StencilAddress(),
                    regs.depth_buffer.DepthWriteAddress(), regs.depth_buffer.StencilWriteAddress());

    runtime.CopyDepthStencil(&read_image, &write_image, sub_range);

    ScopeMarkerEnd();
}

void Rasterizer::DepthToColor(bool is_stencil, u32 sample) {
    const AmdGpu::Regs& regs = Regs();
    const AmdGpu::ColorBuffer& col_buf = regs.color_buffers[0];

    VideoCore::TextureCache::ImageDesc depth_desc = VideoCore::TextureCache::ImageDesc(
        regs.depth_buffer, regs.depth_view, regs.depth_control,
        regs.depth_htile_data_base.GetAddress(), DbExtent(), false);
    VideoCore::TextureCache::ImageDesc color_desc =
        VideoCore::TextureCache::ImageDesc(col_buf, CbExtent()[0]);

    const VideoCore::ImageId depth_id = texture_cache.FindImage(depth_desc);
    const VideoCore::ImageId color_id = texture_cache.FindImage(color_desc);
    texture_cache.UpdateImage(depth_id);
    // Marks the target as written by the GPU and keeps its cmask and fmask known
    const VideoCore::ImageView& color_view = texture_cache.FindRenderTarget(color_id, color_desc);
    texture_cache.TouchMeta(col_buf.CmaskAddress(), color_view.info.range.base.layer, false);

    VideoCore::Image& depth_image = texture_cache.GetImage(depth_id);
    VideoCore::Image& color_image = texture_cache.GetImage(color_id);

    HostMarkerBegin("DepthToColor:D=0x%" PRIxPTR ":C=0x%" PRIxPTR ":stencil=%s:sample=%u",
                    depth_image.info.guest_address, color_image.info.guest_address,
                    (is_stencil) ? "true" : "false", sample);
    // The channels of the image the game's mask stands for
    const VkColorComponentFlags write_mask =
        col_buf.Swizzle().ApplyMask(regs.color_target_mask.GetMask(0));
    runtime.CopyDepthToColor(&depth_image, &color_image, is_stencil,
                             AmdGpu::IsInteger(col_buf.GetNumberFmt()), write_mask, sample,
                             regs.depth_view.slice_start, color_view.info.range.base.layer);
    ScopeMarkerEnd();
}

void Rasterizer::FillBuffer(VAddr address, u32 num_bytes, u32 value, bool is_gds) {
    if (OnStageA()) {
        if (u32* const p = PipeBegin(
                [](Rasterizer* self, const u32* p, u32) {
                    VAddr addr;
                    memcpy(&addr, p, sizeof(addr));
                    self->FillBuffer(addr, p[2], p[3], p[4] != 0);
                },
                5)) {
            memcpy(p, &address, sizeof(address));
            p[2] = num_bytes;
            p[3] = value;
            p[4] = is_gds;
            PipeEnd();
        }
        if (!is_gds) {
            pipe_copy_seq = pipe_sent;
            PipeNoteWrite(address, num_bytes);
        }
        return;
    }
    ASSERT_MSG(address % 4 == 0 && num_bytes % 4 == 0,
               "FillBuffer address and size must be a multiple of 4 bytes");
    if (!is_gds) {
        texture_cache.ClearMeta(address);
        if (!buffer_cache.IsRegionGpuModified(address, num_bytes)) {
            u32* const buffer = reinterpret_cast<u32*>(address);
            for (u32 i = 0; i < num_bytes / sizeof(u32); ++i) {
                buffer[i] = value;
            }
            return;
        }
    }
    u64 offset = address;
    const VideoCore::Buffer* buffer =
        is_gds ? buffer_cache.GetGdsBuffer()
               : buffer_cache.ObtainBuffer(address, num_bytes, &offset,
                                           VideoCore::ObtainBufferFlags::IsWritten);
    runtime.FillBuffer(buffer, offset, num_bytes, value);
}

void Rasterizer::CopyBuffer(VAddr dst, VAddr src, u32 num_bytes, bool dst_gds, bool src_gds) {
    if (OnStageA()) {
        if (u32* const p = PipeBegin(
                [](Rasterizer* self, const u32* p, u32) {
                    VAddr d, s;
                    memcpy(&d, p, sizeof(d));
                    memcpy(&s, p + 2, sizeof(s));
                    self->CopyBuffer(d, s, p[4], p[5] != 0, p[6] != 0);
                },
                7)) {
            memcpy(p, &dst, sizeof(dst));
            memcpy(p + 2, &src, sizeof(src));
            p[4] = num_bytes;
            p[5] = dst_gds;
            p[6] = src_gds;
            PipeEnd();
        }
        if (!dst_gds) {
            pipe_copy_seq = pipe_sent;
            PipeNoteWrite(dst, num_bytes);
        }
        return;
    }
    if (!dst_gds && !buffer_cache.IsRegionGpuModified(dst, num_bytes)) {
        if (!src_gds && !buffer_cache.IsRegionGpuModified(src, num_bytes) &&
            !texture_cache.FindImageFromRange(src, num_bytes)) {
            // Both buffers were not transferred to GPU yet. Can safely copy in host memory.
            memcpy(reinterpret_cast<void*>(dst), reinterpret_cast<const void*>(src), num_bytes);
            return;
        }
    }
    texture_cache.InvalidateMemoryFromGPU(dst, num_bytes);
    const VideoCore::Buffer* gds_buffer = buffer_cache.GetGdsBuffer();
    u64 src_offset = src;
    const VideoCore::Buffer* src_buffer =
        src_gds ? gds_buffer
                : buffer_cache.ObtainBuffer(src, num_bytes, &src_offset,
                                            VideoCore::ObtainBufferFlags::IsTexelBuffer);
    u64 dst_offset = dst;
    const VideoCore::Buffer* dst_buffer =
        dst_gds ? gds_buffer
                : buffer_cache.ObtainBuffer(dst, num_bytes, &dst_offset,
                                            VideoCore::ObtainBufferFlags::IsWritten |
                                                VideoCore::ObtainBufferFlags::IsTexelBuffer);
    const VkBufferCopy copy = {src_offset, dst_offset, num_bytes};
    runtime.CopyBuffer(src_buffer, dst_buffer, &copy, 1);
}

u32 Rasterizer::ReadDataFromGds(u32 gds_offset) {
    const VideoCore::Buffer* gds_buf = buffer_cache.GetGdsBuffer();
    u32 value;
    memcpy(&value, gds_buf->mapped_data + gds_offset, sizeof(u32));
    return value;
}

bool Rasterizer::InvalidateMemory(VAddr addr, u64 size, bool assume_locks) {
    if (!IsMapped(addr, size)) {
        // Not GPU mapped memory, can skip invalidation logic entirely.
        return false;
    }
    // An asynchronous read back into it still landing lands before the CPU writes there
    if (OnStageA()) {
        // Stage A's own write (the constant engine's dump): stage B lands it, and the GPU
        // thread waits for that here, which a command would not (it is the one to pass it on)
        PipeWaitWritebacks(addr, size);
    } else {
        buffer_cache.WaitWritebacks(addr, size, assume_locks);
    }
    buffer_cache.InvalidateMemory(addr, size, assume_locks);
    texture_cache.InvalidateMemory(addr, size);
    return true;
}

bool Rasterizer::OnWriteFault(VAddr addr, u64 size, bool assume_locks) {
    if (!InvalidateMemory(addr, size, assume_locks)) {
        return false;
    }
    buffer_cache.ExtendWriteFault(addr);
    return true;
}

bool Rasterizer::ReadMemory(VAddr addr, u64 size, bool assume_locks) {
    if (!IsMapped(addr, size)) {
        // Not GPU mapped memory, can skip invalidation logic entirely.
        return false;
    }
    buffer_cache.ReadMemory(addr, size, false, false, assume_locks);
    return true;
}

const AmdGpu::ComputeProgram& Rasterizer::CsRegs() const {
    return cs_regs_view ? *cs_regs_view : liverpool->GetCsRegs();
}

bool Rasterizer::IsMapped(VAddr addr, u64 size) {
    if (size == 0) {
        // There is no memory, so not mapped.
        return false;
    }
    if (static_cast<u64>(addr) > ~u64{0} - size) {
        // Memory range wrapped the address space, cannot be mapped.
        return false;
    }
    return mapped_ranges.Read(
        [&](const IntervalList<>& ranges) { return ranges.Contains(addr, addr + size); });
}

bool Rasterizer::TouchesMapped(VAddr addr, u64 size) {
    if (size == 0 || static_cast<u64>(addr) > ~u64{0} - size) {
        return false;
    }
    return mapped_ranges.Read(
        [&](const IntervalList<>& ranges) { return ranges.Overlaps(addr, addr + size); });
}

void Rasterizer::MapMemory(VAddr addr, u64 size) {
    mapped_ranges.Update([&](IntervalList<>& ranges) { ranges.Add(Interval{addr, addr + size}); });
    buffer_cache.MapGuestMemory(addr, size);
}

void Rasterizer::RegisterMemory(VAddr addr, u64 size) {
    page_manager.OnGpuMap(addr, size);
}

void Rasterizer::UnmapMemory(VAddr addr, u64 size) {
    // Nothing read back lands in it once it is gone (its pages may be the game's elsewhere)
    buffer_cache.WaitWritebacks(addr, size,
                                sthread_get_current_thread_id() == GetGpuCommandProcessorThread());
    buffer_cache.InvalidateMemory(addr, size);
    texture_cache.UnmapMemory(addr, size);
    mapped_ranges.Update([&](IntervalList<>& ranges) { ranges.Subtract(addr, addr + size); });
}

void Rasterizer::UpdateDynamicState(const GraphicsPipeline* pipeline, const bool is_indexed) const {
    UpdateViewportScissorState();
    UpdateDepthStencilState();
    UpdatePrimitiveState(is_indexed);
    UpdateRasterizationState();
    UpdateColorBlendingState(pipeline);

    DynamicState& dynamic_state = scheduler.GetDynamicState();
    if (const Vulkan::GraphicsPipelineKey& key = pipeline->GetGraphicsKey(); key.sample_locations) {
        u8 locs[AMDGPU_SAMPLE_LOCS_MAX];
        if (const u32 grid =
                amdgpu_sample_locs(Regs().aa_sample_locs, key.num_samples,
                                   instance.SampleLocationGrid(key.num_samples), locs)) {
            dynamic_state.SetSampleLocations(static_cast<u8>(grid), key.num_samples, locs);
        }
    }
    dynamic_state.Commit(instance, scheduler.CommandBuffer());
}

void Rasterizer::ClearDepthArea(const RenderState& state) {
    const amdgpu_area_t& area = depth_area_clear.area;
    const s32 right = Common::Min<s32>(area.right, state.width);
    const s32 bottom = Common::Min<s32>(area.bottom, state.height);
    if (area.left < right && area.top < bottom) {
        VkClearAttachment clear{};
        clear.aspectMask = depth_area_clear.aspects;
        clear.clearValue.depthStencil = depth_area_clear.value;
        const VkClearRect rect = {
            .rect = {{area.left, area.top},
                     {static_cast<u32>(right - area.left), static_cast<u32>(bottom - area.top)}},
            .baseArrayLayer = 0,
            .layerCount = state.num_layers,
        };
        vkCmdClearAttachments(scheduler.CommandBuffer(), 1, &clear, 1, &rect);
    }
    depth_area_clear.aspects = 0;
}

u32 Rasterizer::DescribeViewports(amdgpu_viewport_t* out, u32 scale_num, u32 scale_den) const {
    // What the registers say, worked out where the Direct3D 12 renderer's are too
    // (amdgpu/viewports.h)
    amdgpu_viewport_regs_t in;
    Regs().DescribeViewports(&in);
    in.depth_range_unrestricted = instance.IsDepthRangeUnrestrictedSupported();
    in.max_viewport_width = instance.GetMaxViewportWidth();
    in.max_viewport_height = instance.GetMaxViewportHeight();
    in.scale_num = scale_num;
    in.scale_den = scale_den;
    return amdgpu_viewports(&in, out);
}

void Rasterizer::UpdateViewportScissorState() const {
    const AmdGpu::Regs& regs = Regs();

    if (regs.polygon_control.enable_window_offset &&
        (regs.window_offset.window_x_offset != 0 || regs.window_offset.window_y_offset != 0)) {
        LOG_ERROR(Render_Vulkan,
                  "PA_SU_SC_MODE_CNTL.VTX_WINDOW_OFFSET_ENABLE support is not yet implemented.");
    }

    amdgpu_viewport_t set[AmdGpu::NUM_VIEWPORTS];
    const u32 count = DescribeViewports(set, target_scale_num, target_scale_den);

    VkViewport viewports[AmdGpu::NUM_VIEWPORTS];
    VkRect2D scissors[AmdGpu::NUM_VIEWPORTS];
    for (u32 i = 0; i < count; i++) {
        viewports[i] = VkViewport{set[i].x,      set[i].y,         set[i].width,
                                  set[i].height, set[i].min_depth, set[i].max_depth};
        scissors[i] = VkRect2D{{set[i].scissor_x, set[i].scissor_y},
                               {set[i].scissor_width, set[i].scissor_height}};
    }

    DynamicState& dynamic_state = scheduler.GetDynamicState();
    if (count == 0) {
        // Vulkan requires providing at least one viewport.
        constexpr VkViewport empty_viewport = {
            .x = -1.0f,
            .y = -1.0f,
            .width = 1.0f,
            .height = 1.0f,
            .minDepth = 0.0f,
            .maxDepth = 1.0f,
        };
        constexpr VkRect2D empty_scissor = {
            .offset = {0, 0},
            .extent = {1, 1},
        };
        dynamic_state.SetViewports(&empty_viewport, 1);
        dynamic_state.SetScissors(&empty_scissor, 1);
        return;
    }
    dynamic_state.SetViewports(viewports, count);
    dynamic_state.SetScissors(scissors, count);
}

/// Whether a face's stencil ops write the op value (GCN's REPLACE_OP)
static bool StencilUsesOpVal(AmdGpu::StencilFunc fail, AmdGpu::StencilFunc zpass,
                             AmdGpu::StencilFunc zfail) {
    return fail == AmdGpu::StencilFunc::ReplaceOp || zpass == AmdGpu::StencilFunc::ReplaceOp ||
           zfail == AmdGpu::StencilFunc::ReplaceOp;
}

/// Whether a face's test reads a reference other than the one its ops write
static bool StencilRefConflict(AmdGpu::CompareFunc func, const AmdGpu::StencilRefMask& ref) {
    return func != AmdGpu::CompareFunc::Always && func != AmdGpu::CompareFunc::Never &&
           ref.stencil_test_val != ref.stencil_op_val;
}

void Rasterizer::UpdateDepthStencilState() const {
    const AmdGpu::Regs& regs = Regs();
    DynamicState& dynamic_state = scheduler.GetDynamicState();

    const bool depth_test_enabled =
        regs.depth_control.depth_enable && regs.depth_buffer.DepthValid();
    dynamic_state.SetDepthTestEnabled(depth_test_enabled);
    if (depth_test_enabled) {
        dynamic_state.SetDepthWriteEnabled(regs.depth_control.depth_write_enable &&
                                           !regs.depth_render_control.depth_clear_enable);
        dynamic_state.SetDepthCompareOp(
            static_cast<VkCompareOp>(LiverpoolToVK::CompareOp(regs.depth_control.depth_func)));
    }

    const u32 depth_bounds_test_enabled = regs.depth_control.depth_bounds_enable;
    dynamic_state.SetDepthBoundsTestEnabled(depth_bounds_test_enabled);
    if (depth_bounds_test_enabled) {
        dynamic_state.SetDepthBounds(regs.depth_bounds_min, regs.depth_bounds_max);
    }

    const bool depth_bias_enabled = regs.polygon_control.NeedsBias();
    dynamic_state.SetDepthBiasEnabled(depth_bias_enabled);
    if (depth_bias_enabled) {
        const bool front = regs.polygon_control.enable_polygon_offset_front;
        dynamic_state.SetDepthBias(
            front ? regs.poly_offset.front_offset : regs.poly_offset.back_offset,
            regs.poly_offset.depth_bias,
            (front ? regs.poly_offset.front_scale : regs.poly_offset.back_scale) / 16.f);
    }

    const bool stencil_test_enabled =
        regs.depth_control.stencil_enable && regs.depth_buffer.StencilValid();
    dynamic_state.SetStencilTestEnabled(stencil_test_enabled);
    if (stencil_test_enabled) {
        const StencilOps front_ops{
            .fail_op = static_cast<VkStencilOp>(
                LiverpoolToVK::StencilOp(regs.stencil_control.stencil_fail_front)),
            .pass_op = static_cast<VkStencilOp>(
                LiverpoolToVK::StencilOp(regs.stencil_control.stencil_zpass_front)),
            .depth_fail_op = static_cast<VkStencilOp>(
                LiverpoolToVK::StencilOp(regs.stencil_control.stencil_zfail_front)),
            .compare_op = static_cast<VkCompareOp>(
                LiverpoolToVK::CompareOp(regs.depth_control.stencil_ref_func)),
        };
        const StencilOps back_ops = regs.depth_control.backface_enable ? StencilOps{
            .fail_op = static_cast<VkStencilOp>(LiverpoolToVK::StencilOp(regs.stencil_control.stencil_fail_back)),
            .pass_op = static_cast<VkStencilOp>(LiverpoolToVK::StencilOp(regs.stencil_control.stencil_zpass_back)),
            .depth_fail_op = static_cast<VkStencilOp>(LiverpoolToVK::StencilOp(regs.stencil_control.stencil_zfail_back)),
            .compare_op = static_cast<VkCompareOp>(LiverpoolToVK::CompareOp(regs.depth_control.stencil_bf_func)),
        } : front_ops;
        dynamic_state.SetStencilOps(front_ops, back_ops);

        const bool stencil_clear = regs.depth_render_control.stencil_clear_enable;
        const AmdGpu::StencilRefMask front = regs.stencil_ref_front;
        const AmdGpu::StencilRefMask back =
            regs.depth_control.backface_enable ? regs.stencil_ref_back : regs.stencil_ref_front;
        // GCN REPLACE_OP writes DB_STENCILREFMASK.STENCILOPVAL, so a face whose stencil ops
        // include ReplaceOp takes its Vulkan reference from op_val.
        const AmdGpu::StencilControl& sc = regs.stencil_control;
        const bool front_op =
            StencilUsesOpVal(sc.stencil_fail_front, sc.stencil_zpass_front, sc.stencil_zfail_front);
        const bool back_op = regs.depth_control.backface_enable
                                 ? StencilUsesOpVal(sc.stencil_fail_back, sc.stencil_zpass_back,
                                                    sc.stencil_zfail_back)
                                 : front_op;
        if ((front_op && StencilRefConflict(regs.depth_control.stencil_ref_func, front)) ||
            (back_op && regs.depth_control.backface_enable &&
             StencilRefConflict(regs.depth_control.stencil_bf_func, back))) {
            LOG_WARNING(Render_Vulkan, "Stencil test requires test_val while ReplaceOp requires "
                                       "op_val; the stencil test will use op_val");
        }
        dynamic_state.SetStencilReferences(front_op ? front.stencil_op_val : front.stencil_test_val,
                                           back_op ? back.stencil_op_val : back.stencil_test_val);
        dynamic_state.SetStencilWriteMasks(!stencil_clear ? front.stencil_write_mask : 0U,
                                           !stencil_clear ? back.stencil_write_mask : 0U);
        dynamic_state.SetStencilCompareMasks(front.stencil_mask, back.stencil_mask);
    }
}

static bool IsListTopology(const AmdGpu::PrimitiveType type) {
    const VkPrimitiveTopology topology =
        static_cast<VkPrimitiveTopology>(LiverpoolToVK::PrimitiveType(type));
    return topology == VK_PRIMITIVE_TOPOLOGY_POINT_LIST ||
           topology == VK_PRIMITIVE_TOPOLOGY_LINE_LIST ||
           topology == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST ||
           topology == VK_PRIMITIVE_TOPOLOGY_LINE_LIST_WITH_ADJACENCY ||
           topology == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST_WITH_ADJACENCY;
}

static bool IsPatchListTopology(const AmdGpu::PrimitiveType type) {
    // Quad and rect lists are emulated using tessellation.
    return type == AmdGpu::PrimitiveType::PatchPrimitive ||
           type == AmdGpu::PrimitiveType::QuadList || type == AmdGpu::PrimitiveType::RectList;
}

void Rasterizer::UpdatePrimitiveState(const bool is_indexed) const {
    const AmdGpu::Regs& regs = Regs();
    DynamicState& dynamic_state = scheduler.GetDynamicState();

    const bool prim_restart =
        (regs.enable_primitive_restart & 1) != 0 &&
        (instance.IsListRestartSupported() || !IsListTopology(regs.primitive_type)) &&
        (instance.IsPatchListRestartSupported() || !IsPatchListTopology(regs.primitive_type));
    if (is_indexed && prim_restart && regs.primitive_restart_index != 0xFFFF &&
        regs.primitive_restart_index != 0xFFFFFFFF) {
        // It stopped the core here before
        static retro_atomic_int_t said{0};
        if (retro_atomic_fetch_add_int(&said, 1) < 4) {
            LOG_ERROR(Render_Vulkan, "Primitives are restarted by index 0x%x, which is not done",
                      regs.primitive_restart_index);
        }
    }

    const VkCullModeFlags cull_mode = LiverpoolToVK::IsPrimitiveCulled(regs.primitive_type)
                                          ? static_cast<VkCullModeFlags>(LiverpoolToVK::CullMode(
                                                regs.polygon_control.CullingMode()))
                                          : VK_CULL_MODE_NONE;
    const VkFrontFace front_face =
        static_cast<VkFrontFace>(LiverpoolToVK::FrontFace(regs.polygon_control.front_face));

    dynamic_state.SetPrimitiveRestartEnabled(prim_restart);
    dynamic_state.SetRasterizerDiscardEnabled(regs.clipper_control.dx_rasterization_kill);
    dynamic_state.SetCullMode(cull_mode);
    dynamic_state.SetFrontFace(front_face);
}

void Rasterizer::UpdateRasterizationState() const {
    const AmdGpu::Regs& regs = Regs();
    DynamicState& dynamic_state = scheduler.GetDynamicState();
    dynamic_state.SetLineWidth(regs.line_control.Width());
}

void Rasterizer::UpdateColorBlendingState(const GraphicsPipeline* pipeline) const {
    const AmdGpu::Regs& regs = Regs();
    DynamicState& dynamic_state = scheduler.GetDynamicState();
    dynamic_state.SetBlendConstants(regs.blend_constants);
    dynamic_state.SetColorWriteMasks(pipeline->GetGraphicsKey().write_masks);
    dynamic_state.SetAttachmentFeedbackLoopEnabled(attachment_feedback_loop);
}

void Rasterizer::HostMarkerBegin(const char* format, ...) {
    if (!host_markers_enabled) {
        return;
    }
    char text[MarkerBytes];
    va_list args;
    va_start(args, format);
    const int n = vsnprintf(text, sizeof(text), format, args);
    va_end(args);
    ScopeMarkerBegin(MarkerText(text, n > 0 ? static_cast<size_t>(n) : 0));
}

void Rasterizer::ScopeMarkerBegin(const char* str, bool from_guest) {
    if ((from_guest && !emu_settings_get_vkguest_markers()) ||
        (!from_guest && !emu_settings_get_vkhost_markers())) {
        return;
    }
    if (OnStageA()) {
        // The label, ended by its NUL, after a word for from_guest
        const size_t len = strnlen(str, MarkerBytes - 1);
        PipeTouch(str, len);
        if (u32* const p = PipeBegin(
                [](Rasterizer* self, const u32* p, u32) {
                    self->ScopeMarkerBegin(reinterpret_cast<const char*>(p + 1), p[0] != 0);
                },
                static_cast<u32>(1 + (len + 1 + 3) / 4))) {
            p[0] = from_guest;
            memcpy(p + 1, str, len);
            reinterpret_cast<char*>(p + 1)[len] = '\0';
            PipeEnd();
        }
        return;
    }
    const VkCommandBuffer cmdbuf = scheduler.CommandBuffer();
    const VkDebugUtilsLabelEXT label{
        .sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT,
        .pLabelName = str,
    };
    vkCmdBeginDebugUtilsLabelEXT(cmdbuf, &label);
}

void Rasterizer::ScopeMarkerEnd(bool from_guest) {
    if ((from_guest && !emu_settings_get_vkguest_markers()) ||
        (!from_guest && !emu_settings_get_vkhost_markers())) {
        return;
    }
    if (OnStageA()) {
        if (u32* const p = PipeBegin(
                [](Rasterizer* self, const u32* p, u32) { self->ScopeMarkerEnd(p[0] != 0); }, 1)) {
            p[0] = from_guest;
            PipeEnd();
        }
        return;
    }
    const VkCommandBuffer cmdbuf = scheduler.CommandBuffer();
    vkCmdEndDebugUtilsLabelEXT(cmdbuf);
}

void Rasterizer::ScopedMarkerInsert(const char* str, bool from_guest) {
    if ((from_guest && !emu_settings_get_vkguest_markers()) ||
        (!from_guest && !emu_settings_get_vkhost_markers())) {
        return;
    }
    if (OnStageA()) {
        // The label, ended by its NUL, after a word for from_guest
        const size_t len = strnlen(str, MarkerBytes - 1);
        PipeTouch(str, len);
        if (u32* const p = PipeBegin(
                [](Rasterizer* self, const u32* p, u32) {
                    self->ScopedMarkerInsert(reinterpret_cast<const char*>(p + 1), p[0] != 0);
                },
                static_cast<u32>(1 + (len + 1 + 3) / 4))) {
            p[0] = from_guest;
            memcpy(p + 1, str, len);
            reinterpret_cast<char*>(p + 1)[len] = '\0';
            PipeEnd();
        }
        return;
    }
    const VkCommandBuffer cmdbuf = scheduler.CommandBuffer();
    const VkDebugUtilsLabelEXT label{
        .sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT,
        .pLabelName = str,
    };
    vkCmdInsertDebugUtilsLabelEXT(cmdbuf, &label);
}

void Rasterizer::ScopedMarkerInsertColor(const char* str, const u32 color, bool from_guest) {
    if ((from_guest && !emu_settings_get_vkguest_markers()) ||
        (!from_guest && !emu_settings_get_vkhost_markers())) {
        return;
    }
    if (OnStageA()) {
        // from_guest, the colour, then the label ended by its NUL
        const size_t len = strnlen(str, MarkerBytes - 1);
        PipeTouch(str, len);
        if (u32* const p = PipeBegin(
                [](Rasterizer* self, const u32* p, u32) {
                    self->ScopedMarkerInsertColor(reinterpret_cast<const char*>(p + 2), p[1],
                                                  p[0] != 0);
                },
                static_cast<u32>(2 + (len + 1 + 3) / 4))) {
            p[0] = from_guest;
            p[1] = color;
            memcpy(p + 2, str, len);
            reinterpret_cast<char*>(p + 2)[len] = '\0';
            PipeEnd();
        }
        return;
    }
    const VkCommandBuffer cmdbuf = scheduler.CommandBuffer();
    const VkDebugUtilsLabelEXT label{
        .sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT,
        .pLabelName = str,
        .color = {(f32)((color >> 16) & 0xff) / 255.0f, (f32)((color >> 8) & 0xff) / 255.0f,
                  (f32)(color & 0xff) / 255.0f, (f32)((color >> 24) & 0xff) / 255.0f},
    };
    vkCmdInsertDebugUtilsLabelEXT(cmdbuf, &label);
}

uintptr_t Rasterizer::GetGpuCommandProcessorThread() {
    // With the draw pipe, the thread that records and holds the caches is stage B
    return pipe ? pipe_b_thread : liverpool->GetGpuCommandProcessorThread();
}

#ifdef __linux__
u32 Rasterizer::GetGpuCommandProcessorThreadId() {
    return pipe ? static_cast<u32>(retro_atomic_load_acquire_int(&pipe_b_tid))
                : liverpool->GetGpuCommandProcessorThreadId();
}
#endif

// The draw pipe (docs/draw_pipe.md)

namespace {

/// Which thread this is to the draw pipe: 0 not known yet, 1 stage A, 2 another
thread_local int pipe_role;

/// The ring's packets: the register blocks written since the packet before, and a call (its
/// function first, then what it reads)
constexpr u32 PipeKindRegs = 1;
constexpr u32 PipeKindCall = 2;
constexpr size_t PipeRingBytes = 16_MB;

/// A draw or dispatch, its pipeline picked on stage A; its stages' user data follow it
struct PipeWorkPacket {
    u32 kind;
    u32 is_indexed;
    u32 index_offset;
    u32 offset;
    u32 stride;
    u32 max_count;
    u16 vertex_sgpr;
    u16 instance_sgpr;
    u32 num_views;
    u64 arg_address;
    u64 count_address;
    const Pipeline* pipeline;
    /// Up to where the room for constants was used by this and the work before it, and
    /// whether this used it
    u64 const_end;
    u32 uses_consts;
    u32 pad2;
    AmdGpu::CbDbExtent cb_extent[AmdGpu::NUM_COLOR_BUFFERS];
    AmdGpu::CbDbExtent db_extent;
    u32 pad;
    AmdGpu::ComputeProgram cs;
};
static_assert(sizeof(PipeWorkPacket) % 8 == 0);

/// A stage's user data as stage A left it: its user data and flattened user data words
/// follow, then where each of its buffers is in the room for constants (~0u: not there),
/// rounded up to 8 bytes
struct PipeView {
    const Shader::Info* info;
    u64 pgm_base;
    u32 user_data_size;
    u32 flat_size;
    u32 num_consts;
    u32 pad;
};
static_assert(sizeof(PipeView) % 8 == 0);

u32 PipeViewWords(const Shader::Info& info, bool consts) {
    const u32 words = info.user_data_count + info.flat_count + (consts ? info.buffer_count : 0);
    return static_cast<u32>(sizeof(PipeView) / sizeof(u32)) + ((words + 1) & ~1u);
}

/// The ranges a draw writes, which its read-only buffers are not copied from
constexpr u32 PipeMaxWritten = 32;
/// The buffers of a draw's stages copied into the room at most
constexpr u32 PipeMaxConsts = 256;

constexpr size_t PipeConstBytes = 16_MB;
/// The largest buffer copied so: the buffer cache's own (BufferCache::STREAM_THRESHOLD)
constexpr u64 PipeConstMax = 16_KB;

} // namespace

bool Rasterizer::OnStageA() const {
    if (!pipe) {
        return false;
    }
    if (pipe_role == 0) {
        if (sthread_get_current_thread_id() == liverpool->GetGpuCommandProcessorThread()) {
            pipe_role = 1;
            // The pipeline cache's notes, in order with what stage B records
            Instance::SetThreadNoteForward(PipeNote, const_cast<Rasterizer*>(this));
        } else {
            pipe_role = 2;
        }
    }
    return pipe_role == 1;
}

void Rasterizer::PipeStart() {
    pipe = draw_ring_new(PipeRingBytes);
    gpu.pipe_on = pipe != nullptr;
    if (!pipe) {
        LOG_WARNING(Render_Vulkan, "Draw pipe: no ring to be had, off");
        return;
    }
    retro_atomic_int_init(&pipe_done, 0);
    if (!retro_eventcount_init_lock_free(&pipe_done_ec)) {
        LOG_WARNING(Render_Vulkan, "Draw pipe: no lock-free wait to be had, off");
        draw_ring_free(pipe);
        pipe = nullptr;
        gpu.pipe_on = 0;
        return;
    }
    pipe_regs = new AmdGpu::Regs{};
    pipe_targets = new target_addrs_t;
    target_addrs_init(pipe_targets);
    pipe_writes = new pending_writes_t;
    pending_writes_init(pipe_writes);
    pipe_labels = new pending_labels_t;
    pending_labels_init(pipe_labels);
    // The room for constants: mapped, else the draws bind their buffers as before
    pipe_consts_buffer = new VideoCore::Buffer(instance, 0, PipeConstBytes,
                                               VideoCore::MemoryType::Stream, "DrawPipeConstants");
    if (pipe_consts_buffer->mapped_data) {
        pipe_consts = const_ring_new(PipeConstBytes);
    }
    if (!pipe_consts) {
        delete pipe_consts_buffer;
        pipe_consts_buffer = nullptr;
    }
    pipe_thread = sthread_create(PipeThread, this);
    if (!pipe_thread) {
        LOG_WARNING(Render_Vulkan, "Draw pipe: no thread to be had, off");
        draw_ring_free(pipe);
        pipe = nullptr;
        gpu.pipe_on = 0;
        retro_eventcount_free(&pipe_done_ec);
        delete pipe_regs;
        pipe_regs = nullptr;
        delete pipe_targets;
        pipe_targets = nullptr;
        return;
    }
    pipe_b_thread = sthread_get_thread_id(pipe_thread);
    // Stage B reads its own copy of the registers, which the first packets fill
    regs_view = pipe_regs;
    pipeline_cache.SetDeferSink(PipeDefer, this);
    liverpool->track_reg_writes = true;
    liverpool->MarkAllRegs();
    LOG_INFO(Render_Vulkan, "Draw pipe: on (each draw on two threads)");
}

void Rasterizer::PipeStop() {
    if (!pipe) {
        return;
    }
    // Stage B records what is left in the ring, then ends
    draw_ring_cancel(pipe);
    sthread_join(pipe_thread);
    pipe_thread = nullptr;
    LOG_INFO(Render_Vulkan,
             "Draw pipe: the ring was full %llu times; the GPU thread waited %llu times for "
             "a write into memory before reading it; %llu small buffers bound from its copies, "
             "%llu not",
             static_cast<unsigned long long>(draw_ring_full_waits(pipe)),
             static_cast<unsigned long long>(pipe_read_waits),
             static_cast<unsigned long long>(pipe_consts_bound),
             static_cast<unsigned long long>(pipe_consts_left));
    draw_ring_free(pipe);
    pipe = nullptr;
    gpu.pipe_on = 0;
    retro_eventcount_free(&pipe_done_ec);
    liverpool->track_reg_writes = false;
    pipeline_cache.SetDeferSink(nullptr, nullptr);
    regs_view = &liverpool->regs;
    delete pipe_regs;
    pipe_regs = nullptr;
    delete pipe_targets;
    pipe_targets = nullptr;
    delete pipe_writes;
    pipe_writes = nullptr;
    delete pipe_labels;
    pipe_labels = nullptr;
    const_ring_free(pipe_consts);
    pipe_consts = nullptr;
    // Stage B is done; what the GPU still reads of the room it finishes first
    scheduler.Finish();
    delete pipe_consts_buffer;
    pipe_consts_buffer = nullptr;
}

void Rasterizer::PipeThread(void* arg) {
    Rasterizer* const self = static_cast<Rasterizer*>(arg);
    thread_name_set("shadPS4:GpuRecorder");
#ifdef __linux__
    retro_atomic_store_release_int(&self->pipe_b_tid, static_cast<int>(gettid()));
#endif
    pipe_role = 2;
    u32 kind = 0;
    u32 words = 0;
    u32 done = 0;
    while (const u32* p = draw_ring_next(self->pipe, &kind, &words)) {
        if (kind == PipeKindRegs) {
            reg_blocks_apply(self->pipe_regs->reg_array, p, words);
        } else {
            PipeFn fn;
            memcpy(&fn, p, sizeof(fn));
            fn(self, p + 2, words - 2);
        }
        draw_ring_done(self->pipe);
        // How far stage B has got, for a read of stage A's that waits on a write before it
        ++done;
        retro_atomic_store_release_int(&self->pipe_done, static_cast<int>(done));
        retro_eventcount_notify(&self->pipe_done_ec);
        if (self->pipe_consts && (done & 31) == 0) {
            const_ring_retire(
                self->pipe_consts,
                [](void* ctx, uint64_t tick) {
                    return static_cast<Rasterizer*>(ctx)->scheduler.IsFree(tick) ? 1 : 0;
                },
                self);
        }
    }
    retro_eventcount_thread_cleanup();
}

void Rasterizer::PipeFlushRegs() {
    if (retro_atomic_exchange_int(&liverpool->gs_rings_written, 0) != 0) {
        liverpool->MarkField(liverpool->regs.vgt_esgs_ring_size);
        liverpool->MarkField(liverpool->regs.vgt_gsvs_ring_size);
    }
    reg_blocks_t& marks = liverpool->reg_writes;
    while (marks.count != 0) {
        constexpr u32 MaxBlocks = DRAW_RING_MAX_WORDS / REG_BLOCK_PACKED_WORDS;
        const u32 blocks = marks.count < MaxBlocks ? marks.count : MaxBlocks;
        u32* const p = draw_ring_begin(pipe, blocks * REG_BLOCK_PACKED_WORDS);
        if (!p) {
            return;
        }
        const size_t packed = reg_blocks_pack(&marks, liverpool->regs.reg_array, p,
                                              blocks * REG_BLOCK_PACKED_WORDS);
        ASSERT(packed == blocks * REG_BLOCK_PACKED_WORDS);
        draw_ring_end(pipe, PipeKindRegs);
        ++pipe_sent;
    }
}

u32* Rasterizer::PipeBegin(PipeFn fn, u32 words) {
    PipeFlushRegs();
    u32* const p = draw_ring_begin(pipe, 2 + words);
    if (!p) {
        return nullptr;
    }
    memcpy(p, &fn, sizeof(fn));
    return p + 2;
}

void Rasterizer::PipeEnd() {
    draw_ring_end(pipe, PipeKindCall);
    ++pipe_sent;
}

void Rasterizer::InOrder(InOrderFn fn, void* ctx, const void* data, u32 words, VAddr write_addr,
                         u64 write_size) {
    if (!OnStageA()) {
        fn(ctx, static_cast<const u32*>(data), words);
        return;
    }
    PipeTouch(data, words * sizeof(u32));
    u32* const p = PipeBegin(
        [](Rasterizer*, const u32* p, u32 w) {
            InOrderFn f;
            void* c;
            memcpy(&f, p, sizeof(f));
            memcpy(&c, p + 2, sizeof(c));
            f(c, p + 4, w - 4);
        },
        4 + words);
    if (!p) {
        return;
    }
    memcpy(p, &fn, sizeof(fn));
    memcpy(p + 2, &ctx, sizeof(ctx));
    if (words) {
        memcpy(p + 4, data, words * sizeof(u32));
    }
    PipeEnd();
    pipe_write_seq = pipe_sent;
    if (write_size) {
        PipeNoteWrite(write_addr, write_size);
    }
}

void Rasterizer::PipeNoteLabel(VAddr addr, u64 value, u32 bytes) {
    if (!pipe_labels || !OnStageA()) {
        return;
    }
    if (bytes == 0) {
        // Its value is not known now: the two words a 64-bit label has
        pending_labels_unknown(pipe_labels, addr, pipe_sent);
        pending_labels_unknown(pipe_labels, addr + 4, pipe_sent);
        return;
    }
    pending_labels_note(pipe_labels, addr, value, bytes, pipe_sent);
}

bool Rasterizer::PipeLabel(VAddr addr, u32* value) const {
    if (!pipe_labels || !OnStageA()) {
        return false;
    }
    return pending_labels_value(pipe_labels, addr,
                                static_cast<u32>(retro_atomic_load_acquire_int(&pipe_done)),
                                value) != 0;
}

void Rasterizer::PipeNoteWrite(VAddr addr, u64 size) {
    const u32 done = static_cast<u32>(retro_atomic_load_acquire_int(&pipe_done));
    if (size == ~u64{0}) {
        // Where is not known: all of it
        pending_writes_note(pipe_writes, 0, ~u64{0} >> 1, pipe_sent, done);
        return;
    }
    pending_writes_note(pipe_writes, addr, size, pipe_sent, done);
}

void Rasterizer::PipeNote(void* ctx, const char* what, u64 a, u64 b, u64 c, u64 d) {
    Rasterizer* const self = static_cast<Rasterizer*>(ctx);
    u32* const p = self->PipeBegin(
        [](Rasterizer* self, const u32* p, u32) {
            const char* w;
            u64 v[4];
            memcpy(&w, p, sizeof(w));
            memcpy(v, p + 2, sizeof(v));
            self->instance.Note(w, v[0], v[1], v[2], v[3]);
        },
        10);
    if (!p) {
        return;
    }
    const u64 v[4] = {a, b, c, d};
    memcpy(p, &what, sizeof(what));
    memcpy(p + 2, v, sizeof(v));
    self->PipeEnd();
}

void Rasterizer::PipeDefer(void* ctx, PipelineCache::DeferFn fn, void* a, void* b) {
    Rasterizer* const self = static_cast<Rasterizer*>(ctx);
    if (!self->OnStageA()) {
        self->scheduler.DeferOperation([fn, a, b] { fn(a, b); });
        return;
    }
    // Deferred on stage B, after the draws picked before it, which may use what goes
    u32* const p = self->PipeBegin(
        [](Rasterizer* self, const u32* p, u32) {
            PipelineCache::DeferFn f;
            void* x;
            void* y;
            memcpy(&f, p, sizeof(f));
            memcpy(&x, p + 2, sizeof(x));
            memcpy(&y, p + 4, sizeof(y));
            self->scheduler.DeferOperation([f, x, y] { f(x, y); });
        },
        6);
    if (!p) {
        return;
    }
    memcpy(p, &fn, sizeof(fn));
    memcpy(p + 2, &a, sizeof(a));
    memcpy(p + 4, &b, sizeof(b));
    self->PipeEnd();
}

bool Rasterizer::PipeMaySkip(void* arg) {
    // TargetsDrawnLastFrame, by the targets' addresses and stage A's count of the frames
    Rasterizer* const self = static_cast<Rasterizer*>(arg);
    const AmdGpu::Regs& regs = self->liverpool->regs;
    bool any = false;
    bool all = true;
    if (regs.color_control.mode != AmdGpu::ColorControl::OperationMode::Disable) {
        for (s32 cb = 0; cb < AmdGpu::NUM_COLOR_BUFFERS; ++cb) {
            const AmdGpu::ColorBuffer& col_buf = regs.color_buffers[cb];
            if (col_buf && regs.color_target_mask.GetMask(cb)) {
                any = true;
                all &= target_addrs_recurring_draw(self->pipe_targets, col_buf.Address(),
                                                   self->gpu.pipe_frame) != 0;
            }
        }
    }
    if (regs.depth_buffer.DepthValid()) {
        any = true;
        all &= target_addrs_recurring_draw(self->pipe_targets, regs.depth_buffer.DepthAddress(),
                                           self->gpu.pipe_frame) != 0;
    } else if (regs.depth_buffer.StencilValid()) {
        any = true;
        all &= target_addrs_recurring_draw(self->pipe_targets, regs.depth_buffer.StencilAddress(),
                                           self->gpu.pipe_frame) != 0;
    }
    return any && all;
}

void Rasterizer::PipeMarkTargets() {
    const AmdGpu::Regs& regs = liverpool->regs;
    u64 addrs[AmdGpu::NUM_COLOR_BUFFERS + 1]{};
    if (regs.color_control.mode != AmdGpu::ColorControl::OperationMode::Disable) {
        for (s32 cb = 0; cb < AmdGpu::NUM_COLOR_BUFFERS; ++cb) {
            const AmdGpu::ColorBuffer& col_buf = regs.color_buffers[cb];
            if (col_buf && regs.color_target_mask.GetMask(cb)) {
                addrs[cb] = col_buf.Address();
            }
        }
    }
    if (regs.depth_buffer.DepthValid()) {
        addrs[AmdGpu::NUM_COLOR_BUFFERS] = regs.depth_buffer.DepthAddress();
    } else if (regs.depth_buffer.StencilValid()) {
        addrs[AmdGpu::NUM_COLOR_BUFFERS] = regs.depth_buffer.StencilAddress();
    }
    if (pipe_marked_frame == gpu.pipe_frame && memcmp(addrs, pipe_marked, sizeof(addrs)) == 0) {
        return;
    }
    for (const u64 addr : addrs) {
        if (addr) {
            target_addrs_draw(pipe_targets, addr, gpu.pipe_frame);
        }
    }
    memcpy(pipe_marked, addrs, sizeof(addrs));
    pipe_marked_frame = gpu.pipe_frame;
}

bool Rasterizer::PipeReached(u32 seq) const {
    const u32 done = static_cast<u32>(retro_atomic_load_acquire_int(&pipe_done));
    return static_cast<s32>(done - seq) >= 0;
}

void Rasterizer::PipeWaitReached(u32 seq) {
    if (PipeReached(seq)) {
        return;
    }
    ++pipe_read_waits;
    for (;;) {
        const int key = retro_eventcount_prepare_wait(&pipe_done_ec);
        if (PipeReached(seq) || draw_ring_cancelled(pipe)) {
            retro_eventcount_cancel_wait(&pipe_done_ec);
            return;
        }
        retro_eventcount_commit_wait(&pipe_done_ec, key);
    }
}

void Rasterizer::BeforeMemoryRead() {
    // Before stage A reads the game's memory where an earlier write of the stream may land
    // (CondExec): every write sent so far done by stage B
    if (OnStageA()) {
        PipeWaitReached(pipe_write_seq);
    }
}

void Rasterizer::PipeWaitDone(retro_atomic_int_t* done) {
    for (;;) {
        const int key = retro_eventcount_prepare_wait(&pipe_done_ec);
        if (retro_atomic_load_acquire_int(done) != 0) {
            retro_eventcount_cancel_wait(&pipe_done_ec);
            return;
        }
        retro_eventcount_commit_wait(&pipe_done_ec, key);
    }
}

void Rasterizer::PipeWaitWritebacks(VAddr addr, u64 size) {
    if (!buffer_cache.WritebackLanding(addr, size)) {
        return;
    }
    retro_atomic_int_t done;
    retro_atomic_int_init(&done, 0);
    retro_atomic_int_t* const done_ptr = &done;
    u32* const p = PipeBegin(
        [](Rasterizer* self, const u32* p, u32) {
            VAddr a;
            u64 s;
            retro_atomic_int_t* d;
            memcpy(&a, p, sizeof(a));
            memcpy(&s, p + 2, sizeof(s));
            memcpy(&d, p + 4, sizeof(d));
            self->buffer_cache.WaitWritebacks(a, s, true);
            retro_atomic_store_release_int(d, 1);
            retro_eventcount_notify(&self->pipe_done_ec);
        },
        6);
    if (!p) {
        return;
    }
    memcpy(p, &addr, sizeof(addr));
    memcpy(p + 2, &size, sizeof(size));
    memcpy(p + 4, &done_ptr, sizeof(done_ptr));
    PipeEnd();
    PipeWaitDone(&done);
}

bool Rasterizer::PipePickReadMemory(const Pipeline& pipeline) {
    const Shader::Info* const* stages = nullptr;
    const u32 num_stages = pipeline.GetStages(&stages);
    for (u32 i = 0; i < num_stages; ++i) {
        const Shader::Info* const info = stages[i];
        if (info &&
            (info->walker || info->has_fetch_shader || info->tess_consts_dword_offset >= 0)) {
            return true;
        }
    }
    return false;
}

const ComputePipeline* Rasterizer::DispatchPipeline() {
    if (pipe_has_picked) {
        return static_cast<const ComputePipeline*>(pipe_picked);
    }
    return pipeline_cache.GetComputePipeline();
}

void Rasterizer::PipeWork(PipeWorkKind kind, bool is_indexed, u32 index_offset, VAddr arg_address,
                          u32 offset, u32 stride, u32 max_count, VAddr count_address,
                          u16 vertex_sgpr, u16 instance_sgpr) {
    // The pipeline, picked here from Liverpool's registers: none for a draw that is something
    // else (FilterDraw does it on stage B, from the same registers)
    const auto pick = [&]() -> const Pipeline* {
        if (kind == PipeWorkKind::Draw || kind == PipeWorkKind::DrawIndirect) {
            if (ClassifyDraw(liverpool->regs) != SpecialDraw::None) {
                return nullptr;
            }
            DrawIndirectParams params{};
            if (kind == PipeWorkKind::DrawIndirect) {
                params.vertex_sgpr_offset = vertex_sgpr;
                params.instance_sgpr_offset = instance_sgpr;
                params.is_indirect = true;
            }
            const GraphicsPipeline* graphics =
                pipeline_cache.GetGraphicsPipeline(params, PipeMaySkip, this);
            if (graphics) {
                PipeMarkTargets();
            }
            return graphics;
        }
        return pipeline_cache.GetComputePipeline();
    };
    // A pick may read the game's memory (its stages' resource tables, its vertex buffers'
    // V#s), where a copy sent before may still have to land: then, if the pipeline picked
    // did read it, the copy is waited for and the pick made again. A pick that read nothing
    // there (no table walked, no V# read through a pointer) waits for nothing.
    const bool copy_pending = !PipeReached(pipe_copy_seq);
    const Pipeline* pipeline = pick();
    if (copy_pending && pipeline && PipePickReadMemory(*pipeline)) {
        PipeWaitReached(pipe_copy_seq);
        pipeline = pick();
    }

    // Its stages' user data as the pick left them: stage B reads them where they lie
    const Shader::Info* const* stages = nullptr;
    const u32 num_stages = pipeline ? pipeline->GetStages(&stages) : 0;

    // What it writes of the game's memory: not to be read for it, nor for the work after it
    // until stage B has recorded it
    VAddr written[PipeMaxWritten * 2];
    u32 num_written = 0;
    bool consts = pipe_consts != nullptr;
    for (u32 i = 0; i < num_stages; ++i) {
        if (!stages[i]) {
            continue;
        }
        for (const Shader::BufferResource& desc : stages[i]->Buffers()) {
            if (!desc.is_written || desc.IsSpecial()) {
                continue;
            }
            const AmdGpu::Buffer vsharp = desc.GetSharp(*stages[i]);
            if (vsharp.base_address == 0 || vsharp.GetSize() == 0) {
                continue;
            }
            if (num_written == PipeMaxWritten) {
                consts = false;
                break;
            }
            written[num_written * 2] = vsharp.base_address;
            written[num_written * 2 + 1] = vsharp.base_address + vsharp.GetSize();
            ++num_written;
        }
    }

    // Its small read-only buffers copied into the room now, before the packet is begun (the
    // copy reads the game's memory): where each went, for the packet
    u32 const_offsets[PipeMaxConsts];
    u32 num_consts = 0;
    if (consts) {
        for (u32 i = 0; i < num_stages; ++i) {
            if (stages[i]) {
                num_consts += stages[i]->buffer_count;
            }
        }
        consts = num_consts <= PipeMaxConsts;
    }
    if (consts) {
        u32 at = 0;
        for (u32 i = 0; i < num_stages; ++i) {
            if (stages[i]) {
                PipeCopyConstants(*stages[i], const_offsets + at, written, num_written);
                at += stages[i]->buffer_count;
            }
        }
    }

    u32 words = static_cast<u32>(sizeof(PipeWorkPacket) / sizeof(u32));
    u32 num_views = 0;
    for (u32 i = 0; i < num_stages; ++i) {
        if (stages[i]) {
            words += PipeViewWords(*stages[i], consts);
            ++num_views;
        }
    }
    ASSERT_MSG(num_views <= Shader::MaxUdViews && words <= DRAW_RING_MAX_WORDS - 2,
               "Draw pipe: a draw of %u stages and %u words", num_views, words);

    u32* const p = PipeBegin(PipeRunWork, words);
    if (!p) {
        return;
    }
    PipeWorkPacket* const w = reinterpret_cast<PipeWorkPacket*>(p);
    w->kind = static_cast<u32>(kind);
    w->is_indexed = is_indexed;
    w->index_offset = index_offset;
    w->offset = offset;
    w->stride = stride;
    w->max_count = max_count;
    w->vertex_sgpr = vertex_sgpr;
    w->instance_sgpr = instance_sgpr;
    w->num_views = num_views;
    w->arg_address = arg_address;
    w->count_address = count_address;
    w->pipeline = pipeline;
    w->pad2 = 0;
    memcpy(w->cb_extent, liverpool->last_cb_extent, sizeof(w->cb_extent));
    w->db_extent = liverpool->last_db_extent;
    w->pad = 0;
    if (kind == PipeWorkKind::Dispatch || kind == PipeWorkKind::DispatchIndirect) {
        memcpy(&w->cs, &liverpool->GetCsRegs(), sizeof(w->cs));
    }
    u32* q = p + sizeof(PipeWorkPacket) / sizeof(u32);
    u32 const_at = 0;
    for (u32 i = 0; i < num_stages; ++i) {
        const Shader::Info* const info = stages[i];
        if (!info) {
            continue;
        }
        PipeView v;
        v.info = info;
        v.pgm_base = info->pgm_base;
        v.user_data_size = info->user_data_count;
        v.flat_size = info->flat_count;
        v.num_consts = consts ? info->buffer_count : 0;
        v.pad = 0;
        memcpy(q, &v, sizeof(v));
        u32* const data = q + sizeof(PipeView) / sizeof(u32);
        if (v.user_data_size) {
            memcpy(data, info->user_data, v.user_data_size * sizeof(u32));
        }
        if (v.flat_size) {
            memcpy(data + v.user_data_size, info->flat, v.flat_size * sizeof(u32));
        }
        if (v.num_consts) {
            memcpy(data + v.user_data_size + v.flat_size, const_offsets + const_at,
                   v.num_consts * sizeof(u32));
            const_at += v.num_consts;
        }
        q += PipeViewWords(*info, consts);
    }
    w->uses_consts = consts;
    w->const_end = consts ? const_ring_head(pipe_consts) : 0;
    PipeEnd();
    for (u32 i = 0; i < num_written; ++i) {
        PipeNoteWrite(written[i * 2], written[i * 2 + 1] - written[i * 2]);
    }
}

void Rasterizer::PipeCopyConstants(const Shader::Info& info, u32* offsets, const VAddr* written,
                                   u32 num_written) {
    // As the buffer cache's own copy of a small read-only buffer into its stream buffer
    // (ObtainBuffer), but here: stage B's state of the memory as stage B would find it, the
    // GPU having written none of it, nor a write sent before it still to be done
    const u64 storage_align = instance.StorageMinAlignment();
    const u64 uniform_align = instance.UniformMinAlignment();
    const u64 alignment = storage_align > uniform_align ? storage_align : uniform_align;
    const u32 done = static_cast<u32>(retro_atomic_load_acquire_int(&pipe_done));
    u32 index = 0;
    for (const Shader::BufferResource& desc : info.Buffers()) {
        u32& out = offsets[index++];
        out = ~0u;
        if (desc.is_written || desc.IsSpecial()) {
            continue;
        }
        const AmdGpu::Buffer vsharp = desc.GetSharp(info);
        if (vsharp.base_address == 0 || vsharp.GetSize() == 0) {
            continue;
        }
        const u64 size = memory->ClampRangeSize(vsharp.base_address, vsharp.GetSize());
        if (size == 0 || size > PipeConstMax) {
            continue;
        }
        const VAddr addr = vsharp.base_address;
        bool overlaps = false;
        for (u32 i = 0; i < num_written && !overlaps; ++i) {
            overlaps = addr < written[i * 2 + 1] && addr + size > written[i * 2];
        }
        if (overlaps || buffer_cache.IsRegionGpuModified(addr, size) ||
            pending_writes_overlap(pipe_writes, addr, size, done)) {
            ++pipe_consts_left;
            continue;
        }
        size_t at = 0;
        if (!const_ring_alloc(pipe_consts, size, alignment, &at)) {
            ++pipe_consts_left;
            continue;
        }
        memory->CopySparseMemory(addr, pipe_consts_buffer->mapped_data + at, size);
        pipe_consts_buffer->Flush(at, size);
        out = static_cast<u32>(at);
        ++pipe_consts_bound;
    }
}

void Rasterizer::PipeRunWork(Rasterizer* self, const u32* p, u32) {
    const PipeWorkPacket* const w = reinterpret_cast<const PipeWorkPacket*>(p);
    // The stages read their user data from the packet, the targets' size hints and the
    // compute registers too
    const u32* q = p + sizeof(PipeWorkPacket) / sizeof(u32);
    for (u32 i = 0; i < w->num_views; ++i) {
        PipeView v;
        memcpy(&v, q, sizeof(v));
        const u32* const data = q + sizeof(PipeView) / sizeof(u32);
        Shader::ud_views[i] = Shader::UdView{
            v.info,
            data,
            v.user_data_size,
            data + v.user_data_size,
            v.flat_size,
            static_cast<VAddr>(v.pgm_base),
            v.num_consts ? data + v.user_data_size + v.flat_size : nullptr};
        q = data + ((v.user_data_size + v.flat_size + v.num_consts + 1) & ~1u);
    }
    Shader::num_ud_views = w->num_views;
    self->cb_extent_view = w->cb_extent;
    self->db_extent_view = &w->db_extent;
    self->pipe_picked = w->pipeline;
    self->pipe_has_picked = true;
    switch (static_cast<PipeWorkKind>(w->kind)) {
    case PipeWorkKind::Draw:
        self->Draw(w->is_indexed != 0, w->index_offset);
        break;
    case PipeWorkKind::DrawIndirect:
        self->DrawIndirect(w->is_indexed != 0, w->arg_address, w->offset, w->stride, w->max_count,
                           w->count_address, w->vertex_sgpr, w->instance_sgpr);
        break;
    case PipeWorkKind::Dispatch:
        self->cs_regs_view = &w->cs;
        self->DispatchDirect();
        break;
    case PipeWorkKind::DispatchIndirect:
        self->cs_regs_view = &w->cs;
        self->DispatchIndirect(w->arg_address, w->offset, w->stride);
        break;
    }
    if (w->uses_consts) {
        // The room it read is given back once the GPU is done with what was recorded
        const_ring_used(self->pipe_consts, self->scheduler.CurrentTick(),
                        static_cast<size_t>(w->const_end));
    }
    self->cs_regs_view = nullptr;
    self->pipe_has_picked = false;
    self->pipe_picked = nullptr;
    Shader::num_ud_views = 0;
}

Rasterizer* Rasterizer::FromGpu(gpu_rasterizer_t* r) {
    return reinterpret_cast<Rasterizer*>(reinterpret_cast<char*>(r) - offsetof(Rasterizer, gpu));
}

const Rasterizer* Rasterizer::FromGpu(const gpu_rasterizer_t* r) {
    return reinterpret_cast<const Rasterizer*>(reinterpret_cast<const char*>(r) -
                                               offsetof(Rasterizer, gpu));
}

} // namespace Vulkan

// The rasterizer as the rest of the core calls it (video_core/gpu_backend.h): each entry
// point is the method of the same name

using Vulkan::Rasterizer;

extern "C" {

void gpu_vk_rasterizer_describe_progress(const gpu_rasterizer_t* r, char* text, size_t size) {
    Rasterizer::FromGpu(r)->DescribeProgress(text, size);
}

void gpu_vk_rasterizer_draw(gpu_rasterizer_t* r, int is_indexed, uint32_t index_offset) {
    Rasterizer::FromGpu(r)->Draw(is_indexed != 0, index_offset);
}

void gpu_vk_rasterizer_draw_indirect(gpu_rasterizer_t* r, int is_indexed, uint64_t arg_address,
                                     uint32_t offset, uint32_t size, uint32_t max_count,
                                     uint64_t count_address, uint16_t vertex_sgpr_offset,
                                     uint16_t instance_sgpr_offset) {
    Rasterizer::FromGpu(r)->DrawIndirect(is_indexed != 0, arg_address, offset, size, max_count,
                                         count_address, vertex_sgpr_offset, instance_sgpr_offset);
}

void gpu_vk_rasterizer_dispatch_direct(gpu_rasterizer_t* r) {
    Rasterizer::FromGpu(r)->DispatchDirect();
}

void gpu_vk_rasterizer_dispatch_indirect(gpu_rasterizer_t* r, uint64_t address, uint32_t offset,
                                         uint32_t size) {
    Rasterizer::FromGpu(r)->DispatchIndirect(address, offset, size);
}

void gpu_vk_rasterizer_marker_begin(gpu_rasterizer_t* r, const char* text, int from_guest) {
    Rasterizer::FromGpu(r)->ScopeMarkerBegin(text, from_guest != 0);
}

void gpu_vk_rasterizer_marker_end(gpu_rasterizer_t* r, int from_guest) {
    Rasterizer::FromGpu(r)->ScopeMarkerEnd(from_guest != 0);
}

void gpu_vk_rasterizer_marker_insert_color(gpu_rasterizer_t* r, const char* text, uint32_t color,
                                           int from_guest) {
    Rasterizer::FromGpu(r)->ScopedMarkerInsertColor(text, color, from_guest != 0);
}

void gpu_vk_rasterizer_fill_buffer(gpu_rasterizer_t* r, uint64_t address, uint32_t num_bytes,
                                   uint32_t value, int is_gds) {
    Rasterizer::FromGpu(r)->FillBuffer(address, num_bytes, value, is_gds != 0);
}

void gpu_vk_rasterizer_copy_buffer(gpu_rasterizer_t* r, uint64_t dst, uint64_t src,
                                   uint32_t num_bytes, int dst_gds, int src_gds) {
    Rasterizer::FromGpu(r)->CopyBuffer(dst, src, num_bytes, dst_gds != 0, src_gds != 0);
}

void gpu_vk_rasterizer_map_memory(gpu_rasterizer_t* r, uint64_t address, uint64_t size) {
    Rasterizer::FromGpu(r)->MapMemory(address, size);
}

void gpu_vk_rasterizer_register_memory(gpu_rasterizer_t* r, uint64_t address, uint64_t size) {
    Rasterizer::FromGpu(r)->RegisterMemory(address, size);
}

void gpu_vk_rasterizer_unmap_memory(gpu_rasterizer_t* r, uint64_t address, uint64_t size) {
    Rasterizer::FromGpu(r)->UnmapMemory(address, size);
}

void gpu_vk_rasterizer_finish(gpu_rasterizer_t* r) {
    Rasterizer::FromGpu(r)->Finish();
}

void gpu_vk_rasterizer_on_submit(gpu_rasterizer_t* r) {
    Rasterizer::FromGpu(r)->OnSubmit();
}

void gpu_vk_rasterizer_on_fence(gpu_rasterizer_t* r) {
    Rasterizer::FromGpu(r)->OnFence();
}

void gpu_vk_rasterizer_before_memory_read(gpu_rasterizer_t* r) {
    Rasterizer::FromGpu(r)->BeforeMemoryRead();
}

void gpu_vk_rasterizer_pipe_note_label(gpu_rasterizer_t* r, uint64_t address, uint64_t value,
                                       uint32_t bytes) {
    Rasterizer::FromGpu(r)->PipeNoteLabel(address, value, bytes);
}

void gpu_vk_rasterizer_in_order(gpu_rasterizer_t* r, gpu_in_order_fn fn, void* ctx,
                                const void* data, uint32_t words, uint64_t write_address,
                                uint64_t write_size) {
    Rasterizer::FromGpu(r)->InOrder(fn, ctx, data, words, write_address, write_size);
}

uint32_t gpu_vk_rasterizer_read_data_from_gds(gpu_rasterizer_t* r, uint32_t gds_offset) {
    return Rasterizer::FromGpu(r)->ReadDataFromGds(gds_offset);
}

int gpu_vk_rasterizer_invalidate_memory(gpu_rasterizer_t* r, uint64_t address, uint64_t size,
                                        int assume_locks) {
    return Rasterizer::FromGpu(r)->InvalidateMemory(address, size, assume_locks != 0);
}

int gpu_vk_rasterizer_on_write_fault(gpu_rasterizer_t* r, uint64_t address, uint64_t size,
                                     int assume_locks) {
    return Rasterizer::FromGpu(r)->OnWriteFault(address, size, assume_locks != 0);
}

int gpu_vk_rasterizer_read_memory(gpu_rasterizer_t* r, uint64_t address, uint64_t size,
                                  int assume_locks) {
    return Rasterizer::FromGpu(r)->ReadMemory(address, size, assume_locks != 0);
}

int gpu_vk_rasterizer_is_mapped(gpu_rasterizer_t* r, uint64_t address, uint64_t size) {
    return Rasterizer::FromGpu(r)->IsMapped(address, size);
}

int gpu_vk_rasterizer_touches_mapped(gpu_rasterizer_t* r, uint64_t address, uint64_t size) {
    return Rasterizer::FromGpu(r)->TouchesMapped(address, size);
}

uint64_t gpu_vk_rasterizer_flush(gpu_rasterizer_t* r) {
    return Rasterizer::FromGpu(r)->Flush();
}

int gpu_vk_rasterizer_pipe_label(const gpu_rasterizer_t* r, uint64_t address, uint32_t* value) {
    return Rasterizer::FromGpu(r)->PipeLabel(address, value);
}

int gpu_vk_rasterizer_pipe_on_stage_a(const gpu_rasterizer_t* r) {
    return Rasterizer::FromGpu(r)->PipeOnStageA();
}

int gpu_vk_rasterizer_occlusion_dump(gpu_rasterizer_t* r, uint64_t address, uint32_t pairs) {
    return Rasterizer::FromGpu(r)->OcclusionDump(address, pairs);
}

uintptr_t gpu_vk_rasterizer_gpu_thread(gpu_rasterizer_t* r) {
    return Rasterizer::FromGpu(r)->GetGpuCommandProcessorThread();
}

uint32_t gpu_vk_rasterizer_gpu_thread_id(gpu_rasterizer_t* r) {
#ifdef __linux__
    return Rasterizer::FromGpu(r)->GetGpuCommandProcessorThreadId();
#else
    (void)r;
    return 0;
#endif
}

#define GPU_VK_RASTERIZER_ENTRY_VOID(name, parameters, arguments) gpu_vk_rasterizer_##name,
#define GPU_VK_RASTERIZER_ENTRY(result, name, parameters, arguments) gpu_vk_rasterizer_##name,
// clang-format off
const gpu_rasterizer_ops_t gpu_vk_rasterizer_ops = {
    GPU_RASTERIZER_VOID_ENTRIES(GPU_VK_RASTERIZER_ENTRY_VOID)
    GPU_RASTERIZER_VALUE_ENTRIES(GPU_VK_RASTERIZER_ENTRY)
};
// clang-format on
#undef GPU_VK_RASTERIZER_ENTRY_VOID
#undef GPU_VK_RASTERIZER_ENTRY

} // extern "C"
