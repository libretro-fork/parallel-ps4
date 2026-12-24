/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Between values made once and registers: ir_ssa_repair and ir_lower_phis */

#include <string.h>

#include "common/c_bridge.h"
#include "shader_recompiler/backend/dxil/dxil_ir_opcodes.h"
#include "shader_recompiler/ir/passes/ssa.h"

static uint64_t virtual_register(uint32_t number, uint32_t value_type) {
    return (uint64_t)value_type << 32 | number;
}

static ir_inst_t* insert_load(ir_block_t* block, list_hook_t* place, uint64_t reg) {
    ir_inst_t* const load = ir_block_insert(block, place, DXIL_IR_OP_GetVirtualRegister, 1);

    ir_arg_init(&load->args[0], IR_VALUE_VIRTUAL_REG, reg);
    return load;
}

static void insert_store(ir_block_t* block, list_hook_t* place, uint64_t reg, uint32_t value_type,
                         uint64_t value_bits) {
    ir_inst_t* const store = ir_block_insert(block, place, DXIL_IR_OP_SetVirtualRegister, 2);

    ir_arg_init(&store->args[0], IR_VALUE_VIRTUAL_REG, reg);
    ir_arg_init(&store->args[1], value_type, value_bits);
}

void ir_ssa_repair(ir_block_t* const* blocks, uint32_t count, uint32_t* next_register) {
    ir_scratch_list_t invalid;
    ir_inst_pool_t* pool;
    uint32_t i;
    uint32_t k;

    if (!count) {
        return;
    }
    pool = blocks[0]->pool;
    memset(&invalid, 0, sizeof(invalid));
    ir_dominators(blocks, count);
    for (i = 0; i < count; i++) {
        ir_block_t* const block = blocks[i];
        list_hook_t* hook;

        list_for_each(hook, &block->inst_list) {
            ir_inst_t* const inst = ir_inst_of(hook);
            ir_arg_t* use;
            uint64_t reg;

            invalid.item_count = 0;
            for (use = inst->uses; use; use = use->next_use) {
                const ir_block_t* const user = (const ir_block_t*)ir_arg_user(use)->parent;

                if (user != block && !ir_block_dominates(block, user)) {
                    ir_scratch_push(pool, &invalid, use);
                }
            }
            if (!invalid.item_count) {
                continue;
            }
            reg = virtual_register((*next_register)++, ir_inst_result_type(inst));
            insert_store(block, hook->next, reg, IR_VALUE_INST, (uint64_t)(uintptr_t)inst);
            for (k = 0; k < invalid.item_count; k++) {
                ir_inst_t* const user = ir_arg_user((const ir_arg_t*)invalid.items[k]);
                const ir_inst_t* const load =
                    insert_load((ir_block_t*)user->parent, &user->hook, reg);

                use = (ir_arg_t*)invalid.items[k];
                ir_arg_drop(use);
                ir_arg_init(use, IR_VALUE_INST, (uint64_t)(uintptr_t)load);
            }
        }
    }
    ir_scratch_reset(pool);
}

/* A load of the register a phi stands for, before it */
static ir_inst_t* insert_register_load(ir_inst_t* phi) {
    ir_block_t* const block = (ir_block_t*)phi->parent;
    const uint32_t index = phi->reg_tag[1];
    ir_inst_t* load;

    switch (phi->reg_tag[0]) {
    case IR_REG_SCALAR:
        load = ir_block_insert(block, &phi->hook, DXIL_IR_OP_GetScalarRegister, 1);
        ir_arg_init(&load->args[0], IR_VALUE_SCALAR_REG, index);
        return load;
    case IR_REG_VECTOR:
        load = ir_block_insert(block, &phi->hook, DXIL_IR_OP_GetVectorRegister, 1);
        ir_arg_init(&load->args[0], IR_VALUE_VECTOR_REG, index);
        return load;
    case IR_REG_SCC:
        return ir_block_insert(block, &phi->hook, DXIL_IR_OP_GetScc, 0);
    case IR_REG_EXEC:
        return ir_block_insert(block, &phi->hook, DXIL_IR_OP_GetExec, 0);
    case IR_REG_VCC_LO:
        return ir_block_insert(block, &phi->hook, DXIL_IR_OP_GetVccLo, 0);
    case IR_REG_VCC_HI:
        return ir_block_insert(block, &phi->hook, DXIL_IR_OP_GetVccHi, 0);
    case IR_REG_M0:
        return ir_block_insert(block, &phi->hook, DXIL_IR_OP_GetM0, 0);
    case IR_REG_VIRTUAL:
        return insert_load(block, &phi->hook, virtual_register(index, phi->reg_tag[2]));
    default:
        c_unreachable(__FILE__, __LINE__, "insert_register_load", "a phi of no register");
        return NULL;
    }
}

void ir_lower_phis(ir_block_t* const* blocks, uint32_t count, uint32_t* next_register) {
    uint32_t i;
    uint32_t k;

    for (i = count; i-- > 0;) {
        ir_block_t* const block = blocks[i];
        list_hook_t* hook;

        list_for_each(hook, &block->inst_list) {
            ir_inst_t* const inst = ir_inst_of(hook);
            uint64_t reg;

            if (inst->op == DXIL_IR_OP_Void) {
                continue;
            }
            if (inst->op != DXIL_IR_OP_Phi) {
                break;
            }
            if (inst->reg_tag[0] != IR_REG_NONE) {
                ir_inst_replace_with_inst(inst, insert_register_load(inst));
                continue;
            }
            reg = virtual_register((*next_register)++, (uint32_t)inst->flags);
            for (k = 0; k < inst->num_args; k++) {
                ir_block_t* const from = (ir_block_t*)ir_inst_phi_blocks(inst)[k];

                insert_store(from, &from->inst_list, reg, inst->args[k].value_type,
                             inst->args[k].value_bits);
            }
            ir_inst_replace_with_inst(inst, insert_load(block, hook, reg));
        }
    }
}
