// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <unordered_set>
#include <vector>
#include "shader_recompiler/ir/basic_block.h"
#include "shader_recompiler/ir/passes/fold_constants.h"
#include "shader_recompiler/ir/passes/resource_pass.h"
#include "shader_recompiler/ir/passes/srt_program.h"
#include "shader_recompiler/ir/passes/ssa.h"
#include "shader_recompiler/ir/program.h"

namespace Shader {
struct Profile;
void InjectClipDistanceAttributes(IR::Program& program, RuntimeInfo& runtime_info);
} // namespace Shader

namespace Shader::Optimization {

// The passes in C (ssa.h)
inline void SsaRewritePass(IR::Program& program) {
    ir_ssa_rewrite(IR::CBlocks(program.post_order_blocks),
                   static_cast<u32>(program.post_order_blocks.size()));
}
inline void SsaRepairPass(IR::Program& program) {
    ir_ssa_repair(IR::CBlocks(program.post_order_blocks),
                  static_cast<u32>(program.post_order_blocks.size()), &program.next_reg_index);
}
inline void PhiSimplificationPass(IR::Program& program) {
    ir_simplify_phis(IR::CBlocks(program.blocks), static_cast<u32>(program.blocks.size()));
}
inline void InverseBallotEliminationPass(IR::Program& program) {
    ir_eliminate_inverse_ballots(IR::CBlocks(program.blocks),
                                 static_cast<u32>(program.blocks.size()));
}
inline void LowerPhisToRegsPass(IR::Program& program) {
    ir_lower_phis(IR::CBlocks(program.post_order_blocks),
                  static_cast<u32>(program.post_order_blocks.size()), &program.next_reg_index);
}
inline void DeadCodeEliminationPass(IR::Program& program) {
    ir_eliminate_dead_code(IR::CBlocks(program.post_order_blocks),
                           static_cast<u32>(program.post_order_blocks.size()));
}

/// Whether an instruction's result can differ between invocations of one workgroup whatever its
/// arguments are: the invocation's index, a per-lane mask count, what an atomic returns, and the
/// subgroup operations a workgroup of two host subgroups gives two different results for.
bool IsPerLaneInst(const IR::Inst* inst);
/// Blocks every thread of a workgroup goes through together. uniform_insts are taken to have the
/// same result in the whole workgroup.
std::vector<IR::Block*> FindWave64UniformBlocks(
    const IR::Program& program, const std::unordered_set<const IR::Inst*>* uniform_insts);
void LowerWave64BallotPass(IR::Program& program, const RuntimeInfo& runtime_info,
                           const Profile& profile);
void LowerHardwareIntrinsics(IR::Program& program);
/// fold_constants.h, for every block, those that lead to others first
inline void ConstantPropagationPass(IR::BlockList& post_order_blocks) {
    for (auto it = post_order_blocks.rbegin(); it != post_order_blocks.rend(); ++it) {
        ir_fold_constants((*it)->Instructions().Root());
    }
}
void FlattenExtendedUserdataPass(IR::Program& program, srt_program_t& srt);
void ReadLaneEliminationPass(IR::Program& program);
ResourceDiscoveryList ResourceDiscoverPass(IR::Program& program, const Profile& profile);
void ResourcePatchingPass(Shader::Info& info, const ResourceDiscoveryList& sharp_usages,
                          const Profile& profile);
void CollectShaderInfoPass(IR::Program& program, const Profile& profile);
void LowerBufferFormatToRaw(IR::Program& program);
void LowerUserClipPlanes(IR::Program& program, const RuntimeInfo& runtime_info);
void LowerDrawStart(IR::Program& program, const Profile& profile);
void LowerFp64ToFp32(IR::Program& program);
void RingAccessElimination(const IR::Program& program, const RuntimeInfo& runtime_info);
/// False for a discovery without the draw's tessellation constants: it has found where they
/// are and stopped (GuestSnapshot::tess_wanted), the program not transformed
bool TessellationPreprocess(IR::Program& program, RuntimeInfo& runtime_info);
void HullShaderTransform(IR::Program& program, const RuntimeInfo& runtime_info);
void DomainShaderTransform(const IR::Program& program, const RuntimeInfo& runtime_info);
void SharedMemoryBarrierPass(IR::Program& program, const RuntimeInfo& runtime_info,
                             const Profile& profile);
void SharedMemorySimplifyPass(IR::Program& program, const Profile& profile);
void SharedMemoryToStoragePass(IR::Program& program, const RuntimeInfo& runtime_info,
                               const Profile& profile);

} // namespace Shader::Optimization
