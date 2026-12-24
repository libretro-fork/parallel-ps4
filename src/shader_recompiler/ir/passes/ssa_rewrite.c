/* SPDX-FileCopyrightText: Copyright 2025 Philip Rebohle
 * SPDX-License-Identifier: MIT */

/* This file implements the SSA rewriting algorithm proposed in
 *
 *      Simple and Efficient Construction of Static Single Assignment Form.
 *      Braun M., Buchwald S., Hack S., Leiba R., Mallon C., Zwinkau A. (2013)
 *      In: Jhala R., De Bosschere K. (eds)
 *      Compiler Construction. CC 2013.
 *      Lecture Notes in Computer Science, vol 7791.
 *      Springer, Berlin, Heidelberg
 *
 *      https://link.springer.com/chapter/10.1007/978-3-642-37051-9_6
 */

#include <string.h>

#include "common/c_bridge.h"
#include "shader_recompiler/backend/dxil/dxil_ir_opcodes.h"
#include "shader_recompiler/ir/passes/ssa.h"

/* What a variable is at the end of each block is kept in pages of this many blocks, each made
 * once something is known in one of them: most variables are looked for in few blocks, which
 * lie near each other */
#define SSA_PAGE_BLOCKS 32u

#define SSA_VARIABLES_MAX 0x1000000u

typedef struct ssa_variable {
    uint32_t reg_type; /* IR_REG_* */
    uint32_t reg_index;
    uint32_t value_type; /* a virtual register's */
} ssa_variable_t;

typedef struct ssa_rewrite {
    ir_inst_pool_t* pool;
    uint32_t block_count;   /* those nothing leads to with them */
    uint32_t page_count;    /* a variable has */
    uint32_t variable_room; /* variables there is a place for */
    ir_value_t*** pages;    /* by the variable, then by the page */
    ir_scratch_list_t phis; /* made and without operands yet; then those to look at */
    ir_scratch_list_t passed;
} ssa_rewrite_t;

/* The value of each block in what of the variable's pages it lies */
static ir_value_t** ssa_pages(ssa_rewrite_t* ssa, const ssa_variable_t* variable) {
    uint32_t number = variable->reg_type + variable->reg_index;

    if (variable->reg_type >= IR_REG_FIXED_END) {
        if (variable->reg_index >= SSA_VARIABLES_MAX) {
            c_unreachable(__FILE__, __LINE__, "ssa_pages", "too many variables in a shader");
        }
        number =
            IR_REG_FIXED_END + variable->reg_index * 2 + (variable->reg_type == IR_REG_VIRTUAL);
    }
    if (number >= ssa->variable_room) {
        const uint32_t room = number + number / 2 + IR_REG_FIXED_END;
        ir_value_t*** const pages =
            (ir_value_t***)ir_scratch_take_zeroed(ssa->pool, room * sizeof(*pages));

        if (ssa->variable_room) {
            memcpy(pages, ssa->pages, ssa->variable_room * sizeof(*pages));
        }
        ssa->pages = pages;
        ssa->variable_room = room;
    }
    if (!ssa->pages[number]) {
        /* A small program's one page comes with it */
        const size_t with_page = ssa->page_count == 1 ? ssa->block_count * sizeof(ir_value_t) : 0;
        ir_value_t** const pages = (ir_value_t**)ir_scratch_take_zeroed(
            ssa->pool, ssa->page_count * sizeof(ir_value_t*) + with_page);

        if (with_page) {
            pages[0] = (ir_value_t*)(void*)(pages + 1);
        }
        ssa->pages[number] = pages;
    }
    return ssa->pages[number];
}

static ir_value_t* ssa_place(ssa_rewrite_t* ssa, ir_value_t** pages, const ir_block_t* block) {
    const uint32_t index = block->post_order_index;
    ir_value_t** const page = &pages[index / SSA_PAGE_BLOCKS];

    if (!*page) {
        const uint32_t left = ssa->block_count - index / SSA_PAGE_BLOCKS * SSA_PAGE_BLOCKS;

        *page = (ir_value_t*)ir_scratch_take_zeroed(
            ssa->pool, (left < SSA_PAGE_BLOCKS ? left : SSA_PAGE_BLOCKS) * sizeof(**page));
    }
    return &(*page)[index % SSA_PAGE_BLOCKS];
}

static ir_value_t ssa_result_of(const ir_inst_t* inst) {
    ir_value_t value;

    value.value_type = IR_VALUE_INST;
    value.value_unused = 0;
    value.value_bits = (uint64_t)(uintptr_t)inst;
    return value;
}

static uint32_t ssa_type_of(const ssa_variable_t* variable) {
    switch (variable->reg_type) {
    case IR_REG_SCC:
    case IR_REG_EXEC:
    case IR_REG_GOTO_VARIABLE:
        return IR_VALUE_U1;
    case IR_REG_VIRTUAL:
        return variable->value_type;
    default:
        return IR_VALUE_U32;
    }
}

/* A value for @variable where nothing was ever stored in it: any will do */
static ir_value_t ssa_undefined(ir_block_t* block, list_hook_t* place,
                                const ssa_variable_t* variable) {
    ir_inst_t* inst;
    uint32_t op = DXIL_IR_OP_UndefU32;
    uint32_t num_args = 0;
    uint32_t i;

    switch (ssa_type_of(variable)) {
    case IR_VALUE_U1:
        op = DXIL_IR_OP_UndefU1;
        break;
    case IR_VALUE_U32:
        break;
    case IR_VALUE_U64:
        op = DXIL_IR_OP_UndefU64;
        break;
    case IR_VALUE_U32X2:
        op = DXIL_IR_OP_UndefU32x2;
        break;
    case IR_VALUE_U32X3:
        op = DXIL_IR_OP_UndefU32x3;
        break;
    case IR_VALUE_U32X4:
        op = DXIL_IR_OP_UndefU32x4;
        break;
    case IR_VALUE_F32:
        op = DXIL_IR_OP_UndefF32;
        break;
    case IR_VALUE_F32X2:
        op = DXIL_IR_OP_CompositeConstructF32x2;
        num_args = 2;
        break;
    case IR_VALUE_F32X3:
        op = DXIL_IR_OP_CompositeConstructF32x3;
        num_args = 3;
        break;
    case IR_VALUE_F32X4:
        op = DXIL_IR_OP_CompositeConstructF32x4;
        num_args = 4;
        break;
    case IR_VALUE_F64: {
        ir_value_t zero;

        memset(&zero, 0, sizeof(zero));
        zero.value_type = IR_VALUE_F64;
        return zero;
    }
    default:
        c_unreachable(__FILE__, __LINE__, "ssa_undefined", "a register of an unknown type");
    }
    inst = ir_block_insert(block, place, op, num_args);
    for (i = 0; i < num_args; i++) {
        ir_arg_init(&inst->args[i], IR_VALUE_F32, 0);
    }
    return ssa_result_of(inst);
}

/* What @variable is at the end of @block */
static ir_value_t ssa_read(ssa_rewrite_t* ssa, const ssa_variable_t* variable, ir_block_t* block) {
    ir_value_t** const pages = ssa_pages(ssa, variable);
    ir_value_t result;
    uint32_t i;

    ssa->passed.item_count = 0;
    for (;;) {
        ir_value_t* const place = ssa_place(ssa, pages, block);

        if (place->value_type != IR_VALUE_NONE) {
            result = *place;
            break;
        }
        if (block->previous_count == 1 && ssa->passed.item_count < ssa->block_count) {
            /* The common case: what it was there, and no phi. (Past every block, the way goes
             * round a loop that nothing leads into.) */
            ir_scratch_push(ssa->pool, &ssa->passed, place);
            block = block->previous[0];
            continue;
        }
        if (block->previous_count <= 1) {
            result = ssa_undefined(block, block->inst_list.next, variable);
        } else {
            /* It may need a phi, which is the variable's value here from now on: so a loop
             * ends in it */
            ir_inst_t* const phi = ir_block_insert(block, block->inst_list.next, DXIL_IR_OP_Phi, 0);

            phi->flags = ssa_type_of(variable);
            phi->reg_tag[0] = variable->reg_type;
            phi->reg_tag[1] = variable->reg_index;
            phi->reg_tag[2] = variable->value_type;
            ir_scratch_push(ssa->pool, &ssa->phis, phi);
            result = ssa_result_of(phi);
        }
        *place = result;
        break;
    }
    for (i = 0; i < ssa->passed.item_count; i++) {
        *(ir_value_t*)ssa->passed.items[i] = result;
    }
    return result;
}

/* The register the instruction reads (1) or writes (2); 0 if it does neither */
static int ssa_register_of(const ir_inst_t* inst, ssa_variable_t* variable) {
    variable->reg_index = 0;
    variable->value_type = 0;
    switch (inst->op) {
    case DXIL_IR_OP_GetScalarRegister:
    case DXIL_IR_OP_SetScalarRegister:
        variable->reg_type = IR_REG_SCALAR;
        variable->reg_index = (uint32_t)inst->args[0].value_bits;
        return inst->op == DXIL_IR_OP_GetScalarRegister ? 1 : 2;
    case DXIL_IR_OP_GetVectorRegister:
    case DXIL_IR_OP_SetVectorRegister:
        variable->reg_type = IR_REG_VECTOR;
        variable->reg_index = (uint32_t)inst->args[0].value_bits;
        return inst->op == DXIL_IR_OP_GetVectorRegister ? 1 : 2;
    case DXIL_IR_OP_GetVirtualRegister:
    case DXIL_IR_OP_SetVirtualRegister:
        variable->reg_type = IR_REG_VIRTUAL;
        variable->reg_index = (uint32_t)inst->args[0].value_bits;
        variable->value_type = (uint32_t)(inst->args[0].value_bits >> 32);
        return inst->op == DXIL_IR_OP_GetVirtualRegister ? 1 : 2;
    case DXIL_IR_OP_GetGotoVariable:
    case DXIL_IR_OP_SetGotoVariable:
        variable->reg_type = IR_REG_GOTO_VARIABLE;
        variable->reg_index = (uint32_t)inst->args[0].value_bits;
        return inst->op == DXIL_IR_OP_GetGotoVariable ? 1 : 2;
    case DXIL_IR_OP_GetExec:
    case DXIL_IR_OP_SetExec:
        variable->reg_type = IR_REG_EXEC;
        return inst->op == DXIL_IR_OP_GetExec ? 1 : 2;
    case DXIL_IR_OP_GetScc:
    case DXIL_IR_OP_SetScc:
        variable->reg_type = IR_REG_SCC;
        return inst->op == DXIL_IR_OP_GetScc ? 1 : 2;
    case DXIL_IR_OP_GetVccLo:
    case DXIL_IR_OP_SetVccLo:
        variable->reg_type = IR_REG_VCC_LO;
        return inst->op == DXIL_IR_OP_GetVccLo ? 1 : 2;
    case DXIL_IR_OP_GetVccHi:
    case DXIL_IR_OP_SetVccHi:
        variable->reg_type = IR_REG_VCC_HI;
        return inst->op == DXIL_IR_OP_GetVccHi ? 1 : 2;
    case DXIL_IR_OP_GetM0:
    case DXIL_IR_OP_SetM0:
        variable->reg_type = IR_REG_M0;
        return inst->op == DXIL_IR_OP_GetM0 ? 1 : 2;
    default:
        return 0;
    }
}

/* Blocks that nothing leads to can lead to those that are gone through. They get numbers past
 * theirs. Returns how many blocks there are with them. */
static uint32_t ssa_number_unreached(ir_inst_pool_t* pool, ir_block_t* const* blocks,
                                     uint32_t count) {
    const uint32_t known = ir_inst_pool_new_mark(pool);
    ir_scratch_list_t unreached;
    uint32_t i;
    uint32_t k;

    memset(&unreached, 0, sizeof(unreached));
    for (i = 0; i < count; i++) {
        blocks[i]->visit_mark = known;
    }
    for (i = 0; i < count + unreached.item_count; i++) {
        const ir_block_t* const block =
            i < count ? blocks[i] : (const ir_block_t*)unreached.items[i - count];

        for (k = 0; k < block->previous_count; k++) {
            ir_block_t* const previous = block->previous[k];

            if (previous->visit_mark != known) {
                previous->visit_mark = known;
                previous->post_order_index = count + unreached.item_count;
                ir_scratch_push(pool, &unreached, previous);
            }
        }
    }
    return count + unreached.item_count;
}

/* Gives the phis their operands. Reading them can make more phis, which are done too. */
static void ssa_complete_phis(ssa_rewrite_t* ssa) {
    uint32_t i;
    uint32_t k;

    for (i = 0; i < ssa->phis.item_count; i++) {
        ir_inst_t* const phi = (ir_inst_t*)ssa->phis.items[i];
        const ir_block_t* const block = (const ir_block_t*)phi->parent;
        ssa_variable_t variable;

        variable.reg_type = phi->reg_tag[0];
        variable.reg_index = phi->reg_tag[1];
        variable.value_type = phi->reg_tag[2];
        ir_inst_reserve_args(phi, block->previous_count);
        for (k = 0; k < block->previous_count; k++) {
            const ir_value_t value = ssa_read(ssa, &variable, block->previous[k]);

            ir_inst_add_phi_arg(phi, block->previous[k], value.value_type, value.value_bits);
        }
    }
}

/* The one value the phi can have; one of no type if it has none but itself. Returns 0 if there
 * are more. */
static int ssa_only_value(const ir_inst_t* phi, ir_value_t* only) {
    uint32_t i;

    memset(only, 0, sizeof(*only));
    for (i = 0; i < phi->num_args; i++) {
        const ir_arg_t* const arg = &phi->args[i];

        if ((arg->value_type == only->value_type && arg->value_bits == only->value_bits) ||
            ir_arg_inst(arg) == phi) {
            continue;
        }
        if (only->value_type != IR_VALUE_NONE) {
            return 0;
        }
        only->value_type = arg->value_type;
        only->value_bits = arg->value_bits;
    }
    return 1;
}

/* Takes out the phis that are always the one value. That can make others such. */
static void ssa_drop_trivial_phis(ssa_rewrite_t* ssa) {
    while (ssa->phis.item_count) {
        ir_inst_t* const phi = (ir_inst_t*)ir_scratch_pop(&ssa->phis);
        const ir_arg_t* use;
        ir_value_t only;

        if (phi->op == DXIL_IR_OP_Void || !ssa_only_value(phi, &only)) {
            continue;
        }
        if (only.value_type == IR_VALUE_NONE) {
            ir_block_t* const block = (ir_block_t*)phi->parent;
            ssa_variable_t variable;

            variable.reg_type = phi->reg_tag[0];
            variable.reg_index = phi->reg_tag[1];
            variable.value_type = phi->reg_tag[2];
            only = ssa_undefined(block, ir_block_after_phis(block), &variable);
        }
        for (use = phi->uses; use; use = use->next_use) {
            ir_inst_t* const user = ir_arg_user(use);

            if (user->op == DXIL_IR_OP_Phi && user != phi) {
                ir_scratch_push(ssa->pool, &ssa->phis, user);
            }
        }
        ir_inst_replace_with(phi, only.value_type, only.value_bits);
        list_hook_unlink(&phi->hook);
    }
}

void ir_ssa_rewrite(ir_block_t* const* blocks, uint32_t count) {
    ssa_rewrite_t ssa;
    uint32_t i;

    if (!count) {
        return;
    }
    memset(&ssa, 0, sizeof(ssa));
    ssa.pool = blocks[0]->pool;
    ssa.block_count = ssa_number_unreached(ssa.pool, blocks, count);
    ssa.page_count = (ssa.block_count + SSA_PAGE_BLOCKS - 1) / SSA_PAGE_BLOCKS;
    for (i = count; i-- > 0;) {
        ir_block_t* const block = blocks[i];
        list_hook_t* hook;

        list_for_each(hook, &block->inst_list) {
            ir_inst_t* const inst = ir_inst_of(hook);
            ssa_variable_t variable;
            const int access = ssa_register_of(inst, &variable);

            if (access == 1) {
                const ir_value_t value = ssa_read(&ssa, &variable, block);

                ir_inst_replace_with(inst, value.value_type, value.value_bits);
            } else if (access == 2) {
                ir_value_t* const place = ssa_place(&ssa, ssa_pages(&ssa, &variable), block);
                const ir_arg_t* const stored = &inst->args[inst->num_args - 1];

                place->value_type = stored->value_type;
                place->value_bits = stored->value_bits;
            }
        }
    }
    ssa_complete_phis(&ssa);
    ssa_drop_trivial_phis(&ssa);
    ir_scratch_reset(ssa.pool);
}
