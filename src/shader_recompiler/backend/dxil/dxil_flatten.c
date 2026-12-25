/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "shader_recompiler/backend/dxil/dxil_flatten.h"

#include <stdio.h>
#include <string.h>

#include "shader_recompiler/backend/dxil/dxil_ir_opcodes.h"
#include "shader_recompiler/backend/dxil/dxil_shader.h"
#include "shader_recompiler/ir/ir_names.h"

#define NO_NUMBER 0xFFFFFFFFu

/* Blocks and instructions are marked with their numbers, from the first mark of each on */
typedef struct flat_numbers {
    uint32_t first_block;
    uint32_t block_count;
    uint32_t first_inst;
    uint32_t inst_count;
} flat_numbers_t;

static uint32_t number_of_block(const flat_numbers_t* numbers, const void* block) {
    const uint32_t number = ((const ir_block_t*)block)->visit_mark - numbers->first_block;

    return number < numbers->block_count ? number : NO_NUMBER;
}

static dxil_ir_value_t flat_value(const flat_numbers_t* numbers, ir_value_t value) {
    const ir_inst_t* const inst = ir_value_inst(value);
    dxil_ir_value_t flat;

    flat.type = value.value_type;
    flat.reserved = 0;
    flat.payload = value.value_bits;
    if (inst) {
        const uint32_t number = inst->mark - numbers->first_inst;

        flat.payload = number < numbers->inst_count ? number : NO_NUMBER;
    } else if (value.value_type != IR_VALUE_SCALAR_REG && value.value_type != IR_VALUE_ATTRIBUTE &&
               value.value_type != IR_VALUE_PATCH &&
               (value.value_type < IR_VALUE_U1 || value.value_type > IR_VALUE_F64)) {
        /* Other registers and strings: nothing a backend translates */
        flat.payload = 0;
    }
    return flat;
}

static uint32_t flatten_inst(const flat_numbers_t* numbers, const ir_inst_t* inst,
                             dxil_ir_inst_t* flat, dxil_ir_value_t* args, uint32_t first_arg) {
    const int is_phi = inst->op == DXIL_IR_OP_Phi;
    uint32_t at = first_arg;
    uint32_t i;

    memset(flat, 0, sizeof(*flat));
    flat->opcode = (uint16_t)inst->op;
    flat->type = ir_inst_result_type(inst);
    flat->first_arg = first_arg;
    /* A phi's type is what its flags hold: here that is the type alone */
    flat->flags = is_phi ? 0 : (uint32_t)inst->flags;
    for (i = 0; i < inst->num_args; i++) {
        if (is_phi) {
            /* Where the value comes from, then the value */
            args[at].type = DXIL_IR_TYPE_VOID;
            args[at].reserved = 0;
            args[at++].payload = number_of_block(numbers, ir_inst_phi_blocks(inst)[i]);
        }
        args[at++] = flat_value(numbers, ir_arg_value(inst, i));
    }
    flat->arg_count = (uint16_t)(at - first_arg);
    return at;
}

static void flatten_node(const flat_numbers_t* numbers, const ir_syntax_node_t* node,
                         dxil_ir_node_t* flat) {
    memset(flat, 0, sizeof(*flat));
    flat->type = node->type;
    switch (node->type) {
    case DXIL_IR_NODE_BLOCK:
        flat->block = number_of_block(numbers, node->data.block);
        break;
    case DXIL_IR_NODE_IF:
        flat->block = number_of_block(numbers, node->data.if_node.body);
        flat->merge = number_of_block(numbers, node->data.if_node.merge);
        flat->condition = flat_value(numbers, node->data.if_node.cond);
        break;
    case DXIL_IR_NODE_END_IF:
        flat->merge = number_of_block(numbers, node->data.end_if.merge);
        break;
    case DXIL_IR_NODE_LOOP:
        flat->block = number_of_block(numbers, node->data.loop.body);
        flat->other = number_of_block(numbers, node->data.loop.continue_block);
        flat->merge = number_of_block(numbers, node->data.loop.merge);
        break;
    case DXIL_IR_NODE_REPEAT:
        flat->block = number_of_block(numbers, node->data.repeat.loop_header);
        flat->merge = number_of_block(numbers, node->data.repeat.merge);
        flat->condition = flat_value(numbers, node->data.repeat.cond);
        break;
    case DXIL_IR_NODE_BREAK:
        flat->merge = number_of_block(numbers, node->data.break_node.merge);
        flat->other = number_of_block(numbers, node->data.break_node.skip);
        flat->condition = flat_value(numbers, node->data.break_node.cond);
        break;
    default:
        break;
    }
}

void dxil_flatten(dxil_ir_program_t* flat, ir_block_t* const* blocks, uint32_t count,
                  const ir_syntax_node_t* nodes, uint32_t node_count) {
    ir_inst_pool_t* const pool = blocks[0]->pool;
    dxil_ir_node_t* flat_nodes;
    dxil_ir_block_t* flat_blocks;
    dxil_ir_inst_t* insts;
    dxil_ir_value_t* args;
    flat_numbers_t numbers;
    uint32_t inst_count = 0;
    uint32_t arg_count = 0;
    list_hook_t* hook;
    uint32_t i;

    for (i = 0; i < count; i++) {
        for (hook = blocks[i]->inst_list.next; hook != &blocks[i]->inst_list; hook = hook->next) {
            const ir_inst_t* const inst = ir_inst_of(hook);

            inst_count++;
            arg_count += inst->op == DXIL_IR_OP_Phi ? inst->num_args * 2 : inst->num_args;
        }
    }
    /* Every instruction's number first: a value may name one further on (a phi's does) */
    numbers.first_block = ir_inst_pool_new_marks(pool, count + inst_count);
    numbers.block_count = count;
    numbers.first_inst = numbers.first_block + count;
    numbers.inst_count = 0;
    for (i = 0; i < count; i++) {
        blocks[i]->visit_mark = numbers.first_block + i;
        for (hook = blocks[i]->inst_list.next; hook != &blocks[i]->inst_list; hook = hook->next) {
            ir_inst_of(hook)->mark = numbers.first_inst + numbers.inst_count++;
        }
    }

    flat_nodes = (dxil_ir_node_t*)ir_scratch_take(pool, node_count * sizeof(*flat_nodes));
    flat_blocks = (dxil_ir_block_t*)ir_scratch_take(pool, count * sizeof(*flat_blocks));
    insts = (dxil_ir_inst_t*)ir_scratch_take(pool, inst_count * sizeof(*insts));
    args = (dxil_ir_value_t*)ir_scratch_take(pool, arg_count * sizeof(*args));
    inst_count = 0;
    arg_count = 0;
    for (i = 0; i < count; i++) {
        flat_blocks[i].first_inst = inst_count;
        for (hook = blocks[i]->inst_list.next; hook != &blocks[i]->inst_list; hook = hook->next) {
            arg_count =
                flatten_inst(&numbers, ir_inst_of(hook), &insts[inst_count++], args, arg_count);
        }
        flat_blocks[i].inst_count = inst_count - flat_blocks[i].first_inst;
    }
    for (i = 0; i < node_count; i++) {
        flatten_node(&numbers, &nodes[i], &flat_nodes[i]);
    }
    flat->nodes = flat_nodes;
    flat->node_count = node_count;
    flat->blocks = flat_blocks;
    flat->block_count = count;
    flat->insts = insts;
    flat->inst_count = inst_count;
    flat->args = args;
    flat->arg_count = arg_count;
}

int dxil_translate(dxil_translation_t* translation, const dxil_ir_program_t* program,
                   ir_inst_pool_t* pool) {
    const size_t scratch_size = dxil_emit_scratch_size(program);
    const size_t container_room = dxil_emit_container_room(program);
    dxil_limits_t limits;
    dxil_module_t* module;
    size_t storage_size;

    dxil_emit_limits(program, &limits);
    storage_size = dxil_module_storage(&limits);
    translation->container = NULL;
    translation->container_size = 0;
    translation->result =
        (dxil_emit_result_t*)ir_scratch_take_zeroed(pool, sizeof(*translation->result));
    module = storage_size
                 ? dxil_module_init(ir_scratch_take(pool, storage_size), storage_size, &limits)
                 : NULL;
    translation->module = module;
    if (!module || !dxil_emit(program, module, ir_scratch_take(pool, scratch_size + 8),
                              scratch_size, translation->result)) {
        return 0;
    }
    translation->container = (uint8_t*)ir_scratch_take(pool, container_room);
    translation->container_size = dxil_shader_write(translation->container, container_room,
                                                    &translation->result->shader, module);
    return translation->container_size != 0;
}

void dxil_translation_refusal(const dxil_translation_t* translation,
                              const dxil_ir_program_t* program, char reason[DXIL_REASON_ROOM]) {
    const dxil_emit_result_t* const result = translation->result;
    const uint32_t* const group = program->group_size;

    if (!translation->module) {
        strcpy(reason, "refused NoRoomInModule");
    } else if (result->refused_opcode < DXIL_IR_OP_COUNT) {
        sprintf(reason, "refused %.64s at instruction %lu", ir_op_name(result->refused_opcode),
                (unsigned long)result->refused_inst);
    } else if (result->refused_attribute != DXIL_EMIT_NO_ATTRIBUTE) {
        sprintf(reason, "refused %s attribute %lu",
                result->refused_attribute_output ? "output" : "input",
                (unsigned long)result->refused_attribute);
    } else if (program->stage != DXIL_SHADER_VERTEX && program->stage != DXIL_SHADER_PIXEL &&
               program->stage != DXIL_SHADER_COMPUTE && program->stage != DXIL_SHADER_GEOMETRY) {
        strcpy(reason, "refused Stage");
    } else if (program->stage == DXIL_SHADER_GEOMETRY && result->refused_inst == 0 &&
               program->inst_count != 0 &&
               (program->geometry_input == 0 || program->geometry_output == 0 ||
                program->geometry_max_vertices == 0 || program->geometry_max_vertices > 1024 ||
                program->geometry_instances == 0 || program->geometry_instances > 32)) {
        /* A primitive DXIL has none for, or more vertices or runs than Direct3D's */
        sprintf(reason, "refused Geometry %lu %lu %lu %lu", (unsigned long)program->geometry_input,
                (unsigned long)program->geometry_output,
                (unsigned long)program->geometry_max_vertices,
                (unsigned long)program->geometry_instances);
    } else if (program->stage == DXIL_SHADER_COMPUTE &&
               (group[0] == 0 || group[1] == 0 || group[2] == 0 ||
                group[0] * group[1] * group[2] > 1024)) {
        /* More threads a group than Direct3D runs, or none said */
        sprintf(reason, "refused GroupSize %lu %lu %lu", (unsigned long)group[0],
                (unsigned long)group[1], (unsigned long)group[2]);
    } else {
        strcpy(reason, dxil_module_ok(translation->module) ? "refused Structure or Container"
                                                           : "refused NoRoomInModule");
    }
}
