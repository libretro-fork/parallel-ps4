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
    Shader::InjectClipDistanceAttributes(program, runtime_info);

    // Run optimization passes on unstructured graph
    if (!profile.support_float64) {
        Shader::Optimization::LowerFp64ToFp32(program);
    }
    Shader::Optimization::SsaRewritePass(program);
    Shader::Optimization::ConstantPropagationPass(program.post_order_blocks);
    Shader::Optimization::ReadLaneEliminationPass(program);
    if (info.sw_stage == SwStage::TessellationControl) {
        if (!Shader::Optimization::TessellationPreprocess(program, runtime_info)) {
            return program;
        }
        Shader::Optimization::HullShaderTransform(program, runtime_info);
    } else if (info.sw_stage == SwStage::TessellationEval) {
        if (!Shader::Optimization::TessellationPreprocess(program, runtime_info)) {
            return program;
        }
        Shader::Optimization::DomainShaderTransform(program, runtime_info);
    }
    Shader::Optimization::RingAccessElimination(program, runtime_info);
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
    Shader::Optimization::LowerUserClipPlanes(program, runtime_info);
    Shader::Optimization::LowerDrawStart(program, profile);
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
