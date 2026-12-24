// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <bit>

#include "common/logging/classes.h"
#include "core/emulator_settings.h"
#include "shader_recompiler/backend/dxil/dxil_ir.h"
#include "shader_recompiler/frontend/gcn_cfg.h"
#include "shader_recompiler/frontend/gcn_decode.h"
#include "shader_recompiler/frontend/structured_control_flow.h"
#include "shader_recompiler/frontend/translate/translate.h"
#include "shader_recompiler/ir/passes/ir_passes.h"
#include "shader_recompiler/ir/program.h"
#include "shader_recompiler/profile.h"
#include "shader_recompiler/recompiler.h"

namespace Shader {

static_assert(static_cast<u32>(IR::Condition::False) == GCN_COND_FALSE &&
              static_cast<u32>(IR::Condition::True) == GCN_COND_TRUE &&
              static_cast<u32>(IR::Condition::Scc0) == GCN_COND_SCC0 &&
              static_cast<u32>(IR::Condition::Scc1) == GCN_COND_SCC1 &&
              static_cast<u32>(IR::Condition::Vccz) == GCN_COND_VCCZ &&
              static_cast<u32>(IR::Condition::Vccnz) == GCN_COND_VCCNZ &&
              static_cast<u32>(IR::Condition::Execz) == GCN_COND_EXECZ &&
              static_cast<u32>(IR::Condition::Execnz) == GCN_COND_EXECNZ);

void GenerateBlocks(const IR::AbstractSyntaxList& syntax_list, IR::BlockList& blocks) {
    blocks.clear();
    for (const auto& [data, type] : syntax_list) {
        if (type == IR::AbstractSyntaxNode::Type::Block) {
            blocks.push_back(data.block);
        }
    }
}

/// Fills @post_order_blocks with the blocks @first_block leads to, each after those it leads to
static void PostOrder(IR::Block* first_block, IR::BlockList& post_order_blocks) {
    ir_scratch_list_t found{};
    ir_post_order(first_block, &found);
    post_order_blocks.resize(found.item_count);
    for (u32 i = 0; i < found.item_count; ++i) {
        post_order_blocks[i] = static_cast<IR::Block*>(static_cast<ir_block_t*>(found.items[i]));
    }
    ir_scratch_reset(first_block->pool);
}

void EmitControlFlowGraph(IR::Program& program, Pools& pools, RuntimeInfo& runtime_info,
                          const Profile& profile) {
    Gcn::Translator translator{program.info, runtime_info, profile};
    program.blocks.reserve(pools.gcn_cfg.num_blocks);
    for (gcn_block_t* block = pools.gcn_cfg.first; block; block = block->next) {
        const u32 start = block->begin_index;
        const u32 size = block->end_index - start + 1;
        Shader::IR::Block* ir_block = pools.block_pool.Create(pools.inst_pool);
        block->ir_block = ir_block;
        translator.Translate(ir_block, block->begin, static_cast<IR::Condition>(block->cond),
                             {pools.gcn_insts.insts + start, size});
        program.blocks.push_back(ir_block);
    }
    translator.EmitPrologue(program.blocks.front());
    ASSERT_MSG(!program.info.translation_failed, "Shader translation has failed");
    for (const gcn_block_t* block = pools.gcn_cfg.first; block; block = block->next) {
        IR::Block* ir_block = block->ir_block;
        if (block->branch_true) {
            IR::Block* true_block = block->branch_true->ir_block;
            ir_block->AddBranch(true_block);
        }
        if (block->branch_false) {
            IR::Block* false_block = block->branch_false->ir_block;
            ir_block->AddBranch(false_block);
        }
    }
    program.post_order_blocks.reserve(program.blocks.size());
    PostOrder(program.blocks.front(), program.post_order_blocks);
}

static_assert(sizeof(IR::AbstractSyntaxNode) == sizeof(ir_syntax_node_t) &&
              sizeof(IR::Value) == sizeof(ir_value_t) &&
              offsetof(IR::AbstractSyntaxNode, type) == offsetof(ir_syntax_node_t, type) &&
              static_cast<u32>(IR::AbstractSyntaxNode::Type::Break) == DXIL_IR_NODE_BREAK);

/// The structured program for the C passes
static const ir_syntax_node_t* CNodes(const IR::AbstractSyntaxList& list) {
    return reinterpret_cast<const ir_syntax_node_t*>(list.data());
}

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
    program.info.buffers.push_back(BufferResource{
        .used_types = static_cast<IR::Type>(types),
        .buffer_type = BufferType::SharedMemory,
        .is_written = true,
    });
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
        CNodes(program.syntax_list), static_cast<u32>(program.syntax_list.size()),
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
        CNodes(program.syntax_list), static_cast<u32>(program.syntax_list.size()), &wave_info);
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
        ASSERT_MSG(gcn_copy_shader_parse(&copy, gs.vs_copy.data(), gs.vs_copy.size()),
                   "The copy shader of geometry shader 0x%" PRIx64 " cannot be read",
                   info.pgm_hash);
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
    info.buffers.push_back(BufferResource{
        .used_types = IR::Type::F32,
        .buffer_type = BufferType::ClipPlanes,
    });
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

/// An indirect draw's first vertex and instance, read from the draw's own arguments where the
/// device does not tell the shader what they are
static void LowerDrawStart(IR::Program& program, const Profile& profile) {
    Info& info = program.info;
    if (profile.numbers_from_draw_start && info.sw_stage == SwStage::Vertex &&
        ir_lower_draw_start(IR::CBlocks(program.blocks), static_cast<u32>(program.blocks.size()),
                            static_cast<u32>(info.buffers.size()))) {
        info.buffers.push_back(BufferResource{
            .used_types = IR::Type::U32,
            .buffer_type = BufferType::DrawStart,
        });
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
    info.uses_patches |= usage.patches;
    info.shared_types |= static_cast<IR::Type>(usage.shared_types);
    info.stores_tess_level_outer |= uses(IR_USES_TESS_LEVEL_OUTER);
    info.stores_tess_level_inner |= uses(IR_USES_TESS_LEVEL_INNER);
    info.uses_shared_int64_atomics |= uses(IR_USES_SHARED_INT64_ATOMICS);
    info.uses_fp16 |= uses(IR_USES_FP16);
    info.uses_fp64 |= uses(IR_USES_FP64);
    info.has_storage_images |= uses(IR_USES_STORAGE_IMAGES);
    info.uses_group_quad |= uses(IR_USES_QUAD);
    info.uses_group_shuffle |= uses(IR_USES_SHUFFLE);
    info.uses_group_ballot |= uses(IR_USES_BALLOT);
    info.has_discard |= uses(IR_USES_DISCARD);
    info.has_bitwise_xor |= uses(IR_USES_XOR);
    info.has_image_gather |= uses(IR_USES_GATHER);
    info.has_image_query |= uses(IR_USES_IMAGE_QUERY);
    info.uses_image_atomic_float_min_max |= uses(IR_USES_IMAGE_FLOAT_MIN_MAX);
    info.uses_buffer_atomic_float_min_max |= uses(IR_USES_BUFFER_FLOAT_MIN_MAX);
    info.uses_buffer_int64_atomics |= uses(IR_USES_BUFFER_INT64_ATOMICS);
    info.uses_lane_id |= uses(IR_USES_LANE_ID);
    info.uses_shader_clock |= uses(IR_USES_CLOCK);
    info.uses_pack_10_11_11 |= uses(IR_USES_PACK_10_11_11);
    info.uses_unpack_10_11_11 |= uses(IR_USES_UNPACK_10_11_11);

    if (uses(IR_USES_FLAT_BUFFER) && !info.has_flatbuf) {
        info.buffers.push_back({
            .used_types = IR::Type::U32,
            .buffer_type = BufferType::Flatbuf,
        });
        info.has_flatbuf = true;
    }
    info.uses_dma = uses(IR_USES_GAME_MEMORY) && emu_settings_get_direct_memory_access_enabled();
    info.readconst_types = Info::ReadConstType::None;
    if (info.uses_dma) {
        info.readconst_types = Info::ReadConstType::Immediate | Info::ReadConstType::Dynamic;
        info.buffers.push_back({
            .used_types = IR::Type::U64,
            .buffer_type = BufferType::BdaPagetable,
            .is_written = true,
        });
        info.buffers.push_back({
            .used_types = IR::Type::U32,
            .buffer_type = BufferType::FaultBuffer,
            .is_written = true,
        });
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
    Shader::Optimization::FlattenExtendedUserdataPass(program, pools.srt);
    if (info.snapshot && info.snapshot->discover_only) {
        // The walker is made: all a discovery is for (GuestSnapshot), unless the shader reads
        // nothing a snapshot would hold beyond the user data the discovery already has. Then
        // the flat buffer is that user data whichever draw it came from, and the rest of the
        // translation is as one from a snapshot would be: it goes on from here.
        const bool reads_beyond_user_data = info.srt_info.walker_func || info.has_fetch_shader ||
                                            info.sw_stage == SwStage::TessellationControl ||
                                            info.sw_stage == SwStage::TessellationEval ||
                                            info.tess_consts_dword_offset >= 0;
        if (!info.snapshot->finished || reads_beyond_user_data) {
            return program;
        }
        *info.snapshot->finished = true;
    }
    Shader::IR::DumpProgram(program, info, "pre-res-patch.");
    Shader::Optimization::ResourcePatchingPass(program.info, resources, profile);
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
    program.syntax_list = Shader::Gcn::BuildASL(pools);
    GenerateBlocks(program.syntax_list, program.blocks);
    PostOrder(program.syntax_list.front().data.block, program.post_order_blocks);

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
