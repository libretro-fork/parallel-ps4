// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <bit>
#include <ranges>

#include <file/file_path.h>
#include <retro_miscellaneous.h>

#include "common/arch.h"
#include "common/backing_lend.h"
#include "common/hash.h"
#include "common/io_file.h"
#include "common/path_util.h"
#include "common/signal_context.h"
#include "common/string_util.h"
#include "common/thread_name.h"
#include "core/emulator_settings.h"
#include "core/memory.h"
#include "core/signals.h"
#include "shader_recompiler/backend/spirv/emit_spirv.h"
#include "shader_recompiler/frontend/fetch_shader.h"
#include "shader_recompiler/frontend/gcn_decode.h"
#include "shader_recompiler/info.h"
#include "shader_recompiler/recompiler.h"
#include "shader_recompiler/runtime_info.h"
#include "video_core/amdgpu/blend.h"
#include "video_core/amdgpu/liverpool.h"
#include "video_core/amdgpu/sample_locs.h"
#include "video_core/cache_storage.h"
#include "video_core/renderer_vulkan/liverpool_to_vk.h"
#include "video_core/renderer_vulkan/pipeline_cache_blob.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_pipeline_serialization.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/renderer_vulkan/vk_shader_util.h"

#if defined(__aarch64__) && defined(__linux__)
#include <ucontext.h>
#endif

namespace Vulkan {

// What the compiler thread is handed, and gives back. Made when a draw finds something
// missing, which is when a compile would have allocated anyway.
enum class PipelineCache::JobKind : u8 {
    Discover,    // a shader not seen before: its walker (gcn_snapshot_t)
    Program,     // its translation, permutation 0
    Permutation, // another permutation of a translated shader
    Check,       // a permutation the cache gave, translated again to be compared
    Graphics,    // a graphics pipeline, from shaders all translated
};

struct PipelineCache::CompileJob {
    mpsc_stack_node_t node; // first: the stacks link jobs through it
    using Kind = JobKind;
    Kind kind{};

    // Discover, Program, Permutation, Check: the shader, with the user data copied as the draw
    // had it, and its code where the game has it (not copied). The binary info that follows
    // the code, with the hash and CRC the draw saw, is looked at before and after the
    // translation, through the backing page table (CodeUnchanged): code the game reused
    // meanwhile is not translated, or what was made from it is thrown away, and the job goes
    // again at a later draw.
    Shader::HwStage hw_stage{};
    Shader::SwStage sw_stage{};
    u32 user_data[Shader::ShaderParams::NumShaderUserData]{};
    std::span<const u32> code;
    /// The same code by the memory behind the game's address, which is never protected, or
    /// where that is not in one piece put together in code_joined: what the compiler thread
    /// reads (common/backing_lend.h). Empty until it is put together, by that thread.
    std::span<const u32> code_lent;
    std::vector<u32> code_joined;
    /// A geometry shader's copy shader, copied at the draw: runtime has it from here
    std::vector<u32> copy_shader;
    VAddr code_info{};
    u64 code_hash{};
    u32 code_crc{};
    // The code is the core's own, in none of the game's memory (sceGnmSetEmbeddedVsShader's
    // fullscreen triangle): it cannot change, and the game's memory has nothing to compare
    bool code_static{};
    bool code_changed{};

    // What the translation reads of the game's memory, taken at the draw (CaptureSnapshot)
    gcn_snapshot_t snapshot{};
    std::vector<u32> snap_flat;
    Shader::Gcn::FetchShaderData snap_fetch{};
    Common::SmallVector<gcn_snapshot_read_t, 40> snap_reads; // attributes and the tess V#
    gcn_tess_constants_t snap_tess{};
    /// The walker the snapshot was taken with (shared, so lent): a translation that makes another
    /// (it should not) was made from a flat buffer of another layout, and is not used
    const srt_walker_t* snap_walker{};
    bool stale{};
    /// Discover: the translation went on to the end (gcn_snapshot_t::finished), and the job has
    /// made the program as a Program job does
    bool finished{};
    /// Discover: it found where the tessellation constants are, and stopped for their values
    /// (gcn_snapshot_t::tess_wanted)
    bool tess_wanted{};
    u64 hash{};
    size_t perm_idx{};
    Shader::RuntimeInfo runtime{};
    gcn_bindings_t start{};

    // Program: the translated program. Permutation: the module.
    /// Owned by the job until filed
    Program* program{};
    ShaderModuleHandle module{};

    // Check: what the cache kept, and what the translation made (in fresh, where Permutation has
    // its description, too large for the stack)
    const srt_walker_t* kept_walker{};
    u32 kept_flatbuf_dw{};
    u32 kept_resources[4]{};
    bool kept_dma{};
    Shader::Info fresh;
    bool same_spv{}, same_walker{}, same_resources{};

    // Graphics: the key, and copies of the stages as the draw had them, with the vertex
    // buffers' V#s
    gcn_snapshot_t stage_snapshots[MaxShaderStages]{};
    GraphicsPipelineKey key{};
    u64 key_hash{};
    Shader::Info stage_infos[MaxShaderStages]{};
    bool has_stage[MaxShaderStages]{};
    u32 stage_user_data[MaxShaderStages][Shader::ShaderParams::NumShaderUserData]{};
    Shader::RuntimeInfo runtimes[MaxShaderStages]{};
    Shader::Gcn::FetchShaderData fetch{};
    bool has_fetch{};
    ShaderModuleHandle modules[MaxShaderStages]{};
    GraphicsPipeline* pipeline{};
    GraphicsPipeline::SerializationSupport sdata{};

    ~CompileJob() {
        delete program;
    }

    Shader::ShaderParams Params() const {
        return {.user_data =
                    std::span<const u32, Shader::ShaderParams::NumShaderUserData>{user_data},
                .code = code,
                .hash = hash};
    }
};

using Shader::HwStage;
using Shader::SwStage;

constexpr static u32 SpirvVersion1_6 = 0x00010600U;

constexpr static VkDescriptorPoolSize DescriptorHeapSizes[] = {
    {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 512}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 8192},
    {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 8192}, {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1024},
    {VK_DESCRIPTOR_TYPE_SAMPLER, 1024},
};

static u32 MapOutputs(u8 (*outputs)[4], const AmdGpu::VsOutputControl& ctl) {
    u32 num_outputs = 0;

    if (ctl.vs_out_misc_enable) {
        u8* const misc_vec = outputs[num_outputs++];
        misc_vec[0] = ctl.use_vtx_point_size ? IR_OUTPUT_POINT_SIZE : IR_OUTPUT_NONE;
        misc_vec[1] = ctl.use_vtx_edge_flag
                          ? IR_OUTPUT_EDGE_FLAG
                          : (ctl.use_vtx_gs_cut_flag ? IR_OUTPUT_GS_CUT_FLAG : IR_OUTPUT_NONE);
        misc_vec[2] =
            ctl.use_vtx_kill_flag
                ? IR_OUTPUT_KILL_FLAG
                : (ctl.use_vtx_render_target_idx ? IR_OUTPUT_RENDER_TARGET_INDEX : IR_OUTPUT_NONE);
        misc_vec[3] = ctl.use_vtx_viewport_idx ? IR_OUTPUT_VIEWPORT_INDEX : IR_OUTPUT_NONE;
    }

    // Then two of clip and cull distances
    const bool has_distances[] = {ctl.vs_out_ccdist0_enable != 0, ctl.vs_out_ccdist1_enable != 0};
    for (u32 i = 0; i < 8; ++i) {
        if (!has_distances[i / 4]) {
            continue;
        }
        outputs[num_outputs][i % 4] = ctl.IsClipDistEnabled(i)   ? IR_OUTPUT_CLIP_DISTANCE_0 + i
                                      : ctl.IsCullDistEnabled(i) ? IR_OUTPUT_CULL_DISTANCE_0 + i
                                                                 : IR_OUTPUT_NONE;
        num_outputs += i % 4 == 3;
    }

    return num_outputs;
}

#if defined(ARCH_X86_64) || defined(__linux__)
/// A read of an SRT walker's that faulted (srt_walker.h)
static bool WalkerFault(void* context, void* fault_address) {
    void* const code = Common::GetRip(context);
    srt_fault_t fault;
    const srt_fault_action action = srt_shared_walkers_fault(code, &fault);
    if (action == SRT_FAULT_REFUSED) {
        return false;
    }
#ifdef ARCH_X86_64
    if (action == SRT_FAULT_SKIP) {
        Common::SkipRead(context,
                         fault.target == SRT_FAULT_RDI   ? Common::WalkerRegister::Rdi
                         : fault.target == SRT_FAULT_R10 ? Common::WalkerRegister::R10
                                                         : Common::WalkerRegister::Xmm0,
                         fault.length);
    }
    if (fault.is_first || action == SRT_FAULT_CHANGED) {
        LOG_WARNING(Render_Recompiler, "SRT walker at %p: a bad pointer (%p) reads as 0%s", code,
                    fault_address, action == SRT_FAULT_CHANGED ? " from now on" : "");
    }
#else
    auto& machine = static_cast<ucontext_t*>(context)->uc_mcontext;
    machine.regs[0] = 0;
    machine.pc = machine.regs[30];
#endif
    return true;
}
#endif

static void HandleWalkerFaults() {
    srt_shared_walkers_setup([] {
#if defined(ARCH_X86_64) || defined(__linux__)
        // Called after the memory invalidation handler
        Core::Signals::Instance()->RegisterAccessViolationHandler(WalkerFault, 1);
#endif
    });
}

/// gcn_pools_t::read_game
static void ReadGame(uint64_t address, void* out, size_t size) {
    Core::Memory::Instance()->CopySparseMemory(address, static_cast<u8*>(out), size);
}

/// What every stage's runtime info takes from its program's registers
static void BuildCommon(Shader::RuntimeInfo& info, const AmdGpu::ShaderProgram& program) {
    info.props.fp_denorm_mode32 = u8(program.settings.fp_denorm_mode32);
    info.props.fp_denorm_mode16_64 = u8(program.settings.fp_denorm_mode64);
    info.props.fp_round_mode32 = u8(program.settings.fp_round_mode32);
    info.props.fp_round_mode16_64 = u8(program.settings.fp_round_mode64);
    info.props.num_allocated_vgprs = program.NumVgprs();
    info.props.num_user_data = program.settings.num_user_regs;
    info.props.num_input_vgprs = program.settings.vgpr_comp_cnt;
    info.props.dx10_clamp = program.settings.dx10_clamp;
}

/// What is done to the position of the last stage before the rasterizer
template <typename LastStage>
static void PositionInfo(LastStage& stage, const AmdGpu::Regs& regs,
                         const ShaderFrontDevice& front) {
    stage.emulate_depth_negative_one_to_one =
        !front.depth_clip_control &&
        regs.clipper_control.clip_space == AmdGpu::ClipSpace::MinusWToW;
    stage.clip_disable = regs.IsClipDisabled();
    // As amdgpu_viewports has them: with clipping off the viewport is the whole window
    stage.turn_y = front.viewport_y_up &&
                   (stage.clip_disable ||
                    (regs.viewport_control.yscale_enable ? regs.viewports[0].yscale : 1.f) > 0.f);
}

/// The parameters among @attributes (gcn_info_t's loads or stores), a bit each
static u32 ParameterBits(const u8* attributes) {
    u32 bits = 0;
    for (u32 i = 0; i < 32; ++i) {
        bits |= u32(attributes[IR_ATTRIBUTE_PARAMETER_0 + i] != 0) << i;
    }
    return bits;
}

/// The primitive a tessellation's output reaches the geometry shader as
static AmdGpu::PrimitiveType TessellatedPrimitive(AmdGpu::TessellationTopology topology) {
    switch (topology) {
    case AmdGpu::TessellationTopology::Point:
        return AmdGpu::PrimitiveType::PointList;
    case AmdGpu::TessellationTopology::Line:
        return AmdGpu::PrimitiveType::LineList;
    case AmdGpu::TessellationTopology::TriangleCw:
    case AmdGpu::TessellationTopology::TriangleCcw:
        return AmdGpu::PrimitiveType::TriangleList;
    default:
        UNREACHABLE();
    }
}

const Shader::RuntimeInfo& PipelineCache::BuildRuntimeInfo(HwStage stage, SwStage l_stage) {
    Shader::RuntimeInfo& info = runtime_infos[u32(l_stage)];
    const AmdGpu::Regs& regs = liverpool->regs;
    info.Initialize(stage, l_stage);
    info.props.knows_scale = retro_atomic_load_acquire_int(&draws_smaller) != 0;
    switch (stage) {
    case HwStage::Local: {
        BuildCommon(info, regs.ls_program);
        gcn_tess_constants_t tess_constants{};
        const Shader::Info* hull_info = infos[u32(SwStage::TessellationControl)];
        hull_info->ReadTessConstants(tess_constants);
        info.hw.ls.ls_stride = tess_constants.ls_stride;
        break;
    }
    case HwStage::Hull:
        BuildCommon(info, regs.hs_program);
        break;
    case HwStage::Export:
        BuildCommon(info, regs.es_program);
        info.hw.es.vertex_data_size = regs.vgt_esgs_ring_itemsize;
        break;
    case HwStage::Geometry: {
        BuildCommon(info, regs.gs_program);
        info.hw.gs.num_outputs = MapOutputs(info.hw.gs.outputs, regs.vs_output_control);
        info.hw.gs.output_vertices = regs.vgt_gs_max_vert_out;
        info.hw.gs.num_invocations =
            regs.vgt_gs_instance_cnt.IsEnabled() ? regs.vgt_gs_instance_cnt.count : 1;
        if (regs.stage_enable.raw == AmdGpu::ShaderStageEnable::LsHsEsGs) {
            info.hw.gs.in_primitive = u32(TessellatedPrimitive(regs.tess_config.topology));
        } else {
            info.hw.gs.in_primitive = u32(regs.primitive_type);
        }
        for (u32 stream_id = 0; stream_id < GCN_GEOMETRY_STREAMS; ++stream_id) {
            info.hw.gs.out_primitive[stream_id] =
                u32(regs.vgt_gs_out_prim_type.GetPrimitiveType(stream_id));
        }
        info.hw.gs.in_vertex_data_size = regs.vgt_esgs_ring_itemsize;
        info.hw.gs.out_vertex_data_size = regs.vgt_gs_vert_itemsize[0];
        info.hw.gs.gs_scenario = u32(regs.vgt_gs_mode.mode);
        if (front.stages_meet) {
            // Both are bound before it (RefreshGraphicsStages). The vertex shader's own: of a
            // tessellation's stages, the last
            const Shader::Info* const before = infos[u32(SwStage::TessellationEval)]
                                                   ? infos[u32(SwStage::TessellationEval)]
                                                   : infos[u32(SwStage::Vertex)];
            const Shader::Info* const pixel = infos[u32(SwStage::Fragment)];
            info.hw.gs.absent_parameters = ~ParameterBits(before->stores);
            info.hw.gs.extra_parameters = pixel ? ParameterBits(pixel->loads) : 0;
            PositionInfo(info.hw.gs, regs, front);
        }
        const Shader::ShaderParams params_vc = AmdGpu::GetParams(regs.vs_program);
        info.hw.gs.copy_code = params_vc.code.data();
        info.hw.gs.copy_word_count = params_vc.code.size();
        info.hw.gs.copy_hash = params_vc.hash;
        DumpShader(params_vc.code, params_vc.hash, Shader::HwStage::Vertex, 0, "copy.bin");
        break;
    }
    case HwStage::Vertex: {
        BuildCommon(info, regs.vs_program);
        info.hw.vs.user_clip_plane_mask = regs.clipper_control.user_clip_plane_enable;
        info.hw.vs.num_outputs = MapOutputs(info.hw.vs.outputs, regs.vs_output_control);
        PositionInfo(info.hw.vs, regs, front);
        info.hw.vs.store_positions = store_positions && l_stage == SwStage::Vertex;
        break;
    }
    case HwStage::Fragment: {
        BuildCommon(info, regs.ps_program);
        info.hw.fs.enabled_registers = std::bit_cast<u32>(regs.ps_input_ena);
        info.hw.fs.addressed_registers = std::bit_cast<u32>(regs.ps_input_addr);
        info.hw.fs.num_inputs = regs.num_interp;
        info.hw.fs.front_face_all_bits = regs.barycentric_control.front_face_all_bits;
        info.hw.fs.depth_before_shader = regs.depth_shader_control.depth_before_shader;
        info.hw.fs.num_samples =
            regs.ps_input_addr.sample_coverage_ena && regs.ps_input_ena.sample_coverage_ena
                ? regs.aa_config.NumSamples()
                : 1;
        info.hw.fs.z_export_format = u8(regs.z_export_format);
        u8 stencil_ref_export_enable = regs.depth_shader_control.stencil_op_val_export_enable |
                                       regs.depth_shader_control.stencil_test_val_export_enable;
        info.hw.fs.mrtz_mask = regs.depth_shader_control.z_export_enable |
                               (stencil_ref_export_enable << 1) |
                               (regs.depth_shader_control.mask_export_enable << 2) |
                               (regs.depth_shader_control.coverage_to_mask_enable << 3);
        // The console tests depth and stencil before the pixel shader when Z_ORDER asks for it, so
        // a fragment that fails never runs. A shader that writes storage needs to be told so
        // here, or the writes of failing fragments land too (the deferred decals of Shadow of the
        // Colossus painted their whole box into the G-buffer, as its PC port found). Not with a
        // depth, stencil reference or sample mask export, which the tests need.
        {
            const AmdGpu::ZOrder z_order = regs.depth_shader_control.z_order;
            // EXEC_ON_HIER_FAIL and EXEC_ON_NOOP ask for the shader to run even where the
            // tests reject the pixel, for what it writes besides its colour: then it must
            info.hw.fs.early_z =
                (z_order == AmdGpu::ZOrder::EarlyZLateZ || z_order == AmdGpu::ZOrder::EarlyZReZ) &&
                (info.hw.fs.mrtz_mask & 0x7) == 0 && !regs.depth_shader_control.exec_on_hier_fail &&
                !regs.depth_shader_control.exec_on_noop;
        }
        const AmdGpu::BlendControl& cb0_blend = regs.blend_control[0];
        if (cb0_blend.enable) {
            info.hw.fs.dual_source_blending =
                LiverpoolToVK::IsDualSourceBlendFactor(cb0_blend.color_dst_factor) ||
                LiverpoolToVK::IsDualSourceBlendFactor(cb0_blend.color_src_factor);
            if (cb0_blend.separate_alpha_blend) {
                info.hw.fs.dual_source_blending |=
                    LiverpoolToVK::IsDualSourceBlendFactor(cb0_blend.alpha_dst_factor) ||
                    LiverpoolToVK::IsDualSourceBlendFactor(cb0_blend.alpha_src_factor);
            }
        } else {
            info.hw.fs.dual_source_blending = false;
        }
        for (u32 i = 0; i < regs.num_interp; i++) {
            const AmdGpu::PsInputControl& input = regs.ps_inputs[i];
            info.hw.fs.inputs[i] = GCN_MAKE_INPUT(input.input_offset, input.use_default,
                                                  input.flat_shade, input.default_value);
        }
        for (u32 i = 0; i < Shader::MaxColorBuffers; i++) {
            info.hw.fs.color_buffers[i] =
                std::bit_cast<gcn_target_info_t>(graphics_key.color_buffers[i]);
        }
        // Lowered user clip planes ride the same emulation path as guest-exported distances, so
        // the fragment side arms whenever the hardware vertex stage lowers them, keeping its input
        // locations in sync with the shifted vertex outputs.
        const bool lowers_user_clip_planes =
            regs.clipper_control.user_clip_plane_enable &&
            !regs.stage_enable.IsStageEnabled(static_cast<u32>(HwStage::Geometry));
        info.hw.fs.clip_distance_emulation =
            ((regs.vs_output_control.clip_distance_enable &&
              !regs.stage_enable.IsStageEnabled(static_cast<u32>(HwStage::Local))) ||
             lowers_user_clip_planes) &&
            profile.needs_clip_distance_emulation;
        break;
    }
    case HwStage::Compute: {
        const AmdGpu::ComputeProgram& cs_pgm = liverpool->GetCsRegs();
        info.props.num_user_data = cs_pgm.settings.num_user_regs;
        info.props.num_allocated_vgprs = cs_pgm.settings.num_vgprs * 4;
        info.props.fp_denorm_mode32 = u8(cs_pgm.settings.fp_denorm_mode32);
        info.props.fp_denorm_mode16_64 = u8(cs_pgm.settings.fp_denorm_mode64);
        info.props.fp_round_mode32 = u8(cs_pgm.settings.fp_round_mode32);
        info.props.fp_round_mode16_64 = u8(cs_pgm.settings.fp_round_mode64);
        info.props.dx10_clamp = cs_pgm.settings.dx10_clamp;
        info.hw.cs.workgroup_size[0] = cs_pgm.num_thread_x.full;
        info.hw.cs.workgroup_size[1] = cs_pgm.num_thread_y.full;
        info.hw.cs.workgroup_size[2] = cs_pgm.num_thread_z.full;
        for (u32 i = 0; i < 3; ++i) {
            info.hw.cs.tgid_enable[i] = cs_pgm.IsTgidEnabled(i);
        }
        info.hw.cs.shared_memory_size = cs_pgm.SharedMemSize();
        break;
    }
    default:
        break;
    }
    switch (l_stage) {
    case SwStage::Vertex:
        info.sw.vs.step_rate_0 = regs.vgt_instance_step_rate_0;
        info.sw.vs.step_rate_1 = regs.vgt_instance_step_rate_1;
        info.sw.vs.vertex_sgpr_offset = draw_indirect_params.vertex_sgpr_offset;
        info.sw.vs.instance_sgpr_offset = draw_indirect_params.instance_sgpr_offset;
        info.sw.vs.is_indirect = draw_indirect_params.is_indirect;
        // (another renderer has no such stages: what the shader says of layers is taken there)
        info.sw.vs.tess_emulated_primitive =
            !front.module_from_program && (regs.primitive_type == AmdGpu::PrimitiveType::RectList ||
                                           regs.primitive_type == AmdGpu::PrimitiveType::QuadList);
        break;
    case SwStage::TessellationControl: {
        info.sw.tcs.num_input_control_points = regs.ls_hs_config.hs_input_control_points;
        info.sw.tcs.num_threads = regs.ls_hs_config.hs_output_control_points;
        info.sw.tcs.tess_type = u32(regs.tess_config.type);
        info.sw.tcs.offchip_lds_enable = regs.hs_program.settings.oc_lds_en;
        if (front.stages_meet) {
            info.sw.tcs.tess_topology = u32(regs.tess_config.topology);
            info.sw.tcs.tess_partitioning = u32(regs.tess_config.partitioning);
        }
        break;
    }
    case SwStage::TessellationEval: {
        info.sw.tes.tess_type = u32(regs.tess_config.type);
        info.sw.tes.tess_topology = u32(regs.tess_config.topology);
        info.sw.tes.tess_partitioning = u32(regs.tess_config.partitioning);
        if (front.stages_meet) {
            // The hull and the pixel shader are bound before it (RefreshGraphicsStages)
            const Shader::Info* const hull = infos[u32(SwStage::TessellationControl)];
            const Shader::Info* const pixel = infos[u32(SwStage::Fragment)];
            Shader::RuntimeInfo storage;
            const gcn_tess_control_info_t& tcs =
                Shader::WithItsOwn(*hull, runtime_infos[u32(SwStage::TessellationControl)], storage)
                    .sw.tcs;
            info.sw.tes.num_control_points =
                gcn_is_passthrough(&tcs) ? tcs.num_input_control_points : tcs.num_threads;
            info.sw.tes.extra_parameters =
                pixel && stage == HwStage::Vertex ? ParameterBits(pixel->loads) : 0;
            info.sw.tes.absent_patches = ~hull->uses_patches;
        }
        break;
    }
    default:
        break;
    }
    return info;
}

PipelineCache::PipelineCache(const Instance& instance_, Scheduler& scheduler_,
                             AmdGpu::Liverpool* liverpool_, u32 sparse_page_shift)
    : instance{&instance_}, scheduler{&scheduler_}, liverpool{liverpool_},
      desc_heap{new DescriptorHeap(instance_, scheduler_.GetWorkSemaphore(), DescriptorHeapSizes,
                                   sizeof(DescriptorHeapSizes) / sizeof(DescriptorHeapSizes[0]))} {
    front.geometry_stage = instance->IsGeometryStageSupported();
    front.tessellation = instance->IsTessellationSupported();
    front.mixed_any_samples = instance->IsMixedAnySamplesSupported();
    front.mixed_depth_samples = instance->IsMixedDepthSamplesSupported();
    front.depth_clip_control = instance->IsDepthClipControlSupported();
    front.vertex_input_dynamic = instance->IsVertexInputDynamicState();
    front.write_masks_dynamic = instance->IsDynamicColorWriteMaskSupported();
    front.blends_dynamic = instance->IsDynamicColorBlendSupported();
    front.sample_location_grids[0] = 0;
    front.sample_location_grids[1] = instance->SampleLocationGrid(2);
    front.sample_location_grids[2] = instance->SampleLocationGrid(4);
    front.sample_location_grids[3] = instance->SampleLocationGrid(8);
    front.ctx = instance->GetDevice();
    front.make_module = [](void* ctx, const u32* code, size_t num_words) {
        return static_cast<ShaderModuleHandle>(
            CompileSPV(code, num_words, static_cast<VkDevice>(ctx)));
    };
    front.free_module = [](void* ctx, void* module) {
        vkDestroyShaderModule(static_cast<VkDevice>(ctx), static_cast<VkShaderModule>(module),
                              nullptr);
    };
    front.drop_module = [](void* ctx, ShaderModuleHandle module) {
        vkDestroyShaderModule(static_cast<VkDevice>(ctx), static_cast<VkShaderModule>(module),
                              nullptr);
    };
    const VkPhysicalDeviceVulkan12Properties& vk12_props = instance->GetVk12Properties();
    profile = Shader::Profile{
        .max_viewport_width = instance->GetMaxViewportWidth(),
        .max_viewport_height = instance->GetMaxViewportHeight(),
        .max_shared_memory_size = instance->MaxComputeSharedMemorySize(),
        .supported_spirv = SpirvVersion1_6,
        .subgroup_size = instance->SubgroupSize(),
        .sparse_page_shift = sparse_page_shift,
        .support_int8 = instance->IsShaderInt8Supported(),
        .support_int16 = instance->IsShaderInt16Supported(),
        .support_int64 = instance->IsShaderInt64Supported(),
        .support_float16 = instance->IsShaderFloat16Supported(),
        .support_float64 = instance->IsShaderFloat64Supported(),
        .supports_denorm_behavior_independence =
            vk12_props.denormBehaviorIndependence != VK_SHADER_FLOAT_CONTROLS_INDEPENDENCE_NONE,
        .supports_rounding_mode_independence =
            vk12_props.roundingModeIndependence != VK_SHADER_FLOAT_CONTROLS_INDEPENDENCE_NONE,
        .support_fp16_denorm_preserve = bool(vk12_props.shaderDenormPreserveFloat16),
        .support_fp16_denorm_flush = bool(vk12_props.shaderDenormFlushToZeroFloat16),
        .support_fp16_round_to_zero = bool(vk12_props.shaderRoundingModeRTZFloat16),
        .support_fp32_denorm_preserve = bool(vk12_props.shaderDenormPreserveFloat32),
        .support_fp32_denorm_flush = bool(vk12_props.shaderDenormFlushToZeroFloat32),
        .support_fp32_round_to_zero = bool(vk12_props.shaderRoundingModeRTZFloat32),
        .support_fp64_denorm_preserve = bool(vk12_props.shaderDenormPreserveFloat64),
        .support_fp64_denorm_flush = bool(vk12_props.shaderDenormFlushToZeroFloat64),
        .support_fp64_round_to_zero = bool(vk12_props.shaderRoundingModeRTZFloat64),
        .support_fp16_signed_zero_inf_nan_preserve =
            bool(vk12_props.shaderSignedZeroInfNanPreserveFloat16),
        .support_fp32_signed_zero_inf_nan_preserve =
            bool(vk12_props.shaderSignedZeroInfNanPreserveFloat32),
        .support_fp64_signed_zero_inf_nan_preserve =
            bool(vk12_props.shaderSignedZeroInfNanPreserveFloat64),
        .supports_image_load_store_lod = instance->IsImageLoadStoreLodSupported(),
        .supports_native_cube_calc = instance->IsAmdGcnShaderSupported(),
        .supports_trinary_minmax = instance->IsAmdShaderTrinaryMinMaxSupported(),
        .supports_buffer_fp32_atomic_min_max =
            instance->IsShaderAtomicFloatBuffer32MinMaxSupported(),
        .supports_image_fp32_atomic_min_max = instance->IsShaderAtomicFloatImage32MinMaxSupported(),
        .supports_buffer_int64_atomics = instance->IsBufferInt64AtomicsSupported(),
        .supports_shared_int64_atomics = instance->IsSharedInt64AtomicsSupported(),
        .supports_workgroup_explicit_memory_layout =
            instance->IsWorkgroupMemoryExplicitLayoutSupported(),
        .supports_amd_shader_explicit_vertex_parameter =
            instance->IsAmdShaderExplicitVertexParameterSupported(),
        .supports_fragment_shader_barycentric = instance->IsFragmentShaderBarycentricSupported(),
        .supports_shader_subgroup_clock = instance->IsShaderSubgroupClockSupported(),
        .needs_manual_interpolation = instance->IsFragmentShaderBarycentricSupported() &&
                                      instance->GetDriverID() == VK_DRIVER_ID_NVIDIA_PROPRIETARY,
        .needs_lds_barriers = instance->GetDriverID() == VK_DRIVER_ID_NVIDIA_PROPRIETARY ||
                              instance->GetDriverID() == VK_DRIVER_ID_MESA_KOSMICKRISP,
        .needs_buffer_offsets = instance->StorageMinAlignment() > 4,
        .needs_unorm_fixup = instance->GetDriverID() == VK_DRIVER_ID_MESA_KOSMICKRISP,
        .needs_clip_distance_emulation = instance->GetDriverID() == VK_DRIVER_ID_NVIDIA_PROPRIETARY,
        .supports_shader_stencil_export = instance->IsShaderStencilExportSupported(),
        .fast_shader_math = emu_settings_get_fast_shader_math(),
    };
    StartFront();
}

PipelineCache::PipelineCache(const ShaderFrontDevice& device, const Shader::Profile& profile_,
                             AmdGpu::Liverpool* liverpool_)
    : front{device}, liverpool{liverpool_}, profile{profile_} {
    ASSERT_MSG(front.module_from_program && front.free_module && front.drop_module,
               "A shader front without a Vulkan device makes its modules itself");
    StartFront();
}

void PipelineCache::StartFront() {
    HandleWalkerFaults();
    gcn_pools_init(&pools, ReadGame);
    // Sized for a large game's shaders and pipelines, so they seldom grow mid-game
    ptr_table_init(&program_cache, 4096);
    ptr_table_init(&compute_pipelines, 1024);
    ptr_table_init(&graphics_pipelines, 8192);
    // The shader patches, looked for once: a game's shaders are compiled while it plays, and
    // with none to find each one went to the disk for its patch
    {
        const std::filesystem::path patch_dir =
            Common::FS::GetUserPath(Common::FS::PathType::ShaderDir) / "patch";
        if (!Common::FS::Exists(patch_dir)) {
            Common::FS::CreateDirectories(patch_dir);
        }
        Common::FS::ForEachEntry(patch_dir, [this](std::string_view, bool is_dir) {
            has_shader_patches = has_shader_patches || !is_dir;
        });
    }
    if (instance) {
        WarmUp();
        if (!pipeline_cache) {
            CreateDriverCache(false);
        }
        // What the driver built is kept for the next start, written as the disk cache closes
        // (the emulator's process is ended then, and this cache with it)
        if (Storage::DataBase::Instance().IsOpened()) {
            driver_cache_hook = {
                [](void* self) { static_cast<PipelineCache*>(self)->SaveDriverCache(); }, this};
            Storage::DataBase::Instance().SetCloseHook(&driver_cache_hook);
        }
    } else if (KeepsShaders()) {
        // The renderer asks for what it needs of it (LoadKeptStage)
        (void)OpenKept();
    }

    async_compile = emu_settings_get_async_shaders();
    mpsc_stack_init(&compile_jobs);
    mpsc_stack_init(&compile_results);
    retro_eventcount_init(&compile_jobs_ec);
    retro_eventcount_init(&compile_results_ec);
    stop_thread_start(
        &compiler, [](void* self) { static_cast<PipelineCache*>(self)->CompilerThread(); }, this);
}

PipelineCache::~PipelineCache() {
    if (instance) {
        Storage::DataBase::Instance().SetCloseHook(nullptr);
    }
    stop_thread_request(&compiler);
    retro_eventcount_notify(&compile_jobs_ec);
    stop_thread_join(&compiler);
    gcn_pools_free(&pools);
    for (mpsc_stack_node_t* node = mpsc_stack_drain(&compile_results); node;) {
        CompileJob* job = reinterpret_cast<CompileJob*>(node);
        node = node->next;
        delete job->pipeline;
        delete job;
    }
    for (mpsc_stack_node_t* node = mpsc_stack_drain(&compile_jobs); node;) {
        CompileJob* job = reinterpret_cast<CompileJob*>(node);
        node = node->next;
        delete job;
    }
    retro_eventcount_free(&compile_jobs_ec);
    retro_eventcount_free(&compile_results_ec);
    size_t pos = 0;
    while (GraphicsPipeline* p =
               static_cast<GraphicsPipeline*>(ptr_table_next(&graphics_pipelines, &pos))) {
        delete p;
    }
    pos = 0;
    while (ComputePipeline* p =
               static_cast<ComputePipeline*>(ptr_table_next(&compute_pipelines, &pos))) {
        delete p;
    }
    pos = 0;
    while (Program* p = static_cast<Program*>(ptr_table_next(&program_cache, &pos))) {
        // Each module is its program's own, and every pipeline made from it is gone by now
        for (const Program::Module& module : p->modules) {
            front.free_module(front.ctx, module.module);
        }
        delete p;
    }
    ptr_table_free(&graphics_pipelines);
    ptr_table_free(&compute_pipelines);
    ptr_table_free(&program_cache);
    if (instance) {
        vkDestroyPipelineCache(instance->GetDevice(), pipeline_cache, nullptr);
    }
    // After the pipelines, which took their descriptor sets from it
    delete desc_heap;
}

void PipelineCache::CreateDriverCache(bool from_disk) {
    const VkDevice device = instance->GetDevice();
    VkPipelineCacheCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO;
    if (from_disk) {
        // Mapped, and handed to the driver where it lies
        const Common::Span<const u8> kept =
            Storage::DataBase::Instance().Load(Storage::BlobType::DriverCache, "driver");
        if (!kept.empty() &&
            pipeline_cache_blob_fits(kept.data(), kept.size(), instance->GetVendorID(),
                                     instance->GetDeviceID(), instance->GetPipelineCacheUUID())) {
            info.initialDataSize = kept.size();
            info.pInitialData = kept.data();
            const VkResult result = vkCreatePipelineCache(device, &info, nullptr, &pipeline_cache);
            if (result == VK_SUCCESS) {
                LOG_INFO(Render_Vulkan, "Driver pipeline cache: %zu bytes kept", kept.size());
                return;
            }
            pipeline_cache = VK_NULL_HANDLE;
            LOG_WARNING(Render_Vulkan, "Driver pipeline cache not taken: %s", ResultName(result));
            info.initialDataSize = 0;
            info.pInitialData = nullptr;
        } else if (!kept.empty()) {
            LOG_INFO(Render_Vulkan, "Driver pipeline cache of another GPU or driver: not taken");
        }
    }
    const VkResult result = vkCreatePipelineCache(device, &info, nullptr, &pipeline_cache);
    ASSERT_MSG(result == VK_SUCCESS, "Failed to create pipeline cache: %s", ResultName(result));
}

void PipelineCache::SaveDriverCache() {
    if (!pipeline_cache) {
        return;
    }
    // The driver's cache is its own to lock: read while pipelines are made into it. The driver
    // writes it straight into the buffer handed to the disk cache.
    const VkDevice device = instance->GetDevice();
    u8* data = nullptr;
    size_t size = 0;
    VkResult result;
    do {
        size = 0;
        result = vkGetPipelineCacheData(device, pipeline_cache, &size, nullptr);
        if (result != VK_SUCCESS || size == 0) {
            free(data);
            return;
        }
        u8* const grown = static_cast<u8*>(realloc(data, size));
        if (!grown) {
            free(data);
            return;
        }
        data = grown;
        result = vkGetPipelineCacheData(device, pipeline_cache, &size, data);
    } while (result == VK_INCOMPLETE);
    if (result != VK_SUCCESS || size == 0) {
        free(data);
        return;
    }
    Storage::DataBase::Instance().Save(Storage::BlobType::DriverCache, "driver", data, size);
}

static int MatchGraphicsKey(const void* pipeline, const void* key) {
    return static_cast<const GraphicsPipeline*>(pipeline)->GetGraphicsKey() ==
           *static_cast<const GraphicsPipelineKey*>(key);
}

GraphicsPipeline* PipelineCache::FindGraphicsPipeline(const GraphicsPipelineKey& key,
                                                      u64 hash) const {
    return static_cast<GraphicsPipeline*>(
        ptr_table_find(&graphics_pipelines, hash, MatchGraphicsKey, &key));
}

// Whether every image the draw renders into is small. What a game carries from one frame to the
// next is kept in such images at the end of a chain that makes it smaller and smaller (exposure,
// the scene's average luminance, eye adaptation): a draw into one skipped while the draws that
// read it run leaves a value the next frames build on (black, or not a number, for good).
bool PipelineCache::DrawsIntoSmallTargets() const {
    constexpr u64 SmallTargetTexels = 256 * 256;
    const AmdGpu::Regs& regs = liverpool->regs;
    bool any = false;
    if (regs.color_control.mode != AmdGpu::ColorControl::OperationMode::Disable) {
        for (s32 cb = 0; cb < AmdGpu::NUM_COLOR_BUFFERS; ++cb) {
            const AmdGpu::ColorBuffer& col_buf = regs.color_buffers[cb];
            if (!col_buf || !regs.color_target_mask.GetMask(cb)) {
                continue;
            }
            any = true;
            if (u64{col_buf.Pitch()} * col_buf.Height() > SmallTargetTexels) {
                return false;
            }
        }
    }
    if (regs.depth_buffer.DepthValid() || regs.depth_buffer.StencilValid()) {
        any = true;
        if (u64{regs.depth_buffer.Pitch()} * regs.depth_buffer.Height() > SmallTargetTexels) {
            return false;
        }
    }
    return any;
}

void PipelineCache::NoteSkipped() const {
    const AmdGpu::Regs& regs = liverpool->regs;
    instance->Note("draw left out: reason (1 skipped while its pipeline is made), vertex shader|"
                   "pixel shader<<32",
                   1,
                   u64(regs.vs_program.Address<VAddr>() & 0xffffffffu) |
                       u64(regs.ps_program.Address<VAddr>() & 0xffffffffu) << 32);
}

void PipelineCache::Defer(DeferFn fn, void* a, void* b) {
    if (defer_sink) {
        defer_sink(defer_ctx, fn, a, b);
        return;
    }
    ASSERT_MSG(scheduler, "A shader front without a scheduler defers through its sink");
    scheduler->DeferOperation([fn, a, b] { fn(a, b); });
}

bool PipelineCache::WantsPositions() const {
    const u64 wanted = retro_atomic_load_acquire_size(&positions_depth);
    if (wanted == 0) [[likely]] {
        return false;
    }
    // Triangles straight from a vertex shader, one sample a pixel, that write depth into it
    const AmdGpu::Regs& regs = liverpool->regs;
    const AmdGpu::PrimitiveType prim = regs.primitive_type;
    return !draw_indirect_params.is_indirect &&
           regs.stage_enable.raw == AmdGpu::ShaderStageEnable::VgtStages::Vs &&
           (prim == AmdGpu::PrimitiveType::TriangleList ||
            prim == AmdGpu::PrimitiveType::TriangleStrip ||
            prim == AmdGpu::PrimitiveType::TriangleFan) &&
           regs.polygon_control.PolyMode() == AmdGpu::PolygonMode::Fill &&
           regs.depth_control.depth_enable && regs.depth_control.depth_write_enable &&
           !regs.depth_render_control.depth_clear_enable && regs.depth_buffer.DepthValid() &&
           regs.depth_buffer.DepthAddress() == wanted && regs.depth_buffer.NumSamples() == 1;
}

const GraphicsPipeline* PipelineCache::GetGraphicsPipeline(const DrawIndirectParams params,
                                                           MaySkip may_skip, void* ctx) {
    draw_indirect_params = params;
    // Asynchronous: a draw whose pipeline is not ready is skipped, but one into small images,
    // one whose shaders write to memory (StagesWriteMemory: Sekiro's voxelization writes its
    // lighting volume, a 3D image, beside the target it renders into), or into an image the
    // game did not draw into the frame before (@may_skip), only waits
    // for it, as compute work does. Worked out only if the pipeline turns out not to be
    // ready: a draw whose pipeline is made pays nothing for the option.
    int skip = -1;
    // Tried first with the vertex shader that keeps its positions, when that is wanted; while
    // that one is being made the draw is made without, never waited for or left out
    store_positions = WantsPositions();
    for (;;) {
        DrainCompiled();
        stage_pending = false;
        if (!RefreshGraphicsKey()) {
            if (store_positions) {
                store_positions = false;
                continue;
            }
            if (!stage_pending) {
                // Its stages are ones the core does not draw with: say which, for frame notes
                const AmdGpu::Regs& regs = liverpool->regs;
                instance->Note("draw left out: reason (2 stages refused), stage enable, gs onchip|"
                               "streamout config<<32, geometry supported|tessellation supported<<1",
                               2, regs.stage_enable.raw,
                               u64(regs.vgt_gs_mode.onchip) | u64(regs.vgt_strmout_config.raw)
                                                                  << 32,
                               u64(front.geometry_stage) | u64(front.tessellation) << 1);
                return nullptr;
            }
            if (SkipUnready(skip, may_skip, ctx)) {
                NoteSkipped();
                return nullptr;
            }
            WaitCompiled();
            continue;
        }
        const u64 pipeline_hash = graphics_key.Hash();
        if (GraphicsPipeline* pipeline = FindGraphicsPipeline(graphics_key, pipeline_hash)) {
            return pipeline;
        }
        if (!IsPipelinePending(pipeline_hash)) {
            if (num_pending_pipelines == MaxPendingPipelines) {
                if (store_positions) {
                    store_positions = false;
                    continue;
                }
                // As many in the making as there is room for: this one waits its turn
                if (SkipUnready(skip, may_skip, ctx)) {
                    NoteSkipped();
                    return nullptr;
                }
                WaitCompiled();
                continue;
            }
            LOG_INFO(Render_Vulkan, "Compiling graphics pipeline 0x%llx",
                     static_cast<unsigned long long>(pipeline_hash));
            CompileJob* job = new CompileJob;
            job->kind = CompileJob::Kind::Graphics;
            job->key = graphics_key;
            job->key_hash = pipeline_hash;
            for (u32 stage = 0; stage < MaxShaderStages; ++stage) {
                if (!infos[stage]) {
                    continue;
                }
                job->has_stage[stage] = true;
                job->stage_infos[stage] = *infos[stage];
                memcpy(job->stage_user_data[stage], infos[stage]->user_data,
                       infos[stage]->user_data_count * sizeof(u32));
                job->stage_infos[stage].user_data = job->stage_user_data[stage];
                job->runtimes[stage] = runtime_infos[stage];
                job->modules[stage] = modules[stage];
            }
            if (fetch_shader) {
                job->fetch = *fetch_shader;
                job->has_fetch = true;
            }
            // Made on the compiler thread from what the draw saw: the vertex buffers' V#s
            // (their formats) read now, the stages' flat buffers copied with them
            for (u32 stage = 0; stage < MaxShaderStages; ++stage) {
                if (!infos[stage]) {
                    continue;
                }
                gcn_snapshot_t& snap = job->stage_snapshots[stage];
                if (infos[stage]->sw_stage == Shader::SwStage::Vertex && job->has_fetch) {
                    for (const Shader::Gcn::VertexAttribute& attrib : job->fetch.Attributes()) {
                        job->snap_reads.push_back(
                            infos[stage]->ReadSharp(attrib.sgpr_base, attrib.dword_offset));
                    }
                    snap.fetch = &job->fetch;
                    snap.reads = job->snap_reads.data();
                    snap.read_count = job->snap_reads.size();
                }
                snap.flat = job->stage_infos[stage].flat;
                snap.flat_count = job->stage_infos[stage].flat_count;
                job->stage_infos[stage].snapshot = &snap;
            }
            pending_pipelines[num_pending_pipelines++] = pipeline_hash;
            Submit(job);
        }
        if (store_positions) {
            store_positions = false;
            continue;
        }
        if (SkipUnready(skip, may_skip, ctx)) {
            NoteSkipped();
            return nullptr;
        }
        WaitCompiled();
    }
}

const ComputePipeline* PipelineCache::GetComputePipeline() {
    // The game reads back what a dispatch writes: it waits for its shader, whatever the option
    for (;;) {
        DrainCompiled();
        stage_pending = false;
        RefreshComputeKey();
        if (!stage_pending) {
            break;
        }
        WaitCompiled();
    }
    ComputePipeline* pipeline = FindComputePipeline(compute_key);
    if (!pipeline) {
        const u64 pipeline_hash = compute_key.value;
        LOG_INFO(Render_Vulkan, "Compiling compute pipeline 0x%llx",
                 static_cast<unsigned long long>(pipeline_hash));

        ComputePipeline::SerializationSupport sdata{};
        pipeline = new ComputePipeline(*instance, *scheduler, *desc_heap, profile,
                                       static_cast<VkPipelineCache>(pipeline_cache), compute_key,
                                       *infos[0], StageRuntimeInfo(u32(SwStage::Compute)),
                                       static_cast<VkShaderModule>(modules[0]), sdata, false);
        ptr_table_insert(&compute_pipelines, compute_key.value, pipeline);
        RegisterPipelineData(compute_key, sdata);
        ++num_new_pipelines;
    }
    return pipeline;
}

u32 TargetBlend(const AmdGpu::Regs& regs, u32 cb, const Shader::PsColorBuffer& target) {
    if (!regs.blend_control[cb].enable || regs.color_buffers[cb].info.blend_bypass) {
        return 0;
    }
    u32 control;
    static_assert(sizeof(control) == sizeof(regs.blend_control[cb]));
    memcpy(&control, &regs.blend_control[cb], sizeof(control));
    // (what the shader does not give the target is taken for one)
    const bool has_alpha =
        (regs.color_shader_mask.GetMask(cb) & AmdGpu::ColorBufferMask::ComponentA) != 0;
    int is_exact = 1;
    const u32 blend = amdgpu_blend_of(control, has_alpha, target.blend_self_scale,
                                      static_cast<u32>(target.num_format), &is_exact);
    if (!is_exact) [[unlikely]] {
        static retro_atomic_int_t said{0};
        if (retro_atomic_load_relaxed_int(&said) < 4 && retro_atomic_fetch_add_int(&said, 1) < 4) {
            LOG_WARNING(Render,
                        "Target %d takes the least or most of what is scaled, which is done "
                        "without that: 0x%x",
                        static_cast<int>(cb), control);
        }
    }
    return blend;
}

bool PipelineCache::RefreshGraphicsKey() {
    memset(&graphics_key, 0, sizeof(GraphicsPipelineKey));
    const AmdGpu::Regs& regs = liverpool->regs;
    GraphicsPipelineKey& key = graphics_key;

    const bool db_enabled = regs.depth_buffer.DepthValid() || regs.depth_buffer.StencilValid();

    key.z_format = regs.depth_buffer.DepthValid() ? regs.depth_buffer.z_info.format
                                                  : AmdGpu::DepthBuffer::ZFormat::Invalid;
    key.stencil_format = regs.depth_buffer.StencilValid()
                             ? regs.depth_buffer.stencil_info.format
                             : AmdGpu::DepthBuffer::StencilFormat::Invalid;
    key.depth_clamp_enable = !regs.depth_render_override.disable_viewport_clamp;
    key.depth_clip_enable = regs.clipper_control.ZclipEnable();
    key.clip_space = regs.clipper_control.clip_space;
    key.provoking_vtx_last = regs.polygon_control.provoking_vtx_last;
    key.prim_type = static_cast<AmdGpu::PrimitiveType>(
        liverpool_vk_primitive_class(static_cast<u32>(regs.primitive_type)));
    key.polygon_mode = regs.polygon_control.PolyMode();
    key.patch_control_points =
        regs.stage_enable.hs_en ? regs.ls_hs_config.hs_input_control_points : 0;
    key.logic_op = regs.color_control.rop3;
    key.depth_samples = db_enabled ? regs.depth_buffer.NumSamples() : 1;
    key.num_samples = key.depth_samples;

    const bool skip_cb_binding =
        regs.color_control.mode == AmdGpu::ColorControl::OperationMode::Disable;

    // First pass to fill render target information needed by shader recompiler
    for (s32 cb = 0; cb < AmdGpu::NUM_COLOR_BUFFERS && !skip_cb_binding; ++cb) {
        const AmdGpu::ColorBuffer& col_buf = regs.color_buffers[cb];
        if (!col_buf || !regs.color_target_mask.GetMask(cb)) {
            // No attachment bound or writing to it is disabled.
            continue;
        }

        // Fill color target information
        Shader::PsColorBuffer& color_buffer = key.color_buffers[cb];
        color_buffer.data_format = col_buf.GetDataFmt();
        color_buffer.num_format = col_buf.GetNumberFmt();
        color_buffer.num_conversion = col_buf.GetNumberConversion();
        color_buffer.export_format = regs.color_export_format.GetFormat(cb);
        color_buffer.swizzle = col_buf.Swizzle();

        const AmdGpu::BlendControl& bc = regs.blend_control[cb];
        color_buffer.blend_self_scale =
            bc.enable && !col_buf.info.blend_bypass &&
            (bc.color_func == AmdGpu::BlendControl::BlendFunc::Min ||
             bc.color_func == AmdGpu::BlendControl::BlendFunc::Max) &&
            bc.color_src_factor == AmdGpu::BlendControl::BlendFactor::SrcColor &&
            bc.color_dst_factor == AmdGpu::BlendControl::BlendFactor::DstColor;
    }

    // Compile and bind shader stages
    if (!RefreshGraphicsStages()) {
        return false;
    }

    // Second pass to mask out render targets not written by shader and fill remaining info
    u8 color_samples = 0;
    bool all_color_samples_same = true;
    bool writes_targets = false;
    // (those behind the last that is written too: they are nothing to the pipeline)
    for (s32 cb = 0; cb < AmdGpu::NUM_COLOR_BUFFERS && !skip_cb_binding; ++cb) {
        const AmdGpu::ColorBuffer& col_buf = regs.color_buffers[cb];
        const u32 target_mask = regs.color_target_mask.GetMask(cb);
        if (!col_buf || !target_mask) {
            continue;
        }
        if ((key.mrt_mask & (1u << cb)) == 0) {
            memset(&key.color_buffers[cb], 0, sizeof(Shader::PsColorBuffer));
            continue;
        }
        // What is only the shader's: another one has another hash
        key.color_buffers[cb].num_conversion = {};
        key.color_buffers[cb].export_format = {};
        writes_targets = true;

        // Fill color blending information
        if (!front.blends_dynamic) {
            key.blends[cb] = TargetBlend(regs, cb, key.color_buffers[cb]);
        }

        // Apply swizzle to target mask
        if (!front.write_masks_dynamic) {
            key.write_masks[cb] = key.color_buffers[cb].swizzle.ApplyMask(target_mask);
        }

        // Fill color samples
        const u8 prev_color_samples = color_samples;
        color_samples = col_buf.NumSamples();
        all_color_samples_same &= color_samples == prev_color_samples || prev_color_samples == 0;
        key.color_samples[cb] = color_samples;
        key.num_samples = key.num_samples > color_samples ? key.num_samples : color_samples;
    }

    if (!writes_targets) {
        key.logic_op = AmdGpu::ColorControl::LogicOp::Copy; // of nothing
    }

    // Force all color samples to match depth samples to avoid unsupported MSAA configuration
    if (color_samples != 0) {
        const bool depth_mismatch = db_enabled && color_samples != key.depth_samples;
        // A fragment shader that runs once for each sample (it reads the sample's number, or an
        // input taken at the sample) writes a colour for each. With fewer colour samples than
        // depth samples (what VK_NV_framebuffer_mixed_samples allows, and forbids together with
        // sample shading) the samples past the colour target's have nowhere to go: Sekiro's
        // checkerboard pass, one colour sample over two of depth, lost the GPU device that way
        // with a write to address nothing. Such a pass gets as many colour samples as depth.
        const Shader::Info* fs_info = infos[static_cast<u32>(Shader::SwStage::Fragment)];
        const bool per_sample =
            regs.ps_input_addr.persp_sample_ena || regs.ps_input_addr.linear_sample_ena ||
            (fs_info && (fs_info->loads[IR_ATTRIBUTE_SAMPLE_INDEX] ||
                         fs_info->loads[IR_ATTRIBUTE_BARYCENTRIC_NO_PERSPECTIVE + 2] ||
                         fs_info->loads[IR_ATTRIBUTE_BARYCENTRIC_SMOOTH + 2]));
        if (!all_color_samples_same && !front.mixed_any_samples ||
            all_color_samples_same && depth_mismatch &&
                (!front.mixed_depth_samples || (per_sample && color_samples < key.depth_samples))) {
            memset(key.color_samples, key.depth_samples, sizeof(key.color_samples));
            key.num_samples = key.depth_samples;
        }
    }

    key.alpha_to_coverage = key.num_samples > 1 && (regs.db_alpha_to_mask & 1) != 0 &&
                            !regs.depth_shader_control.alpha_to_mask_disable;

    // A pass whose samples the game has moved (a checkerboard does, from row to row and frame
    // to frame) gets them where the game put them, on a device that can
    key.sample_locations = 0;
    if (const u32 grid = key.num_samples > 1 ? front.SampleLocationGrid(key.num_samples) : 0) {
        u8 locs[AMDGPU_SAMPLE_LOCS_MAX];
        key.sample_locations =
            amdgpu_sample_locs(regs.aa_sample_locs, key.num_samples, grid, locs) != 0;
    }

    return true;
}

bool PipelineCache::RefreshGraphicsStages() {
    const AmdGpu::Regs& regs = liverpool->regs;
    GraphicsPipelineKey& key = graphics_key;
    fetch_shader = nullptr;

    gcn_bindings_t binding{};

    for (u32 i = 0; i < MaxShaderStages; ++i) {
        infos[i] = nullptr;
        modules[i] = ShaderModuleHandle{};
    }

    BindStage(binding, HwStage::Fragment, SwStage::Fragment);
    if (stage_pending) {
        return false;
    }

    const Shader::Info* fs_info = infos[static_cast<u32>(SwStage::Fragment)];
    key.mrt_mask = fs_info ? fs_info->mrt_mask : 0u;
    // One past the highest colour target written
    u32 num_color_attachments = 0;
    for (u32 mask = key.mrt_mask; mask; mask >>= 1) {
        ++num_color_attachments;
    }
    key.num_color_attachments = num_color_attachments;

    switch (regs.stage_enable.raw) {
    case AmdGpu::ShaderStageEnable::VgtStages::EsGs:
        if (!front.geometry_stage) {
            LOG_WARNING(Render_Vulkan, "Geometry shader stage unsupported, skipping");
            return false;
        }
        if (regs.vgt_gs_mode.onchip || regs.vgt_strmout_config.raw) {
            LOG_WARNING(Render_Vulkan, "Geometry shader features unsupported, skipping");
            return false;
        }
        if (!BindStage(binding, HwStage::Export, SwStage::Vertex)) {
            return false;
        }
        if (!BindStage(binding, HwStage::Geometry, SwStage::Geometry)) {
            return false;
        }
        break;
    case AmdGpu::ShaderStageEnable::VgtStages::LsHs:
        if (!front.tessellation) {
            return false;
        }
        if (!BindStage(binding, HwStage::Hull, SwStage::TessellationControl)) {
            return false;
        }
        if (!BindStage(binding, HwStage::Vertex, SwStage::TessellationEval)) {
            return false;
        }
        if (!BindStage(binding, HwStage::Local, SwStage::Vertex)) {
            return false;
        }
        break;
    case AmdGpu::ShaderStageEnable::VgtStages::LsHsEsGs:
        if (!front.tessellation) {
            return false;
        }
        if (!front.geometry_stage) {
            LOG_WARNING(Render_Vulkan, "Geometry shader stage unsupported, skipping");
            return false;
        }
        if (regs.vgt_gs_mode.onchip || regs.vgt_strmout_config.raw) {
            LOG_WARNING(Render_Vulkan, "Geometry shader features unsupported, skipping");
            return false;
        }
        if (!BindStage(binding, HwStage::Hull, SwStage::TessellationControl)) {
            return false;
        }
        if (!BindStage(binding, HwStage::Export, SwStage::TessellationEval)) {
            return false;
        }
        if (!BindStage(binding, HwStage::Local, SwStage::Vertex)) {
            return false;
        }
        if (!BindStage(binding, HwStage::Geometry, SwStage::Geometry)) {
            return false;
        }
        break;
    case AmdGpu::ShaderStageEnable::VgtStages::Vs:
        BindStage(binding, HwStage::Vertex, SwStage::Vertex);
        break;
    default:
        LOG_WARNING(Render_Vulkan, "unimplemented shader stage %u", (u32)regs.stage_enable.raw);
        return false;
    }

    if (stage_pending) {
        return false;
    }
    const Shader::Info* vs_info = infos[static_cast<u32>(SwStage::Vertex)];
    if (vs_info && fetch_shader && !front.vertex_input_dynamic) {
        // Without vertex input dynamic state, the pipeline needs to specialize on format.
        // Stride will still be handled outside the pipeline using dynamic state.
        u32 vertex_binding = 0;
        for (const Shader::Gcn::VertexAttribute& attrib : fetch_shader->Attributes()) {
            const AmdGpu::Buffer buffer = attrib.GetSharp(*vs_info);
            ASSERT_MSG(vertex_binding < MaxVertexBufferCount,
                       "Vertex attribute binding count exceeded limit: %u >= %u", vertex_binding,
                       MaxVertexBufferCount);
            key.vertex_buffer_formats[vertex_binding++] = static_cast<VkFormat>(
                Vulkan::LiverpoolToVK::SurfaceFormat(buffer.GetDataFmt(), buffer.GetNumberFmt()));
        }
    }

    return true;
}

bool PipelineCache::RefreshComputeKey() {
    gcn_bindings_t binding{};
    const AmdGpu::ComputeProgram& cs_pgm = liverpool->GetCsRegs();
    const Shader::ShaderParams cs_params = AmdGpu::GetParams(cs_pgm);
    const Result result = GetProgram(HwStage::Compute, SwStage::Compute, cs_params, binding);
    infos[0] = result.info;
    modules[0] = result.module;
    compute_key.value = result.hash;
    return true;
}

ShaderModuleHandle PipelineCache::CompileModule(Shader::Info& info,
                                                Shader::RuntimeInfo& runtime_info,
                                                const std::span<const u32>& code, size_t perm_idx,
                                                gcn_bindings_t& binding) {
    LOG_INFO(Render_Vulkan, "Compiling %s shader 0x%" PRIx64 " %s", Shader::NameOf(info.hw_stage),
             info.pgm_hash, perm_idx != 0 ? "(permutation)" : "");
    DumpShader(code, info.pgm_hash, info.hw_stage, perm_idx, "bin");

    gcn_program_t ir_program;
    gcn_translate_program(&ir_program, &pools, code.data(), code.size(), &info, &runtime_info,
                          &profile);
    return ModuleFromProgram(info, runtime_info, ir_program, perm_idx, binding);
}

ShaderModuleHandle PipelineCache::ModuleFromProgram(Shader::Info& info,
                                                    Shader::RuntimeInfo& runtime_info,
                                                    const gcn_program_t& ir_program,
                                                    size_t perm_idx, gcn_bindings_t& binding) {
    if (front.module_from_program) {
        // Another renderer's binary: all its own
        const ShaderModuleHandle made =
            front.module_from_program(front.ctx, info, runtime_info, ir_program, perm_idx);
        if (made && front.pack_module && Storage::DataBase::Instance().IsOpened()) {
            const size_t size = front.pack_module(front.ctx, made, nullptr);
            if (void* const packed = malloc(size)) {
                front.pack_module(front.ctx, made, packed);
                RegisterShaderBinary(packed, size, info.pgm_hash, perm_idx);
            }
        }
        return made;
    }
    size_t spv_count = 0;
    const u32* const spv_words =
        gcn_emit_spirv(&pools.spv, &profile, &runtime_info, &ir_program, &binding, &spv_count);
    const Common::Span<const u32> spv{spv_words, spv_count};
    DumpShader(spv, info.pgm_hash, info.hw_stage, perm_idx, "spv");

    ShaderModuleHandle module;

    const std::optional<Common::FS::FileView> patch_file =
        GetShaderPatch(info.pgm_hash, info.hw_stage, perm_idx, "spv");
    const Common::Span<const u32> patch =
        patch_file ? Common::Span<const u32>{reinterpret_cast<const u32*>(patch_file->data()),
                                             patch_file->size() / sizeof(u32)}
                   : Common::Span<const u32>{};
    const bool is_patched = !patch.empty() && emu_settings_get_patch_shaders();
    if (is_patched) {
        LOG_INFO(Loader, "Loaded patch for %s shader 0x%" PRIx64, Shader::NameOf(info.hw_stage),
                 info.pgm_hash);
        module = front.make_module(front.ctx, patch.data(), patch.size());
    } else {
        module = front.make_module(front.ctx, spv.data(), spv.size());
    }

    RegisterShaderBinary(spv, info.pgm_hash, perm_idx);

    char name[ShaderNameSize];
    GetShaderName(name, sizeof(name), info.hw_stage, info.pgm_hash, static_cast<int>(perm_idx));
    Vulkan::SetObjectName(instance->GetDevice(), static_cast<VkShaderModule>(module), "%s", name);
    return module;
}

/// The drawing thread's half of a translation: what it will read of the game's memory, read
/// now, at the draw (gcn_snapshot_t). @info is the shader's description with this
/// draw's user data, its flat buffer refreshed (gcn_info_refresh).
bool PipelineCache::CodeUnchanged(const CompileJob& job) {
    if (job.code_static) {
        return true;
    }
    AmdGpu::BinaryInfo now{};
    Core::Memory::Instance()->CopySparseMemory(job.code_info, reinterpret_cast<u8*>(&now),
                                               sizeof(now));
    return now.Valid() && now.shader_hash == job.code_hash && now.crc32 == job.code_crc;
}

void PipelineCache::CaptureSnapshot(CompileJob& job, const Shader::Info& info) {
    job.snap_flat.assign(info.flat, info.flat + info.flat_count);
    job.snap_walker = info.walker;
    // Parsed into the job, which has to keep it
    DEBUG_ASSERT(!info.snapshot);
    const auto* const fetch = Shader::Gcn::FindFetchShader(info, job.snap_fetch);
    if (fetch) {
        for (const Shader::Gcn::VertexAttribute& attrib : fetch->Attributes()) {
            job.snap_reads.push_back(info.ReadSharp(attrib.sgpr_base, attrib.dword_offset));
        }
    }
    job.snapshot.fetch = fetch;
    if (info.tess_consts_dword_offset >= 0) {
        job.snap_reads.push_back(info.ReadSharp(info.tess_consts_ptr_base,
                                                static_cast<u32>(info.tess_consts_dword_offset)));
        info.ReadTessConstants(job.snap_tess);
        job.snapshot.tess = &job.snap_tess;
    }
    job.snapshot.flat = job.snap_flat.data();
    job.snapshot.flat_count = job.snap_flat.size();
    job.snapshot.reads = job.snap_reads.data();
    job.snapshot.read_count = job.snap_reads.size();
}

const Shader::Gcn::FetchShaderData* Program::FindFetchShader() {
    if (!info.has_fetch_shader) {
        return nullptr;
    }
    const u32* const code = Shader::Gcn::GetFetchShaderCode(info);
    for (const FetchShader& kept : fetch_shaders) {
        if (gcn_fetch_is_code(kept.code.data(), kept.code.size(), code)) {
            return &kept.data;
        }
    }
    if (fetch_shaders.size() < MaxFetchShaders) {
        next_fetch_shader = static_cast<u32>(fetch_shaders.size());
        fetch_shaders.emplace_back();
    }
    FetchShader& kept = fetch_shaders[next_fetch_shader];
    next_fetch_shader = (next_fetch_shader + 1) % MaxFetchShaders;
    Shader::Gcn::FindFetchShader(info, kept.data);
    kept.code.assign(code, code + kept.data.size / sizeof(u32));
    return &kept.data;
}

PipelineCache::Result PipelineCache::GetProgram(HwStage hw_stage, SwStage sw_stage,
                                                const Shader::ShaderParams& params,
                                                gcn_bindings_t& binding) {
    const Shader::RuntimeInfo& runtime_info = BuildRuntimeInfo(hw_stage, sw_stage);

    Program* program = FindProgram(params.hash);
    if (!program) {
        // Filed now, so that it is compiled once. The compiler thread first makes its walker
        // (a discovery, which reads nothing of the game's but the code), then, from a snapshot
        // the next draw takes, translates it.
        program = new Program(hw_stage, sw_stage, params);
        program->pending = true;
        ptr_table_insert(&program_cache, params.hash, program);
    }
    if (front.module_from_program) {
        binding = {}; // each of its stages has its own
    } else {
        gcn_bindings_begin_stage(&binding, hw_stage, sw_stage,
                                 program->pending ? 0 : program->info.buffer_count);
    }
    if (program->writes_memory < 0) {
        // Read from the code, so known before it is translated
        program->writes_memory = gcn_code_writes_memory(params.code.data(), params.code.size());
    }
    if (program->pending && !program->discovery_submitted) {
        CompileJob* job = MakeJob(hw_stage, sw_stage, params, runtime_info, binding,
                                  CompileJob::Kind::Discover, 0, program);
        job->snapshot.discover_only = true;
        job->snapshot.finished = &job->finished;
        job->snapshot.tess_wanted = &job->tess_wanted;
        if (program->tess_located) {
            // Read here, at the draw, where they are valid: the discovery goes on with them
            Shader::Info& info = program->info;
            info.SetUserData(params.user_data);
            info.ReadTessConstants(job->snap_tess);
            info.SetUserData({});
            job->snapshot.tess = &job->snap_tess;
        }
        program->discovery_submitted = true;
        Submit(job);
        return PendingResult();
    }
    if (program->pending) {
        if (program->discovered && !program->submitted) {
            Shader::Info& info = program->info;
            info.pgm_base = params.Base();
            info.SetUserData(params.user_data);
            gcn_info_refresh(&info);
            CompileJob* job = MakeJob(hw_stage, sw_stage, params, runtime_info, binding,
                                      CompileJob::Kind::Program, 0, program);
            CaptureSnapshot(*job, info);
            program->submitted = true;
            Submit(job);
        }
        return PendingResult();
    }

    Shader::Info& info = program->info;
    info.pgm_base = params.Base(); // Needs to be actualized for inline cbuffer address fixup
    info.SetUserData(params.user_data);
    gcn_info_refresh(&info);
    const Shader::Gcn::FetchShaderData* const fetch =
        sw_stage == SwStage::Vertex ? program->FindFetchShader() : nullptr;
    Shader::MakeStageKey(stage_key, info, fetch, runtime_info, binding);
    const Shader::RuntimeInfo& runtime_now =
        Shader::WithItsOwn(info, runtime_info, tess_runtime_info);

    size_t found = 0;
    while (found < program->modules.size() &&
           !program->modules[found].spec.DoesFor(runtime_now, fetch, stage_key)) {
        ++found;
    }
    if (found == program->modules.size()) {
        // Another permutation: filed now with its specialization, compiled on the thread
        const size_t perm_idx = program->modules.size();
        program->modules.push_back({ShaderModuleHandle{},
                                    Shader::StageSpecialization{runtime_now, fetch, stage_key},
                                    false, true});
        CompileJob* job = MakeJob(hw_stage, sw_stage, params, runtime_info, binding,
                                  CompileJob::Kind::Permutation, perm_idx, program);
        CaptureSnapshot(*job, info);
        Submit(job);
        return PendingResult();
    }
    Program::Module& module = program->modules[found];
    if (module.pending) {
        if (module.again) {
            module.again = false;
            CompileJob* job = MakeJob(hw_stage, sw_stage, params, runtime_info, binding,
                                      CompileJob::Kind::Permutation, found, program);
            CaptureSnapshot(*job, info);
            Submit(job);
        }
        return PendingResult();
    }

    const gcn_bindings_t start = binding;
    gcn_info_add_bindings(&info, info.FlatBuf(), &binding);
    const size_t perm_idx = found;
    const u64 perm_hash = HashCombine(params.hash, perm_idx);
    if (module.from_cache) {
        // Checked against a translation on the thread; used meanwhile
        module.from_cache = false;
        CompileJob* job = MakeJob(hw_stage, sw_stage, params, runtime_info, binding,
                                  CompileJob::Kind::Check, perm_idx, program);
        CaptureSnapshot(*job, info);
        job->start = start;
        job->kept_walker = info.walker;
        job->kept_flatbuf_dw = info.flat_words;
        job->kept_resources[0] = info.buffer_count;
        job->kept_resources[1] = info.image_count;
        job->kept_resources[2] = info.sampler_count;
        job->kept_resources[3] = info.fmask_count;
        job->kept_dma = info.uses_dma;
        Submit(job);
    }
    if (Shader::Gcn::FetchShaderData& fetch = module.spec.fetch_shader_data; !fetch.Empty()) {
        fetch_shader = &fetch;
    }
    return Result{&program->info, module.module, perm_hash};
}

void PipelineCache::Submit(CompileJob* job) {
    mpsc_stack_push(&compile_jobs, &job->node);
    retro_eventcount_notify(&compile_jobs_ec);
}

// Graphics pipelines the compiler thread makes before the driver's cache is kept again, once it
// has nothing left to compile: often enough that little is lost to a process ended without a
// close, seldom enough that a cache of megabytes is not written for each pipeline
static constexpr u32 DriverCacheSaveAfter = 64;

void PipelineCache::CompilerThread() {
    thread_name_set("shadPS4:ShaderCompiler");
    while (!stop_thread_stopping(&compiler)) {
        const int key = retro_eventcount_prepare_wait(&compile_jobs_ec);
        mpsc_stack_node_t* node = mpsc_stack_drain(&compile_jobs);
        if (!node) {
            if (stop_thread_stopping(&compiler)) {
                retro_eventcount_cancel_wait(&compile_jobs_ec);
                break;
            }
            // Nothing left to compile: what the driver built since its cache was last kept is
            // kept now, off the game's threads, should the process end without a close
            if (driver_cache_unsaved >= DriverCacheSaveAfter) {
                retro_eventcount_cancel_wait(&compile_jobs_ec);
                driver_cache_unsaved = 0;
                SaveDriverCache();
                continue;
            }
            retro_eventcount_commit_wait(&compile_jobs_ec, key);
            continue;
        }
        retro_eventcount_cancel_wait(&compile_jobs_ec);
        // Oldest first, as they were handed over
        for (node = mpsc_stack_reverse(node); node;) {
            CompileJob* job = reinterpret_cast<CompileJob*>(node);
            node = node->next;
            if (stop_thread_stopping(&compiler)) {
                delete job;
                continue;
            }
            RunJob(*job);
            mpsc_stack_push(&compile_results, &job->node);
            retro_eventcount_notify(&compile_results_ec);
        }
    }
}

// The compiler thread's half: nothing here touches the tables
void PipelineCache::RunJob(CompileJob& job) {
    const Shader::ShaderParams params = job.Params();
    if (job.kind != CompileJob::Kind::Graphics && !CodeUnchanged(job)) {
        job.code_changed = true; // the game has reused it: done again at a later draw
        return;
    }
    if (job.kind != CompileJob::Kind::Graphics && job.code_lent.empty()) {
        job.code_joined.resize(params.code.size());
        Core::Memory::Instance()->CopySparseMemory(
            params.Base(), reinterpret_cast<u8*>(job.code_joined.data()), params.code.size_bytes());
        job.code_lent = job.code_joined;
    }
    RunJobOn(job, params);
    if (job.kind != CompileJob::Kind::Graphics && !CodeUnchanged(job)) {
        // Changed while it was being translated: what was made from it goes
        job.code_changed = true;
        if (job.module) {
            front.drop_module(front.ctx, job.module);
            job.module = ShaderModuleHandle{};
        }
        if (job.program) {
            for (Program::Module& module : job.program->modules) {
                front.drop_module(front.ctx, module.module);
            }
            job.program->modules.clear();
        }
    }
}

void PipelineCache::RunJobOn(CompileJob& job, const Shader::ShaderParams& params) {
    // Never by the game's address: the drawing thread may be waiting for this job, and a page
    // the GPU has written is protected from being read until that thread brings it back
    const std::span<const u32> code = job.code_lent;
    switch (job.kind) {
    case CompileJob::Kind::Discover: {
        delete job.program;
        job.program = new Program(job.hw_stage, job.sw_stage, params);
        Shader::Info& info = job.program->info;
        info.snapshot = &job.snapshot;
        Shader::RuntimeInfo runtime = job.runtime;
        gcn_program_t ir_program;
        gcn_translate_program(&ir_program, &pools, code.data(), code.size(), &info, &runtime,
                              &profile);
        if (!job.finished) {
            info.snapshot = nullptr;
            break;
        }
        // It read nothing of the game's but its user data: made here, as a Program job would
        // make it from the next draw, with the translation already done
        LOG_INFO(Render_Vulkan, "Compiling %s shader 0x%" PRIx64 " (from its discovery)",
                 Shader::NameOf(info.hw_stage), info.pgm_hash);
        DumpShader(code, info.pgm_hash, info.hw_stage, 0, "bin");
        gcn_bindings_t binding = job.start;
        const ShaderModuleHandle module = ModuleFromProgram(info, runtime, ir_program, 0, binding);
        Shader::StageSpecialization spec = Shader::SpecializationOf(info, runtime, job.start);
        info.snapshot = nullptr;
        if (KeepsShaders()) {
            RegisterShaderMeta(info, spec.fetch_shader_data, spec, HashCombine(job.hash, 0), 0);
        }
        job.program->AddPermut(module, static_cast<Shader::StageSpecialization&&>(spec));
        break;
    }
    case CompileJob::Kind::Program: {
        delete job.program;
        job.program = new Program(job.hw_stage, job.sw_stage, params);
        Shader::Info& info = job.program->info;
        info.snapshot = &job.snapshot;
        gcn_bindings_t binding = job.start;
        const ShaderModuleHandle module = CompileModule(info, job.runtime, code, 0, binding);
        Shader::StageSpecialization spec = Shader::SpecializationOf(info, job.runtime, job.start);
        info.snapshot = nullptr;
        job.stale = !srt_walker_is_same(info.walker, job.snap_walker);
        if (job.stale) {
            // Its flat buffer was of another layout: thrown away, the walker it made kept
            front.drop_module(front.ctx, module);
            break;
        }
        if (KeepsShaders()) {
            RegisterShaderMeta(info, spec.fetch_shader_data, spec, HashCombine(job.hash, 0), 0);
        }
        job.program->AddPermut(module, static_cast<Shader::StageSpecialization&&>(spec));
        break;
    }
    case CompileJob::Kind::Permutation: {
        Shader::Info& new_info = job.fresh;
        new_info.Begin(job.hw_stage, job.sw_stage, params);
        new_info.snapshot = &job.snapshot;
        gcn_bindings_t binding = job.start;
        job.module = CompileModule(new_info, job.runtime, code, job.perm_idx, binding);
        new_info.snapshot = nullptr;
        if (!srt_walker_is_same(new_info.walker, job.snap_walker)) {
            LOG_WARNING(Render_Vulkan,
                        "%s shader 0x%" PRIx64 " permutation %zu: another SRT walker",
                        Shader::NameOf(job.hw_stage), job.hash, job.perm_idx);
        }
        break;
    }
    case CompileJob::Kind::Check: {
        job.fresh.Begin(job.hw_stage, job.sw_stage, params);
        job.fresh.snapshot = &job.snapshot;
        Shader::RuntimeInfo runtime = job.runtime;
        gcn_bindings_t binding = job.start;
        gcn_program_t ir_program;
        gcn_translate_program(&ir_program, &pools, code.data(), code.size(), &job.fresh, &runtime,
                              &profile);
        // Another renderer's binary is a module at once; SPIR-V is made one only if it differs
        const ShaderModuleHandle fresh_module =
            front.module_from_program
                ? front.module_from_program(front.ctx, job.fresh, runtime, ir_program, job.perm_idx)
                : ShaderModuleHandle{};
        size_t spv_count = 0;
        const u32* const spv_words =
            front.module_from_program
                ? nullptr
                : gcn_emit_spirv(&pools.spv, &profile, &runtime, &ir_program, &binding, &spv_count);
        const Common::Span<const u32> spv{spv_words, spv_count};
        job.fresh.snapshot = nullptr;
        // A shader the cache gave is never compiled: dumped here, from this translation, so a
        // dump has every shader the game draws with, the cached ones too
        if (job.perm_idx == 0) {
            DumpShader(code, job.hash, job.hw_stage, 0, "bin");
        }
        if (!front.module_from_program) {
            DumpShader(spv, job.hash, job.hw_stage, job.perm_idx, "spv");
        }
        char kept_name[40];
        snprintf(kept_name, sizeof(kept_name), "0x%016" PRIx64 "_%zu", job.hash, job.perm_idx);
        const Common::Span<const u8> kept_spv =
            Storage::DataBase::Instance().Load(Storage::BlobType::ShaderBinary, kept_name);
        job.same_spv =
            front.module_from_program
                ? fresh_module && !kept_spv.empty() &&
                      front.is_packed(front.ctx, fresh_module, kept_spv.data(), kept_spv.size())
                : !kept_spv.empty() && kept_spv.size() == spv.size_bytes() &&
                      memcmp(kept_spv.data(), spv.data(), kept_spv.size()) == 0;
        job.same_walker = srt_walker_is_same(job.fresh.walker, job.kept_walker) &&
                          job.fresh.flat_words == job.kept_flatbuf_dw;
        job.same_resources = job.kept_resources[0] == job.fresh.buffer_count &&
                             job.kept_resources[1] == job.fresh.image_count &&
                             job.kept_resources[2] == job.fresh.sampler_count &&
                             job.kept_resources[3] == job.fresh.fmask_count &&
                             job.kept_dma == job.fresh.uses_dma;
        if (!job.same_spv || !job.same_walker || !job.same_resources) {
            job.module = front.module_from_program
                             ? fresh_module
                             : front.make_module(front.ctx, spv.data(), spv.size());
        } else if (fresh_module) {
            front.drop_module(front.ctx, fresh_module);
        }
        break;
    }
    case CompileJob::Kind::Graphics: {
        const Shader::Info* stage_ptrs[MaxShaderStages]{};
        for (u32 stage = 0; stage < MaxShaderStages; ++stage) {
            stage_ptrs[stage] = job.has_stage[stage] ? &job.stage_infos[stage] : nullptr;
        }
        job.pipeline = new GraphicsPipeline(
            *instance, *scheduler, *desc_heap, profile, job.key,
            static_cast<VkPipelineCache>(pipeline_cache), stage_ptrs, job.runtimes,
            job.has_fetch ? &job.fetch : nullptr, job.modules, job.sdata, false);
        ++driver_cache_unsaved;
        for (Shader::Info& info : job.stage_infos) {
            info.snapshot = nullptr;
        }
        break;
    }
    }
}

bool PipelineCache::DrainCompiled() {
    mpsc_stack_node_t* node = mpsc_stack_drain(&compile_results);
    if (!node) {
        return false;
    }
    for (node = mpsc_stack_reverse(node); node;) {
        CompileJob* job = reinterpret_cast<CompileJob*>(node);
        node = node->next;
        FileJob(*job);
        delete job;
    }
    return true;
}

void PipelineCache::WaitCompiled() {
    const int key = retro_eventcount_prepare_wait(&compile_results_ec);
    if (!mpsc_stack_empty(&compile_results)) {
        retro_eventcount_cancel_wait(&compile_results_ec);
        return;
    }
    retro_eventcount_commit_wait(&compile_results_ec, key);
}

bool PipelineCache::IsPipelinePending(u64 hash) const {
    for (u32 i = 0; i < num_pending_pipelines; ++i) {
        if (pending_pipelines[i] == hash) {
            return true;
        }
    }
    return false;
}

// The drawing thread's half: files what the compiler thread made
void PipelineCache::FileJob(CompileJob& job) {
    switch (job.kind) {
    case CompileJob::Kind::Discover: {
        // Its walker, for the next draw's snapshot (GetProgram)
        Program* placeholder = FindProgram(job.hash);
        ASSERT(placeholder && placeholder->pending && !placeholder->discovered);
        if (job.code_changed) {
            placeholder->discovery_submitted = false;
            break;
        }
        if (job.tess_wanted) {
            // Where its tessellation constants are: the next draw reads them, and submits the
            // discovery again with them
            placeholder->info = static_cast<Shader::Info&&>(job.program->info);
            placeholder->info.SetUserData({});
            placeholder->tess_located = true;
            placeholder->discovery_submitted = false;
            break;
        }
        if (job.finished) {
            // Made whole: filed as a Program job's is
            *placeholder = static_cast<Program&&>(*job.program);
            placeholder->info.SetUserData({});
            placeholder->pending = false;
            break;
        }
        placeholder->info = static_cast<Shader::Info&&>(job.program->info);
        placeholder->info.SetUserData({});
        placeholder->discovered = true;
        break;
    }
    case CompileJob::Kind::Program: {
        Program* placeholder = FindProgram(job.hash);
        ASSERT(placeholder && placeholder->pending && placeholder->submitted);
        if (job.code_changed) {
            placeholder->submitted = false;
            break;
        }
        if (job.stale) {
            // Taken again at the next draw, with the walker this translation made
            placeholder->info = static_cast<Shader::Info&&>(job.program->info);
            placeholder->info.SetUserData({});
            placeholder->submitted = false;
            break;
        }
        *placeholder = static_cast<Program&&>(*job.program);
        placeholder->info.SetUserData({});
        placeholder->pending = false;
        break;
    }
    case CompileJob::Kind::Permutation: {
        Program* program = FindProgram(job.hash);
        ASSERT(program && job.perm_idx < program->modules.size());
        Program::Module& module = program->modules[job.perm_idx];
        if (job.code_changed) {
            module.again = true; // still pending: submitted again at the next draw
            break;
        }
        module.module = job.module;
        module.pending = false;
        if (KeepsShaders()) {
            RegisterShaderMeta(program->info, module.spec.fetch_shader_data, module.spec,
                               HashCombine(job.hash, job.perm_idx), job.perm_idx);
        }
        break;
    }
    case CompileJob::Kind::Check:
        if (job.code_changed) {
            // Checked again at a later draw
            if (Program* program = FindProgram(job.hash);
                program && job.perm_idx < program->modules.size()) {
                program->modules[job.perm_idx].from_cache = true;
            }
            break;
        }
        if (!job.same_spv || !job.same_walker || !job.same_resources) {
            ReplaceCachedPermutation(job);
        }
        break;
    case CompileJob::Kind::Graphics: {
        for (u32 i = 0; i < num_pending_pipelines; ++i) {
            if (pending_pipelines[i] == job.key_hash) {
                pending_pipelines[i] = pending_pipelines[--num_pending_pipelines];
                break;
            }
        }
        // The pipeline binds from the cache's descriptions, not the copies it was made from
        const Shader::Info* stage_ptrs[MaxShaderStages]{};
        for (u32 stage = 0; stage < MaxShaderStages; ++stage) {
            if (job.has_stage[stage]) {
                const Program* program = FindProgram(job.stage_infos[stage].pgm_hash);
                stage_ptrs[stage] = program ? &program->info : nullptr;
            }
        }
        job.pipeline->SetStages(stage_ptrs);
        if (FindGraphicsPipeline(job.key, job.key_hash)) {
            // Made twice (its shader was replaced meanwhile): the first stays
            Defer([](void* a, void*) { delete static_cast<GraphicsPipeline*>(a); }, job.pipeline);
            break;
        }
        ptr_table_insert(&graphics_pipelines, job.key_hash, job.pipeline);
        RegisterPipelineData(job.key, job.key_hash, job.sdata);
        ++num_new_pipelines;
        break;
    }
    }
    job.pipeline = nullptr;
}

void PipelineCache::ReplaceCachedPermutation(CompileJob& job) {
    Program* program = FindProgram(job.hash);
    if (!program || program->pending || job.perm_idx >= program->modules.size()) {
        return;
    }
    Program::Module& cached = program->modules[job.perm_idx];
    LOG_WARNING(
        Render_Vulkan,
        "Pipeline cache: %s shader 0x%" PRIx64 " permutation %zu differs from its translation "
        "(code %s, SRT walker %s, resources %s); the translation is used, and the cache "
        "is started again at the next start",
        Shader::NameOf(job.hw_stage), job.hash, job.perm_idx, job.same_spv ? "same" : "differs",
        job.same_walker ? "same" : "differs", job.same_resources ? "same" : "differ");

    // The cache is started again at the next start (WarmUp: another build's stamp)
    Storage::DataBase::Instance().SaveCopy(Storage::BlobType::ShaderProfile, "build", "-", 1);

    if (defer_sink) {
        // With the draw pipe, its second thread may be recording with the program's
        // description, which is replaced in place below: the kept permutation stays for this
        // session. Its module is let go of.
        Defer(front.free_module, front.ctx, job.module);
        job.module = ShaderModuleHandle{};
        return;
    }

    // The pipelines made with the kept permutation go, once the GPU is done with them
    const u64 perm_hash = HashCombine(job.hash, job.perm_idx);
    struct StalePipeline {
        u64 hash;
        GraphicsPipeline* pipeline;
    };
    Common::SmallVector<StalePipeline, 16> stale;
    size_t pos = 0;
    while (GraphicsPipeline* p =
               static_cast<GraphicsPipeline*>(ptr_table_next(&graphics_pipelines, &pos))) {
        const GraphicsPipelineKey& key = p->GetGraphicsKey();
        for (u32 stage = 0; stage < MaxShaderStages; ++stage) {
            if (key.stage_hashes[stage] == perm_hash) {
                stale.push_back({key.Hash(), p});
                break;
            }
        }
    }
    for (size_t i = 0; i < stale.size(); ++i) {
        GraphicsPipeline* const p = stale[i].pipeline;
        ptr_table_erase(&graphics_pipelines, stale[i].hash, p);
        Defer([](void* a, void*) { delete static_cast<GraphicsPipeline*>(a); }, p);
    }
    if (ComputePipeline* p = FindComputePipeline(ComputePipelineKey{perm_hash})) {
        ptr_table_erase(&compute_pipelines, perm_hash, p);
        Defer([](void* a, void*) { delete static_cast<ComputePipeline*>(a); }, p);
    }

    const ShaderModuleHandle old_module = cached.module;
    cached.module = job.module;
    Defer(front.free_module, front.ctx, old_module);
    // The permutations share the program's description: the translation's from now on
    program->info = static_cast<Shader::Info&&>(job.fresh);
    program->info.SetUserData({});
}

// Every stage the draw runs, not only those bound so far (a stage being translated stops the
// binding of the ones after it): what it writes (a voxel volume, a buffer of particles) the
// game keeps and does not draw again, so a draw that writes is never left out. Each stage's
// code is looked at once (Program::writes_memory)
bool PipelineCache::StagesWriteMemory() {
    const AmdGpu::Regs& regs = liverpool->regs;
    for (u32 stage = 0; stage <= static_cast<u32>(Shader::HwStage::Local); ++stage) {
        if (!regs.stage_enable.IsStageEnabled(stage)) {
            continue;
        }
        const AmdGpu::ShaderProgram* pgm = regs.ProgramForStage(stage);
        if (!pgm || !pgm->Address<u32*>()) {
            continue;
        }
        const Shader::ShaderParams params = AmdGpu::GetParams(*pgm);
        Program* const program = FindProgram(params.hash);
        bool writes;
        if (program && program->writes_memory >= 0) {
            writes = program->writes_memory != 0;
        } else {
            writes = gcn_code_writes_memory(params.code.data(), params.code.size());
            if (program) {
                program->writes_memory = writes ? 1 : 0;
            }
        }
        if (writes) {
            return true;
        }
    }
    return false;
}

bool PipelineCache::SkipUnready(int& skip, MaySkip may_skip, void* ctx) {
    if (skip < 0) {
        skip = async_compile && !DrawsIntoSmallTargets() && !StagesWriteMemory() &&
               (!may_skip || may_skip(ctx));
    }
    return skip != 0;
}

bool PipelineCache::BindStage(gcn_bindings_t& binding, HwStage stage_in, SwStage stage_out) {
    const AmdGpu::Regs& regs = liverpool->regs;
    GraphicsPipelineKey& key = graphics_key;
    const u32 stage_in_idx = static_cast<u32>(stage_in);
    const u32 stage_out_idx = static_cast<u32>(stage_out);
    if (!regs.stage_enable.IsStageEnabled(stage_in_idx)) {
        key.stage_hashes[stage_out_idx] = 0;
        infos[stage_out_idx] = nullptr;
        return false;
    }

    const AmdGpu::ShaderProgram* pgm = regs.ProgramForStage(stage_in_idx);
    if (!pgm || !pgm->Address<u32*>()) {
        key.stage_hashes[stage_out_idx] = 0;
        infos[stage_out_idx] = nullptr;
        return false;
    }

    const Shader::ShaderParams params = AmdGpu::GetParams(*pgm);
    const Result result = GetProgram(stage_in, stage_out, params, binding);
    infos[stage_out_idx] = result.info;
    modules[stage_out_idx] = result.module;
    key.stage_hashes[stage_out_idx] = result.hash;
    // Being compiled: the stages after it bind after its resources, which are not known yet
    return !stage_pending;
}

/// The backing_lend_run_fn over the memory manager's backing
static u64 CodeRun(void* ctx, u64 addr, u64 size, u64* backing_offset) {
    return static_cast<const Core::MemoryManager*>(ctx)->BackingRun(addr, size, backing_offset);
}

PipelineCache::CompileJob* PipelineCache::MakeJob(HwStage hw_stage, SwStage sw_stage,
                                                  const Shader::ShaderParams& params,
                                                  const Shader::RuntimeInfo& runtime_info,
                                                  const gcn_bindings_t& binding, JobKind kind,
                                                  size_t perm_idx, Program* program) {
    CompileJob* job = new CompileJob;
    job->kind = kind;
    job->hw_stage = hw_stage;
    job->sw_stage = sw_stage;
    memcpy(job->user_data, params.user_data.data(), sizeof(job->user_data));
    // The game's code, borrowed, with what tells whether it is still the same
    (void)program;
    const AmdGpu::BinaryInfo& info = AmdGpu::SearchBinaryInfo(params.code.data());
    job->code = params.code;
    job->code_info = reinterpret_cast<VAddr>(&info);
    job->code_hash = info.shader_hash;
    job->code_crc = info.crc32;
    u64 backing_offset{};
    (void)Core::Memory::Instance()->BackingRun(job->code_info, sizeof(info), &backing_offset);
    job->code_static = backing_offset == ~u64{0};
    Core::MemoryManager* const memory = Core::Memory::Instance();
    if (const void* const lent = backing_lend(CodeRun, memory, memory->BackingBase(), params.Base(),
                                              params.code.size_bytes())) {
        job->code_lent = {static_cast<const u32*>(lent), params.code.size()};
    }
    job->hash = params.hash;
    job->perm_idx = perm_idx;
    job->runtime = runtime_info;
    if (hw_stage == HwStage::Geometry) {
        // The game may have put something else there by the time the compiler thread reads it
        gcn_geometry_info_t& gs = job->runtime.hw.gs;
        job->copy_shader.assign(gs.copy_code, gs.copy_code + gs.copy_word_count);
        gs.copy_code = job->copy_shader.data();
    }
    job->start = binding;
    return job;
}

PipelineCache::Result PipelineCache::PendingResult() {
    stage_pending = true;
    return Result{nullptr, ShaderModuleHandle{}, 0};
}

void PipelineCache::GetShaderName(char* out, size_t size, Shader::HwStage stage, u64 hash,
                                  int perm) {
    if (perm >= 0) {
        snprintf(out, size, "%s_0x%016" PRIx64 "_%d", Shader::NameOf(stage), hash, perm);
    } else {
        snprintf(out, size, "%s_0x%016" PRIx64, Shader::NameOf(stage), hash);
    }
}

void PipelineCache::DumpShader(Common::Span<const u32> code, u64 hash, Shader::HwStage stage,
                               size_t perm_idx, const char* ext) {
    if (!emu_settings_get_dump_shaders()) {
        return;
    }

    char dump_dir[PATH_MAX_LENGTH];
    fill_pathname_join_special(dump_dir,
                               Common::FS::GetUserPathUTF8(Common::FS::PathType::ShaderDir),
                               "dumps", sizeof(dump_dir));
    if (!path_is_directory(dump_dir)) {
        path_mkdir(dump_dir);
    }
    char name[ShaderNameSize];
    GetShaderName(name, sizeof(name), stage, hash, static_cast<int>(perm_idx));
    char filename[ShaderNameSize + 16];
    snprintf(filename, sizeof(filename), "%s.%s", name, ext);
    char path[PATH_MAX_LENGTH];
    fill_pathname_join_special(path, dump_dir, filename, sizeof(path));
    const Common::FS::IOFile file{path, Common::FS::FileAccessMode::Create};
    file.WriteRaw<u32>(code.data(), code.size());
}

std::optional<Common::FS::FileView> PipelineCache::GetShaderPatch(u64 hash, Shader::HwStage stage,
                                                                  size_t perm_idx,
                                                                  const char* ext) {
    if (!has_shader_patches) {
        return {};
    }
    using namespace Common::FS;
    char name[ShaderNameSize];
    GetShaderName(name, sizeof(name), stage, hash, static_cast<int>(perm_idx));
    char filename[ShaderNameSize + 16];
    snprintf(filename, sizeof(filename), "%s.%s", name, ext);
    const std::filesystem::path filepath = GetUserPath(PathType::ShaderDir) / "patch" / filename;
    if (!Common::FS::Exists(filepath)) {
        return {};
    }
    // Mapped where it lies: a mapping starts on a page, so the words are aligned
    return FileView::Map(filepath);
}
} // namespace Vulkan
