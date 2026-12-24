/* SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* ir_eliminate_dead_code */

#include <string.h>

#include "shader_recompiler/backend/dxil/dxil_ir_opcodes.h"
#include "shader_recompiler/ir/passes/ssa.h"

static void drop_inst(ir_inst_t* inst) {
    uint32_t i;

    for (i = 0; i < inst->num_args; i++) {
        ir_arg_drop(&inst->args[i]);
    }
    inst->num_args = 0;
    inst->op = DXIL_IR_OP_Void;
    list_hook_unlink(&inst->hook);
}

void ir_eliminate_dead_code(ir_block_t* const* blocks, uint32_t count) {
    ir_inst_pool_t* pool;
    ir_scratch_list_t found;
    list_hook_t* hook;
    list_hook_t* other;
    uint32_t live;
    uint32_t i;

    if (!count) {
        return;
    }
    /* The instructions that are to stay are marked so */
    pool = blocks[0]->pool;
    live = ir_inst_pool_new_mark(pool);
    memset(&found, 0, sizeof(found));
    /* From the end back: an instruction dropped is a use less of those before it */
    for (i = 0; i < count; i++) {
        list_hook_t* const root = &blocks[i]->inst_list;

        for (hook = root->prev; hook != root; hook = other) {
            ir_inst_t* const inst = ir_inst_of(hook);

            other = hook->prev;
            if (ir_op_has_side_effects(inst->op)) {
                inst->mark = live;
                ir_scratch_push(pool, &found, inst);
            } else if (!inst->uses) {
                drop_inst(inst);
            }
        }
    }
    while (found.item_count) {
        const ir_inst_t* const inst = (const ir_inst_t*)ir_scratch_pop(&found);

        for (i = 0; i < inst->num_args; i++) {
            ir_inst_t* const operand = ir_arg_inst(&inst->args[i]);

            if (operand && operand->mark != live) {
                operand->mark = live;
                ir_scratch_push(pool, &found, operand);
            }
        }
    }
    /* What is left are rings of phis and the like that only need each other */
    for (i = 0; i < count; i++) {
        list_for_each_safe(hook, other, &blocks[i]->inst_list) {
            if (ir_inst_of(hook)->mark != live) {
                drop_inst(ir_inst_of(hook));
            }
        }
    }
    ir_scratch_reset(pool);
}
