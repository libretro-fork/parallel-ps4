// SPDX-FileCopyrightText: Copyright 2021 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include "common/small_vector.h"
#include "shader_recompiler/ir/post_order.h"

namespace Shader::IR {

void PostOrder(Block* const first_block, BlockList& post_order_blocks) {
    const u32 visited = first_block->inst_pool->NewMark();
    Common::SmallVector<Block*, 128> block_stack;

    post_order_blocks.clear();
    first_block->mark = visited;
    block_stack.push_back(first_block);

    while (!block_stack.empty()) {
        Block* const block = block_stack.back();
        const auto visit = [&](Block* branch) {
            if (branch->mark == visited) {
                return false;
            }
            branch->mark = visited;
            // Calling push_back twice is faster than insert on MSVC
            block_stack.push_back(block);
            block_stack.push_back(branch);
            return true;
        };
        block_stack.pop_back();
        if (std::ranges::none_of(block->ImmSuccessors(), visit)) {
            block->po_index = static_cast<u32>(post_order_blocks.size());
            post_order_blocks.push_back(block);
        }
    }
}

} // namespace Shader::IR
