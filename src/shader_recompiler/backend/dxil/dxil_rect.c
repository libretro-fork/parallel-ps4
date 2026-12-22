/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "shader_recompiler/backend/dxil/dxil_rect.h"

#include <stdlib.h>
#include <string.h>

#include "shader_recompiler/backend/dxil/dxil_emit.h"
#include "shader_recompiler/backend/dxil/dxil_shader.h"

#define RECT_INSTS 4096u
#define RECT_ARGS 16384u
#define RECT_ONE 0x3f800000u
#define RECT_MINUS_ONE 0xbf800000u

typedef struct rect_builder {
    dxil_ir_program_t program;
    dxil_ir_node_t nodes[2];
    dxil_ir_block_t block;
    dxil_emit_result_t result;
    dxil_ir_inst_t insts[RECT_INSTS];
    dxil_ir_value_t args[RECT_ARGS];
    /* What each of the four vertices given has for each component, by the position (0) and
     * the parameters (1 to 32) */
    dxil_ir_value_t corners[4][33][4];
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

static uint32_t rect_attribute(unsigned element) {
    return element == 0 ? DXIL_IR_ATTRIBUTE_POSITION0 : DXIL_IR_ATTRIBUTE_PARAM0 + element - 1u;
}

/* The strip's vertices from the triangle's: the corner first, then the two after it as they go
 * round, then the one across from the corner */
static void rect_corners(rect_builder_t* b, uint32_t elements) {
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
    for (element = 0; element < 33; element++) {
        if (element != 0 && !(elements & (1u << (element - 1u)))) {
            continue;
        }
        for (component = 0; component < 4; component++) {
            dxil_ir_value_t across = rect_value(DXIL_IR_TYPE_VOID, 0);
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

static void rect_build(rect_builder_t* b, int rectangle, uint32_t written, uint32_t read) {
    const dxil_ir_value_t none = rect_value(DXIL_IR_TYPE_VOID, 0);
    const unsigned count = rectangle ? 4u : 3u;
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
    b->program.geometry_input = DXIL_IR_GEOMETRY_INPUT_TRIANGLE;
    b->program.geometry_output = DXIL_IR_GEOMETRY_OUTPUT_TRIANGLE_STRIP;
    b->program.geometry_max_vertices = count;
    b->program.geometry_instances = 1;
    b->nodes[0].type = DXIL_IR_NODE_BLOCK;
    b->nodes[1].type = DXIL_IR_NODE_RETURN;
    for (element = 0; element < 33; element++) {
        if (element != 0 && !(written & read & (1u << (element - 1u)))) {
            continue;
        }
        for (vertex = 0; vertex < 3; vertex++) {
            for (component = 0; component < 4; component++) {
                b->corners[vertex][element][component] = rect_inst(
                    b, DXIL_IR_OP_GetAttribute, DXIL_IR_TYPE_F32, 3,
                    rect_value(DXIL_IR_TYPE_ATTRIBUTE, rect_attribute(element)),
                    rect_value(DXIL_IR_TYPE_U32, component), rect_value(DXIL_IR_TYPE_U32, vertex));
            }
        }
    }
    if (rectangle) {
        rect_corners(b, written & read);
    }
    for (vertex = 0; vertex < count; vertex++) {
        for (element = 0; element < 33; element++) {
            const uint32_t bit = element ? 1u << (element - 1u) : 0u;
            if (element != 0 && !(read & bit)) {
                continue;
            }
            for (component = 0; component < 4; component++) {
                rect_inst(b, DXIL_IR_OP_SetAttribute, DXIL_IR_TYPE_VOID, 3,
                          rect_value(DXIL_IR_TYPE_ATTRIBUTE, rect_attribute(element)),
                          element == 0 || (written & bit) ? b->corners[vertex][element][component]
                                                          : rect_value(DXIL_IR_TYPE_F32, 0),
                          rect_value(DXIL_IR_TYPE_U32, component));
            }
        }
        rect_inst(b, DXIL_IR_OP_EmitVertex, DXIL_IR_TYPE_VOID, 0, none, none, none);
    }
    rect_inst(b, DXIL_IR_OP_EmitPrimitive, DXIL_IR_TYPE_VOID, 0, none, none, none);
    b->block.inst_count = b->program.inst_count;
}

size_t dxil_rect_geometry(void* out, size_t room, int rectangle, uint32_t written, uint32_t read) {
    rect_builder_t* const b = (rect_builder_t*)calloc(1, sizeof(*b));
    void* storage = NULL;
    void* scratch = NULL;
    size_t size = 0;
    if (!b) {
        return 0;
    }
    rect_build(b, rectangle, written, read);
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
