// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "common/small_vector.h"
#include "shader_recompiler/ir/program.h"

namespace Shader::Optimization {

void DeadCodeEliminationPass(IR::Program& program) {
    if (program.post_order_blocks.empty()) {
        return;
    }
    // The instructions that are to stay are marked so
    const u32 live = program.post_order_blocks.front()->inst_pool->NewMark();
    Common::SmallVector<IR::Inst*, 256> worklist;

    // We iterate over the instructions in reverse order.
    // This is because removing an instruction reduces the number of uses for earlier instructions.
    for (IR::Block* block : program.post_order_blocks) {
        auto it{block->end()};
        while (it != block->begin()) {
            --it;
            const bool has_side_effects = it->MayHaveSideEffects();
            if (!it->HasUses() && !has_side_effects) {
                it->Invalidate();
                it = block->Instructions().erase(it);
            } else if (has_side_effects) {
                it->Mark(live);
                worklist.push_back(&*it);
            }
        }
    }

    while (!worklist.empty()) {
        const IR::Inst* inst = worklist.back();
        worklist.pop_back();

        for (size_t i = 0; i < inst->NumArgs(); i++) {
            if (IR::Inst* operand = inst->Arg(i).TryInst(); operand && operand->Mark(live)) {
                worklist.push_back(operand);
            }
        }
    }

    for (IR::Block* block : program.post_order_blocks) {
        for (auto it = block->begin(); it != block->end();) {
            if (it->IsMarked(live)) {
                ++it;
            } else {
                it->Invalidate();
                it = block->Instructions().erase(it);
            }
        }
    }
}

} // namespace Shader::Optimization
