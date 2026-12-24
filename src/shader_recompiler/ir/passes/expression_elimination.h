// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "common/small_vector.h"

#include "shader_recompiler/ir/basic_block.h"
#include "shader_recompiler/ir/microinstruction.h"
#include "shader_recompiler/ir/opcodes.h"

namespace Shader::Optimization {

static bool IsAllowedInst(const IR::Inst& inst) {
    return inst.GetOpcode() == IR::Opcode::Ballot ||
           inst.GetOpcode() == IR::Opcode::UnpackUint2x32 ||
           inst.GetOpcode() == IR::Opcode::BitCastU32F32 ||
           inst.GetOpcode() == IR::Opcode::BitCastF32U32;
}

/// Drops those of the instructions above that a block has twice: all have one operand
static void RunLocalCSE(IR::Block* block) {
    // The first of each is marked. One like it is among the uses of the operand they share.
    const u32 first = block->inst_pool->NewMark();
    Common::SmallVector<IR::Inst*, 8> of_immediates;

    auto it = std::ranges::find_if_not(*block, IR::IsPhi);
    for (; it != block->end(); ++it) {
        IR::Inst& inst{*it};
        if (!IsAllowedInst(inst)) {
            continue;
        }
        const IR::Value operand{inst.Arg(0)};
        IR::Inst* same{};
        if (const IR::Inst* const producer = operand.TryInst()) {
            for (const auto& [user, index] : producer->Uses()) {
                if (user->IsMarked(first) && user->GetOpcode() == inst.GetOpcode()) {
                    same = user;
                    break;
                }
            }
        } else {
            for (IR::Inst* const other : of_immediates) {
                if (other->GetOpcode() == inst.GetOpcode() && other->Arg(0) == operand) {
                    same = other;
                    break;
                }
            }
            if (!same) {
                of_immediates.push_back(&inst);
            }
        }
        if (same) {
            inst.ReplaceUsesWithAndRemove(IR::Value{same});
        } else {
            inst.Mark(first);
        }
    }
}

} // namespace Shader::Optimization
