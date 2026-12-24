/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "shader_recompiler/ir/ir_block.h"

#include <string.h>

#include "common/c_bridge.h"
#include "shader_recompiler/backend/dxil/dxil_ir_opcodes.h"

void ir_block_init(ir_block_t* block, ir_inst_pool_t* pool) {
    memset(block, 0, sizeof(*block));
    list_hook_init(&block->inst_list);
    block->pool = pool;
}

ir_block_t* ir_block_new(ir_inst_pool_t* pool) {
    ir_block_t* const block = (ir_block_t*)ir_inst_pool_take(pool, sizeof(*block));

    ir_block_init(block, pool);
    return block;
}

void ir_block_add_next(ir_block_t* block, ir_block_t* next) {
    uint32_t i;

    for (i = 0; i < block->next_count; i++) {
        if (block->next[i] == next) {
            c_unreachable(__FILE__, __LINE__, "ir_block_add_next", "a block leads on twice");
        }
    }
    if (block->next_count == IR_BLOCK_NEXT_MAX) {
        c_unreachable(__FILE__, __LINE__, "ir_block_add_next", "a block has too many ways on");
    }
    block->next[block->next_count++] = next;
    if (next->previous_count == next->previous_capacity) {
        const uint32_t capacity = next->previous_capacity ? next->previous_capacity * 2 : 2;
        ir_block_t** const previous =
            (ir_block_t**)ir_inst_pool_take(next->pool, capacity * sizeof(ir_block_t*));

        for (i = 0; i < next->previous_count; i++) {
            previous[i] = next->previous[i];
        }
        next->previous = previous;
        next->previous_capacity = capacity;
    }
    next->previous[next->previous_count++] = block;
}

void ir_block_clear_edges(ir_block_t* block) {
    block->previous_count = 0;
    block->next_count = 0;
}

ir_inst_t* ir_block_insert(ir_block_t* block, list_hook_t* place, uint32_t op, uint32_t num_args) {
    ir_inst_t* const inst = ir_inst_new(block->pool, op, num_args, 0);

    inst->parent = block;
    list_hook_link_before(&inst->hook, place);
    return inst;
}

list_hook_t* ir_block_after_phis(ir_block_t* block) {
    list_hook_t* hook = block->inst_list.next;

    while (hook != &block->inst_list && ir_inst_of(hook)->op == DXIL_IR_OP_Phi) {
        hook = hook->next;
    }
    return hook;
}

void ir_post_order(ir_block_t* first, ir_scratch_list_t* blocks) {
    ir_inst_pool_t* const pool = first->pool;
    const uint32_t visited = ir_inst_pool_new_mark(pool);
    ir_scratch_list_t stack;

    memset(&stack, 0, sizeof(stack));
    blocks->item_count = 0;
    first->visit_mark = visited;
    ir_scratch_push(pool, &stack, first);
    while (stack.item_count) {
        ir_block_t* const block = (ir_block_t*)stack.items[stack.item_count - 1];
        uint32_t i;

        for (i = 0; i < block->next_count && block->next[i]->visit_mark == visited; i++) {
        }
        if (i < block->next_count) {
            block->next[i]->visit_mark = visited;
            ir_scratch_push(pool, &stack, block->next[i]);
        } else {
            stack.item_count--;
            block->post_order_index = blocks->item_count;
            ir_scratch_push(pool, blocks, block);
        }
    }
}

/* An implementation of "A Simple, Fast Dominance Algorithm" (Cooper, Harvey, Kennedy) */
void ir_dominators(ir_block_t* const* blocks, uint32_t count) {
    ir_block_t* const entry = blocks[count - 1];
    int is_changed = 1;
    uint32_t i;

    for (i = 0; i < count; i++) {
        blocks[i]->immediate_dominator = NULL;
    }
    entry->immediate_dominator = entry;
    while (is_changed) {
        is_changed = 0;
        for (i = count - 1; i-- > 0;) {
            ir_block_t* const block = blocks[i];
            ir_block_t* found = NULL;
            uint32_t k;

            for (k = 0; k < block->previous_count; k++) {
                ir_block_t* other = block->previous[k];

                if (!other->immediate_dominator) {
                    continue;
                }
                if (!found) {
                    found = other;
                    continue;
                }
                while (found != other) {
                    while (found->post_order_index < other->post_order_index) {
                        found = found->immediate_dominator;
                    }
                    while (other->post_order_index < found->post_order_index) {
                        other = other->immediate_dominator;
                    }
                }
            }
            if (block->immediate_dominator != found) {
                block->immediate_dominator = found;
                is_changed = 1;
            }
        }
    }
}

int ir_block_dominates(const ir_block_t* other, const ir_block_t* block) {
    /* A block's dominators come after it in the post-order: past @other's place there is no
     * need to go */
    while (block && block->post_order_index < other->post_order_index) {
        block = block->immediate_dominator;
    }
    return block == other;
}

static ir_value_t make(ir_place_t place, uint32_t op, const ir_value_t* operands, uint32_t count) {
    ir_inst_t* const inst = ir_block_insert(place.block, place.before, op, count);
    uint32_t i;

    for (i = 0; i < count; i++) {
        ir_arg_init(&inst->args[i], operands[i].value_type, operands[i].value_bits);
    }
    return ir_value_of(inst);
}

ir_value_t ir_make_0(ir_place_t place, uint32_t op) {
    return make(place, op, NULL, 0);
}

ir_value_t ir_make_1(ir_place_t place, uint32_t op, ir_value_t a) {
    return make(place, op, &a, 1);
}

ir_value_t ir_make_2(ir_place_t place, uint32_t op, ir_value_t a, ir_value_t b) {
    ir_value_t operands[2];

    operands[0] = a;
    operands[1] = b;
    return make(place, op, operands, 2);
}

ir_value_t ir_make_3(ir_place_t place, uint32_t op, ir_value_t a, ir_value_t b, ir_value_t c) {
    ir_value_t operands[3];

    operands[0] = a;
    operands[1] = b;
    operands[2] = c;
    return make(place, op, operands, 3);
}

ir_value_t ir_make_4(ir_place_t place, uint32_t op, ir_value_t a, ir_value_t b, ir_value_t c,
                     ir_value_t d) {
    ir_value_t operands[4];

    operands[0] = a;
    operands[1] = b;
    operands[2] = c;
    operands[3] = d;
    return make(place, op, operands, 4);
}

ir_value_t ir_make_attribute_u32(ir_place_t place, uint32_t attribute, uint32_t component) {
    return ir_make_2(place, DXIL_IR_OP_GetAttributeU32, ir_value(IR_VALUE_ATTRIBUTE, attribute),
                     ir_value_u32(component));
}
