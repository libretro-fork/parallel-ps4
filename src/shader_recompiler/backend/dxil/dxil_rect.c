/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "shader_recompiler/backend/dxil/dxil_rect.h"

#include <stdlib.h>
#include <string.h>

#include "shader_recompiler/backend/dxil/dxil_emit.h"
#include "shader_recompiler/backend/dxil/dxil_shader.h"

#define RECT_INSTS 4096u
#define RECT_ARGS 16384u
#define RECT_ELEMENTS 35u
#define RECT_ONE 0x3f800000u
#define RECT_MINUS_ONE 0xbf800000u

typedef struct rect_builder {
    dxil_ir_program_t program;
    dxil_ir_node_t nodes[2];
    dxil_ir_block_t block;
    dxil_emit_result_t result;
    dxil_ir_inst_t insts[RECT_INSTS];
    dxil_ir_value_t args[RECT_ARGS];
    const dxil_rect_t* rect;
    /* What each of the four vertices given has for each component, by the position (0), the
     * parameters (1 to 32) and the distances, the clip distances first (33 and 34) */
    dxil_ir_value_t corners[4][RECT_ELEMENTS][4];
} rect_builder_t;

static dxil_ir_value_t rect_value(uint32_t type, uint32_t bits) {
    dxil_ir_value_t value;
    value.type = type;
    value.reserved = 0;
    value.payload = bits;
    return value;
}

/* An instruction of up to three operands; the value that is its result. One past the room
 * there is leaves the count past it, and the program is not made. */
static dxil_ir_value_t rect_inst(rect_builder_t* b, unsigned opcode, uint32_t type, unsigned count,
                                 dxil_ir_value_t x, dxil_ir_value_t y, dxil_ir_value_t z) {
    const uint32_t index = b->program.inst_count++;
    if (index < RECT_INSTS && b->program.arg_count + 3u <= RECT_ARGS) {
        dxil_ir_inst_t* const inst = &b->insts[index];
        inst->opcode = (uint16_t)opcode;
        inst->arg_count = (uint16_t)count;
        inst->type = type;
        inst->first_arg = b->program.arg_count;
        inst->flags = 0;
        b->args[b->program.arg_count] = x;
        b->args[b->program.arg_count + 1u] = y;
        b->args[b->program.arg_count + 2u] = z;
        b->program.arg_count += count;
    } else {
        b->program.inst_count = RECT_INSTS + 1u;
        return rect_value(DXIL_IR_TYPE_OPAQUE, 0);
    }
    return rect_value(DXIL_IR_TYPE_OPAQUE, index);
}

static dxil_ir_value_t rect_two(rect_builder_t* b, unsigned opcode, uint32_t type,
                                dxil_ir_value_t x, dxil_ir_value_t y) {
    return rect_inst(b, opcode, type, 2, x, y, rect_value(DXIL_IR_TYPE_VOID, 0));
}

static dxil_ir_value_t rect_select(rect_builder_t* b, dxil_ir_value_t condition, dxil_ir_value_t x,
                                   dxil_ir_value_t y) {
    return rect_inst(b, DXIL_IR_OP_SelectF32, DXIL_IR_TYPE_F32, 3, condition, x, y);
}

/* Whether the vertex shader gives component @component of an element, and as which number of
 * which attribute */
static int rect_given(const dxil_rect_t* rect, unsigned element, unsigned component,
                      uint32_t* attribute, uint32_t* number) {
    *number = component;
    if (element == 0) {
        *attribute = DXIL_IR_ATTRIBUTE_POSITION0;
        return 1;
    }
    if (element < 33) {
        *attribute = DXIL_IR_ATTRIBUTE_PARAM0 + element - 1u;
        return rect->written >> (element - 1u) & 1u;
    }
    *number += (element - 33u) * 4u;
    *attribute = DXIL_IR_ATTRIBUTE_CLIP_DISTANCE;
    if (*number >= rect->clip_count) {
        *number -= rect->clip_count;
        *attribute = DXIL_IR_ATTRIBUTE_CULL_DISTANCE;
        return *number < rect->cull_count;
    }
    return 1;
}

/* Whether an element is given on at all */
static int rect_wanted(const dxil_rect_t* rect, unsigned element) {
    return element == 0 || element >= 33 || (rect->read >> (element - 1u) & 1u);
}

/* The strip's vertices from the triangle's: the corner first, then the two after it as they go
 * round, then the one across from the corner */
static void rect_corners(rect_builder_t* b) {
    dxil_ir_value_t given[3];
    dxil_ir_value_t same_x[3];
    dxil_ir_value_t same_y[3];
    dxil_ir_value_t corner[3];
    dxil_ir_value_t weight[3];
    unsigned element;
    unsigned component;
    unsigned i;
    for (i = 0; i < 3; i++) {
        /* This one's and the next one's */
        same_x[i] = rect_two(b, DXIL_IR_OP_FPOrdEqual32, DXIL_IR_TYPE_U1, b->corners[i][0][0],
                             b->corners[(i + 1u) % 3u][0][0]);
        same_y[i] = rect_two(b, DXIL_IR_OP_FPOrdEqual32, DXIL_IR_TYPE_U1, b->corners[i][0][1],
                             b->corners[(i + 1u) % 3u][0][1]);
    }
    for (i = 0; i < 3; i++) {
        /* The corner has its x from one of the others and its y from the other */
        const unsigned before = (i + 2u) % 3u;
        corner[i] = rect_two(
            b, DXIL_IR_OP_LogicalOr, DXIL_IR_TYPE_U1,
            rect_two(b, DXIL_IR_OP_LogicalAnd, DXIL_IR_TYPE_U1, same_x[i], same_y[before]),
            rect_two(b, DXIL_IR_OP_LogicalAnd, DXIL_IR_TYPE_U1, same_y[i], same_x[before]));
        weight[i] = rect_select(b, corner[i], rect_value(DXIL_IR_TYPE_F32, RECT_MINUS_ONE),
                                rect_value(DXIL_IR_TYPE_F32, RECT_ONE));
    }
    for (element = 0; element < RECT_ELEMENTS; element++) {
        for (component = 0; component < 4; component++) {
            uint32_t attribute;
            uint32_t number;
            dxil_ir_value_t across = rect_value(DXIL_IR_TYPE_VOID, 0);
            if (!rect_wanted(b->rect, element) ||
                !rect_given(b->rect, element, component, &attribute, &number)) {
                continue;
            }
            for (i = 0; i < 3; i++) {
                dxil_ir_value_t part;
                given[i] = b->corners[i][element][component];
                part = rect_two(b, DXIL_IR_OP_FPMul32, DXIL_IR_TYPE_F32, given[i], weight[i]);
                across =
                    i == 0 ? part : rect_two(b, DXIL_IR_OP_FPAdd32, DXIL_IR_TYPE_F32, across, part);
            }
            for (i = 0; i < 3; i++) {
                b->corners[i][element][component] =
                    rect_select(b, corner[1], given[(i + 1u) % 3u],
                                rect_select(b, corner[2], given[(i + 2u) % 3u], given[i]));
            }
            b->corners[3][element][component] = across;
        }
    }
}

/* An attribute of one of the vertices given, and one of the vertex being given */
static dxil_ir_value_t rect_read(rect_builder_t* b, uint32_t attribute, uint32_t number,
                                 unsigned vertex) {
    return rect_inst(b, DXIL_IR_OP_GetAttribute, DXIL_IR_TYPE_F32, 3,
                     rect_value(DXIL_IR_TYPE_ATTRIBUTE, attribute),
                     rect_value(DXIL_IR_TYPE_U32, number), rect_value(DXIL_IR_TYPE_U32, vertex));
}

static void rect_write(rect_builder_t* b, uint32_t attribute, uint32_t number,
                       dxil_ir_value_t value) {
    rect_inst(b, DXIL_IR_OP_SetAttribute, DXIL_IR_TYPE_VOID, 3,
              rect_value(DXIL_IR_TYPE_ATTRIBUTE, attribute), value,
              rect_value(DXIL_IR_TYPE_U32, number));
}

static void rect_build(rect_builder_t* b) {
    static const uint8_t inputs[5] = {0, DXIL_IR_GEOMETRY_INPUT_POINT, DXIL_IR_GEOMETRY_INPUT_LINE,
                                      DXIL_IR_GEOMETRY_INPUT_TRIANGLE,
                                      DXIL_IR_GEOMETRY_INPUT_TRIANGLE};
    static const uint8_t outputs[5] = {
        0, DXIL_IR_GEOMETRY_OUTPUT_POINT_LIST, DXIL_IR_GEOMETRY_OUTPUT_LINE_STRIP,
        DXIL_IR_GEOMETRY_OUTPUT_TRIANGLE_STRIP, DXIL_IR_GEOMETRY_OUTPUT_TRIANGLE_STRIP};
    const dxil_ir_value_t none = rect_value(DXIL_IR_TYPE_VOID, 0);
    const dxil_rect_t* const rect = b->rect;
    const unsigned count = (unsigned)rect->kind;
    const unsigned given = count < 3 ? count : 3;
    dxil_ir_value_t indices[2];
    uint32_t attribute;
    uint32_t number;
    unsigned vertex;
    unsigned element;
    unsigned component;
    b->program.stage = DXIL_SHADER_GEOMETRY;
    b->program.nodes = b->nodes;
    b->program.node_count = 2;
    b->program.blocks = &b->block;
    b->program.block_count = 1;
    b->program.insts = b->insts;
    b->program.args = b->args;
    b->program.user_data_buffer = DXIL_IR_NO_BUFFER;
    b->program.geometry_input = inputs[count];
    b->program.geometry_output = outputs[count];
    b->program.geometry_max_vertices = count;
    b->program.geometry_instances = 1;
    b->nodes[0].type = DXIL_IR_NODE_BLOCK;
    b->nodes[1].type = DXIL_IR_NODE_RETURN;
    for (element = 0; element < RECT_ELEMENTS; element++) {
        for (component = 0; component < 4; component++) {
            if (!rect_wanted(rect, element) ||
                !rect_given(rect, element, component, &attribute, &number)) {
                continue;
            }
            for (vertex = 0; vertex < given; vertex++) {
                b->corners[vertex][element][component] = rect_read(b, attribute, number, vertex);
            }
        }
    }
    /* The primitive's, whichever vertex says it */
    if (rect->has_layer) {
        indices[0] = rect_read(b, DXIL_IR_ATTRIBUTE_RENDER_TARGET_INDEX, 0, 0);
    }
    if (rect->has_viewport) {
        indices[1] = rect_read(b, DXIL_IR_ATTRIBUTE_VIEWPORT_INDEX, 0, 0);
    }
    if (rect->kind == DXIL_RECT_RECTANGLE) {
        rect_corners(b);
    }
    for (vertex = 0; vertex < count; vertex++) {
        for (element = 0; element < RECT_ELEMENTS; element++) {
            for (component = 0; component < 4; component++) {
                const int is_given = rect_given(rect, element, component, &attribute, &number);
                if (rect_wanted(rect, element) && (is_given || element < 33)) {
                    rect_write(b, attribute, number,
                               is_given ? b->corners[vertex][element][component]
                                        : rect_value(DXIL_IR_TYPE_F32, 0));
                }
            }
        }
        if (rect->has_layer) {
            rect_write(b, DXIL_IR_ATTRIBUTE_RENDER_TARGET_INDEX, 0, indices[0]);
        }
        if (rect->has_viewport) {
            rect_write(b, DXIL_IR_ATTRIBUTE_VIEWPORT_INDEX, 0, indices[1]);
        }
        rect_inst(b, DXIL_IR_OP_EmitVertex, DXIL_IR_TYPE_VOID, 0, none, none, none);
    }
    rect_inst(b, DXIL_IR_OP_EmitPrimitive, DXIL_IR_TYPE_VOID, 0, none, none, none);
    b->block.inst_count = b->program.inst_count;
}

size_t dxil_rect_geometry(void* out, size_t room, const dxil_rect_t* rect) {
    rect_builder_t* const b =
        rect->clip_count + rect->cull_count <= 8 ? (rect_builder_t*)calloc(1, sizeof(*b)) : NULL;
    void* storage = NULL;
    void* scratch = NULL;
    size_t size = 0;
    if (!b) {
        return 0;
    }
    b->rect = rect;
    rect_build(b);
    if (b->program.inst_count <= RECT_INSTS) {
        dxil_limits_t limits;
        size_t storage_size;
        const size_t scratch_size = dxil_emit_scratch_size(&b->program);
        dxil_emit_limits(&b->program, &limits);
        storage_size = dxil_module_storage(&limits);
        storage = malloc(storage_size);
        scratch = malloc(scratch_size);
        if (storage && scratch) {
            dxil_module_t* const module = dxil_module_init(storage, storage_size, &limits);
            if (module && dxil_emit(&b->program, module, scratch, scratch_size, &b->result)) {
                size = dxil_shader_write(out, room, &b->result.shader, module);
            }
        }
    }
    free(scratch);
    free(storage);
    free(b);
    return size;
}
