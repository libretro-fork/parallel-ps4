/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "shader_recompiler/ir/passes/user_data.h"

#include "shader_recompiler/backend/dxil/dxil_ir.h"
#include "shader_recompiler/backend/dxil/dxil_ir_opcodes.h"
#include "shader_recompiler/ir/passes/resources.h"

typedef struct read_finder {
    ir_inst_pool_t* pool;
    srt_program_t* srt;
    ir_scratch_list_t* reads;
    const char* wrong;
    uint32_t numbered; /* marks: its scc_index is its node, */
    uint32_t listed;   /* and it is in the list of reads as well */
} read_finder_t;

static int is_user_data(const ir_arg_t* value) {
    const ir_inst_t* const inst = ir_arg_inst(value);

    return inst && (inst->op == DXIL_IR_OP_GetUserData || inst->op == DXIL_IR_OP_ReadConst ||
                    inst->op == DXIL_IR_OP_ReadConstBuffer);
}

static void list_read(read_finder_t* finder, ir_inst_t* inst) {
    if (inst->mark != finder->listed) {
        inst->mark = finder->listed;
        ir_scratch_push(finder->pool, finder->reads, inst);
    }
}

static srt_arg_t add_node(read_finder_t* finder, srt_op_t op, const srt_arg_t* args,
                          uint32_t count) {
    const srt_arg_t node = srt_program_add(finder->srt, op, args, count);

    if (node.is_node && node.value == 0) {
        finder->wrong = "Out of memory for a shader's tables";
    }
    return node;
}

/* What the walker works out of an instruction; SRT_OPAQUE: nothing */
static srt_op_t node_op(uint32_t op) {
    switch (op) {
    case DXIL_IR_OP_IAdd32:
        return SRT_ADD;
    case DXIL_IR_OP_ISub32:
        return SRT_SUB;
    case DXIL_IR_OP_IMul32:
        return SRT_MUL;
    case DXIL_IR_OP_ShiftLeftLogical32:
        return SRT_SHL;
    case DXIL_IR_OP_ShiftRightLogical32:
        return SRT_SHR;
    case DXIL_IR_OP_BitwiseAnd32:
        return SRT_AND;
    case DXIL_IR_OP_BitwiseOr32:
        return SRT_OR;
    case DXIL_IR_OP_BitwiseXor32:
        return SRT_XOR;
    case DXIL_IR_OP_BitwiseNot32:
        return SRT_NOT;
    case DXIL_IR_OP_UMin32:
        return SRT_UMIN;
    case DXIL_IR_OP_UMax32:
        return SRT_UMAX;
    case DXIL_IR_OP_BitFieldUExtract:
        return SRT_UBFE;
    default:
        return SRT_OPAQUE;
    }
}

static srt_arg_t node_of_inst(read_finder_t* finder, ir_inst_t* inst);

static srt_arg_t node_of(read_finder_t* finder, const ir_arg_t* value) {
    ir_inst_t* const inst = ir_arg_inst(value);
    srt_arg_t number;

    if (inst) {
        return node_of_inst(finder, inst);
    }
    if (value->value_type != IR_VALUE_U32) {
        return add_node(finder, SRT_OPAQUE, NULL, 0);
    }
    number.value = (uint32_t)value->value_bits;
    number.is_node = 0;
    return number;
}

static srt_arg_t make_node(read_finder_t* finder, const ir_inst_t* inst) {
    srt_arg_t args[3];
    srt_op_t op;
    uint32_t i;

    if (inst->op == DXIL_IR_OP_GetUserData) {
        args[0].value = (uint32_t)inst->args[0].value_bits;
        args[0].is_node = 0;
        return add_node(finder, SRT_USER_DATA, args, 1);
    }
    if (inst->op == DXIL_IR_OP_ReadConst || inst->op == DXIL_IR_OP_ReadConstBuffer) {
        const ir_inst_t* const pointer = ir_arg_inst(&inst->args[0]);
        const ir_inst_t* const low = ir_arg_inst(&pointer->args[0]);

        if (low && low->op == DXIL_IR_OP_ReadFirstLane) {
            args[0] = add_node(finder, SRT_OPAQUE, NULL, 0);
        } else if (!is_user_data(&pointer->args[0]) || !is_user_data(&pointer->args[1])) {
            finder->wrong = "A table whose address is not from the user data";
            return add_node(finder, SRT_OPAQUE, NULL, 0);
        } else {
            args[0] = node_of(finder, &pointer->args[0]);
        }
        args[1] = node_of(finder, &inst->args[1]);
        return add_node(finder, SRT_READ, args, 2);
    }
    op = node_op(inst->op);
    if (op == SRT_OPAQUE) {
        return add_node(finder, SRT_OPAQUE, NULL, 0);
    }
    for (i = 0; i < inst->num_args; i++) {
        args[i] = node_of(finder, &inst->args[i]);
    }
    return add_node(finder, op, args, inst->num_args);
}

static srt_arg_t node_of_inst(read_finder_t* finder, ir_inst_t* inst) {
    srt_arg_t node;

    if (inst->mark == finder->numbered || inst->mark == finder->listed) {
        node.value = inst->scc_index;
        node.is_node = 1;
        return node;
    }
    node = make_node(finder, inst);
    if (node.is_node) {
        inst->mark = finder->numbered;
        inst->scc_index = node.value;
    }
    if (inst->op == DXIL_IR_OP_ReadConstBuffer) {
        /* Perhaps one of the shader's constants, that an offset is worked out from */
        list_read(finder, inst);
    }
    return node;
}

/* The compiler may add a fixed offset to a table's address first:
 *     s_add_u32 s12, s2, <offset>; s_addc_u32 s13, s3, 0; s_load_dword s16, s[12:13], 0x0
 * It is put into the reads' own offsets */
static void move_offset_to_reads(const ir_inst_t* read) {
    ir_inst_t* const pointer = ir_arg_inst(&read->args[0]);
    const ir_inst_t* const low = ir_arg_inst(&pointer->args[0]);
    const ir_inst_t* const high = ir_arg_inst(&pointer->args[1]);
    const ir_inst_t* carry;
    const ir_arg_t* use;
    ir_value_t base;
    ir_value_t offset;
    uint32_t base_operand;

    if (!low || !high || low->op != DXIL_IR_OP_IAdd32 || high->op != DXIL_IR_OP_IAdd32) {
        return;
    }
    if (is_user_data(&low->args[0])) {
        base_operand = 0;
    } else if (is_user_data(&low->args[1])) {
        base_operand = 1;
    } else {
        return;
    }
    carry = ir_arg_inst(&high->args[1]);
    if (!carry || carry->op != DXIL_IR_OP_SelectU32 || carry->args[1].value_type != IR_VALUE_U32 ||
        carry->args[1].value_bits != 1 || carry->args[2].value_type != IR_VALUE_U32 ||
        carry->args[2].value_bits != 0) {
        return;
    }
    for (use = pointer->uses; use; use = use->next_use) {
        if (ir_arg_user(use)->op != DXIL_IR_OP_ReadConst || use->operand != 0) {
            return;
        }
    }
    base = ir_arg_value(low, base_operand);
    offset = ir_arg_value(low, 1 - base_operand);
    ir_inst_set_arg(pointer, 0, base.value_type, base.value_bits);
    base = ir_arg_value(high, 0);
    ir_inst_set_arg(pointer, 1, base.value_type, base.value_bits);
    for (use = pointer->uses; use; use = use->next_use) {
        ir_inst_t* const user = ir_arg_user(use);
        const ir_place_t place = ir_place_before(user);
        const ir_value_t own = ir_arg_value(user, 1);
        ir_value_t words;

        if (offset.value_type == IR_VALUE_INST) {
            words = ir_make_2(place, DXIL_IR_OP_ShiftRightLogical32, offset, ir_value_u32(2));
        } else {
            words = ir_value_u32((uint32_t)offset.value_bits >> 2);
        }
        if (own.value_type != IR_VALUE_INST && words.value_type != IR_VALUE_INST) {
            words = ir_value_u32((uint32_t)own.value_bits + (uint32_t)words.value_bits);
        } else {
            words = ir_make_2(place, DXIL_IR_OP_IAdd32, own, words);
        }
        ir_inst_set_arg(user, 1, words.value_type, words.value_bits);
    }
}

const char* ir_find_table_reads(ir_block_t* const* blocks, uint32_t count, srt_program_t* srt,
                                ir_scratch_list_t* reads) {
    read_finder_t finder;

    finder.pool = blocks[0]->pool;
    finder.srt = srt;
    finder.reads = reads;
    finder.wrong = NULL;
    finder.numbered = ir_inst_pool_new_mark(finder.pool);
    finder.listed = ir_inst_pool_new_mark(finder.pool);
    while (count-- > 0 && !finder.wrong) {
        const list_hook_t* const list = &blocks[count]->inst_list;
        list_hook_t* hook;

        for (hook = list->next; hook != list && !finder.wrong; hook = hook->next) {
            ir_inst_t* const inst = ir_inst_of(hook);

            if (inst->op == DXIL_IR_OP_ReadConst) {
                move_offset_to_reads(inst);
            } else if (inst->op != DXIL_IR_OP_ReadConstBuffer ||
                       !(inst->flags & IR_BUFFER_SHARP_SOURCE)) {
                continue;
            }
            node_of_inst(&finder, inst);
            list_read(&finder, inst);
        }
    }
    return finder.wrong;
}

void ir_place_table_reads(ir_inst_pool_t* pool, const srt_program_t* srt,
                          const ir_scratch_list_t* reads) {
    uint32_t i;

    for (i = 0; i < reads->item_count; i++) {
        ir_inst_t* const inst = (ir_inst_t*)reads->items[i];
        const uint32_t slot = srt_program_slot(srt, inst->scc_index) & 0xFFFF;

        if (inst->op == DXIL_IR_OP_ReadConstBuffer) {
            inst->flags = (inst->flags & ~IR_BUFFER_FLAT_OFFSET_MASK) | (uint64_t)slot << 48;
        } else {
            inst->flags = slot;
        }
    }
    ir_scratch_reset(pool);
}
