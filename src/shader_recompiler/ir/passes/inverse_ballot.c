/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* ir_eliminate_inverse_ballots, and the ir_eliminate_common_in_block it starts with */

#include <string.h>

#include "shader_recompiler/backend/dxil/dxil_ir_opcodes.h"
#include "shader_recompiler/ir/passes/ssa.h"

/* These have one operand each */
static int is_common_op(uint32_t op) {
    return op == DXIL_IR_OP_Ballot || op == DXIL_IR_OP_UnpackUint2x32 ||
           op == DXIL_IR_OP_BitCastU32F32 || op == DXIL_IR_OP_BitCastF32U32;
}

void ir_eliminate_common_in_block(ir_block_t* block) {
    /* The first of each is marked. One like it is among the uses of the operand they share. */
    const uint32_t first = ir_inst_pool_new_mark(block->pool);
    ir_scratch_list_t of_constants;
    list_hook_t* hook;
    uint32_t i;

    memset(&of_constants, 0, sizeof(of_constants));
    list_for_each(hook, &block->inst_list) {
        ir_inst_t* const inst = ir_inst_of(hook);
        const ir_inst_t* same = NULL;
        const ir_inst_t* producer;

        if (!is_common_op(inst->op)) {
            continue;
        }
        producer = ir_arg_inst(&inst->args[0]);
        if (producer) {
            const ir_arg_t* use;

            for (use = producer->uses; use && !same; use = use->next_use) {
                const ir_inst_t* const user = ir_arg_user(use);

                if (user->mark == first && user->op == inst->op) {
                    same = user;
                }
            }
        } else {
            for (i = 0; i < of_constants.item_count && !same; i++) {
                const ir_inst_t* const other = (const ir_inst_t*)of_constants.items[i];

                if (other->op == inst->op &&
                    other->args[0].value_type == inst->args[0].value_type &&
                    other->args[0].value_bits == inst->args[0].value_bits) {
                    same = other;
                }
            }
            if (!same) {
                ir_scratch_push(block->pool, &of_constants, inst);
            }
        }
        if (same) {
            ir_inst_replace_with_inst(inst, same);
        } else {
            inst->mark = first;
        }
    }
}

/* A vector put together of all of another's components, in order, is the other */
static void fold_construct(ir_inst_t* inst, uint32_t extract_op) {
    const ir_arg_t* whole = NULL;
    uint32_t i;

    for (i = 0; i < inst->num_args; i++) {
        const ir_inst_t* const part = ir_arg_inst(&inst->args[i]);

        if (!part || part->op != extract_op || part->args[1].value_bits != i) {
            return;
        }
        if (!whole) {
            whole = &part->args[0];
        } else if (whole->value_type != part->args[0].value_type ||
                   whole->value_bits != part->args[0].value_bits) {
            return;
        }
    }
    if (whole) {
        ir_inst_replace_with(inst, whole->value_type, whole->value_bits);
    }
}

static void simplify(ir_inst_t* inst) {
    const ir_inst_t* inner;

    switch (inst->op) {
    case DXIL_IR_OP_PackUint2x32:
        inner = ir_arg_inst(&inst->args[0]);
        if (inner && inner->op == DXIL_IR_OP_UnpackUint2x32) {
            ir_inst_replace_with(inst, inner->args[0].value_type, inner->args[0].value_bits);
        }
        break;
    case DXIL_IR_OP_CompositeConstructU32x2:
        fold_construct(inst, DXIL_IR_OP_CompositeExtractU32x2);
        break;
    case DXIL_IR_OP_CompositeConstructU32x3:
        fold_construct(inst, DXIL_IR_OP_CompositeExtractU32x3);
        break;
    case DXIL_IR_OP_CompositeConstructU32x4:
        fold_construct(inst, DXIL_IR_OP_CompositeExtractU32x4);
        break;
    default:
        break;
    }
}

/* The lane's own bit of an operand, before @place of @block. It goes on the list of those to be
 * looked at. */
static ir_inst_t* insert_bit_of(ir_scratch_list_t* ballots, ir_block_t* block, list_hook_t* place,
                                const ir_arg_t* mask) {
    ir_inst_t* const inst = ir_block_insert(block, place, DXIL_IR_OP_InverseBallot, 1);

    ir_arg_init(&inst->args[0], mask->value_type, mask->value_bits);
    ir_scratch_push(block->pool, ballots, inst);
    return inst;
}

/* The lane's own bit of @mask: what the mask is, done on the lane's bits of its operands. NULL
 * for a mask that is no such thing. */
static ir_inst_t* insert_bitwise(ir_scratch_list_t* ballots, ir_inst_t* mask) {
    ir_block_t* const block = (ir_block_t*)mask->parent;
    ir_inst_t* parts[2];
    ir_inst_t* inst;
    uint32_t op;
    uint32_t first = 0;
    uint32_t i;

    switch (mask->op) {
    case DXIL_IR_OP_Phi:
        inst = ir_block_insert(block, &mask->hook, DXIL_IR_OP_Phi, 0);
        inst->flags = IR_VALUE_U1;
        for (i = 0; i < mask->num_args; i++) {
            ir_block_t* const from = (ir_block_t*)ir_inst_phi_blocks(mask)[i];

            parts[0] = insert_bit_of(ballots, from, &from->inst_list, &mask->args[i]);
            ir_inst_add_phi_arg(inst, from, IR_VALUE_INST, (uint64_t)(uintptr_t)parts[0]);
        }
        return inst;
    case DXIL_IR_OP_SelectU64:
        op = DXIL_IR_OP_SelectU1;
        first = 1;
        break;
    case DXIL_IR_OP_BitwiseNot64:
        op = DXIL_IR_OP_LogicalNot;
        break;
    case DXIL_IR_OP_BitwiseAnd64:
        op = DXIL_IR_OP_LogicalAnd;
        break;
    case DXIL_IR_OP_BitwiseOr64:
        op = DXIL_IR_OP_LogicalOr;
        break;
    case DXIL_IR_OP_BitwiseXor64:
        op = DXIL_IR_OP_LogicalXor;
        break;
    default:
        return NULL;
    }
    for (i = first; i < mask->num_args; i++) {
        parts[i - first] = insert_bit_of(ballots, block, &mask->hook, &mask->args[i]);
    }
    inst = ir_block_insert(block, &mask->hook, op, mask->num_args);
    if (first) {
        ir_arg_init(&inst->args[0], mask->args[0].value_type, mask->args[0].value_bits);
    }
    for (i = first; i < mask->num_args; i++) {
        ir_arg_init(&inst->args[i], IR_VALUE_INST, (uint64_t)(uintptr_t)parts[i - first]);
    }
    return inst;
}

void ir_eliminate_inverse_ballots(ir_block_t* const* blocks, uint32_t count) {
    ir_scratch_list_t ballots;
    ir_scratch_list_t inverses; /* of the masks that are marked, each by its scc_index */
    ir_inst_pool_t* pool;
    list_hook_t* hook;
    uint32_t known;
    uint32_t i;

    if (!count) {
        return;
    }
    pool = blocks[0]->pool;
    memset(&ballots, 0, sizeof(ballots));
    memset(&inverses, 0, sizeof(inverses));
    for (i = 0; i < count; i++) {
        ir_eliminate_common_in_block(blocks[i]);
        list_for_each(hook, &blocks[i]->inst_list) {
            simplify(ir_inst_of(hook));
            if (ir_inst_of(hook)->op == DXIL_IR_OP_InverseBallot) {
                ir_scratch_push(pool, &ballots, hook);
            }
        }
    }
    known = ir_inst_pool_new_mark(pool);
    while (ballots.item_count) {
        ir_inst_t* const inst = (ir_inst_t*)ir_scratch_pop(&ballots);
        ir_inst_t* inverse;
        ir_inst_t* mask;
        ir_arg_t* use;

        if (inst->op == DXIL_IR_OP_Void) {
            continue;
        }
        mask = ir_arg_inst(&inst->args[0]);
        if (!mask) {
            /* Others are left to the GPU */
            if (inst->args[0].value_bits == 0) {
                ir_inst_replace_with(inst, IR_VALUE_U1, 0);
            } else if (inst->args[0].value_bits == ~(uint64_t)0) {
                ir_inst_replace_with(inst, IR_VALUE_U1, 1);
            }
            continue;
        }
        if (mask->op == DXIL_IR_OP_Ballot) {
            ir_inst_replace_with(inst, mask->args[0].value_type, mask->args[0].value_bits);
            continue;
        }
        if (mask->op == DXIL_IR_OP_UndefU64) {
            ir_inst_replace_with_inst(inst, ir_block_insert((ir_block_t*)mask->parent, &mask->hook,
                                                            DXIL_IR_OP_UndefU1, 0));
            continue;
        }
        if (mask->mark == known) {
            inverse = (ir_inst_t*)inverses.items[mask->scc_index];
        } else {
            inverse = insert_bitwise(&ballots, mask);
            if (!inverse) {
                continue;
            }
            mask->mark = known;
            mask->scc_index = inverses.item_count;
            ir_scratch_push(pool, &inverses, inverse);
        }
        use = mask->uses;
        while (use) {
            ir_inst_t* const user = ir_arg_user(use);

            use = use->next_use;
            if (user->op == DXIL_IR_OP_InverseBallot) {
                ir_inst_replace_with_inst(user, inverse);
            }
        }
    }
    ir_scratch_reset(pool);
}
