// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <bit>
#include <cstring>
#include <file/file_path.h>

#include "common/arch.h"
#include "common/c_bridge.h"
#include "common/io_file.h"
#include "common/logging/classes.h"
#include "common/path_util.h"
#include "common/signal_context.h"
#include "common/string_util.h"
#include "core/emulator_settings.h"
#include "core/memory.h"
#include "core/signals.h"
#include "shader_recompiler/backend/dxil/dxil_ir.h"
#include "shader_recompiler/frontend/fetch_shader.h"
#include "shader_recompiler/frontend/gcn_cfg.h"
#include "shader_recompiler/frontend/gcn_decode.h"
#include "shader_recompiler/frontend/gcn_syntax.h"
#include "shader_recompiler/frontend/translate/gcn_translate.h"
#include "shader_recompiler/ir/attribute.h"
#include "shader_recompiler/ir/passes/ir_passes.h"
#include "shader_recompiler/ir/program.h"
#include "shader_recompiler/profile.h"
#include "shader_recompiler/recompiler.h"

#if defined(__aarch64__) && defined(__linux__)
#include <ucontext.h>
#endif

namespace Shader {

static_assert(u32(SwStage::Fragment) == GCN_STAGE_PIXEL &&
              u32(SwStage::TessellationControl) == GCN_STAGE_HULL &&
              u32(SwStage::TessellationEval) == GCN_STAGE_DOMAIN &&
              u32(SwStage::Vertex) == GCN_STAGE_VERTEX &&
              u32(SwStage::Geometry) == GCN_STAGE_GEOMETRY &&
              u32(SwStage::Compute) == GCN_STAGE_COMPUTE);
static_assert(u32(IR::Attribute::Param0) == IR_ATTRIBUTE_PARAMETER_0 &&
              u32(IR::Attribute::VertexId) == IR_ATTRIBUTE_VERTEX_ID &&
              u32(IR::Attribute::PrimitiveId) == IR_ATTRIBUTE_PRIMITIVE_ID &&
              u32(IR::Attribute::InstanceId) == IR_ATTRIBUTE_INSTANCE_ID &&
              u32(IR::Attribute::IsFrontFace) == IR_ATTRIBUTE_IS_FRONT_FACE &&
              u32(IR::Attribute::WorkgroupId) == IR_ATTRIBUTE_WORKGROUP_ID &&
              u32(IR::Attribute::LocalInvocationId) == IR_ATTRIBUTE_LOCAL_INVOCATION_ID &&
              u32(IR::Attribute::FragCoord) == IR_ATTRIBUTE_PIXEL_PLACE &&
              u32(IR::Attribute::BaryCoordNoPersp) == IR_ATTRIBUTE_BARYCENTRIC_NO_PERSPECTIVE &&
              u32(IR::Attribute::BaryCoordSmooth) == IR_ATTRIBUTE_BARYCENTRIC_SMOOTH &&
              u32(IR::Attribute::BaryCoordPullModel) == IR_ATTRIBUTE_BARYCENTRIC_PULL_MODEL &&
              u32(IR::Attribute::TessellationEvaluationPointU) == IR_ATTRIBUTE_TESS_POINT_U &&
              u32(IR::Attribute::PackedHullInvocationInfo) == IR_ATTRIBUTE_PACKED_HULL_INVOCATION &&
              u32(IR::Attribute::OffChipLdsBase) == IR_ATTRIBUTE_OFF_CHIP_BASE &&
              u32(IR::Attribute::TessFactorsBufferBase) == IR_ATTRIBUTE_TESS_FACTORS_BASE &&
              u32(IR::Attribute::SampleMask) == IR_ATTRIBUTE_SAMPLE_MASK &&
              u32(IR::Attribute::PackedAncillary) == IR_ATTRIBUTE_PACKED_ANCILLARY &&
              u32(IR::Attribute::BaseVertex) == IR_ATTRIBUTE_BASE_VERTEX &&
              u32(IR::Attribute::BaseInstance) == IR_ATTRIBUTE_BASE_INSTANCE &&
              u32(IR::Attribute::IsHelperInvocation) == IR_ATTRIBUTE_IS_HELPER);
static_assert(u32(AmdGpu::PrimitiveType::TriangleStrip) == 6 &&
              u32(AmdGpu::PrimitiveType::AdjTriangleStrip) == 13 &&
              u32(AmdGpu::PrimitiveType::RectList) == 17);
static_assert(sizeof(AmdGpu::PsInput) == sizeof(u32) &&
              sizeof(HwFragmentRuntimeInfo::PsInput) == sizeof(uint16_t) &&
              sizeof(Info::Interpolation) == 2);
static_assert(GCN_QUALIFIER_SMOOTH == u32(Qualifier::Smooth) &&
              GCN_QUALIFIER_SAMPLE == u32(Qualifier::Sample) &&
              GCN_COLOR_TARGETS == MaxColorBuffers);

/// Whether a host whose GPU rounds floats up on the way to @target needs them a little less
static bool RoundsUp(const Profile& profile, const PsColorBuffer& target) {
    using enum AmdGpu::NumberFormat;
    using enum AmdGpu::DataFormat;
    return profile.needs_unorm_fixup &&
           (target.num_format == Unorm || target.num_format == Snorm ||
            target.num_format == Srgb) &&
           (target.data_format == Format8 || target.data_format == Format8_8 ||
            target.data_format == Format8_8_8_8);
}

/// What the translation of a pixel shader goes by
static void DescribePixelStage(gcn_pixel_stage_t& pixel, Info& info,
                               const HwFragmentRuntimeInfo& fs, const Profile& profile) {
    for (u32 i = 0; i < MaxColorBuffers; i++) {
        const PsColorBuffer& target = fs.color_buffers[i];
        gcn_color_target_t& out = pixel.targets[i];
        out.export_format = static_cast<u8>(target.export_format);
        out.number_conversion = static_cast<u8>(target.num_conversion);
        out.rounds_up = RoundsUp(profile, target);
        for (u32 comp = 0; comp < 4; comp++) {
            out.component_from[comp] = static_cast<u8>(target.swizzle.Map(comp));
        }
    }
    pixel.depth_format = static_cast<u32>(fs.z_export_format);
    pixel.depth_mask = fs.mrtz_mask;
    pixel.has_dual_source = fs.dual_source_blending;
    pixel.reads_vertices = profile.supports_amd_shader_explicit_vertex_parameter ||
                           profile.supports_fragment_shader_barycentric;
    pixel.is_by_hand = profile.needs_manual_interpolation;
    pixel.inputs = reinterpret_cast<const uint16_t*>(fs.inputs.data());
    pixel.input_qualifiers = reinterpret_cast<uint8_t(*)[2]>(info.fs_interpolation.data());
    pixel.target_mask = &info.mrt_mask;
    gcn_describe_pixel(&pixel, std::bit_cast<u32>(fs.addr_flags));
}

/// Which user data an indirect draw's first vertex or instance goes to, by the register of the
/// console's it is written to
static u32 UserRegister(u16 sgpr_offset, HwStage hw_stage) {
    static constexpr std::array indirect_sgpr_offsets{0u, 0x4cu, 0u, 0xccu, 0u, 0x14cu};
    if (!sgpr_offset) {
        return GCN_NO_REGISTER;
    }
    const u32 ud_reg = sgpr_offset - indirect_sgpr_offsets[u32(hw_stage)];
    ASSERT_MSG(ud_reg < 16, "Out of bounds indirect SGPR copy");
    return ud_reg;
}

/// What is in the registers as the program starts
static gcn_start_t DescribeStart(const Info& info, const RuntimeInfo& runtime_info,
                                 const Profile& profile, const gcn_fetch_t* fetch) {
    gcn_start_t start{};
    start.start_stage = static_cast<u32>(info.sw_stage);
    start.user_data_count = runtime_info.props.num_user_data;
    start.input_count = runtime_info.props.num_input_vgprs;
    switch (info.sw_stage) {
    case SwStage::Vertex: {
        const auto& vs = runtime_info.sw.vs;
        start.is_local = info.hw_stage == HwStage::Local;
        start.is_indirect = vs.is_indirect;
        start.counts_from_draw = profile.numbers_from_draw_start;
        start.vertex_register = UserRegister(vs.vertex_sgpr_offset, info.hw_stage);
        start.instance_register = UserRegister(vs.instance_sgpr_offset, info.hw_stage);
        start.step_rates[0] = vs.step_rate_0;
        start.step_rates[1] = vs.step_rate_1;
        start.fetch = fetch;
        break;
    }
    case SwStage::Fragment: {
        const HwFragmentRuntimeInfo& fs = runtime_info.hw.fs;
        start.pixel_registers = std::bit_cast<u32>(fs.addr_flags);
        start.pixel_enabled = std::bit_cast<u32>(fs.en_flags);
        start.sample_count = fs.num_samples;
        start.front_is_bits = fs.front_face_all_bits;
        break;
    }
    case SwStage::TessellationControl:
        start.has_off_chip = runtime_info.sw.tcs.offchip_lds_enable;
        break;
    case SwStage::Geometry:
        start.primitive_type = static_cast<u32>(runtime_info.hw.gs.in_primitive);
        break;
    case SwStage::Compute:
        for (u32 i = 0; i < 3; i++) {
            start.group_registers[i] = runtime_info.hw.cs.tgid_enable[i];
        }
        break;
    default:
        break;
    }
    return start;
}

/// The fetch shader's code, its first @num_dwords words, by way of the memory behind the game's
/// address: this runs on the compiler thread, which must not wait for a page the GPU has written
/// (common/backing_lend.h). What is not there reads as zeros.
static void ReadFetchShaderCode(const Info& info, u32 sgpr_base, u32* out, size_t num_dwords) {
    Core::Memory::Instance()->CopySparseMemory(
        reinterpret_cast<VAddr>(Gcn::GetFetchShaderCode(info, sgpr_base)),
        reinterpret_cast<u8*>(out), num_dwords * sizeof(u32));
}

static void DumpFetchShader(const Info& info, const gcn_fetch_t& fetch) {
    using namespace Common::FS;
    const std::filesystem::path dump_dir = GetUserPath(PathType::ShaderDir) / "dumps";
    if (!Common::FS::Exists(dump_dir)) {
        Common::FS::CreateDirectories(dump_dir);
    }
    const std::string filename =
        Common::StringFromFormat("vs_0x%016" PRIx64 ".fetch.bin", info.pgm_hash);
    const Common::FS::IOFile file = IOFile{dump_dir / filename, FileAccessMode::Create};
    u32 code[GCN_FETCH_WORDS_MAX];
    ReadFetchShaderCode(info, info.fetch_shader_sgpr_base, code, GCN_FETCH_WORDS_MAX);
    file.WriteRaw<u8>(code, std::min<size_t>(fetch.size, sizeof(code)));
}

/// The fetch shader's own code in place of its call, its loads as the shader's own: for finding
/// faults
static void InlineFetchShader(gcn_translator_t& translator, const Info& info, u32 sgpr_base) {
    u32 code[GCN_FETCH_WORDS_MAX];
    ReadFetchShaderCode(info, sgpr_base, code, GCN_FETCH_WORDS_MAX);
    const u32* const end = code + GCN_FETCH_WORDS_MAX;
    gcn_inst_t inst;
    for (const u32* next = code; next != end;) {
        next = gcn_decode(next, end, &inst);
        if (inst.opcode == Gcn::Opcode::S_SETPC_B64) {
            // Assume we're swapping back to the main shader.
            break;
        }
        gcn_translate_inst(&translator, &inst);
    }
}

/// A call of the fetch shader, whose address is in @sgpr_base. Gives what it does, where that is
/// known by itself: parsed into @storage, if a snapshot does not have it.
static const Gcn::FetchShaderData* TranslateFetchShader(gcn_translator_t& translator, Info& info,
                                                        u32 sgpr_base,
                                                        Gcn::FetchShaderData& storage) {
    ASSERT(info.hw_stage == HwStage::Vertex || info.hw_stage == HwStage::Export ||
           info.hw_stage == HwStage::Local);
    if (emu_settings_get_inline_fetch_shader()) {
        InlineFetchShader(translator, info, sgpr_base);
        return nullptr;
    }
    info.has_fetch_shader = true;
    info.fetch_shader_sgpr_base = sgpr_base;
    if (info.snapshot && info.snapshot->discover_only) {
        // Where the fetch shader is, for the drawing thread to parse: nothing more is wanted
        return nullptr;
    }
    const Gcn::FetchShaderData* const fetch = Gcn::FindFetchShader(info, storage);
    ASSERT(fetch);
    if (emu_settings_get_dump_shaders()) {
        DumpFetchShader(info, *fetch);
    }

    // The V# of each attribute says how many components it has, and of which kind
    gcn_vertex_format_t formats[GCN_FETCH_ATTRIBUTES_MAX];
    for (u32 i = 0; i < fetch->num_attributes; i++) {
        const AmdGpu::Buffer buffer = fetch->Attributes()[i].GetSharp(info);
        const AmdGpu::CompMapping swizzle = buffer.DstSelect();
        formats[i].number_conversion = static_cast<u32>(buffer.GetNumberConversion());
        for (u32 comp = 0; comp < 4; comp++) {
            formats[i].selectors[comp] = static_cast<u8>(swizzle.array[comp]);
        }
    }
    gcn_translate_fetch(&translator, fetch, formats);
    return fetch;
}

/// The blocks @first_block leads to, each after those it leads to
static IR::BlockList PostOrder(ir_block_t* first_block) {
    ir_scratch_list_t found{};
    ir_post_order(first_block, &found);
    const size_t bytes = found.item_count * sizeof(ir_block_t*);
    auto** const blocks = static_cast<ir_block_t**>(ir_inst_pool_take(first_block->pool, bytes));
    std::memcpy(blocks, found.items, bytes);
    ir_scratch_reset(first_block->pool);
    return IR::CppBlocks(blocks, found.item_count);
}

void EmitControlFlowGraph(IR::Program& program, Pools& pools, RuntimeInfo& runtime_info,
                          const Profile& profile) {
    Info& info = program.info;
    Gcn::FetchShaderData storage;
    const Gcn::FetchShaderData* fetch = nullptr;
    gcn_pixel_stage_t pixel{};
    gcn_spilled_t spilled{};
    gcn_translator_t translator{};
    translator.clamps_nan = runtime_info.props.dx10_clamp;
    // The field has 8 bits, and all 256 registers are 0 in it
    translator.vector_count =
        runtime_info.props.num_allocated_vgprs ? runtime_info.props.num_allocated_vgprs : 256;
    translator.has_float16 = profile.support_float16;
    translator.position_outputs = reinterpret_cast<const u8*>(runtime_info.hw.vs.outputs.data());
    translator.is_before_tessellation =
        info.sw_stage == SwStage::Vertex && runtime_info.sw.vs.tess_emulated_primitive;
    if (info.hw_stage == HwStage::Fragment) {
        DescribePixelStage(pixel, info, runtime_info.hw.fs, profile);
        spilled.next_register = translator.vector_count;
        translator.pixel = &pixel;
        translator.spilled = &spilled;
    }

    ir_inst_pool_t* const pool = pools.inst_pool.Pool();
    auto** const blocks = static_cast<ir_block_t**>(
        ir_inst_pool_take(pool, pools.gcn_cfg.num_blocks * sizeof(ir_block_t*)));
    u32 num_blocks = 0;
    for (gcn_block_t* block = pools.gcn_cfg.first; block; block = block->next) {
        const gcn_inst_t* const insts = pools.gcn_insts.insts + block->begin_index;
        const size_t count = block->end_index - block->begin_index + 1;
        block->ir_block = ir_block_new(pool);
        gcn_begin_block(&translator, block->ir_block, block->begin);
        for (size_t done = 0; done < count; done++) {
            done += gcn_translate_code(&translator, insts + done, count - done);
            if (done < count) {
                translator.next_address += insts[done].length;
                fetch = TranslateFetchShader(translator, info, insts[done].src[0].code, storage);
            }
        }
        gcn_end_block(&translator, block->cond);
        blocks[num_blocks++] = block->ir_block;
    }
    program.blocks = IR::CppBlocks(blocks, num_blocks);
    const gcn_start_t start = DescribeStart(info, runtime_info, profile, fetch);
    gcn_translate_start(&translator, blocks[0], &start);
    info.translation_failed |= translator.has_failed != 0;
    ASSERT_MSG(!info.translation_failed, "Shader translation has failed");
    for (const gcn_block_t* block = pools.gcn_cfg.first; block; block = block->next) {
        if (block->branch_true) {
            ir_block_add_next(block->ir_block, block->branch_true->ir_block);
        }
        if (block->branch_false) {
            ir_block_add_next(block->ir_block, block->branch_false->ir_block);
        }
    }
    program.post_order_blocks = PostOrder(program.blocks.front());
}

static_assert(sizeof(IR::AbstractSyntaxNode) == sizeof(ir_syntax_node_t) &&
              sizeof(IR::Value) == sizeof(ir_value_t) &&
              offsetof(IR::AbstractSyntaxNode, type) == offsetof(ir_syntax_node_t, type) &&
              static_cast<u32>(IR::AbstractSyntaxNode::Type::Break) == DXIL_IR_NODE_BREAK);

/// What the host's shared memory cannot be used as is made of words, or put into a buffer
static void LowerSharedMemory(IR::Program& program, const RuntimeInfo& runtime_info,
                              const Profile& profile) {
    if (program.info.hw_stage != HwStage::Compute) {
        return;
    }
    ir_block_t* const* const blocks = IR::CBlocks(program.blocks);
    const u32 count = static_cast<u32>(program.blocks.size());
    if (!profile.supports_workgroup_explicit_memory_layout) {
        ir_simplify_shared_memory(blocks, count);
    }
    // A buffer when there is more of it than the host has, or it is used as several types that
    // cannot be laid over each other
    const u32 shared_memory_size = runtime_info.hw.cs.shared_memory_size;
    const u32 types = ir_shared_memory_types(blocks, count);
    if (types == 0 ||
        (shared_memory_size <= profile.max_shared_memory_size &&
         (profile.supports_workgroup_explicit_memory_layout || std::popcount(types) == 1))) {
        return;
    }
    const u32 binding = static_cast<u32>(program.info.buffers.size());
    program.info.buffers.push_back(gcn_own_buffer(GCN_BUFFER_SHARED_MEMORY, types, true));
    ir_shared_memory_to_buffer(blocks, count, binding, shared_memory_size);
}

static void InsertSharedMemoryBarriers(IR::Program& program, const RuntimeInfo& runtime_info,
                                       const Profile& profile) {
    const HwComputeRuntimeInfo& cs = runtime_info.hw.cs;
    if (program.info.hw_stage != HwStage::Compute || cs.shared_memory_size == 0) {
        return;
    }
    // The compiler omits the barriers the shader's source asked for when the whole workgroup is
    // in one wave: its threads then run in step, and what one wrote to shared memory is there
    // when another reads it. (A group of 8x4 threads that fills shared memory per thread and
    // then sums over all of them, as UE4's exposure histogram does, has no S_BARRIER in its code
    // at all.) Only a workgroup of more than one wave has to carry its own.
    const u32 num_threads = cs.workgroup_size[0] * cs.workgroup_size[1] * cs.workgroup_size[2];
    ir_insert_shared_barriers(
        IR::CNodes(program.syntax_list), static_cast<u32>(program.syntax_list.size()),
        cs.workgroup_size.data(), num_threads <= IR_WAVE_LANES && profile.needs_lds_barriers);
}

static void LowerWaves(IR::Program& program, const RuntimeInfo& runtime_info,
                       const Profile& profile) {
    if (program.info.hw_stage != HwStage::Compute || profile.subgroup_size >= IR_WAVE_LANES) {
        return;
    }
    const HwComputeRuntimeInfo& cs = runtime_info.hw.cs;
    const ir_wave_info_t wave_info = {
        .host_lanes = profile.subgroup_size,
        .thread_count = cs.workgroup_size[0] * cs.workgroup_size[1] * cs.workgroup_size[2],
        .shared_memory_size = cs.shared_memory_size,
    };
    program.info.shared_memory_scratch_size = ir_lower_waves(
        IR::CBlocks(program.blocks), static_cast<u32>(program.blocks.size()),
        IR::CNodes(program.syntax_list), static_cast<u32>(program.syntax_list.size()), &wave_info);
}

/// Drops the pixels beyond the clip distances the vertex shader exports, where the host's
/// hardware interpolates them wrongly
static void EmulateClipDistances(IR::Program& program, RuntimeInfo& runtime_info) {
    HwFragmentRuntimeInfo& fs = runtime_info.hw.fs;
    if (program.info.sw_stage != SwStage::Fragment || !fs.clip_distance_emulation) {
        return;
    }
    // How many the vertex shader has is not known yet: four are taken for the most there are (of
    // eight), so that they take one input
    ir_discard_by_distances(program.blocks.front(), IR_ATTRIBUTE_PARAMETER_0 + fs.num_inputs,
                            MaxEmulatedClipDistances);
    ++fs.num_inputs;
}

/// Makes the host's inputs, outputs and tessellation levels of what a hull or domain shader
/// does. False for a discovery without the draw's tessellation constants: it has found where
/// they are and stopped (GuestSnapshot::tess_wanted), the program not changed.
static bool LowerTessellation(IR::Program& program, RuntimeInfo& runtime_info) {
    Info& info = program.info;
    ir_block_t* const* const blocks = IR::CBlocks(program.blocks);
    const u32 count = static_cast<u32>(program.blocks.size());
    const auto check = [&info](const char* wrong) {
        ASSERT_MSG(!wrong, "%s (shader 0x%" PRIx64 ")", wrong, info.pgm_hash);
    };

    ir_tess_sharp_t sharp{};
    check(ir_find_tess_constants(blocks, count, &sharp));
    info.tess_consts_ptr_base = sharp.pointer_register == IR_TESS_NO_POINTER
                                    ? IR::ScalarReg::Max
                                    : static_cast<IR::ScalarReg>(sharp.pointer_register);
    info.tess_consts_dword_offset = static_cast<s32>(sharp.word_offset);
    TessellationDataConstantBuffer constants;
    info.ReadTessConstantBuffer(constants);
    runtime_info.InitFromTessConstants(constants);
    if (info.snapshot && info.snapshot->discover_only && !info.snapshot->tess) {
        // Found where the constants are; their values are the next draw's (GuestSnapshot)
        if (info.snapshot->tess_wanted) {
            *info.snapshot->tess_wanted = true;
        }
        return false;
    }

    ir_tess_info_t tess{};
    tess.input_stride = constants.ls_stride;
    tess.output_stride = constants.hs_cp_stride;
    tess.patch_words = constants.patch_const_size / 4;
    if (info.sw_stage == SwStage::TessellationControl) {
        const SwTessControlRuntimeInfo& tcs = runtime_info.sw.tcs;
        const bool is_quad = tcs.tess_type == AmdGpu::TessellationType::Quad;
        const bool is_isoline = tcs.tess_type == AmdGpu::TessellationType::Isoline;
        tess.is_hull = true;
        tess.is_passthrough = tcs.IsPassthrough();
        tess.outer_count = is_isoline ? 2 : is_quad ? 4 : 3;
        tess.inner_count = is_isoline ? 0 : is_quad ? 2 : 1;
    }
    check(ir_resolve_tess_constants(blocks, count, &sharp, &tess));
    Optimization::ConstantPropagationPass(program.post_order_blocks);
    check(ir_lower_tessellation(blocks, count, &tess));
    return true;
}

static_assert(sizeof(OutputMap) == 4 &&
              static_cast<u32>(Output::ViewportIndex) == IR_OUTPUT_VIEWPORT_INDEX &&
              static_cast<u32>(Output::ClipDist7) == IR_OUTPUT_END - 1);

/// Makes outputs and inputs of what the stages before the rasterizer hand on through memory
static void LowerRings(IR::Program& program, const RuntimeInfo& runtime_info) {
    Info& info = program.info;
    ir_block_t* const* const blocks = IR::CBlocks(program.blocks);
    const u32 count = static_cast<u32>(program.blocks.size());
    const char* wrong = nullptr;
    switch (info.hw_stage) {
    case HwStage::Local:
        wrong = ir_lower_local_outputs(blocks, count);
        break;
    case HwStage::Export:
        wrong = ir_lower_export_ring(blocks, count, runtime_info.hw.es.vertex_data_size);
        break;
    case HwStage::Geometry: {
        const HwGeometryRuntimeInfo& gs = runtime_info.hw.gs;
        gcn_copy_shader_t copy;
        if (!gcn_copy_shader_parse(&copy, gs.vs_copy.data(), gs.vs_copy.size())) {
            LOG_ERROR(Render_Recompiler,
                      "Geometry shader 0x%" PRIx64 " draws nothing: 0x%" PRIx64
                      ", %zu words from 0x%x on, is no copy shader",
                      info.pgm_hash, gs.vs_copy_hash, gs.vs_copy.size(),
                      gs.vs_copy.empty() ? 0u : gs.vs_copy[0]);
        } else if (copy.unknown_count) {
            LOG_ERROR(Render_Recompiler,
                      "Geometry shader 0x%" PRIx64 " lacks %u outputs: copy shader 0x%" PRIx64
                      " loads them from an offset that is not known (0x%x)",
                      info.pgm_hash, copy.unknown_count, gs.vs_copy_hash, copy.unknown_code);
        }
        info.gs_num_params = copy.parameter_count;
        u32 vertex_words = gs.out_vertex_data_size;
        if (copy.load_count > vertex_words) {
            LOG_WARNING(Render_Recompiler,
                        "VERT_ITEMSIZE %u is different than actual number of dwords per vertex %u",
                        vertex_words, copy.load_count);
            vertex_words = copy.load_count;
        }
        const ir_geometry_info_t geometry = {
            .copy = &copy,
            .outputs = reinterpret_cast<const u8*>(gs.outputs.data()),
            .vertex_count = gs.output_vertices,
            .vertex_words = vertex_words,
        };
        wrong = ir_lower_geometry_rings(blocks, count, &geometry);
        break;
    }
    default:
        break;
    }
    ASSERT_MSG(!wrong, "%s (shader 0x%" PRIx64 ")", wrong, info.pgm_hash);
}

/// Lowers the fixed-function user clip planes in PA_CL_UCP_*, enabled by the UCP_ENA bits of
/// PA_CL_CLIP_CNTL, to clip distances. Planes apply to the post-transform position and change per
/// draw, so they are supplied through a per-draw uniform buffer.
static void LowerUserClipPlanes(IR::Program& program, const RuntimeInfo& runtime_info) {
    Info& info = program.info;
    if (info.hw_stage != HwStage::Vertex) {
        return;
    }
    const u32 binding = static_cast<u32>(info.buffers.size());
    info.buffers.push_back(gcn_own_buffer(GCN_BUFFER_CLIP_PLANES, IR_VALUE_F32, false));
    const HwVertexRuntimeInfo& vs = runtime_info.hw.vs;
    if (vs.user_clip_plane_mask == 0) {
        return;
    }
    // GCN clips against user planes and shader-exported distances independently, but both share
    // the eight ClipDistance slots here, and the guest's exports own their indices. Lowering is
    // skipped for such shaders, which restores the previous behavior of clipping by the exported
    // distances alone.
    for (u32 i = 0; i < vs.num_outputs; ++i) {
        for (const Output output : vs.outputs[i]) {
            if (output >= Output::ClipDist0 && output <= Output::ClipDist7) {
                LOG_WARNING(Render_Recompiler,
                            "Skipping user clip planes: shader 0x%" PRIx64
                            " exports its own clip distances",
                            info.pgm_hash);
                return;
            }
        }
    }
    ir_lower_clip_planes(IR::CBlocks(program.blocks), static_cast<u32>(program.blocks.size()),
                         vs.user_clip_plane_mask, binding);
}

#if defined(ARCH_X86_64) || defined(__linux__)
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

void HandleWalkerFaults() {
    srt_shared_walkers_setup([] {
#if defined(ARCH_X86_64) || defined(__linux__)
        // Called after the memory invalidation handler
        Core::Signals::Instance()->RegisterAccessViolationHandler(WalkerFault, 1);
#endif
    });
}

/// What the shader reads through its user data, read ahead of it into the flat buffer
static void FlattenUserData(IR::Program& program, srt_program_t& srt) {
    Info& info = program.info;
    const char* const wrong = ir_flatten_user_data(
        IR::CBlocks(program.post_order_blocks), static_cast<u32>(program.post_order_blocks.size()),
        &srt, NUM_USER_DATA_REGS, &info.walker, &info.flat_words);
    ASSERT_MSG(!wrong, "%s (shader 0x%" PRIx64 ")", wrong, info.pgm_hash);
    if (info.walker && emu_settings_get_dump_shaders()) {
        char path[4096];
        const size_t length = c_get_user_path(C_USER_PATH_SHADER, path, sizeof(path));
        if (length + 64 < sizeof(path)) {
            strcpy(path + length, "/dumps");
            path_mkdir(path);
            snprintf(path + length, sizeof(path) - length,
                     "/dumps/%s_0x%016" PRIx64 ".srtprogram.txt", NameOf(info.hw_stage),
                     info.pgm_hash);
            srt_walker_dump(info.walker, path);
        }
    }
    info.RefreshFlatBuf();
}

/// Gives the resources ir_discover_resources found their bindings
static void BindResources(Info& info, ir_resource_t* uses, const Profile& profile) {
    gcn_resources_t resources = info.Resources();
    // The lists are filled in where they are
    info.buffers.resize(NUM_BUFFERS);
    info.images.resize(NUM_IMAGES);
    info.samplers.resize(NUM_SAMPLERS);
    info.fmasks.resize(NUM_FMASKS);
    const gcn_binding_info_t binding_info{
        .flat = info.FlatBuf(),
        .program_base = info.PgmBase(),
        .is_pixel = info.hw_stage == HwStage::Fragment,
        .is_compute = info.sw_stage == SwStage::Compute,
        .has_buffer_float_extremes = profile.supports_buffer_fp32_atomic_min_max,
        .has_image_float_extremes = profile.supports_image_fp32_atomic_min_max,
        .has_storage_levels = profile.supports_image_load_store_lod,
    };
    gcn_bind_resources(&resources, uses, &binding_info);
    info.buffers.resize(resources.buffer_count);
    info.images.resize(resources.image_count);
    info.samplers.resize(resources.sampler_count);
    info.fmasks.resize(resources.fmask_count);
}

/// An indirect draw's first vertex and instance, read from the draw's own arguments where the
/// device does not tell the shader what they are
static void LowerDrawStart(IR::Program& program, const Profile& profile) {
    Info& info = program.info;
    if (profile.numbers_from_draw_start && info.sw_stage == SwStage::Vertex &&
        ir_lower_draw_start(IR::CBlocks(program.blocks), static_cast<u32>(program.blocks.size()),
                            static_cast<u32>(info.buffers.size()))) {
        info.buffers.push_back(gcn_own_buffer(GCN_BUFFER_DRAW_START, IR_VALUE_U32, false));
    }
}

/// What the program uses, for the back ends and the pipelines
static void CollectShaderInfo(IR::Program& program) {
    Info& info = program.info;
    ir_usage_t usage{};
    usage.loads = info.loads.flags.data();
    usage.stores = info.stores.flags.data();
    ir_collect_usage(IR::CBlocks(program.post_order_blocks),
                     static_cast<u32>(program.post_order_blocks.size()), &usage);
    const auto uses = [&usage](u32 bits) { return (usage.bits & bits) != 0; };
    info.usage_bits |= usage.bits;
    info.uses_patches |= usage.patches;
    info.shared_types |= static_cast<IR::Type>(usage.shared_types);
    info.has_bitwise_xor |= uses(IR_USES_XOR);

    if (uses(IR_USES_FLAT_BUFFER) && !info.has_flatbuf) {
        info.buffers.push_back(gcn_own_buffer(GCN_BUFFER_USER_DATA, IR_VALUE_U32, false));
        info.has_flatbuf = true;
    }
    info.uses_dma = uses(IR_USES_GAME_MEMORY) && emu_settings_get_direct_memory_access_enabled();
    if (info.uses_dma) {
        info.buffers.push_back(gcn_own_buffer(GCN_BUFFER_PAGE_TABLE, IR_VALUE_U64, true));
        info.buffers.push_back(gcn_own_buffer(GCN_BUFFER_FAULTS, IR_VALUE_U32, true));
        LOG_ERROR(Render, "Enabling DMA for shader 0x%" PRIx64, info.pgm_hash);
    }
}

IR::Program TranslateProgram(const std::span<const u32>& code, Pools& pools, Info& info,
                             RuntimeInfo& runtime_info, const Profile& profile) {
    // Ensure first instruction is expected.
    constexpr u32 token_mov_vcchi = 0xBEEB03FF;
    if (code[0] != token_mov_vcchi) {
        LOG_WARNING(Render_Recompiler, "First instruction is not s_mov_b32 vcc_hi, #imm");
    }

    // Clear any previous pooled data.
    pools.ReleaseContents();

    // Decode the instructions and make their control flow graph, in the storage the last
    // translation left
    IR::Program program{info};
    ASSERT_MSG(gcn_inst_list_decode(&pools.gcn_insts, code.data(), code.size()) &&
                   gcn_cfg_build(&pools.gcn_cfg, pools.gcn_insts.insts, pools.gcn_insts.count,
                                 code.size()),
               "No memory for a shader of %zu words", code.size());
    EmitControlFlowGraph(program, pools, runtime_info, profile);

    // On NVIDIA GPUs HW interpolation of clip distance values seems broken, and we need to emulate
    // it with expensive discard in PS.
    EmulateClipDistances(program, runtime_info);

    // Run optimization passes on unstructured graph
    if (!profile.support_float64) {
        Shader::Optimization::LowerFp64ToFp32(program);
    }
    Shader::Optimization::SsaRewritePass(program);
    Shader::Optimization::ConstantPropagationPass(program.post_order_blocks);
    Shader::Optimization::ReadLaneEliminationPass(program);
    if ((info.sw_stage == SwStage::TessellationControl ||
         info.sw_stage == SwStage::TessellationEval) &&
        !LowerTessellation(program, runtime_info)) {
        return program;
    }
    LowerRings(program, runtime_info);
    Shader::IR::DumpProgram(program, info, "pre-res-discover.");
    ir_resource_t* const resources =
        ir_discover_resources(IR::CBlocks(program.blocks), static_cast<u32>(program.blocks.size()));
    FlattenUserData(program, pools.srt);
    if (info.snapshot && info.snapshot->discover_only) {
        // The walker is made: all a discovery is for (GuestSnapshot), unless the shader reads
        // nothing a snapshot would hold beyond the user data the discovery already has. Then
        // the flat buffer is that user data whichever draw it came from, and the rest of the
        // translation is as one from a snapshot would be: it goes on from here.
        const bool reads_beyond_user_data =
            info.walker || info.has_fetch_shader || info.sw_stage == SwStage::TessellationControl ||
            info.sw_stage == SwStage::TessellationEval || info.tess_consts_dword_offset >= 0;
        if (!info.snapshot->finished || reads_beyond_user_data) {
            return program;
        }
        *info.snapshot->finished = true;
    }
    Shader::IR::DumpProgram(program, info, "pre-res-patch.");
    BindResources(info, resources, profile);
    LowerSharedMemory(program, runtime_info, profile);
    LowerUserClipPlanes(program, runtime_info);
    LowerDrawStart(program, profile);
    Shader::Optimization::PhiSimplificationPass(program);
    Shader::Optimization::InverseBallotEliminationPass(program);
    Shader::IR::DumpProgram(program, info, "pre-lower-phi.");

    // Prepare for structurization by clearing flow graph and lowering phis
    for (Shader::IR::Block* ir_block : program.blocks) {
        ir_block_clear_edges(ir_block);
    }
    Shader::Optimization::LowerPhisToRegsPass(program);

    // Structurize control flow graph and create program.
    gcn_syntax_t syntax;
    gcn_syntax_build(&syntax, &pools.gcn_structure, &pools.gcn_cfg, pools.inst_pool.Pool());
    program.syntax_list = {reinterpret_cast<const IR::AbstractSyntaxNode*>(syntax.syntax_nodes),
                           syntax.node_count};
    program.blocks = IR::CppBlocks(syntax.syntax_blocks, syntax.block_count);
    program.post_order_blocks = PostOrder(syntax.syntax_blocks[0]);

    // Run optimization passes on structured graph
    Shader::Optimization::SsaRepairPass(program);
    Shader::Optimization::SsaRewritePass(program);
    InsertSharedMemoryBarriers(program, runtime_info, profile);
    Shader::Optimization::DeadCodeEliminationPass(program);
    LowerWaves(program, runtime_info, profile);
    Shader::Optimization::LowerHardwareIntrinsics(program);
    Shader::Optimization::ConstantPropagationPass(program.post_order_blocks);
    Shader::Optimization::DeadCodeEliminationPass(program);
    CollectShaderInfo(program);
    Shader::IR::DumpProgram(program, info, "", &runtime_info);

    return program;
}

} // namespace Shader
