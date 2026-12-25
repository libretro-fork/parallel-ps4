/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* What vertex shaders hand on to hull and geometry shaders, and those to the rasterizer */

#include "shader_recompiler/backend/dxil/dxil_ir.h"
#include "shader_recompiler/backend/dxil/dxil_ir_opcodes.h"
#include "shader_recompiler/ir/passes/resources.h"
#include "shader_recompiler/ir/passes/stages.h"

/* A ring's accesses are marked by both */
#define RING_FLAGS (IR_BUFFER_SYSTEM_COHERENT | IR_BUFFER_GLOBALLY_COHERENT)

static int is_ring_access(const ir_inst_t* inst) {
    return (inst->flags & RING_FLAGS) == RING_FLAGS;
}

static ir_value_t attribute_value(uint32_t attribute) {
    return ir_value(IR_VALUE_ATTRIBUTE, attribute);
}

static void set_attribute(ir_place_t place, uint32_t attribute, uint32_t component,
                          ir_value_t value) {
    ir_make_3(place, DXIL_IR_OP_SetAttribute, attribute_value(attribute), value,
              ir_value_u32(component));
}

int ir_export_position(ir_place_t place, uint32_t attribute, uint32_t component, ir_value_t value,
                       const uint8_t* outputs) {
    uint32_t output;

    if (attribute == IR_ATTRIBUTE_POSITION_0) {
        set_attribute(place, attribute, component, value);
        return 1;
    }
    output = outputs[(attribute - IR_ATTRIBUTE_POSITION_0 - 1) * 4 + component];
    if (output >= IR_OUTPUT_CLIP_DISTANCE_0 && output < IR_OUTPUT_END) {
        set_attribute(place, IR_ATTRIBUTE_CLIP_DISTANCE, output - IR_OUTPUT_CLIP_DISTANCE_0, value);
        return 1;
    }
    if (output >= IR_OUTPUT_CULL_DISTANCE_0 && output < IR_OUTPUT_CLIP_DISTANCE_0) {
        set_attribute(place, IR_ATTRIBUTE_CULL_DISTANCE, output - IR_OUTPUT_CULL_DISTANCE_0, value);
        return 1;
    }
    switch (output) {
    case IR_OUTPUT_NONE: /* not taken for anything */
        return 1;
    case IR_OUTPUT_POINT_SIZE:
        set_attribute(place, IR_ATTRIBUTE_POINT_SIZE, 0, value);
        return 1;
    case IR_OUTPUT_RENDER_TARGET_INDEX:
        set_attribute(place, IR_ATTRIBUTE_RENDER_TARGET_INDEX, 0, value);
        return 1;
    case IR_OUTPUT_VIEWPORT_INDEX:
        set_attribute(place, IR_ATTRIBUTE_VIEWPORT_INDEX, 0, value);
        return 1;
    default:
        return 0;
    }
}

const char* ir_lower_local_outputs(ir_block_t* const* blocks, uint32_t count) {
    uint32_t i;

    for (i = 0; i < count; i++) {
        list_hook_t* hook;

        for (hook = blocks[i]->inst_list.next; hook != &blocks[i]->inst_list; hook = hook->next) {
            ir_inst_t* const inst = ir_inst_of(hook);
            const int is_double = inst->op == DXIL_IR_OP_WriteSharedU64;
            ir_place_t place;
            ir_value_t data;
            uint32_t offset;
            uint32_t word;

            if (!is_double && inst->op != DXIL_IR_OP_WriteSharedU32) {
                continue;
            }
            if (inst->args[0].value_type == IR_VALUE_INST) {
                return "A vertex's output at an address only the shader knows";
            }
            place = ir_place_before(inst);
            offset = (uint32_t)inst->args[0].value_bits;
            if (offset / 4 + (uint32_t)is_double >= 32 * 4) {
                return "A vertex's output past the last there can be";
            }
            data = ir_arg_value(inst, 1);
            if (is_double) {
                data = ir_make_1(place, DXIL_IR_OP_UnpackUint2x32, data);
            }
            for (word = 0; word < 1u + (uint32_t)is_double; word++, offset += 4) {
                const ir_value_t part = is_double
                                            ? ir_make_2(place, DXIL_IR_OP_CompositeExtractU32x2,
                                                        data, ir_value_u32(word))
                                            : data;

                set_attribute(place, IR_ATTRIBUTE_PARAMETER_0 + offset / 16, offset / 4 % 4,
                              ir_make_1(place, DXIL_IR_OP_BitCastF32U32, part));
            }
            ir_inst_replace_op(inst, DXIL_IR_OP_Void, 0);
        }
    }
    return NULL;
}

/* Makes the instruction one that sets a component of an attribute to the same data */
static void become_attribute(ir_inst_t* inst, uint32_t attribute, uint32_t component) {
    const ir_value_t data =
        ir_make_1(ir_place_before(inst), DXIL_IR_OP_BitCastF32U32, ir_arg_value(inst, 2));

    ir_inst_set_arg(inst, 0, IR_VALUE_ATTRIBUTE, attribute);
    ir_inst_set_arg(inst, 1, data.value_type, data.value_bits);
    ir_inst_set_arg(inst, 2, IR_VALUE_U32, component);
    ir_inst_replace_op(inst, DXIL_IR_OP_SetAttribute, 3);
    inst->flags = 0;
}

const char* ir_lower_export_ring(ir_block_t* const* blocks, uint32_t count, uint32_t vertex_words) {
    uint32_t i;

    for (i = 0; i < count; i++) {
        list_hook_t* hook;

        for (hook = blocks[i]->inst_list.next; hook != &blocks[i]->inst_list; hook = hook->next) {
            ir_inst_t* const inst = ir_inst_of(hook);
            uint32_t offset;

            if (inst->op != DXIL_IR_OP_StoreBufferU32 || !is_ring_access(inst)) {
                continue;
            }
            offset = IR_BUFFER_INST_OFFSET(inst->flags);
            if (offset >= vertex_words * 4) {
                return "An output past the end of its vertex";
            }
            become_attribute(inst,
                             offset < 16 ? IR_ATTRIBUTE_POSITION_0
                                         : IR_ATTRIBUTE_PARAMETER_0 + offset / 16 - 1,
                             offset / 4 % 4);
        }
    }
    return NULL;
}

/* A read of a word of one of the primitive's vertices. The ring has each for 64 vertices
 * together. */
static const char* lower_input(ir_inst_t* inst) {
    const ir_inst_t* const address = ir_arg_inst(&inst->args[1]);
    const ir_arg_t* const vertex = &address->args[inst->flags & IR_BUFFER_INDEX ? 0 : 1];
    const ir_arg_t* const word_offset = &address->args[2];
    uint32_t word;
    ir_value_t value;

    if (vertex->value_type == IR_VALUE_INST || word_offset->value_type == IR_VALUE_INST) {
        return "A geometry shader's input at an address only the shader knows";
    }
    word = (uint32_t)word_offset->value_bits / 256;
    value = ir_make_3(ir_place_before(inst), DXIL_IR_OP_GetAttribute,
                      attribute_value(word < 4 ? IR_ATTRIBUTE_POSITION_0
                                               : IR_ATTRIBUTE_PARAMETER_0 + word / 4 - 1),
                      ir_value_u32(word % 4), ir_value_u32((uint32_t)vertex->value_bits >> 2));
    ir_inst_set_arg(inst, 0, value.value_type, value.value_bits);
    ir_inst_replace_op(inst, DXIL_IR_OP_BitCastU32F32, 1);
    inst->flags = 0;
    return NULL;
}

/* A write of a word of one of the vertices the shader gives: the copy shader knows which */
static const char* lower_output(ir_inst_t* inst, const ir_geometry_info_t* info) {
    const uint32_t offset = IR_BUFFER_INST_OFFSET(inst->flags);
    const uint32_t word_bytes = info->copy->vertex_count * 4;
    const uint32_t ring_bytes = info->vertex_count * info->vertex_words * 4;
    const gcn_copy_word_t* word;
    uint32_t start;

    if (ring_bytes == 0) {
        return "A geometry shader without vertices";
    }
    /* A copy shader of one word does not tell how far apart they are, but there is one */
    start = word_bytes ? offset / word_bytes * word_bytes % ring_bytes : 0;
    word = gcn_copy_shader_find(info->copy, start * 16);
    if (!word) {
        /* Nobody reads it from the ring again */
        ir_inst_replace_op(inst, DXIL_IR_OP_Void, 0);
        return NULL;
    }
    if (word->attribute >= IR_ATTRIBUTE_POSITION_0 &&
        word->attribute < IR_ATTRIBUTE_POSITION_0 + 4) {
        const ir_place_t place = ir_place_before(inst);
        const ir_value_t data = ir_make_1(place, DXIL_IR_OP_BitCastF32U32, ir_arg_value(inst, 2));

        if (!ir_export_position(place, word->attribute, word->component, data, info->outputs)) {
            return "A position's component the host has nothing for";
        }
        ir_inst_replace_op(inst, DXIL_IR_OP_Void, 0);
    } else {
        become_attribute(inst, word->attribute, word->component);
    }
    return NULL;
}

const char* ir_lower_geometry_rings(ir_block_t* const* blocks, uint32_t count,
                                    const ir_geometry_info_t* info) {
    const char* wrong = NULL;
    uint32_t i;

    for (i = 0; i < count && !wrong; i++) {
        list_hook_t* hook;

        for (hook = blocks[i]->inst_list.next; hook != &blocks[i]->inst_list && !wrong;
             hook = hook->next) {
            ir_inst_t* const inst = ir_inst_of(hook);

            if (inst->op == DXIL_IR_OP_LoadBufferU32 && is_ring_access(inst)) {
                wrong = lower_input(inst);
            } else if (inst->op == DXIL_IR_OP_StoreBufferU32 && is_ring_access(inst)) {
                wrong = lower_output(inst, info);
            }
        }
    }
    return wrong;
}
