/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "shader_recompiler/ir/ir_text.h"

#include <stdio.h>
#include <string.h>

#include "shader_recompiler/backend/dxil/dxil_ir.h"
#include "shader_recompiler/backend/dxil/dxil_ir_opcodes.h"
#include "shader_recompiler/ir/ir_names.h"

/* The most a value or a node is written in */
#define PIECE_ROOM (IR_NAME_ROOM + 64)

/* Numbers are marks (ir_inst_pool_new_marks): an instruction met for the first time has none of
 * those from first_inst on */
typedef struct text_numbers {
    ir_inst_pool_t* pool;
    uint32_t first_block;
    uint32_t first_inst;
    uint32_t block_count;
} text_numbers_t;

static void add(ir_text_t* text, const char* piece) {
    const size_t size = strlen(piece);

    if (text->text_size + size + 1 > text->text_capacity) {
        const size_t capacity = (text->text_capacity + size + 4096) * 2;
        char* const characters = (char*)ir_scratch_take(text->pool, capacity);

        if (text->text_size) {
            memcpy(characters, text->characters, text->text_size);
        }
        text->characters = characters;
        text->text_capacity = capacity;
    }
    memcpy(text->characters + text->text_size, piece, size + 1);
    text->text_size += size;
}

static unsigned long inst_number(const text_numbers_t* numbers, ir_inst_t* inst) {
    if (inst->mark - numbers->first_inst >= numbers->pool->last_mark + 1 - numbers->first_inst) {
        inst->mark = ir_inst_pool_new_marks(numbers->pool, 1);
    }
    return (unsigned long)numbers->block_count + 1 + (inst->mark - numbers->first_inst);
}

static const char* block_name(const text_numbers_t* numbers, const void* block, char* piece) {
    const uint32_t number = ((const ir_block_t*)block)->visit_mark - numbers->first_block;

    if (number < numbers->block_count) {
        sprintf(piece, "$%lu", (unsigned long)number);
        return piece;
    }
    return "$?";
}

/* A 64-bit number, which C89 has no format for */
static const char* decimal(uint64_t number, char* digits, size_t room) {
    char* at = digits + room - 1;

    *at = 0;
    do {
        *--at = (char)('0' + (int)(number % 10));
        number /= 10;
    } while (number);
    return at;
}

static void add_register(ir_text_t* text, uint32_t number, uint32_t type) {
    char piece[PIECE_ROOM];
    char name[IR_NAME_ROOM];

    sprintf(piece, "REG%lu_%s", (unsigned long)number, ir_type_name(type, name, sizeof(name)));
    add(text, piece);
}

static void add_value(ir_text_t* text, const text_numbers_t* numbers, ir_value_t value) {
    const unsigned long bits = (unsigned long)(value.value_bits & 0xFFFFFFFFu);
    char piece[PIECE_ROOM];
    float number;

    switch (value.value_type) {
    case IR_VALUE_NONE:
        add(text, "<null>");
        return;
    case IR_VALUE_INST:
        sprintf(piece, "%%%lu", inst_number(numbers, ir_value_inst(value)));
        break;
    case IR_VALUE_U1:
        add(text, bits ? "#true" : "#false");
        return;
    case IR_VALUE_U8:
    case IR_VALUE_U16:
    case IR_VALUE_U32:
        sprintf(piece, "#%lu", bits);
        break;
    case IR_VALUE_U64:
        add(text, "#");
        add(text, decimal(value.value_bits, piece, sizeof(piece)));
        return;
    case IR_VALUE_F32: {
        const uint32_t word = (uint32_t)value.value_bits;

        memcpy(&number, &word, sizeof(number));
        sprintf(piece, "#%g", number);
        break;
    }
    case IR_VALUE_SCALAR_REG:
        sprintf(piece, "SGPR%lu", bits);
        break;
    case IR_VALUE_VECTOR_REG:
        sprintf(piece, "VGPR%lu", bits);
        break;
    case IR_VALUE_VIRTUAL_REG:
        add_register(text, (uint32_t)bits, (uint32_t)(value.value_bits >> 32));
        return;
    case IR_VALUE_ATTRIBUTE:
        add(text, ir_attribute_name((uint32_t)bits, piece, sizeof(piece)));
        return;
    case IR_VALUE_PATCH:
        add(text, ir_patch_name((uint32_t)bits, piece, sizeof(piece)));
        return;
    default:
        add(text, "<unknown immediate type>");
        return;
    }
    add(text, piece);
}

/* The register a value is one's */
static void add_tag(ir_text_t* text, const uint32_t* tag) {
    char piece[PIECE_ROOM];

    switch (tag[0]) {
    case IR_REG_SCALAR:
        sprintf(piece, "SGPR%lu", (unsigned long)tag[1]);
        break;
    case IR_REG_VECTOR:
        sprintf(piece, "VGPR%lu", (unsigned long)tag[1]);
        break;
    case IR_REG_VIRTUAL:
        add_register(text, tag[1], tag[2]);
        return;
    case IR_REG_GOTO_VARIABLE:
        sprintf(piece, "GOTO%lu", (unsigned long)tag[1]);
        break;
    default:
        add(text, tag[0] == IR_REG_VCC_LO   ? "VCC_LO"
                  : tag[0] == IR_REG_VCC_HI ? "VCC_HI"
                  : tag[0] == IR_REG_EXEC   ? "EXEC"
                  : tag[0] == IR_REG_SCC    ? "SCC"
                                            : "M0");
        return;
    }
    add(text, piece);
}

static void add_inst(ir_text_t* text, const text_numbers_t* numbers, ir_inst_t* inst) {
    const int is_phi = inst->op == DXIL_IR_OP_Phi;
    const int has_result = ir_op_result_type(inst->op) != IR_VALUE_NONE;
    const uint64_t address = (uint64_t)(uintptr_t)inst;
    char piece[PIECE_ROOM];
    uint32_t i;

    sprintf(piece, "[%08lx%08lx] ", (unsigned long)(address >> 32),
            (unsigned long)(address & 0xFFFFFFFFu));
    add(text, piece);
    if (has_result) {
        sprintf(piece, "%%%-5lu = ", inst_number(numbers, inst));
        add(text, piece);
    } else {
        add(text, "         ");
    }
    add(text, ir_op_name(inst->op));
    if (inst->op == DXIL_IR_OP_ReadConst || inst->op == DXIL_IR_OP_ImageSampleRaw) {
        sprintf(piece, " (flags=0x%lx) ", (unsigned long)(inst->flags & 0xFFFFFFFFu));
        add(text, piece);
    } else if (inst->op == DXIL_IR_OP_ReadConstBuffer) {
        sprintf(piece, " (sharp_source=%s, flatbuf_off_dw=0x%lx) ",
                inst->flags >> 24 & 1u ? "true" : "false", (unsigned long)(inst->flags >> 48));
        add(text, piece);
    }
    for (i = 0; i < inst->num_args; i++) {
        const ir_value_t value = ir_arg_value(inst, i);

        add(text, i ? ", " : " ");
        if (is_phi) {
            add(text, "[ ");
            add_value(text, numbers, value);
            add(text, ", {Block ");
            add(text, block_name(numbers, ir_inst_phi_blocks(inst)[i], piece));
            add(text, "} ]");
        } else {
            const uint32_t type = value.value_type == IR_VALUE_INST
                                      ? ir_inst_result_type(ir_value_inst(value))
                                      : value.value_type;
            const uint32_t wanted = ir_op_operand_type(inst->op, i);

            add_value(text, numbers, value);
            if (type != wanted && type != IR_VALUE_INST && wanted != IR_VALUE_INST) {
                add(text, "<type error: ");
                add(text, ir_type_name(type, piece, sizeof(piece)));
                add(text, " != ");
                add(text, ir_type_name(wanted, piece, sizeof(piece)));
                add(text, ">");
            }
        }
    }
    if (has_result) {
        sprintf(piece, " (uses: %lu)", (unsigned long)inst->num_uses);
        add(text, piece);
        if (inst->reg_tag[0] != IR_REG_NONE) {
            add(text, " (tag: ");
            add_tag(text, inst->reg_tag);
            add(text, ")");
        }
        if (is_phi) {
            sprintf(piece, " (scc%lu)", (unsigned long)inst->scc_index);
            add(text, piece);
        }
    }
    add(text, "\n");
}

static void add_block(ir_text_t* text, const text_numbers_t* numbers, ir_block_t* block) {
    char piece[PIECE_ROOM];
    list_hook_t* hook;
    uint32_t i;

    add(text, "Block ");
    add(text, block_name(numbers, block, piece));
    add(text, " predecessors [");
    for (i = 0; i < block->previous_count; i++) {
        add(text, i ? ", " : "");
        add(text, block_name(numbers, block->previous[i], piece));
    }
    add(text, "]\n");
    for (hook = block->inst_list.next; hook != &block->inst_list; hook = hook->next) {
        add_inst(text, numbers, ir_inst_of(hook));
    }
    add(text, "\n");
}

/* What a node says: its condition, if it has one, and its blocks */
static void add_node(ir_text_t* text, const text_numbers_t* numbers, const char* what,
                     const ir_value_t* cond, const char* const* names,
                     const ir_block_t* const* blocks, uint32_t count) {
    char piece[PIECE_ROOM];
    uint32_t i;

    add(text, what);
    if (cond) {
        add(text, "cond = ");
        add_value(text, numbers, *cond);
        add(text, ", ");
    }
    for (i = 0; i < count; i++) {
        add(text, i ? ", " : "");
        add(text, names[i]);
        add(text, block_name(numbers, blocks[i], piece));
    }
    add(text, "\n");
}

static void add_syntax_node(ir_text_t* text, const text_numbers_t* numbers,
                            const ir_syntax_node_t* node) {
    static const char* const block_names[] = {""};
    static const char* const if_names[] = {"body = ", "merge = "};
    static const char* const loop_names[] = {"body = ", "continue = ", "merge = "};
    static const char* const repeat_names[] = {"header = ", "merge = "};
    static const char* const break_names[] = {"merge = ", "skip = "};
    const ir_block_t* blocks[3];

    switch (node->type) {
    case DXIL_IR_NODE_BLOCK:
        blocks[0] = node->data.block;
        add_node(text, numbers, "Block: ", NULL, block_names, blocks, 1);
        break;
    case DXIL_IR_NODE_IF:
        blocks[0] = node->data.if_node.body;
        blocks[1] = node->data.if_node.merge;
        add_node(text, numbers, "If: ", &node->data.if_node.cond, if_names, blocks, 2);
        break;
    case DXIL_IR_NODE_END_IF:
        blocks[0] = node->data.end_if.merge;
        add_node(text, numbers, "EndIf: ", NULL, if_names + 1, blocks, 1);
        break;
    case DXIL_IR_NODE_LOOP:
        blocks[0] = node->data.loop.body;
        blocks[1] = node->data.loop.continue_block;
        blocks[2] = node->data.loop.merge;
        add_node(text, numbers, "Loop: ", NULL, loop_names, blocks, 3);
        break;
    case DXIL_IR_NODE_REPEAT:
        blocks[0] = node->data.repeat.loop_header;
        blocks[1] = node->data.repeat.merge;
        add_node(text, numbers, "Repeat: ", &node->data.repeat.cond, repeat_names, blocks, 2);
        break;
    case DXIL_IR_NODE_BREAK:
        blocks[0] = node->data.break_node.merge;
        blocks[1] = node->data.break_node.skip;
        add_node(text, numbers, "Break: ", &node->data.break_node.cond, break_names, blocks, 2);
        break;
    case DXIL_IR_NODE_RETURN:
        add(text, "Return\n");
        break;
    default:
        add(text, "Unreachable\n");
        break;
    }
}

void ir_write_program(ir_text_t* text, ir_text_t* structure, ir_block_t* const* blocks,
                      uint32_t count, const ir_syntax_node_t* nodes, uint32_t node_count) {
    text_numbers_t numbers;
    uint32_t i;

    numbers.pool = text->pool;
    numbers.first_block = ir_inst_pool_new_marks(text->pool, count);
    numbers.first_inst = numbers.first_block + count;
    numbers.block_count = count;
    for (i = 0; i < count; i++) {
        blocks[i]->visit_mark = numbers.first_block + i;
    }
    for (i = 0; i < count; i++) {
        add_block(text, &numbers, blocks[i]);
    }
    for (i = 0; i < node_count; i++) {
        add_syntax_node(structure, &numbers, &nodes[i]);
    }
}
