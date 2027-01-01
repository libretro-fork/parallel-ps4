/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The game's draws as the Direct3D 12 renderer makes them (d3d12_draws.c), whole: each is
 * described as the renderer describes one, from memory of this program's own standing for
 * the game's, and the target it drew into is read back and every pixel compared.
 *
 * What is drawn: two instances; indices of both sizes that reach vertices far into a
 * buffer, with an offset; a strip cut in two; quads; a shader that reads its vertex's
 * number, which has the offset in it; one draw behind another; thousands of draws with
 * large constants, more than the upload buffer holds; the picture shown in another format;
 * points that a geometry shader makes rectangles of, a patch through a hull and a domain shader.
 * Textures of the game's memory: in rows and in tiles, blocks, levels, layers, more than
 * the upload buffer holds; read again when the game has written them and not otherwise.
 * Dispatches: buffers written, more than once, read again by dispatches, copies, vertices,
 * indices and as a dispatch's size; images written, whole and a level of one at a time, and
 * what the game writes beside what the GPU wrote.
 * And what is left out: a draw whose pipeline is being made, and one whose viewport is the
 * other way up.
 *
 * It needs a Direct3D 12 that takes DXIL: Windows', or vkd3d-proton (the wine rig). The
 * distribution's vkd3d takes none, and there the test says so and passes. */

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "shader_recompiler/backend/dxil/dxil_emit.h"
#include "shader_recompiler/backend/dxil/dxil_shader.h"
#include "video_core/amdgpu/detile.h"
#include "video_core/renderer_d3d12/d3d12_draws.h"
#include "video_core/renderer_d3d12/liverpool_to_d3d12.h"

static int failures;

static void check(int ok, const char* what) {
    if (!ok) {
        printf("d3d12_draws_test: FAILED: %s\n", what);
        failures++;
    }
}

static dxil_ir_value_t program_args[400];
static dxil_ir_inst_t program_insts[160];
static dxil_ir_block_t program_blocks[1];
static dxil_ir_node_t program_nodes[2];
static dxil_ir_program_t program;

static dxil_ir_value_t value_of(uint32_t type, uint64_t payload) {
    dxil_ir_value_t value;
    value.type = type;
    value.reserved = 0;
    value.payload = payload;
    return value;
}

static uint32_t add(unsigned opcode, uint32_t type, unsigned count, ...) {
    dxil_ir_inst_t* const inst = &program_insts[program.inst_count];
    va_list list;
    unsigned i;
    inst->opcode = (uint16_t)opcode;
    inst->arg_count = (uint16_t)count;
    inst->type = type;
    inst->first_arg = program.arg_count;
    inst->flags = 0;
    va_start(list, count);
    for (i = 0; i < count; i++) {
        program_args[program.arg_count++] = va_arg(list, dxil_ir_value_t);
    }
    va_end(list);
    program_blocks[0].inst_count++;
    return program.inst_count++;
}

#define INST(index) value_of(DXIL_IR_TYPE_OPAQUE, index)
#define U32(v) value_of(DXIL_IR_TYPE_U32, v)
#define F32(bits) value_of(DXIL_IR_TYPE_F32, bits)
#define ATTRIBUTE(a) value_of(DXIL_IR_TYPE_ATTRIBUTE, a)

static void program_begin(unsigned stage) {
    memset(&program, 0, sizeof(program));
    program.stage = stage;
    program.nodes = program_nodes;
    program.blocks = program_blocks;
    program.insts = program_insts;
    program.args = program_args;
    program_blocks[0].first_inst = 0;
    program_blocks[0].inst_count = 0;
    program.block_count = 1;
    program_nodes[0].type = DXIL_IR_NODE_BLOCK;
    program_nodes[1].type = DXIL_IR_NODE_RETURN;
    program.node_count = 2;
}

static dxil_ir_value_t get(unsigned attribute, unsigned component) {
    return INST(add(DXIL_IR_OP_GetAttribute, DXIL_IR_TYPE_F32, 3, ATTRIBUTE(attribute),
                    U32(component), U32(0)));
}

static void set(unsigned attribute, dxil_ir_value_t value, unsigned component) {
    add(DXIL_IR_OP_SetAttribute, DXIL_IR_TYPE_VOID, 3, ATTRIBUTE(attribute), value, U32(component));
}

/* The position: attribute 0's two floats, x moved by attribute 2's first, the depth the
 * second word of the shader's buffer 0. The colour, attribute 1's four floats, handed on;
 * with @numbered 1, its red is the vertex's number, with 2, where an indirect draw starts. With 3
 * its alpha is the layer it is drawn into.
 * @changes: what is done to the position (DXIL_IR_POSITION_*). */
static void build_vertex_program(int numbered, uint32_t changes) {
    dxil_ir_value_t x;
    dxil_ir_value_t y;
    dxil_ir_value_t z;
    unsigned i;
    program_begin(DXIL_SHADER_VERTEX);
    program.position_changes = changes;
    program.position_buffer = 1;
    x = INST(add(DXIL_IR_OP_FPAdd32, DXIL_IR_TYPE_F32, 2, get(DXIL_IR_ATTRIBUTE_PARAM0, 0),
                 get(DXIL_IR_ATTRIBUTE_PARAM0 + 2, 0)));
    y = get(DXIL_IR_ATTRIBUTE_PARAM0, 1);
    z = INST(add(DXIL_IR_OP_ReadConstBuffer, DXIL_IR_TYPE_U32, 2, U32(0), U32(1)));
    z = INST(add(DXIL_IR_OP_BitCastF32U32, DXIL_IR_TYPE_F32, 1, z));
    set(DXIL_IR_ATTRIBUTE_POSITION0, x, 0);
    set(DXIL_IR_ATTRIBUTE_POSITION0, y, 1);
    set(DXIL_IR_ATTRIBUTE_POSITION0, z, 2);
    set(DXIL_IR_ATTRIBUTE_POSITION0, F32(0x3f800000u), 3);
    for (i = 0; i < 4; i++) {
        dxil_ir_value_t part = get(DXIL_IR_ATTRIBUTE_PARAM0 + 1, i);
        if (numbered == 2 && i == 0) {
            /* Where an indirect draw starts: its first vertex and a thousand first instances */
            dxil_ir_value_t instance =
                INST(add(DXIL_IR_OP_ReadConstBuffer, DXIL_IR_TYPE_U32, 2, U32(2), U32(1)));
            instance = INST(add(DXIL_IR_OP_IMul32, DXIL_IR_TYPE_U32, 2, instance, U32(1000)));
            part = INST(add(DXIL_IR_OP_ReadConstBuffer, DXIL_IR_TYPE_U32, 2, U32(2), U32(0)));
            part = INST(add(DXIL_IR_OP_IAdd32, DXIL_IR_TYPE_U32, 2, part, instance));
            part = INST(add(DXIL_IR_OP_ConvertF32U32, DXIL_IR_TYPE_F32, 1, part));
        } else if (numbered == 3 && i == 3) {
            set(DXIL_IR_ATTRIBUTE_RENDER_TARGET_INDEX,
                INST(add(DXIL_IR_OP_ConvertU32F32, DXIL_IR_TYPE_U32, 1, part)), 0);
        } else if (numbered == 1 && i == 0) {
            part = INST(add(DXIL_IR_OP_GetAttributeU32, DXIL_IR_TYPE_U32, 2,
                            ATTRIBUTE(DXIL_IR_ATTRIBUTE_VERTEX_ID), U32(0)));
            part = INST(add(DXIL_IR_OP_ConvertF32U32, DXIL_IR_TYPE_F32, 1, part));
        }
        set(DXIL_IR_ATTRIBUTE_PARAM0, part, i);
    }
}

/* The colour handed on, its blue the last word of the shader's buffer 0; @reads_more: its
 * green with a parameter added that no vertex shader here writes */
static void build_pixel_program(uint32_t last_word, int reads_more) {
    unsigned i;
    program_begin(DXIL_SHADER_PIXEL);
    for (i = 0; i < 4; i++) {
        dxil_ir_value_t part = get(DXIL_IR_ATTRIBUTE_PARAM0, i);
        if (i == 2) {
            part =
                INST(add(DXIL_IR_OP_ReadConstBuffer, DXIL_IR_TYPE_U32, 2, U32(0), U32(last_word)));
            part = INST(add(DXIL_IR_OP_BitCastF32U32, DXIL_IR_TYPE_F32, 1, part));
        }
        if (reads_more && i == 1) {
            part = INST(add(DXIL_IR_OP_FPAdd32, DXIL_IR_TYPE_F32, 2, part,
                            get(DXIL_IR_ATTRIBUTE_PARAM0 + 5, 2)));
        }
        set(DXIL_IR_ATTRIBUTE_RENDER_TARGET0, part, i);
    }
}

/* A geometry shader: of a point, twice, a rectangle of four pixels by seven from the point on, in
 * pixels, the second six to the right. Its right half is clipped away. The colour handed on; its
 * green has a parameter in it that no vertex shader here writes. The width is the second word of
 * the shader's buffer 0. */
static void build_geometry_program(void) {
    dxil_ir_value_t x;
    dxil_ir_value_t y;
    dxil_ir_value_t width;
    dxil_ir_value_t moved;
    dxil_ir_value_t colour[4];
    unsigned i;
    unsigned vertex;
    program_begin(DXIL_SHADER_GEOMETRY);
    program.geometry_input = DXIL_IR_GEOMETRY_INPUT_POINT;
    program.geometry_output = DXIL_IR_GEOMETRY_OUTPUT_TRIANGLE_STRIP;
    program.geometry_max_vertices = 4;
    program.geometry_instances = 2;
    program.absent_parameters = 1u << 3;
    program.extra_parameters = 1u << 5;
    program.position_changes = DXIL_IR_POSITION_WINDOW | DXIL_IR_POSITION_TURN_Y;
    program.position_buffer = 1;
    moved = INST(add(DXIL_IR_OP_GetAttributeU32, DXIL_IR_TYPE_U32, 3,
                     ATTRIBUTE(DXIL_IR_ATTRIBUTE_INVOCATION_ID), U32(0), U32(0)));
    moved = INST(add(DXIL_IR_OP_ConvertF32U32, DXIL_IR_TYPE_F32, 1, moved));
    moved = INST(add(DXIL_IR_OP_FPMul32, DXIL_IR_TYPE_F32, 2, moved, F32(0x40c00000u)));
    x = INST(
        add(DXIL_IR_OP_FPAdd32, DXIL_IR_TYPE_F32, 2, get(DXIL_IR_ATTRIBUTE_POSITION0, 0), moved));
    y = get(DXIL_IR_ATTRIBUTE_POSITION0, 1);
    width = INST(add(DXIL_IR_OP_ReadConstBuffer, DXIL_IR_TYPE_U32, 2, U32(0), U32(1)));
    width = INST(add(DXIL_IR_OP_BitCastF32U32, DXIL_IR_TYPE_F32, 1, width));
    for (i = 0; i < 4; i++) {
        colour[i] = get(DXIL_IR_ATTRIBUTE_PARAM0, i);
    }
    colour[1] = INST(add(DXIL_IR_OP_FPAdd32, DXIL_IR_TYPE_F32, 2, colour[1],
                         get(DXIL_IR_ATTRIBUTE_PARAM0 + 3, 1)));
    for (vertex = 0; vertex < 4; vertex++) {
        const int right = vertex >> 1;
        set(DXIL_IR_ATTRIBUTE_POSITION0,
            right ? INST(add(DXIL_IR_OP_FPAdd32, DXIL_IR_TYPE_F32, 2, x, width)) : x, 0);
        set(DXIL_IR_ATTRIBUTE_POSITION0,
            (vertex & 1u) ? INST(add(DXIL_IR_OP_FPAdd32, DXIL_IR_TYPE_F32, 2, y, F32(0x40e00000u)))
                          : y,
            1);
        set(DXIL_IR_ATTRIBUTE_CLIP_DISTANCE, F32(right ? 0xbf800000u : 0x3f800000u), 6);
        for (i = 0; i < 4; i++) {
            set(DXIL_IR_ATTRIBUTE_PARAM0, colour[i], i);
        }
        add(DXIL_IR_OP_EmitVertex, DXIL_IR_TYPE_VOID, 0);
    }
    add(DXIL_IR_OP_EmitPrimitive, DXIL_IR_TYPE_VOID, 0);
}

/* A hull shader of four points, given in the first parameter's first two numbers and handed on
 * there. The third of the second parameter is the first word of its buffer 0, and what the edges
 * and the inside are divided into is that of the last point, read back. Every point's run writes
 * the red, so that the last one's is what counts: three quarters. */
static void build_hull_program(void) {
    dxil_ir_value_t point;
    dxil_ir_value_t value;
    dxil_ir_value_t level;
    unsigned i;
    program_begin(DXIL_SHADER_HULL);
    program.tess_domain = DXIL_IR_TESS_DOMAIN_QUAD;
    program.tess_partitioning = DXIL_IR_TESS_PARTITIONING_INTEGER;
    program.tess_output = DXIL_IR_TESS_OUTPUT_TRIANGLE_CW;
    program.tess_points_in = program.tess_points_out = 4;
    program.tess_parameters_in = 1;
    program.tess_parameters_out = 2;
    point = INST(add(DXIL_IR_OP_GetAttributeU32, DXIL_IR_TYPE_U32, 2,
                     ATTRIBUTE(DXIL_IR_ATTRIBUTE_PACKED_HULL_INVOCATION), U32(0)));
    point = INST(add(DXIL_IR_OP_ShiftRightLogical32, DXIL_IR_TYPE_U32, 2, point, U32(8)));
    for (i = 0; i < 2; i++) {
        value = INST(
            add(DXIL_IR_OP_GetTessGenericAttribute, DXIL_IR_TYPE_F32, 3, point, U32(0), U32(i)));
        add(DXIL_IR_OP_SetTcsGenericAttribute, DXIL_IR_TYPE_VOID, 3, value, U32(0), U32(i));
    }
    value = INST(add(DXIL_IR_OP_LoadBufferF32, DXIL_IR_TYPE_F32, 2, U32(0), U32(0)));
    add(DXIL_IR_OP_SetTcsGenericAttribute, DXIL_IR_TYPE_VOID, 3, value, U32(1), U32(2));
    level = INST(
        add(DXIL_IR_OP_ReadTcsGenericOuputAttribute, DXIL_IR_TYPE_F32, 3, U32(3), U32(1), U32(2)));
    for (i = 0; i < DXIL_IR_PATCH_COMPONENT_0; i++) {
        add(DXIL_IR_OP_SetPatch, DXIL_IR_TYPE_VOID, 2, value_of(DXIL_IR_TYPE_PATCH, i), level);
    }
    value = INST(add(DXIL_IR_OP_ConvertF32U32, DXIL_IR_TYPE_F32, 1, point));
    value = INST(add(DXIL_IR_OP_FPMul32, DXIL_IR_TYPE_F32, 2, value, F32(0x3e800000u)));
    add(DXIL_IR_OP_SetPatch, DXIL_IR_TYPE_VOID, 2,
        value_of(DXIL_IR_TYPE_PATCH, DXIL_IR_PATCH_COMPONENT_0 + 5u), value);
}

/* And its domain shader: from the patch's first point to its last in pixels, there and back
 * again across, so that nothing is covered unless the patch is divided in two that way. Which
 * parameter the points are is a word of its buffer 0. A four of the patch's that the hull shader
 * has not is added to the green, and the pixel shader reads a parameter that this has not. */
static void build_domain_program(void) {
    dxil_ir_value_t place[2];
    dxil_ir_value_t row;
    dxil_ir_value_t green;
    unsigned i;
    program_begin(DXIL_SHADER_DOMAIN);
    program.tess_domain = DXIL_IR_TESS_DOMAIN_QUAD;
    program.tess_points_in = 4;
    program.tess_parameters_in = 2;
    program.absent_patches = 1u << 2;
    program.extra_parameters = 1u << 5;
    program.position_changes = DXIL_IR_POSITION_WINDOW | DXIL_IR_POSITION_TURN_Y;
    program.position_buffer = 1;
    place[0] = get(DXIL_IR_ATTRIBUTE_TESS_POINT_U, 0);
    place[1] = get(DXIL_IR_ATTRIBUTE_TESS_POINT_U + 1u, 0);
    /* 4u(1 - u) */
    green = INST(add(DXIL_IR_OP_FPSub32, DXIL_IR_TYPE_F32, 2, F32(0x3f800000u), place[0]));
    green = INST(add(DXIL_IR_OP_FPMul32, DXIL_IR_TYPE_F32, 2, green, F32(0x40800000u)));
    place[0] = INST(add(DXIL_IR_OP_FPMul32, DXIL_IR_TYPE_F32, 2, place[0], green));
    row = INST(add(DXIL_IR_OP_LoadBufferU32, DXIL_IR_TYPE_U32, 2, U32(0), U32(1)));
    for (i = 0; i < 2; i++) {
        const dxil_ir_value_t from =
            INST(add(DXIL_IR_OP_GetTessGenericAttribute, DXIL_IR_TYPE_F32, 3, U32(0), row, U32(i)));
        const dxil_ir_value_t to =
            INST(add(DXIL_IR_OP_GetTessGenericAttribute, DXIL_IR_TYPE_F32, 3, U32(3), row, U32(i)));
        dxil_ir_value_t at = INST(add(DXIL_IR_OP_FPSub32, DXIL_IR_TYPE_F32, 2, to, from));
        at = INST(add(DXIL_IR_OP_FPMul32, DXIL_IR_TYPE_F32, 2, at, place[i]));
        at = INST(add(DXIL_IR_OP_FPAdd32, DXIL_IR_TYPE_F32, 2, at, from));
        set(DXIL_IR_ATTRIBUTE_POSITION0, at, i);
    }
    set(DXIL_IR_ATTRIBUTE_PARAM0,
        INST(add(DXIL_IR_OP_GetPatch, DXIL_IR_TYPE_F32, 1,
                 value_of(DXIL_IR_TYPE_PATCH, DXIL_IR_PATCH_COMPONENT_0 + 5u))),
        0);
    green = INST(add(DXIL_IR_OP_GetPatch, DXIL_IR_TYPE_F32, 1,
                     value_of(DXIL_IR_TYPE_PATCH, DXIL_IR_PATCH_COMPONENT_0 + 9u)));
    set(DXIL_IR_ATTRIBUTE_PARAM0,
        INST(add(DXIL_IR_OP_FPAdd32, DXIL_IR_TYPE_F32, 2, green, F32(0x3f000000u))), 1);
    set(DXIL_IR_ATTRIBUTE_PARAM0, F32(0x3f800000u), 3);
}

static dxil_ir_image_t sampled_image;

/* The texture at the place its first two colours say, as it is read */
static void build_sampling_program(void) {
    dxil_ir_value_t place;
    dxil_ir_value_t texel;
    unsigned i;
    program_begin(DXIL_SHADER_PIXEL);
    sampled_image.kind = DXIL_RESOURCE_KIND_TEXTURE_2D;
    sampled_image.component = DXIL_SIGNATURE_FLOAT32;
    program.images = &sampled_image;
    program.image_count = 1;
    place = get(DXIL_IR_ATTRIBUTE_PARAM0, 0);
    place = INST(add(DXIL_IR_OP_CompositeConstructF32x2, DXIL_IR_TYPE_F32X2, 2, place,
                     get(DXIL_IR_ATTRIBUTE_PARAM0, 1)));
    texel = INST(add(DXIL_IR_OP_ImageSampleImplicitLod, DXIL_IR_TYPE_F32X4, 4, U32(0), place,
                     value_of(DXIL_IR_TYPE_VOID, 0), value_of(DXIL_IR_TYPE_VOID, 0)));
    for (i = 0; i < 4; i++) {
        set(DXIL_IR_ATTRIBUTE_RENDER_TARGET0,
            INST(add(DXIL_IR_OP_CompositeExtractF32x4, DXIL_IR_TYPE_F32, 2, texel, U32(i))), i);
    }
}

/* The middle of the layer its first colour says, at the level its second does; @is_whole: of whole
 * numbers */
static void build_layered_program(int is_whole) {
    const dxil_ir_value_t half = F32(0x3f000000u);
    dxil_ir_value_t place;
    dxil_ir_value_t texel;
    unsigned i;
    program_begin(DXIL_SHADER_PIXEL);
    sampled_image.kind = DXIL_RESOURCE_KIND_TEXTURE_2D_ARRAY;
    sampled_image.component = is_whole ? DXIL_SIGNATURE_UINT32 : DXIL_SIGNATURE_FLOAT32;
    program.images = &sampled_image;
    program.image_count = 1;
    /* Of an odd row, just above the middle: one read from between rows is seen */
    place = INST(add(DXIL_IR_OP_CompositeConstructF32x3, DXIL_IR_TYPE_F32X3, 3, half,
                     F32(0x3ef0a3d7u), get(DXIL_IR_ATTRIBUTE_PARAM0, 0)));
    texel = INST(add(DXIL_IR_OP_ImageSampleExplicitLod, DXIL_IR_TYPE_F32X4, 4, U32(0), place,
                     get(DXIL_IR_ATTRIBUTE_PARAM0, 1), value_of(DXIL_IR_TYPE_VOID, 0)));
    for (i = 0; i < 4; i++) {
        dxil_ir_value_t part =
            INST(add(DXIL_IR_OP_CompositeExtractF32x4, DXIL_IR_TYPE_F32, 2, texel, U32(i)));
        if (is_whole) {
            part = INST(add(DXIL_IR_OP_BitCastU32F32, DXIL_IR_TYPE_U32, 1, part));
            part = INST(add(DXIL_IR_OP_ConvertF32U32, DXIL_IR_TYPE_F32, 1, part));
        }
        set(DXIL_IR_ATTRIBUTE_RENDER_TARGET0, part, i);
    }
}

/* The same of a volume of four slices: the layer's number is how deep it is looked at */
static void build_volume_program(void) {
    const dxil_ir_value_t half = F32(0x3f000000u);
    dxil_ir_value_t deep;
    dxil_ir_value_t place;
    dxil_ir_value_t texel;
    unsigned i;
    program_begin(DXIL_SHADER_PIXEL);
    sampled_image.kind = DXIL_RESOURCE_KIND_TEXTURE_3D;
    sampled_image.component = DXIL_SIGNATURE_FLOAT32;
    program.images = &sampled_image;
    program.image_count = 1;
    deep =
        INST(add(DXIL_IR_OP_FPAdd32, DXIL_IR_TYPE_F32, 2, get(DXIL_IR_ATTRIBUTE_PARAM0, 0), half));
    deep = INST(add(DXIL_IR_OP_FPMul32, DXIL_IR_TYPE_F32, 2, deep, F32(0x3e800000u)));
    place = INST(add(DXIL_IR_OP_CompositeConstructF32x3, DXIL_IR_TYPE_F32X3, 3, half,
                     F32(0x3ef0a3d7u), deep));
    texel = INST(add(DXIL_IR_OP_ImageSampleExplicitLod, DXIL_IR_TYPE_F32X4, 4, U32(0), place,
                     F32(0), value_of(DXIL_IR_TYPE_VOID, 0)));
    for (i = 0; i < 4; i++) {
        set(DXIL_IR_ATTRIBUTE_RENDER_TARGET0,
            INST(add(DXIL_IR_OP_CompositeExtractF32x4, DXIL_IR_TYPE_F32, 2, texel, U32(i))), i);
    }
}

static dxil_ir_value_t thread_id(unsigned way) {
    return INST(add(DXIL_IR_OP_GetAttributeU32, DXIL_IR_TYPE_U32, 2,
                    ATTRIBUTE(DXIL_IR_ATTRIBUTE_GLOBAL_INVOCATION_ID), U32(way)));
}

/* Each word of buffer 1 has the word of buffer 0 added to it: 64 a group */
static void build_adding_program(void) {
    dxil_ir_value_t at;
    dxil_ir_value_t sum;
    program_begin(DXIL_SHADER_COMPUTE);
    program.group_size[0] = 64;
    program.group_size[1] = program.group_size[2] = 1;
    at = thread_id(0);
    sum = INST(add(DXIL_IR_OP_IAdd32, DXIL_IR_TYPE_U32, 2,
                   INST(add(DXIL_IR_OP_LoadBufferU32, DXIL_IR_TYPE_U32, 2, U32(0), at)),
                   INST(add(DXIL_IR_OP_LoadBufferU32, DXIL_IR_TYPE_U32, 2, U32(1), at))));
    add(DXIL_IR_OP_StoreBufferU32, DXIL_IR_TYPE_VOID, 3, U32(1), at, sum);
}

static dxil_ir_image_t written_images[2];

/* A 4 by 4 image written: red is buffer 0's word of the column, green the fourth after it.
 * @halves: half of what image 1 is at its first level is added to both. */
static void build_writing_program(int halves) {
    dxil_ir_value_t x;
    dxil_ir_value_t at;
    dxil_ir_value_t red;
    dxil_ir_value_t green;
    program_begin(DXIL_SHADER_COMPUTE);
    program.group_size[0] = program.group_size[1] = 4;
    program.group_size[2] = 1;
    memset(written_images, 0, sizeof(written_images));
    written_images[0].kind = written_images[1].kind = DXIL_RESOURCE_KIND_TEXTURE_2D;
    written_images[0].component = written_images[1].component = DXIL_SIGNATURE_FLOAT32;
    written_images[0].written = 1;
    program.images = written_images;
    program.image_count = halves ? 2 : 1;
    x = thread_id(0);
    at = INST(add(DXIL_IR_OP_CompositeConstructU32x2, DXIL_IR_TYPE_U32X2, 2, x, thread_id(1)));
    red = INST(add(DXIL_IR_OP_LoadBufferF32, DXIL_IR_TYPE_F32, 2, U32(0), x));
    green = INST(add(DXIL_IR_OP_LoadBufferF32, DXIL_IR_TYPE_F32, 2, U32(0),
                     INST(add(DXIL_IR_OP_IAdd32, DXIL_IR_TYPE_U32, 2, x, U32(4)))));
    if (halves) {
        const dxil_ir_value_t texel = INST(add(DXIL_IR_OP_ImageRead, DXIL_IR_TYPE_F32X4, 4, U32(1),
                                               at, U32(0), value_of(DXIL_IR_TYPE_VOID, 0)));
        const dxil_ir_value_t half = INST(
            add(DXIL_IR_OP_FPMul32, DXIL_IR_TYPE_F32, 2,
                INST(add(DXIL_IR_OP_CompositeExtractF32x4, DXIL_IR_TYPE_F32, 2, texel, U32(0))),
                F32(0x3f000000u)));
        red = INST(add(DXIL_IR_OP_FPAdd32, DXIL_IR_TYPE_F32, 2, red, half));
        green = INST(add(DXIL_IR_OP_FPAdd32, DXIL_IR_TYPE_F32, 2, green, half));
    }
    add(DXIL_IR_OP_ImageWrite, DXIL_IR_TYPE_VOID, 5, U32(0), at, U32(0),
        value_of(DXIL_IR_TYPE_VOID, 0),
        INST(add(DXIL_IR_OP_CompositeConstructF32x4, DXIL_IR_TYPE_F32X4, 4, red, green, F32(0),
                 F32(0x3f800000u))));
}

/* A volume of 16 by 16 by 4 written all over, a sixteenth red: as a game clears one */
static void build_volume_writing_program(void) {
    dxil_ir_value_t at;
    program_begin(DXIL_SHADER_COMPUTE);
    program.group_size[0] = program.group_size[1] = 16;
    program.group_size[2] = 4;
    memset(written_images, 0, sizeof(written_images));
    written_images[0].kind = DXIL_RESOURCE_KIND_TEXTURE_3D;
    written_images[0].component = DXIL_SIGNATURE_FLOAT32;
    written_images[0].written = 1;
    program.images = written_images;
    program.image_count = 1;
    at = INST(add(DXIL_IR_OP_CompositeConstructU32x3, DXIL_IR_TYPE_U32X3, 3, thread_id(0),
                  thread_id(1), thread_id(2)));
    add(DXIL_IR_OP_ImageWrite, DXIL_IR_TYPE_VOID, 5, U32(0), at, U32(0),
        value_of(DXIL_IR_TYPE_VOID, 0),
        INST(add(DXIL_IR_OP_CompositeConstructF32x4, DXIL_IR_TYPE_F32X4, 4, F32(0x3d800000u),
                 F32(0), F32(0), F32(0x3f800000u))));
}

/* A pass that counts in the game's pixels, over a frame that may be drawn smaller: at each red and
 * green are its place, blue the width of an image, alpha one. With @reads, red and green are those
 * of the image read at that place. A pixel shader, or a compute shader that writes image 0. */
static void build_placed_program(int is_pixel, int reads) {
    const unsigned from = is_pixel ? 0u : reads ? 1u : 0u;
    dxil_ir_value_t place[2];
    dxil_ir_value_t parts[4];
    dxil_ir_value_t at;
    dxil_ir_value_t size;
    unsigned i;
    program_begin(is_pixel ? DXIL_SHADER_PIXEL : DXIL_SHADER_COMPUTE);
    program.group_size[0] = program.group_size[1] = 4;
    program.group_size[2] = 1;
    program.scale_buffer = 1; /* buffer 0 */
    memset(written_images, 0, sizeof(written_images));
    written_images[0].kind = written_images[1].kind = DXIL_RESOURCE_KIND_TEXTURE_2D;
    written_images[0].component = written_images[1].component = DXIL_SIGNATURE_FLOAT32;
    written_images[0].written = !is_pixel;
    program.images = written_images;
    program.image_count = from + 1u;
    for (i = 0; i < 2; i++) {
        place[i] = is_pixel ? INST(add(DXIL_IR_OP_ConvertU32F32, DXIL_IR_TYPE_U32, 1,
                                       get(DXIL_IR_ATTRIBUTE_FRAG_COORD, i)))
                            : thread_id(i);
    }
    at = INST(add(DXIL_IR_OP_CompositeConstructU32x2, DXIL_IR_TYPE_U32X2, 2, place[0], place[1]));
    if (reads) {
        const dxil_ir_value_t texel =
            INST(add(DXIL_IR_OP_ImageRead, DXIL_IR_TYPE_F32X4, 4, U32(from), at, U32(0),
                     value_of(DXIL_IR_TYPE_VOID, 0)));
        for (i = 0; i < 2; i++) {
            parts[i] =
                INST(add(DXIL_IR_OP_CompositeExtractF32x4, DXIL_IR_TYPE_F32, 2, texel, U32(i)));
        }
    } else {
        for (i = 0; i < 2; i++) {
            parts[i] = INST(add(DXIL_IR_OP_ConvertF32U32, DXIL_IR_TYPE_F32, 1, place[i]));
        }
    }
    size = INST(add(DXIL_IR_OP_ImageQueryDimensions, DXIL_IR_TYPE_U32X4, 3, U32(from), U32(0),
                    value_of(DXIL_IR_TYPE_U1, 0)));
    size = INST(add(DXIL_IR_OP_CompositeExtractU32x4, DXIL_IR_TYPE_U32, 2, size, U32(0)));
    parts[2] = INST(add(DXIL_IR_OP_ConvertF32U32, DXIL_IR_TYPE_F32, 1, size));
    parts[3] = F32(0x3f800000u);
    if (is_pixel) {
        for (i = 0; i < 4; i++) {
            set(DXIL_IR_ATTRIBUTE_RENDER_TARGET0, parts[i], i);
        }
        return;
    }
    add(DXIL_IR_OP_ImageWrite, DXIL_IR_TYPE_VOID, 5, U32(0), at, U32(0),
        value_of(DXIL_IR_TYPE_VOID, 0),
        INST(add(DXIL_IR_OP_CompositeConstructF32x4, DXIL_IR_TYPE_F32X4, 4, parts[0], parts[1],
                 parts[2], parts[3])));
}

/* The program translated, and kept as the renderer keeps a shader; NULL if it is refused */
static d3d12_shader_t* translate(void) {
    static const dxil_limits_t limits = {48, 128, 32, 256, 256, 512, 8, 512, 2048, 16, 2048};
    static unsigned char container[16384];
    static dxil_emit_result_t result;
    const size_t storage_size = dxil_module_storage(&limits);
    void* const storage = malloc(storage_size);
    const size_t scratch_size = dxil_emit_scratch_size(&program);
    void* const scratch = malloc(scratch_size ? scratch_size : 1);
    d3d12_shader_t* shader = NULL;
    dxil_module_t* module;
    if (storage && scratch) {
        module = dxil_module_init(storage, storage_size, &limits);
        if (module && dxil_emit(&program, module, scratch, scratch_size, &result)) {
            const size_t size =
                dxil_shader_write(container, sizeof(container), &result.shader, module);
            shader = size ? d3d12_shader_create(container, size, &result) : NULL;
        }
    }
    free(scratch);
    free(storage);
    return shader;
}

#define TARGET_SIZE 16u
#define COLOUR_ADDRESS ((uint64_t)0x1000000)
#define DEPTH_ADDRESS ((uint64_t)0x2000000)
#define READBACK_BYTES (64u * 1024u)
/* The pixel shader's buffer: large enough that a few thousand draws are more than the
 * upload buffer holds */
#define PIXEL_WORDS 16384u

static ID3D12Resource* readback_create(d3d12_device_t* device, uint64_t size) {
    D3D12_HEAP_PROPERTIES heap;
    D3D12_RESOURCE_DESC desc;
    ID3D12Resource* buffer = NULL;
    memset(&heap, 0, sizeof(heap));
    heap.Type = D3D12_HEAP_TYPE_READBACK;
    memset(&desc, 0, sizeof(desc));
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = size;
    desc.Height = 1;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    if (FAILED(ID3D12Device_CreateCommittedResource(device->device, &heap, D3D12_HEAP_FLAG_NONE,
                                                    &desc, D3D12_RESOURCE_STATE_COPY_DEST, NULL,
                                                    &IID_ID3D12Resource, (void**)&buffer))) {
        return NULL;
    }
    return buffer;
}

/* The game's memory: rectangles' corners far into a vertex buffer, a position and a colour
 * each */
#define VERTEX_COUNT 70100u
typedef struct test_vertex {
    float position[2];
    float colour[4];
} test_vertex_t;
static test_vertex_t vertex_memory[VERTEX_COUNT];
static const float instance_memory[2][2] = {{0.0f, 0.0f}, {1.0f, 0.0f}};
static float vertex_constants[4];
static float pixel_constants[PIXEL_WORDS];

/* A column's rectangle, a quarter of the picture's width, of @red: its corners in a strip's
 * order at @first */
static void put_quarter(uint32_t first, unsigned quarter, float red) {
    unsigned i;
    for (i = 0; i < 4; i++) {
        test_vertex_t* const vertex = &vertex_memory[first + i];
        vertex->position[0] = -1.0f + 0.5f * (float)(quarter + (i >> 1));
        vertex->position[1] = (i & 1) ? 1.0f : -1.0f;
        vertex->colour[0] = red;
        vertex->colour[1] = 0.5f;
        vertex->colour[2] = 0.0f;
        vertex->colour[3] = 1.0f;
    }
}

static d3d12_draws_t draws;
static d3d12_draw_buffer_t vertex_buffers[3];
/* Pixels to the clip space of a window as large as the target */
static const float window_constants[4] = {2.0f / TARGET_SIZE, -1.0f, 2.0f / TARGET_SIZE, -1.0f};
static d3d12_draw_buffer_t pixel_buffers[1];
static d3d12_vertex_attribute_t attributes[3];

/* A draw of the test's: a colour target, no depth, a viewport the console's usual way */
static void describe(d3d12_draw_t* draw, const d3d12_shader_t* vertex, const d3d12_shader_t* pixel,
                     uint64_t colour_address) {
    memset(draw, 0, sizeof(*draw));
    vertex_buffers[0].data = vertex_constants;
    vertex_buffers[0].bytes = sizeof(vertex_constants);
    pixel_buffers[0].data = pixel_constants;
    pixel_buffers[0].bytes = sizeof(pixel_constants);
    d3d12_pipeline_key_init(&draw->key);
    draw->key.stage_hashes[D3D12_PIPELINE_STAGE_VERTEX] = (uint64_t)(size_t)vertex;
    draw->key.stage_hashes[D3D12_PIPELINE_STAGE_PIXEL] = (uint64_t)(size_t)pixel;
    draw->key.target_count = 1;
    draw->key.target_formats[0] = DXGI_FORMAT_R32G32B32A32_FLOAT;
    draw->key.target_number_formats[0] = LIVERPOOL_NUMBER_FLOAT;
    draw->key.target_write_masks[0] = 0xf;
    draw->key.logic_op = LIVERPOOL_LOGIC_COPY;
    draw->key.sample_count = 1;
    draw->key.primitive_type = LIVERPOOL_PRIMITIVE_TRIANGLE_STRIP;
    draw->key.depth_clip_enable = 1;
    draw->stages[D3D12_PIPELINE_STAGE_VERTEX].shader = vertex;
    draw->stages[D3D12_PIPELINE_STAGE_VERTEX].buffers = vertex_buffers;
    vertex_buffers[1].data = window_constants;
    vertex_buffers[1].bytes = sizeof(window_constants);
    vertex_buffers[1].is_host = 1;
    draw->stages[D3D12_PIPELINE_STAGE_VERTEX].buffer_count = 2;
    draw->stages[D3D12_PIPELINE_STAGE_PIXEL].shader = pixel;
    draw->stages[D3D12_PIPELINE_STAGE_PIXEL].buffers = pixel_buffers;
    draw->stages[D3D12_PIPELINE_STAGE_PIXEL].buffer_count = 1;
    draw->attributes = attributes;
    draw->attribute_count = 3;
    draw->step_rate_0 = 1;
    draw->step_rate_1 = 1;
    draw->targets[0].address = colour_address;
    draw->targets[0].width = TARGET_SIZE;
    draw->targets[0].height = TARGET_SIZE;
    draw->viewports[0].y = (float)TARGET_SIZE;
    draw->viewports[0].width = (float)TARGET_SIZE;
    draw->viewports[0].height = -(float)TARGET_SIZE;
    draw->viewports[0].max_depth = 1.0f;
    draw->viewports[0].scissor_width = TARGET_SIZE;
    draw->viewports[0].scissor_height = TARGET_SIZE;
    draw->viewport_count = 1;
    draw->vertex_count = 4;
    draw->instance_count = 1;
}

/* The draw made, once its pipeline is there */
static void draw_it(d3d12_draw_t* draw, const char* what) {
    int result = d3d12_draws_draw(&draws, draw);
    unsigned again;
    /* Its own, and one the renderer needs to bring there what it is drawn over */
    for (again = 0; again < 2u && result == D3D12_DRAW_PIPELINE_WAITED; again++) {
        d3d12_pipeline_maker_finish(&draws.maker);
        result = d3d12_draws_draw(&draws, draw);
    }
    if (result != D3D12_DRAWN) {
        printf("d3d12_draws_test: FAILED: %s: result %d\n", what, result);
        failures++;
    }
}

/* @image read back into @readback and mapped; the first row's bytes, NULL if it was not */
static const uint8_t* look(d3d12_image_t* image, ID3D12Resource* readback, uint32_t* row_pitch) {
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT placed;
    D3D12_RANGE range;
    ID3D12GraphicsCommandList* const list = d3d12_draws_list(&draws);
    void* mapped = NULL;
    if (!list || !d3d12_image_copy_out(image, &draws.device, list, 0, 0, readback, 0, &placed)) {
        return NULL;
    }
    d3d12_device_wait(&draws.device, d3d12_draws_submit(&draws));
    range.Begin = 0;
    range.End = READBACK_BYTES;
    if (FAILED(ID3D12Resource_Map(readback, 0, &range, &mapped)) || !mapped) {
        return NULL;
    }
    *row_pitch = placed.Footprint.RowPitch;
    return (const uint8_t*)mapped + (size_t)placed.Offset;
}

/* The target at @address compared: each quarter's columns are of the red given, with the
 * constants' blue, or untouched where it is below nought. The first row by @first_reds. */
static void expect_rows(uint64_t address, ID3D12Resource* readback, const float* first_reds,
                        const float* reds, float blue, const char* what) {
    d3d12_drawn_target_t* const target = d3d12_draws_target_at(&draws, address);
    const uint8_t* pixels;
    uint32_t row_pitch = 0;
    uint32_t wrong = 0;
    uint32_t x;
    uint32_t y;
    pixels = target ? look(&target->image, readback, &row_pitch) : NULL;
    if (!pixels) {
        printf("d3d12_draws_test: FAILED: %s: no target to read\n", what);
        failures++;
        return;
    }
    for (y = 0; y < TARGET_SIZE; y++) {
        for (x = 0; x < TARGET_SIZE; x++) {
            const float red = (y ? reds : first_reds)[x / (TARGET_SIZE / 4)];
            const int drawn = red >= 0.0f;
            float pixel[4];
            memcpy(pixel, pixels + (size_t)y * row_pitch + (size_t)x * 16u, sizeof(pixel));
            if (pixel[0] != (drawn ? red : 0.0f) || pixel[1] != (drawn ? 0.5f : 0.0f) ||
                pixel[2] != (drawn ? blue : 0.0f) || pixel[3] != (drawn ? 1.0f : 0.0f)) {
                if (!wrong) {
                    printf("d3d12_draws_test: %s: pixel %u,%u is %g %g %g %g\n", what, x, y,
                           pixel[0], pixel[1], pixel[2], pixel[3]);
                }
                wrong++;
            }
        }
    }
    check(wrong == 0, what);
    ID3D12Resource_Unmap(readback, 0, NULL);
}

static void expect(uint64_t address, ID3D12Resource* readback, const float* reds, float blue,
                   const char* what) {
    expect_rows(address, readback, reds, reds, blue, what);
}

static void make_attributes(void) {
    memset(attributes, 0, sizeof(attributes));
    attributes[0].address = (uint64_t)(size_t)&vertex_memory[0].position[0];
    attributes[0].size = sizeof(vertex_memory);
    attributes[0].stride = sizeof(vertex_memory[0]);
    attributes[0].data_format = LIVERPOOL_FORMAT_32_32;
    attributes[0].number_format = LIVERPOOL_NUMBER_FLOAT;
    attributes[1].address = (uint64_t)(size_t)&vertex_memory[0].colour[0];
    attributes[1].size = sizeof(vertex_memory) - 2 * sizeof(float);
    attributes[1].stride = sizeof(vertex_memory[0]);
    attributes[1].data_format = LIVERPOOL_FORMAT_32_32_32_32;
    attributes[1].number_format = LIVERPOOL_NUMBER_FLOAT;
    attributes[2].address = (uint64_t)(size_t)&instance_memory[0][0];
    attributes[2].size = sizeof(instance_memory);
    attributes[2].stride = sizeof(instance_memory[0]);
    attributes[2].data_format = LIVERPOOL_FORMAT_32_32;
    attributes[2].number_format = LIVERPOOL_NUMBER_FLOAT;
    attributes[2].step = D3D12_VERTEX_STEP_INSTANCE;
}

static void draw_all(d3d12_shader_t* const* vertex, const d3d12_shader_t* pixel,
                     ID3D12Resource* readback) {
    static const uint16_t strip_16[9] = {1000, 1001, 1002, 1003, 0xffff, 2000, 2001, 2002, 2003};
    static const uint32_t strip_32[4] = {69000, 69001, 69002, 69003};
    d3d12_draw_t draw;
    float reds[4];
    uint32_t i;

    /* Its pipeline asked for: the draw goes by, and is there the next time */
    put_quarter(0, 0, 0.25f);
    describe(&draw, vertex[0], pixel, COLOUR_ADDRESS);
    draw.instance_count = 2;
    check(d3d12_draws_draw(&draws, &draw) == D3D12_DRAW_PIPELINE_WAITED,
          "a draw whose pipeline is not made yet is left out");
    d3d12_pipeline_maker_finish(&draws.maker);
    check(d3d12_draws_draw(&draws, &draw) == D3D12_DRAWN, "and drawn once it is");
    reds[0] = 0.25f;
    reds[1] = -1.0f;
    reds[2] = 0.25f;
    reds[3] = -1.0f;
    expect(COLOUR_ADDRESS, readback, reds, 0.75f, "two instances");

    /* The same again takes no pipeline and no target */
    i = draws.target_count;
    check(d3d12_draws_draw(&draws, &draw) == D3D12_DRAWN && draws.target_count == i,
          "the same draw again finds what it needs");

    /* A strip cut in two, its vertices far into the buffer and moved on by the offset */
    put_quarter(1000 + 77, 1, 0.5f);
    put_quarter(2000 + 77, 3, 0.125f);
    describe(&draw, vertex[0], pixel, COLOUR_ADDRESS + 0x10000u);
    draw.key.strip_cut = D3D12_PIPELINE_STRIP_CUT_16;
    draw.indices = strip_16;
    draw.index_size = 2;
    draw.vertex_count = 9;
    draw.vertex_offset = 77;
    draw_it(&draw, "an indexed strip");
    reds[0] = -1.0f;
    reds[1] = 0.5f;
    reds[2] = -1.0f;
    reds[3] = 0.125f;
    expect(COLOUR_ADDRESS + 0x10000u, readback, reds, 0.75f, "a strip cut in two, with an offset");

    /* 32 bit indices, into the first target beside what is there */
    put_quarter(69000, 1, 0.625f);
    describe(&draw, vertex[0], pixel, COLOUR_ADDRESS);
    draw.indices = strip_32;
    draw.index_size = 4;
    draw_it(&draw, "32 bit indices");
    reds[0] = 0.25f;
    reds[1] = 0.625f;
    reds[2] = 0.25f;
    reds[3] = -1.0f;
    expect(COLOUR_ADDRESS, readback, reds, 0.75f, "32 bit indices, drawn beside what is there");

    /* A quad, whose corners go round */
    put_quarter(3000, 2, 0.375f);
    {
        const test_vertex_t third = vertex_memory[3002];
        vertex_memory[3002] = vertex_memory[3003];
        vertex_memory[3003] = third;
    }
    describe(&draw, vertex[0], pixel, COLOUR_ADDRESS + 0x20000u);
    draw.key.primitive_type = LIVERPOOL_PRIMITIVE_QUAD_LIST;
    draw.vertex_offset = 3000;
    draw_it(&draw, "a quad");
    reds[0] = -1.0f;
    reds[1] = -1.0f;
    reds[2] = 0.375f;
    reds[3] = -1.0f;
    expect(COLOUR_ADDRESS + 0x20000u, readback, reds, 0.75f, "a quad");
}

/* A strip of the four corners whose red is the vertex's number: across the quarter, from
 * the left corners' number to the right corners' two on, so between them everywhere */
static void expect_numbers(uint64_t address, ID3D12Resource* readback, unsigned quarter,
                           float lowest, const char* what) {
    d3d12_drawn_target_t* const target = d3d12_draws_target_at(&draws, address);
    uint32_t row_pitch = 0;
    uint32_t wrong = 0;
    uint32_t x;
    uint32_t y;
    const uint8_t* const pixels = target ? look(&target->image, readback, &row_pitch) : NULL;
    check(pixels != NULL, what);
    for (y = 0; pixels && y < TARGET_SIZE; y++) {
        for (x = 0; x < TARGET_SIZE; x++) {
            float pixel[4];
            memcpy(pixel, pixels + (size_t)y * row_pitch + (size_t)x * 16u, sizeof(pixel));
            if (x / (TARGET_SIZE / 4) == quarter ? !(pixel[0] > lowest && pixel[0] < lowest + 3.0f)
                                                 : pixel[0] != 0.0f) {
                if (!wrong) {
                    printf("d3d12_draws_test: %s: pixel %u,%u is %g\n", what, x, y, pixel[0]);
                }
                wrong++;
            }
        }
    }
    check(wrong == 0, what);
    if (pixels) {
        ID3D12Resource_Unmap(readback, 0, NULL);
    }
}

/* The rectangle from @left, @top to @right, @bottom is of the red given and the rest is not
 * drawn into */
static void expect_box(uint64_t address, ID3D12Resource* readback, uint32_t left, uint32_t top,
                       uint32_t right, uint32_t bottom, float red, const char* what) {
    d3d12_drawn_target_t* const target = d3d12_draws_target_at(&draws, address);
    uint32_t row_pitch = 0;
    uint32_t wrong = 0;
    uint32_t x;
    uint32_t y;
    const uint8_t* const pixels = target ? look(&target->image, readback, &row_pitch) : NULL;
    check(pixels != NULL, what);
    for (y = 0; pixels && y < TARGET_SIZE; y++) {
        for (x = 0; x < TARGET_SIZE; x++) {
            const int in = x >= left && x < right && y >= top && y < bottom;
            float pixel[4];
            memcpy(pixel, pixels + (size_t)y * row_pitch + (size_t)x * 16u, sizeof(pixel));
            if (pixel[0] != (in ? red : 0.0f) || pixel[1] != (in ? 0.5f : 0.0f) ||
                pixel[2] != (in ? 0.75f : 0.0f)) {
                if (!wrong) {
                    printf("d3d12_draws_test: %s: pixel %u,%u is %g %g %g\n", what, x, y, pixel[0],
                           pixel[1], pixel[2]);
                }
                wrong++;
            }
        }
    }
    check(wrong == 0, what);
    if (pixels) {
        ID3D12Resource_Unmap(readback, 0, NULL);
    }
}

/* Rectangles of three vertices, in pixels with clipping off; viewports with y running down;
 * depths from -w; a pixel shader's parameter that no vertex shader writes */
static void draw_changed(d3d12_shader_t* const* vertex, const d3d12_shader_t* const* pixel,
                         ID3D12Resource* readback) {
    /* A rectangle's corners as they go round, x and y; each three of them one after another */
    static const float box[4][2] = {{4.0f, 2.0f}, {12.0f, 2.0f}, {12.0f, 9.0f}, {4.0f, 9.0f}};
    d3d12_draw_t draw;
    unsigned first;
    unsigned i;
    for (first = 0; first < 4; first++) {
        const uint64_t address = COLOUR_ADDRESS + 0x100000u * (first + 1u);
        for (i = 0; i < 3; i++) {
            /* The corner first, second or last among the three */
            const unsigned from = (first + (i + first) % 3u) % 4u;
            test_vertex_t* const at = &vertex_memory[6000 + first * 3 + i];
            at->position[0] = box[from][0];
            at->position[1] = box[from][1];
            at->colour[0] = 0.25f;
            at->colour[1] = 0.5f;
            at->colour[3] = 1.0f;
        }
        describe(&draw, vertex[2], pixel[first & 1u], address);
        draw.key.primitive_type = LIVERPOOL_PRIMITIVE_RECT_LIST;
        draw.turns_y = 1;
        draw.viewports[0].y = 0.0f;
        draw.viewports[0].height = (float)TARGET_SIZE;
        draw.vertex_count = 3;
        draw.vertex_offset = 6000 + first * 3;
        draw_it(&draw, "a rectangle in pixels");
        expect_box(address, readback, 4, 2, 12, 9, 0.25f, "a rectangle of three vertices");
    }
    /* The top half in a clip space whose y runs down, and a depth of -0.5, which is a quarter
     * of the way */
    for (i = 0; i < 4; i++) {
        test_vertex_t* const at = &vertex_memory[6100 + i];
        at->position[0] = (i >> 1) ? 0.0f : -1.0f;
        at->position[1] = (i & 1) ? 0.0f : -1.0f;
        at->colour[0] = 0.125f;
        at->colour[1] = 0.5f;
        at->colour[3] = 1.0f;
    }
    describe(&draw, vertex[3], pixel[0], COLOUR_ADDRESS + 0x500000u);
    draw.turns_y = 1;
    draw.viewports[0].y = 0.0f;
    draw.viewports[0].height = (float)TARGET_SIZE;
    draw.vertex_offset = 6100;
    vertex_constants[1] = -0.5f;
    draw_it(&draw, "y down, depth from -w");
    vertex_constants[1] = 0.5f;
    expect_box(COLOUR_ADDRESS + 0x500000u, readback, 0, 0, 8, 8, 0.125f, "y down, depth from -w");
    /* Triangles, with a pixel shader that reads a parameter more than there is */
    put_quarter(6200, 1, 0.5f);
    describe(&draw, vertex[0], pixel[1], COLOUR_ADDRESS + 0x600000u);
    draw.vertex_offset = 6200;
    draw_it(&draw, "a parameter that is not written");
    expect_box(COLOUR_ADDRESS + 0x600000u, readback, 4, 0, 8, TARGET_SIZE, 0.5f,
               "a parameter that is not written reads as nought");
}

/* Each quarter's columns of the target at @address: its red and its green */
static void expect_pairs(uint64_t address, ID3D12Resource* readback, const float (*pairs)[2],
                         const char* what) {
    d3d12_drawn_target_t* const target = d3d12_draws_target_at(&draws, address);
    uint32_t row_pitch = 0;
    uint32_t wrong = 0;
    uint32_t i;
    const uint8_t* const pixels = target ? look(&target->image, readback, &row_pitch) : NULL;
    check(pixels != NULL, what);
    for (i = 0; pixels && i < TARGET_SIZE * TARGET_SIZE; i++) {
        const uint32_t x = i % TARGET_SIZE;
        const float* const pair = pairs[x / (TARGET_SIZE / 4)];
        float pixel[4];
        memcpy(pixel, pixels + (size_t)(i / TARGET_SIZE) * row_pitch + (size_t)x * 16u,
               sizeof(pixel));
        if (pixel[0] - pair[0] > 0.004f || pair[0] - pixel[0] > 0.004f ||
            pixel[1] - pair[1] > 0.004f || pair[1] - pixel[1] > 0.004f) {
            if (!wrong) {
                printf("d3d12_draws_test: %s: pixel %u,%u is %g %g\n", what, x, i / TARGET_SIZE,
                       pixel[0], pixel[1]);
            }
            wrong++;
        }
    }
    check(wrong == 0, what);
    if (pixels) {
        ID3D12Resource_Unmap(readback, 0, NULL);
    }
}

/* Textures that were drawn into: sampled over the whole of another target */
static void draw_sampled(d3d12_shader_t* const* vertex, const d3d12_shader_t* pixel,
                         const d3d12_shader_t* sampling, ID3D12Resource* readback) {
    static const float two[4][2] = {{0.25f, 0.5f}, {0.625f, 0.5f}, {0.25f, 0.5f}, {0.0f, 0.0f}};
    static const float turned[4][2] = {{0.5f, 1.0f}, {0.5f, 1.0f}, {0.5f, 1.0f}, {0.0f, 1.0f}};
    static const float nothing[4][2] = {{0.0f, 0.0f}, {0.0f, 0.0f}, {0.0f, 0.0f}, {0.0f, 0.0f}};
    static const float depths[4][2] = {{0.25f, 0.0f}, {0.75f, 0.0f}, {1.0f, 0.0f}, {1.0f, 0.0f}};
    static const float curved[4][2] = {
        {0.2158f, 0.2158f}, {0.0f, 0.0f}, {0.0f, 0.0f}, {0.0f, 0.0f}};
    static const float cleared[4][2] = {
        {0.25f, 0.75f}, {0.25f, 0.75f}, {0.25f, 0.75f}, {0.25f, 0.75f}};
    const uint64_t to = COLOUR_ADDRESS + 0x1000000u;
    d3d12_draw_image_t image;
    d3d12_draw_sampler_t sampler;
    d3d12_draw_t draw;
    unsigned i;
    /* The whole target, the texture over it once: v runs down */
    for (i = 0; i < 4; i++) {
        test_vertex_t* const at = &vertex_memory[7000 + i];
        at->position[0] = (i >> 1) ? 1.0f : -1.0f;
        at->position[1] = (i & 1) ? 1.0f : -1.0f;
        at->colour[0] = (float)(i >> 1);
        at->colour[1] = (i & 1) ? 0.0f : 1.0f;
    }
    memset(&image, 0, sizeof(image));
    memset(&sampler, 0, sizeof(sampler));
    image.address = COLOUR_ADDRESS; /* draw_all's first target: three quarters drawn */
    image.width = TARGET_SIZE;
    image.height = TARGET_SIZE;
    image.format = DXGI_FORMAT_R32G32B32A32_FLOAT;
    image.number_format = LIVERPOOL_NUMBER_FLOAT;
    for (i = 0; i < 4; i++) {
        image.swizzle[i] = (uint8_t)(LIVERPOOL_SWIZZLE_RED + i);
    }
#define DESCRIBE_SAMPLED(where)                                                                    \
    describe(&draw, vertex[0], sampling, where);                                                   \
    draw.vertex_offset = 7000;                                                                     \
    draw.stages[D3D12_PIPELINE_STAGE_PIXEL].images = &image;                                       \
    draw.stages[D3D12_PIPELINE_STAGE_PIXEL].image_count = 1;                                       \
    draw.stages[D3D12_PIPELINE_STAGE_PIXEL].samplers = &sampler;                                   \
    draw.stages[D3D12_PIPELINE_STAGE_PIXEL].sampler_count = 1
    DESCRIBE_SAMPLED(to);
    draw_it(&draw, "a target sampled");
    expect_pairs(to, readback, two, "a target sampled");
    /* Its components in another order: green, one */
    image.swizzle[0] = LIVERPOOL_SWIZZLE_GREEN;
    image.swizzle[1] = LIVERPOOL_SWIZZLE_ONE;
    draw_it(&draw, "a target sampled in another order");
    expect_pairs(to, readback, turned, "a target sampled in another order");
    image.swizzle[0] = LIVERPOOL_SWIZZLE_RED;
    image.swizzle[1] = LIVERPOOL_SWIZZLE_GREEN;
    /* Nothing drawn there, and the target the draw itself writes */
    image.address = 0x123400;
    draw_it(&draw, "a texture nothing was drawn into");
    expect_pairs(to, readback, nothing, "a texture nothing was drawn into");
    image.address = to;
    draw_it(&draw, "the target drawn into sampled");
    expect_pairs(to, readback, nothing, "the target drawn into sampled reads as nought");

    /* Depth: draw_rest's, with a quarter nearer, one farther and the rest cleared; tested
     * against by the draw that samples it, and written by none */
    image.address = DEPTH_ADDRESS;
    image.format = DXGI_FORMAT_R32_FLOAT;
    image.swizzle[1] = LIVERPOOL_SWIZZLE_ZERO;
    DESCRIBE_SAMPLED(to + 0x10000u);
    draw.key.depth_format = DXGI_FORMAT_D32_FLOAT;
    draw.key.depth_present = 1;
    draw.key.depth_control = (1u << 1) | (7u << 4);
    draw.depth.address = DEPTH_ADDRESS;
    draw.depth.width = TARGET_SIZE;
    draw.depth.height = TARGET_SIZE;
    draw_it(&draw, "depth sampled as it is tested");
    expect_pairs(to + 0x10000u, readback, depths, "depth sampled as it is tested");
    image.swizzle[1] = LIVERPOOL_SWIZZLE_GREEN;

    /* A target written plainly and read through the sRGB curve */
    put_quarter(7100, 0, 0.5f);
    describe(&draw, vertex[0], pixel, to + 0x20000u);
    draw.key.target_formats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
    draw.key.target_number_formats[0] = LIVERPOOL_NUMBER_UNORM;
    draw.vertex_offset = 7100;
    draw_it(&draw, "a target of bytes");
    image.address = to + 0x20000u;
    image.format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    image.number_format = LIVERPOOL_NUMBER_SRGB;
    DESCRIBE_SAMPLED(to);
    draw_it(&draw, "read as sRGB");
    expect_pairs(to, readback, curved, "a target read through the sRGB curve");

    /* Cleared by its metadata, and sampled before anything is drawn into it again */
    describe(&draw, vertex[0], pixel, to + 0x30000u);
    draw.targets[0].meta_address = 0x777000;
    draw.targets[0].clear_colour[0] = 0.25f;
    draw.targets[0].clear_colour[1] = 0.75f;
    draw.vertex_offset = 7100;
    draw_it(&draw, "a target with metadata");
    check(d3d12_draws_written(&draws, 0x777000, 1), "its metadata written");
    image.address = to + 0x30000u;
    image.format = DXGI_FORMAT_R32G32B32A32_FLOAT;
    image.number_format = LIVERPOOL_NUMBER_FLOAT;
    DESCRIBE_SAMPLED(to);
    draw_it(&draw, "a cleared target sampled");
    expect_pairs(to, readback, cleared, "a target cleared by its metadata reads as cleared");
#undef DESCRIBE_SAMPLED
}

static void draw_rest(d3d12_shader_t* const* vertex, const d3d12_shader_t* pixel,
                      const d3d12_shader_t* sampling, ID3D12Resource* readback,
                      d3d12_device_t* device) {
    static const uint16_t numbered[9] = {10, 11, 12, 13, 0xffff, 10, 11, 12, 13};
    d3d12_draw_t draw;
    d3d12_image_desc_t image_desc;
    d3d12_image_view_desc_t view;
    d3d12_image_t shown;
    d3d12_descriptor_pool_t pool;
    D3D12_CPU_DESCRIPTOR_HANDLE handle;
    ID3D12GraphicsCommandList* list;
    const uint8_t* pixels;
    float reds[4];
    uint32_t row_pitch = 0;
    uint32_t wrong = 0;
    uint32_t i;

    /* A vertex's number has the draw's offset in it, with indices and without, and a cut
     * stays one when the indices are made wider for it */
    put_quarter(510, 1, 0.0f);
    describe(&draw, vertex[1], pixel, COLOUR_ADDRESS + 0x30000u);
    draw.vertex_offset = 510;
    draw_it(&draw, "numbered vertices");
    expect_numbers(COLOUR_ADDRESS + 0x30000u, readback, 1, 510.0f, "vertices' numbers");
    put_quarter(910, 2, 0.0f);
    describe(&draw, vertex[1], pixel, COLOUR_ADDRESS + 0x40000u);
    draw.key.strip_cut = D3D12_PIPELINE_STRIP_CUT_16;
    draw.indices = numbered;
    draw.index_size = 2;
    draw.vertex_count = 9;
    draw.vertex_offset = 900;
    draw_it(&draw, "numbered, indexed vertices");
    expect_numbers(COLOUR_ADDRESS + 0x40000u, readback, 2, 910.0f, "indexed vertices' numbers");

    /* One behind another: depth cleared to one, the nearer drawn first, a farther then
     * hidden by it where they meet. DepthControl: z on, written, less. */
    put_quarter(4000, 0, 0.5f);
    put_quarter(4100, 0, 0.25f);
    vertex_memory[4102].position[0] = 0.0f; /* and one quarter wider */
    vertex_memory[4103].position[0] = 0.0f;
    describe(&draw, vertex[0], pixel, COLOUR_ADDRESS + 0x50000u);
    draw.key.depth_format = DXGI_FORMAT_D32_FLOAT;
    draw.key.depth_present = 1;
    draw.key.depth_control = (1u << 1) | (1u << 2) | (1u << 4);
    draw.depth.address = DEPTH_ADDRESS;
    draw.depth.width = TARGET_SIZE;
    draw.depth.height = TARGET_SIZE;
    draw.depth_clears = D3D12_DRAW_CLEAR_DEPTH;
    draw.depth_clear_value = 1.0f;
    draw.vertex_offset = 4000;
    vertex_constants[1] = 0.25f;
    draw_it(&draw, "the nearer");
    draw.depth_clears = 0;
    draw.vertex_offset = 4100;
    vertex_constants[1] = 0.75f;
    draw_it(&draw, "the farther");
    vertex_constants[1] = 0.5f;
    reds[0] = 0.5f;
    reds[1] = 0.25f;
    reds[2] = -1.0f;
    reds[3] = -1.0f;
    expect(COLOUR_ADDRESS + 0x50000u, readback, reds, 0.75f, "one draw behind another");

    /* All of the depth cleared to the near end, then a quarter to the far one: what is drawn over
     * half of it is seen in that quarter alone */
    vertex_constants[1] = 0.75f;
    describe(&draw, vertex[0], pixel, COLOUR_ADDRESS + 0x58000u);
    draw.key.depth_format = DXGI_FORMAT_D32_FLOAT;
    draw.key.depth_present = 1;
    draw.key.depth_control = (1u << 1) | (1u << 4);
    draw.depth.address = DEPTH_ADDRESS + 0x9800000u;
    draw.depth.width = TARGET_SIZE;
    draw.depth.height = TARGET_SIZE;
    draw.depth_clears = D3D12_DRAW_CLEAR_DEPTH;
    draw.depth_clear_value = 0.0f;
    draw.vertex_offset = 4100;
    draw_it(&draw, "depth cleared to nought");
    draw.depth_clear_value = 1.0f;
    draw.clears_part = 1;
    draw.clear_area.right = TARGET_SIZE / 4;
    draw.clear_area.bottom = TARGET_SIZE;
    draw_it(&draw, "the left of it cleared to one");
    vertex_constants[1] = 0.5f;
    reds[0] = 0.25f;
    reds[1] = -1.0f;
    expect(COLOUR_ADDRESS + 0x58000u, readback, reds, 0.75f, "depth cleared in a part of it");

    /* With no depth test, but one of whether the depth that is there is within bounds */
    describe(&draw, vertex[0], pixel, COLOUR_ADDRESS + 0x58000u);
    draw.key.depth_format = DXGI_FORMAT_D32_FLOAT;
    draw.key.depth_present = 1;
    draw.key.depth_control = 1u << 3;
    draw.depth.address = DEPTH_ADDRESS + 0x9a00000u;
    draw.depth.width = TARGET_SIZE;
    draw.depth.height = TARGET_SIZE;
    draw.depth_clears = D3D12_DRAW_CLEAR_DEPTH;
    draw.depth_clear_value = 0.5f;
    draw.depth_bounds[1] = 0.25f;
    draw.vertex_offset = 4000;
    draw_it(&draw, "depth that is out of bounds");
    if (draws.device.caps.depth_bounds) {
        expect(COLOUR_ADDRESS + 0x58000u, readback, reds, 0.75f, "nothing where depth is outside");
    } else {
        /* (its pipeline is made in the same way, and draws without) */
        printf("d3d12_draws_test: the device has no test of depth's bounds\n");
        reds[0] = 0.5f;
        expect(COLOUR_ADDRESS + 0x58000u, readback, reds, 0.75f, "all where there is no test");
    }
    draw.depth_clears = 0;
    draw.depth_bounds[0] = 0.375f;
    draw.depth_bounds[1] = 0.625f;
    draw_it(&draw, "depth that is within bounds");
    reds[0] = 0.5f;
    expect(COLOUR_ADDRESS + 0x58000u, readback, reds, 0.75f, "and all where it is within");
    reds[0] = 0.5f;

    draw_sampled(vertex, pixel, sampling, readback);

    /* More constants than the upload buffer holds, each draw's its own: the last is seen */
    put_quarter(5000, 0, 0.5f);
    describe(&draw, vertex[0], pixel, COLOUR_ADDRESS + 0x60000u);
    draw.vertex_offset = 5000;
    draw_it(&draw, "the first of many");
    wrong = 0;
    for (i = 0; i < 5000; i++) {
        pixel_constants[PIXEL_WORDS - 1u] = (float)i;
        wrong += d3d12_draws_draw(&draws, &draw) != D3D12_DRAWN;
    }
    check(wrong == 0, "five thousand draws, 320 MiB of constants");
    reds[1] = -1.0f;
    expect(COLOUR_ADDRESS + 0x60000u, readback, reds, 4999.0f, "the last of five thousand draws");
    pixel_constants[PIXEL_WORDS - 1u] = 0.75f;

    /* What is left out says so */
    describe(&draw, vertex[0], pixel, COLOUR_ADDRESS + 0x60000u);
    draw.viewports[0].y = 0.0f;
    draw.viewports[0].height = (float)TARGET_SIZE;
    check(d3d12_draws_draw(&draws, &draw) == D3D12_DRAW_TURNED &&
              draws.results[D3D12_DRAW_TURNED] == 1,
          "a picture the other way up is left out, and counted");

    /* The picture shown, in another format */
    memset(&image_desc, 0, sizeof(image_desc));
    image_desc.format = DXGI_FORMAT_R8G8B8A8_UNORM;
    image_desc.dimensions = 2;
    image_desc.sample_count = 1;
    image_desc.mip_count = 1;
    image_desc.depth_or_layers = 1;
    image_desc.width = TARGET_SIZE;
    image_desc.height = TARGET_SIZE;
    image_desc.usage = D3D12_IMAGE_TARGET;
    if (!d3d12_image_create(&shown, device, &image_desc) ||
        !d3d12_descriptor_pool_create(&pool, device, D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 1)) {
        check(0, "a picture to show in");
        return;
    }
    memset(&view, 0, sizeof(view));
    view.view_kind = D3D12_IMAGE_VIEW_2D;
    view.mip_count = 1;
    view.layer_count = 1;
    handle = d3d12_descriptor_pool_handle(&pool, d3d12_descriptor_pool_take(&pool));
    d3d12_image_view_target(&shown, device, &view, handle);
    list = d3d12_draws_list(&draws);
    d3d12_image_transition(&shown, list, D3D12_RESOURCE_STATE_RENDER_TARGET);
    check(d3d12_draws_show(&draws, d3d12_draws_target_at(&draws, COLOUR_ADDRESS + 0x50000u), handle,
                           TARGET_SIZE, TARGET_SIZE, TARGET_SIZE, 0),
          "the picture shown");
    pixels = look(&shown, readback, &row_pitch);
    check(pixels != NULL, "what was shown read back");
    wrong = 0;
    for (i = 0; pixels && i < TARGET_SIZE * TARGET_SIZE; i++) {
        const uint32_t x = i % TARGET_SIZE;
        const uint8_t* const p = pixels + (size_t)(i / TARGET_SIZE) * row_pitch + (size_t)x * 4u;
        /* Between texels' centres nothing is mixed: the sizes are the same */
        const int red = x < 4 ? 128 : x < 8 ? 64 : 0;
        const int blue = x < 8 ? 191 : 0;
        if (abs((int)p[0] - red) > 1 || abs((int)p[2] - blue) > 1 || p[3] != 255) {
            wrong++;
        }
    }
    check(wrong == 0, "what was shown is what was drawn");
    if (pixels) {
        ID3D12Resource_Unmap(readback, 0, NULL);
    }
    d3d12_descriptor_pool_destroy(&pool);
    d3d12_image_destroy(&shown);

    /* Frames go by: what is not drawn into any more is let go */
    check(draws.target_count == 23, "a target for each address drawn into");
    for (i = 0; i < 700; i++) {
        d3d12_draws_frame(&draws);
    }
    check(draws.target_count == 0, "targets no longer drawn into are let go");
}

/* --- More samples than one, and the console's own passes --- */

/* A pass of the test's: what targets it is of is filled in after */
static void describe_pass(d3d12_draw_t* draw, uint32_t pass) {
    unsigned i;
    memset(draw, 0, sizeof(*draw));
    d3d12_pipeline_key_init(&draw->key);
    draw->pass = pass;
    for (i = 0; i < 2; i++) {
        draw->key.target_formats[i] = DXGI_FORMAT_R32G32B32A32_FLOAT;
        draw->key.target_number_formats[i] = LIVERPOOL_NUMBER_FLOAT;
        draw->key.target_write_masks[i] = 0xf;
        draw->targets[i].width = TARGET_SIZE;
        draw->targets[i].height = TARGET_SIZE;
    }
}

static void draw_multisampled(d3d12_shader_t* const* vertex, const d3d12_shader_t* pixel,
                              const d3d12_shader_t* whole, const d3d12_shader_t* sampling,
                              ID3D12Resource* readback) {
    const uint64_t at = COLOUR_ADDRESS + 0x4000000u;
    const uint64_t depth_at = DEPTH_ADDRESS + 0x4000000u;
    static const float first[4][2] = {{0.75f, 0.5f}, {0.0f, 0.0f}, {0.0f, 0.0f}, {0.0f, 0.0f}};
    static const float both[4][2] = {{0.75f, 0.5f}, {0.0f, 0.0f}, {0.5f, 0.5f}, {0.0f, 0.0f}};
    static const float depths[4][2] = {{0.25f, 0.0f}, {0.0f, 0.0f}, {0.0f, 0.0f}, {0.0f, 0.0f}};
    static const float with_stencil[4][2] = {
        {0.25f, 0.4f}, {0.0f, 0.4f}, {0.0f, 0.4f}, {0.0f, 0.4f}};
    static const float cleared[4][2] = {
        {0.25f, 0.75f}, {0.25f, 0.75f}, {0.25f, 0.75f}, {0.25f, 0.75f}};
    d3d12_drawn_target_t* target;
    d3d12_draw_image_t image;
    d3d12_draw_sampler_t sampler;
    d3d12_draw_t draw;
    float reds[4];
    uint32_t row_pitch = 0;
    const uint8_t* pixels;
    unsigned i;
    check((draws.sample_counts & 5u) == 5u, "a pixel can have four samples");

    /* Resolved: the quarter as it is, and, with its edge moved half a pixel on, the pixels
     * there half of it */
    put_quarter(7200, 0, 0.75f);
    vertex_memory[7202].position[0] += 1.0f / TARGET_SIZE;
    vertex_memory[7203].position[0] += 1.0f / TARGET_SIZE;
    describe(&draw, vertex[0], pixel, at);
    draw.key.sample_count = 4;
    draw.vertex_offset = 7200;
    draw_it(&draw, "four samples a pixel");
    describe_pass(&draw, D3D12_DRAW_PASS_RESOLVE);
    draw.targets[0].address = at;
    draw.targets[1].address = at + 0x10000u;
    draw_it(&draw, "a resolve");
    target = d3d12_draws_target_at(&draws, at + 0x10000u);
    pixels = target ? look(&target->image, readback, &row_pitch) : NULL;
    check(pixels != NULL, "a resolved target");
    if (pixels) {
        float pixel_there[3];
        memcpy(&pixel_there[0], pixels + 3u * 16u, sizeof(float));
        memcpy(&pixel_there[1], pixels + 4u * 16u, sizeof(float));
        memcpy(&pixel_there[2], pixels + 5u * 16u, sizeof(float));
        check(pixel_there[0] == 0.75f && pixel_there[1] == 0.375f && pixel_there[2] == 0.0f,
              "the mean of a pixel's samples");
        ID3D12Resource_Unmap(readback, 0, NULL);
    }

    /* Read by a shader that knows nothing of its samples, before and after more is drawn */
    memset(&image, 0, sizeof(image));
    memset(&sampler, 0, sizeof(sampler));
    image.address = at + 0x20000u;
    image.width = TARGET_SIZE;
    image.height = TARGET_SIZE;
    image.format = DXGI_FORMAT_R32G32B32A32_FLOAT;
    image.number_format = LIVERPOOL_NUMBER_FLOAT;
    for (i = 0; i < 4; i++) {
        image.swizzle[i] = (uint8_t)(LIVERPOOL_SWIZZLE_RED + i);
    }
    put_quarter(7210, 0, 0.75f);
    put_quarter(7220, 2, 0.5f);
    for (i = 0; i < 2; i++) {
        describe(&draw, vertex[0], pixel, at + 0x20000u);
        draw.key.sample_count = 4;
        draw.vertex_offset = 7210u + i * 10u;
        draw_it(&draw, "four samples, to be read as one");
        describe(&draw, vertex[0], sampling, at + 0x30000u);
        draw.vertex_offset = 7000; /* draw_sampled's: the texture over the target once */
        draw.stages[D3D12_PIPELINE_STAGE_PIXEL].images = &image;
        draw.stages[D3D12_PIPELINE_STAGE_PIXEL].image_count = 1;
        draw.stages[D3D12_PIPELINE_STAGE_PIXEL].samplers = &sampler;
        draw.stages[D3D12_PIPELINE_STAGE_PIXEL].sampler_count = 1;
        draw_it(&draw, "read as one");
        expect_pairs(at + 0x30000u, readback, i ? both : first,
                     i ? "samples read as one, drawn into since" : "samples read as one");
    }

    /* Whole numbers: the first sample, bit for bit */
    describe(&draw, vertex[0], whole, at + 0x40000u);
    draw.key.sample_count = 4;
    draw.key.target_formats[0] = DXGI_FORMAT_R32G32B32A32_UINT;
    draw.key.target_number_formats[0] = LIVERPOOL_NUMBER_UINT;
    draw.vertex_offset = 7210;
    draw_it(&draw, "whole numbers");
    describe_pass(&draw, D3D12_DRAW_PASS_RESOLVE);
    draw.targets[0].address = at + 0x40000u;
    draw.targets[1].address = at + 0x50000u;
    draw.key.target_formats[0] = draw.key.target_formats[1] = DXGI_FORMAT_R32G32B32A32_UINT;
    draw.key.target_number_formats[0] = draw.key.target_number_formats[1] = LIVERPOOL_NUMBER_UINT;
    draw_it(&draw, "whole numbers resolved");
    reds[0] = 0.75f;
    reds[1] = reds[2] = reds[3] = -1.0f;
    expect(at + 0x50000u, readback, reds, 0.75f, "whole numbers resolved");

    /* Depth and stencil, a sample of each into a colour's red and green */
    put_quarter(7230, 0, 0.75f);
    vertex_constants[1] = 0.25f;
    describe(&draw, vertex[0], pixel, at + 0x60000u);
    draw.key.sample_count = 4;
    draw.key.depth_format = DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
    draw.key.depth_present = 1;
    draw.key.stencil_present = 1;
    draw.key.depth_control = (1u << 1) | (1u << 2) | (7u << 4); /* on, written, always */
    draw.depth.address = depth_at;
    draw.depth.stencil_address = depth_at + 0x8000u;
    draw.depth.width = TARGET_SIZE;
    draw.depth.height = TARGET_SIZE;
    draw.depth_clears = D3D12_DRAW_CLEAR_DEPTH | D3D12_DRAW_CLEAR_STENCIL;
    draw.stencil_clear_value = 102; /* 0.4 of 255 */
    draw.vertex_offset = 7230;
    draw_it(&draw, "depth of four samples");
    vertex_constants[1] = 0.5f;
    for (i = 0; i < 2; i++) {
        const uint64_t from = depth_at + (i ? 0x10000u : 0u);
        const uint64_t to = at + 0x70000u + i * 0x10000u;
        if (i) {
            describe_pass(&draw, D3D12_DRAW_PASS_DEPTH_COPY);
            draw.depth.address = depth_at;
            draw.depth_to.address = from;
            draw.depth_to.stencil_address = from + 0x8000u;
            draw_it(&draw, "depth copied");
        }
        describe_pass(&draw, D3D12_DRAW_PASS_DEPTH_TO_COLOUR);
        draw.depth.address = from;
        draw.targets[0].address = to;
        draw.key.target_write_masks[0] = 1;
        draw.pass_sample = 3;
        draw_it(&draw, "depth to colour");
        expect_pairs(to, readback, depths, "depth to colour");
        draw.pass_stencil = 1;
        draw.key.target_write_masks[0] = 2;
        draw_it(&draw, "stencil to colour");
        expect_pairs(to, readback, with_stencil, "stencil to colour, beside the depth");
    }
    /* The stencil's memory filled by a shader: all of it with one byte, or it is not done here */
    check(!d3d12_draws_fill_stencil(&draws, depth_at + 0x8000u, TARGET_SIZE * TARGET_SIZE,
                                    0x33333300u) &&
              !d3d12_draws_fill_stencil(&draws, depth_at + 0x8000u, TARGET_SIZE * TARGET_SIZE - 4u,
                                        0x33333333u) &&
              !d3d12_draws_fill_stencil(&draws, depth_at + 0x8004u, TARGET_SIZE * TARGET_SIZE,
                                        0x33333333u),
          "what does not fill a stencil");
    check(d3d12_draws_fill_stencil(&draws, depth_at + 0x8000u, TARGET_SIZE * TARGET_SIZE,
                                   0x33333333u),
          "what does");
    for (i = 0; i < 2; i++) {
        /* That depth's, and not the other's */
        float filled[4][2];
        unsigned k;
        memcpy(filled, with_stencil, sizeof(filled));
        for (k = 0; k < 4u && i == 0; k++) {
            filled[k][1] = 0.2f;
        }
        describe_pass(&draw, D3D12_DRAW_PASS_DEPTH_TO_COLOUR);
        draw.depth.address = depth_at + (i ? 0x10000u : 0u);
        draw.targets[0].address = at + 0x70000u + i * 0x10000u;
        draw.key.target_write_masks[0] = 2;
        draw.pass_sample = 3;
        draw.pass_stencil = 1;
        draw_it(&draw, "a filled stencil to colour");
        expect_pairs(draw.targets[0].address, readback, filled, "a stencil filled as memory");
    }

    /* The sample asked for: the edge half a pixel on has the first of that pixel's left of it
     * and the fourth right */
    vertex_constants[1] = 0.25f;
    describe(&draw, vertex[0], pixel, at + 0xc0000u);
    draw.key.sample_count = 4;
    draw.key.depth_format = DXGI_FORMAT_D32_FLOAT;
    draw.key.depth_present = 1;
    draw.key.depth_control = (1u << 1) | (1u << 2) | (7u << 4);
    draw.depth.address = depth_at + 0x20000u;
    draw.depth.width = TARGET_SIZE;
    draw.depth.height = TARGET_SIZE;
    draw.vertex_offset = 7200;
    draw_it(&draw, "depth with an edge in a pixel");
    vertex_constants[1] = 0.5f;
    for (i = 0; i < 4; i += 3) {
        describe_pass(&draw, D3D12_DRAW_PASS_DEPTH_TO_COLOUR);
        draw.depth.address = depth_at + 0x20000u;
        draw.targets[0].address = at + 0xd0000u;
        draw.pass_sample = i;
        draw_it(&draw, "one sample of depth");
        target = d3d12_draws_target_at(&draws, at + 0xd0000u);
        pixels = target ? look(&target->image, readback, &row_pitch) : NULL;
        check(pixels != NULL, "one sample of depth");
        if (pixels) {
            float depth;
            memcpy(&depth, pixels + 4u * 16u, sizeof(float));
            check(depth == (i ? 0.0f : 0.25f), "the sample that was asked for");
            ID3D12Resource_Unmap(readback, 0, NULL);
        }
    }

    /* Cleared by its metadata, and the clear written into it by the console's own pass, of
     * a colour the target was not drawn with; and before anything was drawn into it */
    describe(&draw, vertex[0], pixel, at + 0x90000u);
    draw.targets[0].meta_address = 0x778000;
    draw.vertex_offset = 7210;
    draw_it(&draw, "a target with metadata");
    check(d3d12_draws_written(&draws, 0x778000, 1), "its metadata written");
    for (i = 0; i < 2; i++) {
        const uint64_t to = at + 0x90000u + i * 0x10000u;
        describe_pass(&draw, D3D12_DRAW_PASS_CLEAR);
        draw.targets[0].address = to;
        draw.targets[0].meta_address = 0x778000 + i * 0x1000u;
        draw.targets[0].clear_colour[0] = 0.25f;
        draw.targets[0].clear_colour[1] = 0.75f;
        draw_it(&draw, "a clear written");
        expect_pairs(to, readback, cleared, "a clear written into the target");
    }

    /* Nothing was drawn there */
    describe_pass(&draw, D3D12_DRAW_PASS_RESOLVE);
    draw.targets[0].address = 0x123400;
    draw.targets[1].address = at + 0x10000u;
    check(d3d12_draws_draw(&draws, &draw) == D3D12_DRAW_NOTHING, "nothing to resolve");
    for (i = 0; i < 700; i++) {
        d3d12_draws_frame(&draws);
    }
    check(draws.target_count == 0, "targets of samples let go");
}

/* --- Textures of the game's memory --- */

#define PAGE 4096u
#define TEXTURE_PAGES 100u
static uint8_t texture_space[(TEXTURE_PAGES + 1u) * PAGE];
static uint8_t* texture_memory; /* from a page's start */
static uint8_t texture_watched[TEXTURE_PAGES];
static int texture_is_there;
static d3d12_texture_desc_t texture_descs[12];

/* A descriptor's words are the address and which of texture_descs it is */
static int texture_describe(const uint64_t words[4], d3d12_texture_desc_t* desc) {
    if (words[1] >= sizeof(texture_descs) / sizeof(texture_descs[0])) {
        return 0;
    }
    *desc = texture_descs[words[1]];
    return 1;
}

static const void* texture_lend(uint64_t address, uint64_t size, uint64_t* there) {
    *there = size;
    return texture_is_there ? (const void*)(size_t)address : NULL;
}

/* The memory of a mesh that stands still, the only one whose writes are told of for certain */
#define MESH_PAGES 8u
static uint8_t mesh_space[(MESH_PAGES + 1u) * PAGE];
static uint8_t* mesh_memory;
static uint8_t mesh_watched[MESH_PAGES];

static int texture_is_watchable(uint64_t address, uint64_t size) {
    const uint64_t base = (uint64_t)(size_t)mesh_memory;
    return base != 0 && address >= base && address + size <= base + MESH_PAGES * PAGE;
}

static void texture_watch(uint64_t address, uint64_t size, int on) {
    const uint64_t base = (uint64_t)(size_t)texture_memory;
    uint64_t page;
    if (texture_is_watchable(address, size)) {
        const uint64_t at = address - (uint64_t)(size_t)mesh_memory;
        for (page = at / PAGE; page <= (at + size - 1u) / PAGE; page++) {
            mesh_watched[page] = (uint8_t)on;
        }
        return;
    }
    if (address < base || address >= base + sizeof(texture_space) - PAGE) {
        return;
    }
    for (page = (address - base) / PAGE; page <= (address + size - 1u - base) / PAGE; page++) {
        texture_watched[page] = (uint8_t)on;
    }
}

/* A colour target's memory is texture_descs[7], for the one that lies there, and the depth's
 * texture_descs[11]; and what is shown */
static int target_describe(uint32_t slot, d3d12_texture_desc_t* desc) {
    if (slot != 1u && slot != D3D12_DRAW_SLOT_DEPTH) {
        return 0;
    }
    *desc = texture_descs[slot == 1u ? 7 : 11];
    return desc->bytes != 0;
}

static int shown_describe(const void* group, uint64_t address, d3d12_texture_desc_t* desc) {
    *desc = *(const d3d12_texture_desc_t*)group;
    return desc->address == address;
}

static const d3d12_textures_host_t texture_host = {texture_describe, texture_lend,
                                                   texture_watch,    texture_is_watchable,
                                                   target_describe,  shown_describe};

/* The game writes there: as the fault handler does it, if the page is watched */
static void texture_write(uint8_t* at, const void* from, size_t size) {
    const size_t page = (size_t)(at - texture_memory) / PAGE;
    if (texture_watched[page]) {
        texture_watched[page] = 0;
        d3d12_textures_written(&draws.textures, (uint64_t)(size_t)at, size);
    }
    memcpy(at, from, size);
}

static d3d12_texture_desc_t* texture_plain(unsigned number, const void* memory, uint16_t format,
                                           uint32_t bits, uint32_t width, uint32_t height) {
    d3d12_texture_desc_t* const desc = &texture_descs[number];
    memset(desc, 0, sizeof(*desc));
    desc->address = (uint64_t)(size_t)memory;
    desc->texel_bits = bits;
    desc->bytes = width * height * bits / 8u;
    desc->image.format = format;
    desc->image.dimensions = 2;
    desc->image.sample_count = 1;
    desc->image.mip_count = 1;
    desc->image.depth_or_layers = 1;
    desc->image.width = width;
    desc->image.height = height;
    desc->levels[0].pitch = width;
    desc->levels[0].height = height;
    return desc;
}

/* The picture the draws make, as the game has it in its memory: a red for each quarter */
static void picture_write(uint8_t* memory, const float* reds, uint32_t rows) {
    uint32_t i;
    for (i = 0; i < TARGET_SIZE * rows; i++) {
        float texel[4];
        texel[0] = reds[i % TARGET_SIZE / 4u];
        texel[1] = 0.5f;
        texel[2] = 0.75f;
        texel[3] = 1.0f;
        texture_write(memory + (size_t)i * 16u, texel, sizeof(texel));
    }
}

static void texture_name(d3d12_draw_image_t* image, unsigned number) {
    const d3d12_texture_desc_t* const desc = &texture_descs[number];
    unsigned i;
    memset(image, 0, sizeof(*image));
    image->address = desc->address;
    image->width = desc->image.width;
    image->height = desc->image.height;
    image->format = desc->image.format;
    image->number_format = LIVERPOOL_NUMBER_UNORM;
    image->mip_count = 1;
    image->layer_count = 1;
    image->words[0] = desc->address;
    image->words[1] = number;
    for (i = 0; i < 4; i++) {
        image->swizzle[i] = (uint8_t)(LIVERPOOL_SWIZZLE_RED + i);
    }
}

/* Each column's texel of a quarter of the picture: red and green */
static uint32_t texel_of(unsigned quarter) {
    static const uint32_t texels[4] = {0x40u, 0x8000u, 0xff80u, 0x20ffu};
    return texels[quarter & 3u];
}
static const float texel_pairs[4][2] = {
    {0.251f, 0.0f}, {0.0f, 0.502f}, {0.502f, 1.0f}, {1.0f, 0.1255f}};
static const float texel_nothing[4][2] = {{0.0f, 0.0f}, {0.0f, 0.0f}, {0.0f, 0.0f}, {0.0f, 0.0f}};
/* Texels of 5_5_5_1, their alpha and blue all ones */
static const uint16_t turned_texels[4] = {0xf83fu, 0x07ffu, 0x87ffu, 0xfa3fu};
static const float turned_pairs[4][2] = {
    {1.0f, 0.0f}, {0.0f, 1.0f}, {0.516f, 1.0f}, {1.0f, 0.258f}};
static const float texel_changed[4][2] = {
    {1.0f, 1.0f}, {0.0f, 0.502f}, {0.502f, 1.0f}, {1.0f, 0.1255f}};

static void draw_textures(d3d12_shader_t* const* vertex, const d3d12_shader_t* sampling,
                          ID3D12Resource* readback) {
    /* One layer of these is 12 MiB: more of them than the upload buffer has room for */
    enum { LARGE_WIDTH = 2048, LARGE_HEIGHT = 1536, LARGE_LAYERS = 12 };
    const uint64_t to = COLOUR_ADDRESS + 0x2000000u;
    uint32_t written;
    static uint32_t numbers[64];
    static uint32_t places[64];
    const uint32_t white = 0xffffffffu;
    d3d12_texture_desc_t* desc;
    d3d12_draw_image_t image;
    d3d12_draw_sampler_t sampler;
    d3d12_draw_t draw;
    uint32_t* texels;
    uint32_t* large;
    uint32_t uploads;
    uint32_t i;
    detile_t tiling;
    detile_level_t level;
    texture_memory = (uint8_t*)(((size_t)texture_space + PAGE - 1u) & ~(size_t)(PAGE - 1u));
    texture_is_there = 1;
    memset(&sampler, 0, sizeof(sampler));
    check(d3d12_draws_textures(&draws, &texture_host), "textures are read");
#define DRAW_TEXTURE(what)                                                                         \
    describe(&draw, vertex[0], sampling, to);                                                      \
    draw.vertex_offset = 7000;                                                                     \
    draw.stages[D3D12_PIPELINE_STAGE_PIXEL].images = &image;                                       \
    draw.stages[D3D12_PIPELINE_STAGE_PIXEL].image_count = 1;                                       \
    draw.stages[D3D12_PIPELINE_STAGE_PIXEL].samplers = &sampler;                                   \
    draw.stages[D3D12_PIPELINE_STAGE_PIXEL].sampler_count = 1;                                     \
    draw_it(&draw, what)

    /* In rows, some way into a page and on into the next */
    texels = (uint32_t*)(void*)(texture_memory + PAGE - 32u);
    for (i = 0; i < 16; i++) {
        texels[i] = texel_of(i & 3u);
    }
    texture_plain(0, texels, DXGI_FORMAT_R8G8B8A8_UNORM, 32, 4, 4);
    texture_name(&image, 0);
    DRAW_TEXTURE("a texture in rows");
    expect_pairs(to, readback, texel_pairs, "a texture in rows");
    check(texture_watched[0] && texture_watched[1] && !texture_watched[2], "its pages watched");
    uploads = draws.textures.uploads;
    written = draws.stage_tables.views_written;
    DRAW_TEXTURE("it again");
    check(draws.stage_tables.views_written - written <= 1u,
          "of what it reads only what is another is described again");
    sampler.more_bias = -1.5f;
    DRAW_TEXTURE("with a sharper sampler");
    check(draws.samplers.table_count != 0 &&
              draws.samplers.tables[draws.samplers.table_count - 1u].samplers[0].MipLODBias ==
                  -1.5f,
          "a sampler that has another bias alone is another");
    sampler.more_bias = 0.0f;
    check(draws.textures.uploads == uploads, "read once");
    /* The game writes beside it in its page: it is looked at, and not read again */
    texture_write(texture_memory + 64, &white, 4);
    DRAW_TEXTURE("its page written");
    check(draws.textures.uploads == uploads && texture_watched[0], "looked at, and watched again");
    /* And then in it: its first column */
    for (i = 0; i < 4; i++) {
        texture_write((uint8_t*)(texels + i * 4u), &white, 4);
    }
    DRAW_TEXTURE("it is written");
    expect_pairs(to, readback, texel_changed, "a texture the game wrote");
    check(draws.textures.uploads == uploads + 1u, "read once more");
    /* Another write first in the page, and then in it with the page not watched */
    texture_write(texture_memory + 64, &white, 4);
    for (i = 0; i < 4; i++) {
        const uint32_t texel = texel_of(0);
        texture_write((uint8_t*)(texels + i * 4u), &texel, 4);
    }
    DRAW_TEXTURE("written behind another write");
    expect_pairs(to, readback, texel_pairs, "a texture written behind another write");
    /* The memory taken away, and back */
    texture_is_there = 0;
    d3d12_textures_gone(&draws.textures, (uint64_t)(size_t)texels, 64);
    DRAW_TEXTURE("its memory gone");
    expect_pairs(to, readback, texel_nothing, "a texture whose memory is gone");
    texture_is_there = 1;
    DRAW_TEXTURE("its memory back");
    expect_pairs(to, readback, texel_pairs, "a texture whose memory is back");
    image.words[1] = 9;
    DRAW_TEXTURE("one that is not read");
    expect_pairs(to, readback, texel_nothing, "a descriptor nothing is read of");

    /* In tiles: where each texel is, by a tile of numbers read as one */
    desc = texture_plain(1, texture_memory + 2u * PAGE, DXGI_FORMAT_R8G8B8A8_UNORM, 32, 8, 8);
    desc->is_tiled = 1;
    desc->tiling[0] = 1;
    desc->tiling[1] = 1;
    desc->tiling[2] = 1;
    for (i = 0; i < 64; i++) {
        numbers[i] = i;
    }
    memset(&level, 0, sizeof(level));
    level.pitch = level.height = 8;
    check(detile_init(&tiling, 32, 0, desc->tiling, 0), "a tiling");
    detile_slice(&tiling, &level, 0, numbers, sizeof(numbers), 8, 8, places, 32);
    texels = (uint32_t*)(void*)(texture_memory + 2u * PAGE);
    for (i = 0; i < 64; i++) {
        texels[places[i]] = texel_of((i & 7u) / 2u);
    }
    texture_name(&image, 1);
    DRAW_TEXTURE("a texture in tiles");
    expect_pairs(to, readback, texel_pairs, "a texture in tiles");

    /* Texels of 16 bits with the alpha lowest, which are turned: in rows, then in tiles */
    {
        uint16_t* const rows = (uint16_t*)(void*)(texture_memory + 5u * PAGE);
        uint16_t* const tiles = rows + 64;
        uint16_t numbers_low[64];
        uint16_t places_low[64];
        for (i = 0; i < 64; i++) {
            rows[i] = turned_texels[(i & 7u) / 2u];
            numbers_low[i] = (uint16_t)i;
        }
        desc = texture_plain(1, rows, DXGI_FORMAT_B5G5R5A1_UNORM, 16, 8, 8);
        desc->is_turned = 1;
        texture_name(&image, 1);
        DRAW_TEXTURE("a texture with alpha lowest");
        expect_pairs(to, readback, turned_pairs, "a texture with alpha lowest");
        desc->is_tiled = 1;
        desc->tiling[0] = desc->tiling[1] = desc->tiling[2] = 1;
        check(detile_init(&tiling, 16, 0, desc->tiling, 0), "a tiling of 16 bits");
        detile_slice(&tiling, &level, 0, numbers_low, sizeof(numbers_low), 8, 8, places_low, 16);
        for (i = 0; i < 64; i++) {
            tiles[places_low[i]] = rows[i];
        }
        desc->address = (uint64_t)(size_t)tiles;
        texture_name(&image, 1);
        DRAW_TEXTURE("a texture with alpha lowest in tiles");
        expect_pairs(to, readback, turned_pairs, "a texture with alpha lowest in tiles");
    }

    /* Two levels of two layers: the second level of the second layer */
    desc = texture_plain(2, texture_memory + 3u * PAGE, DXGI_FORMAT_R8G8B8A8_UNORM, 32, 8, 8);
    desc->image.mip_count = 2;
    desc->image.depth_or_layers = 2;
    desc->levels[1].pitch = desc->levels[1].height = 4;
    desc->levels[1].offset = 2u * 256u;
    desc->bytes = 2u * 256u + 2u * 64u;
    texels = (uint32_t*)(void*)(texture_memory + 3u * PAGE + 2u * 256u + 64u);
    for (i = 0; i < 16; i++) {
        texels[i] = texel_of(i & 3u);
    }
    texture_name(&image, 2);
    image.first_mip = 1;
    image.first_layer = 1;
    DRAW_TEXTURE("a level of a layer");
    expect_pairs(to, readback, texel_pairs, "a level of a layer");

    /* Blocks: two by two of them, each of one colour, the picture 7 texels down */
    desc = texture_plain(3, texture_memory + 4u * PAGE, DXGI_FORMAT_BC1_UNORM, 64, 2, 2);
    desc->is_block = 1;
    desc->image.width = 8;
    desc->image.height = 7;
    for (i = 0; i < 4; i++) {
        const uint32_t ends = (i & 1u) ? 0x07e007e0u : 0xf800f800u; /* green, or red */
        memcpy(texture_memory + 4u * PAGE + i * 8u, &ends, 4);
        memset(texture_memory + 4u * PAGE + i * 8u + 4u, 0, 4);
    }
    texture_name(&image, 3);
    {
        static const float blocks[4][2] = {{1.0f, 0.0f}, {1.0f, 0.0f}, {0.0f, 1.0f}, {0.0f, 1.0f}};
        DRAW_TEXTURE("a texture of blocks");
        expect_pairs(to, readback, blocks, "a texture of blocks");
    }

    /* More than the upload buffer holds: read in more batches than one */
    large = (uint32_t*)calloc(LARGE_LAYERS, (size_t)LARGE_WIDTH * LARGE_HEIGHT * 4u);
    if (large) {
        uint32_t* const last = large + (size_t)(LARGE_LAYERS - 1) * LARGE_WIDTH * LARGE_HEIGHT;
        for (i = 0; i < (uint32_t)LARGE_WIDTH * LARGE_HEIGHT; i++) {
            last[i] = texel_of(i % LARGE_WIDTH / (LARGE_WIDTH / 4));
        }
        desc = texture_plain(4, large, DXGI_FORMAT_R8G8B8A8_UNORM, 32, LARGE_WIDTH, LARGE_HEIGHT);
        desc->image.depth_or_layers = LARGE_LAYERS;
        desc->bytes *= LARGE_LAYERS;
        texture_name(&image, 4);
        image.first_layer = LARGE_LAYERS - 1;
        DRAW_TEXTURE("a texture larger than the upload buffer");
        expect_pairs(to, readback, texel_pairs, "a texture larger than the upload buffer");
        /* Kept no longer than there is room for */
        draws.textures.budget = 1u << 20;
        for (i = 0; i < 8; i++) {
            d3d12_draws_submit(&draws);
            d3d12_draws_frame(&draws);
        }
        check(draws.textures.bytes <= draws.textures.budget, "let go when there are too many");
        texture_name(&image, 0);
        DRAW_TEXTURE("a texture drawn with after others were let go");
        expect_pairs(to, readback, texel_pairs, "a texture drawn with after others were let go");
        d3d12_draws_submit(&draws);
        d3d12_device_wait(&draws.device, draws.device.fence_submitted);
        free(large);
    }
    check(large != NULL, "memory for a large texture");
#undef DRAW_TEXTURE
}

/* --- Dispatches --- */

/* The game's memory for them: pages of texture_memory from here on */
#define WORDS_PAGE 8u

static void dispatch_it(const d3d12_shader_t* shader, const d3d12_draw_buffer_t* buffers,
                        const d3d12_draw_image_t* images, uint32_t image_count, uint64_t groups_at,
                        const char* what) {
    d3d12_dispatch_t dispatch;
    int result;
    memset(&dispatch, 0, sizeof(dispatch));
    dispatch.shader_hash = (uint64_t)(size_t)shader;
    dispatch.stage.shader = shader;
    dispatch.stage.buffers = buffers;
    dispatch.stage.buffer_count = 2;
    dispatch.stage.images = images;
    dispatch.stage.image_count = image_count;
    dispatch.groups[0] = dispatch.groups[1] = dispatch.groups[2] = 1;
    dispatch.groups_address = groups_at;
    result = d3d12_draws_dispatch(&draws, &dispatch);
    if (result != D3D12_DRAWN) {
        printf("d3d12_draws_test: FAILED: %s: result %d\n", what, result);
        failures++;
    }
}

/* The GPU's @count words at @memory */
static void expect_words(const uint32_t* memory, const uint32_t* words, uint32_t count,
                         ID3D12Resource* readback, const char* what) {
    const uint64_t address = (uint64_t)(size_t)memory;
    ID3D12GraphicsCommandList* const list = d3d12_draws_list(&draws);
    int needs_submit;
    d3d12_buffer_t* buffer;
    void* mapped = NULL;
    uint32_t i;
    d3d12_textures_update(&draws.textures); /* as a draw does */
    buffer = d3d12_buffers_get(&draws.buffers, &draws.device, list, &draws.stream, address,
                               count * 4u, 0, &needs_submit);
    if (!buffer) {
        check(0, what);
        return;
    }
    d3d12_buffers_transition(buffer, list, D3D12_RESOURCE_STATE_COPY_SOURCE);
    ID3D12GraphicsCommandList_CopyBufferRegion(list, readback, 0, buffer->resource,
                                               address - buffer->begin, count * 4u);
    d3d12_device_wait(&draws.device, d3d12_draws_submit(&draws));
    if (FAILED(ID3D12Resource_Map(readback, 0, NULL, &mapped))) {
        check(0, what);
        return;
    }
    for (i = 0; i < count && ((const uint32_t*)mapped)[i] == words[i]; i++) {
    }
    if (i != count) {
        printf("d3d12_draws_test: %s: word %u is %u, not %u\n", what, i,
               ((const uint32_t*)mapped)[i], words[i]);
    }
    check(i == count, what);
    ID3D12Resource_Unmap(readback, 0, NULL);
}

/* Targets over the game's memory: they start as what it has, and take what is written there after,
 * by the game or by a shader. And a picture the game wrote and nothing was drawn into, shown. */
static void draw_over_memory(d3d12_shader_t* const* vertex, const d3d12_shader_t* pixel,
                             const d3d12_shader_t* sampling, const d3d12_shader_t* adding,
                             ID3D12Resource* readback, d3d12_device_t* device) {
    static const float written[4] = {0.125f, 0.25f, 0.375f, 0.5f};
    static const float again[4] = {0.625f, 0.75f, 0.875f, 1.0f};
    static const float shader_row[4] = {0.0625f, 0.1875f, 0.3125f, 0.4375f};
    static const float sampled[4][2] = {
        {0.625f, 0.5f}, {0.75f, 0.5f}, {0.875f, 0.5f}, {1.0f, 0.5f}};
    uint8_t* const memory = texture_memory + 36u * PAGE;
    uint8_t* const from = texture_memory + 38u * PAGE;
    const uint64_t address = (uint64_t)(size_t)memory;
    const uint64_t to = COLOUR_ADDRESS + 0x7800000u;
    static uint8_t zeroes[TARGET_SIZE * 16u];
    d3d12_texture_desc_t shown_desc;
    d3d12_draw_buffer_t buffers[2];
    d3d12_drawn_target_t* target;
    d3d12_descriptor_pool_t pool;
    d3d12_image_desc_t image_desc;
    d3d12_image_view_desc_t view;
    D3D12_CPU_DESCRIPTOR_HANDLE handle;
    d3d12_draw_image_t image;
    d3d12_draw_sampler_t sampler;
    d3d12_image_t shown;
    d3d12_draw_t draw;
    const uint8_t* pixels;
    uint32_t row_pitch = 0;
    float reds[4];
    unsigned i;
    texture_is_there = 1;
    picture_write(memory, written, TARGET_SIZE);
    texture_plain(7, memory, DXGI_FORMAT_R32G32B32A32_FLOAT, 128, TARGET_SIZE, TARGET_SIZE);
#define DRAW_OVER(quarter, red, what)                                                              \
    put_quarter(6400, quarter, red);                                                               \
    describe(&draw, vertex[0], pixel, address);                                                    \
    draw.targets[0].memory_slot = 1;                                                               \
    draw.vertex_offset = 6400;                                                                     \
    draw_it(&draw, what)
    DRAW_OVER(1, 2.0f, "a target over memory");
    memcpy(reds, written, sizeof(reds));
    reds[1] = 2.0f;
    expect(address, readback, reds, 0.75f, "a target starts as what memory has");
    check(texture_watched[36], "and its memory is watched");
    DRAW_OVER(2, 3.0f, "the target again");
    reds[2] = 3.0f;
    expect(address, readback, reds, 0.75f, "it is not read again");
    /* The game writes all of it */
    picture_write(memory, again, TARGET_SIZE);
    DRAW_OVER(0, 4.0f, "a target the game wrote");
    memcpy(reds, again, sizeof(reds));
    reds[0] = 4.0f;
    expect(address, readback, reds, 0.75f, "a target takes what the game wrote");
    /* A shader writes the first row, as a buffer: by adding to nought */
    texture_write(memory, zeroes, sizeof(zeroes));
    picture_write(from, shader_row, 1);
    memset(buffers, 0, sizeof(buffers));
    buffers[0].data = from;
    buffers[1].data = memory;
    buffers[0].bytes = buffers[1].bytes = sizeof(zeroes);
    dispatch_it(adding, buffers, NULL, 0, 0, "a target's memory written by a shader");
    DRAW_OVER(3, 5.0f, "a target a shader wrote");
    memcpy(reds, again, sizeof(reds));
    reds[3] = 5.0f;
    {
        float first[4];
        memcpy(first, shader_row, sizeof(first));
        first[3] = 5.0f;
        expect_rows(address, readback, first, reds, 0.75f, "a target takes what a shader wrote");
    }
    /* A buffer that only reaches over it is not taken for that */
    buffers[1].data = memory - 256;
    buffers[1].bytes = 256 + TARGET_SIZE * TARGET_SIZE * 16u;
    dispatch_it(adding, buffers, NULL, 0, 0, "a buffer that reaches over a target");
    DRAW_OVER(3, 6.0f, "a target a buffer reaches over");
    reds[3] = 6.0f;
    {
        float first[4];
        memcpy(first, shader_row, sizeof(first));
        first[3] = 6.0f;
        expect_rows(address, readback, first, reds, 0.75f, "what was drawn stays");
    }
    /* The game writes it, and it is sampled with nothing drawn into it since */
    picture_write(memory, again, TARGET_SIZE);
    texture_name(&image, 7);
    image.number_format = LIVERPOOL_NUMBER_FLOAT;
    image.is_plain = 1;
    memset(&sampler, 0, sizeof(sampler));
    describe(&draw, vertex[0], sampling, to);
    draw.vertex_offset = 7000;
    draw.stages[D3D12_PIPELINE_STAGE_PIXEL].images = &image;
    draw.stages[D3D12_PIPELINE_STAGE_PIXEL].image_count = 1;
    draw.stages[D3D12_PIPELINE_STAGE_PIXEL].samplers = &sampler;
    draw.stages[D3D12_PIPELINE_STAGE_PIXEL].sampler_count = 1;
    draw_it(&draw, "a target the game wrote, sampled");
    expect_pairs(to, readback, sampled, "a target the game wrote, sampled");
#undef DRAW_OVER

    /* The game's own picture, blue where its format has red */
    for (i = 0; i < TARGET_SIZE * TARGET_SIZE; i++) {
        const uint32_t texel = 0xff204060u;
        texture_write(from + (size_t)i * 4u, &texel, 4);
    }
    shown_desc = *texture_plain(6, from, DXGI_FORMAT_R8G8B8A8_UNORM, 32, TARGET_SIZE, TARGET_SIZE);
    target = d3d12_draws_picture_at(&draws, shown_desc.address, &shown_desc);
    check(target != NULL &&
              target == d3d12_draws_picture_at(&draws, shown_desc.address, &shown_desc),
          "a picture made of what the game wrote");
    memset(&image_desc, 0, sizeof(image_desc));
    image_desc.format = DXGI_FORMAT_R8G8B8A8_UNORM;
    image_desc.dimensions = 2;
    image_desc.sample_count = 1;
    image_desc.mip_count = 1;
    image_desc.depth_or_layers = 1;
    image_desc.width = image_desc.height = TARGET_SIZE;
    image_desc.usage = D3D12_IMAGE_TARGET;
    if (!target || !d3d12_image_create(&shown, device, &image_desc) ||
        !d3d12_descriptor_pool_create(&pool, device, D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 1)) {
        check(0, "a picture to show in");
        return;
    }
    memset(&view, 0, sizeof(view));
    view.view_kind = D3D12_IMAGE_VIEW_2D;
    view.mip_count = view.layer_count = 1;
    handle = d3d12_descriptor_pool_handle(&pool, d3d12_descriptor_pool_take(&pool));
    d3d12_image_view_target(&shown, device, &view, handle);
    d3d12_image_transition(&shown, d3d12_draws_list(&draws), D3D12_RESOURCE_STATE_RENDER_TARGET);
    check(d3d12_draws_show(&draws, target, handle, TARGET_SIZE, TARGET_SIZE, TARGET_SIZE, 1),
          "it is shown");
    pixels = look(&shown, readback, &row_pitch);
    check(pixels && pixels[0] == 0x20 && pixels[1] == 0x40 && pixels[2] == 0x60 &&
              pixels[row_pitch + 4] == 0x20,
          "with red and blue in their places");
    if (pixels) {
        ID3D12Resource_Unmap(readback, 0, NULL);
    }
    d3d12_descriptor_pool_destroy(&pool);
    d3d12_image_destroy(&shown);
    texture_descs[7].bytes = 0;
}

/* A picture that a shader writes as whole numbers and a draw reads as colours: how a game has the
 * GPU put a texture in its place (Unreal Engine 4 its fonts and its interface's pictures). The
 * game's memory has none of it. Then the same of blocks, whose words are the texels of a picture a
 * fourth as wide and high. */
static void draw_renamed(d3d12_shader_t* const* vertex, const d3d12_shader_t* sampling,
                         const d3d12_shader_t* stamping, ID3D12Resource* readback) {
    enum { HALF = 0x3f800000 };
    static const struct {
        uint16_t written_as;
        uint16_t read_as;
        uint8_t bits;
        uint8_t is_block;
        uint32_t words[2][4]; /* the red and the green of each column */
        float pairs[4][2];
    } kinds[] = {
        {DXGI_FORMAT_R8G8B8A8_UINT,
         DXGI_FORMAT_R8G8B8A8_UNORM,
         32,
         0,
         {{64, 128, 255, 0}, {255, 0, 128, 64}},
         {{0.251f, 1.0f}, {0.502f, 0.0f}, {1.0f, 0.502f}, {0.0f, 0.251f}}},
        {DXGI_FORMAT_R8_UINT,
         DXGI_FORMAT_R8_UNORM,
         8,
         0,
         {{64, 128, 255, 0}, {0, 0, 0, 0}},
         {{0.251f, 0.0f}, {0.502f, 0.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
        {DXGI_FORMAT_R8G8_UINT,
         DXGI_FORMAT_R8G8_UNORM,
         16,
         0,
         {{64, 128, 255, 0}, {255, 0, 128, 64}},
         {{0.251f, 1.0f}, {0.502f, 0.0f}, {1.0f, 0.502f}, {0.0f, 0.251f}}},
        {DXGI_FORMAT_R16_UINT,
         DXGI_FORMAT_R16_FLOAT,
         16,
         0,
         {{0x3400, 0x3800, 0x3c00, 0}, {0, 0, 0, 0}},
         {{0.25f, 0.0f}, {0.5f, 0.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
        {DXGI_FORMAT_R16G16B16A16_UINT,
         DXGI_FORMAT_R16G16B16A16_FLOAT,
         64,
         0,
         {{0x3400, 0x3800, 0x3c00, 0}, {0x3c00, 0, 0x3800, 0x3400}},
         {{0.25f, 1.0f}, {0.5f, 0.0f}, {1.0f, 0.5f}, {0.0f, 0.25f}}},
        {DXGI_FORMAT_R32G32B32A32_UINT,
         DXGI_FORMAT_R32G32B32A32_FLOAT,
         128,
         0,
         {{0x3e800000, 0x3f000000, HALF, 0}, {HALF, 0, 0x3f000000, 0x3e800000}},
         {{0.25f, 1.0f}, {0.5f, 0.0f}, {1.0f, 0.5f}, {0.0f, 0.25f}}},
        /* One the device has no whole numbers of: the words are copied */
        {DXGI_FORMAT_R32_UINT,
         DXGI_FORMAT_R11G11B10_FLOAT,
         32,
         0,
         {{0x340u | 0x3c0u << 11, 0x380u, 0x3c0u | 0x380u << 11, 0x340u << 11}, {0, 0, 0, 0}},
         {{0.25f, 1.0f}, {0.5f, 0.0f}, {1.0f, 0.5f}, {0.0f, 0.25f}}},
        /* Each block of the first of its two colours: red, green, both, none */
        {DXGI_FORMAT_R32G32_UINT,
         DXGI_FORMAT_BC1_UNORM,
         64,
         1,
         {{0xf800, 0x07e0, 0xffe0, 0}, {0, 0, 0, 0}},
         {{1.0f, 0.0f}, {0.0f, 1.0f}, {1.0f, 1.0f}, {0.0f, 0.0f}}},
        /* And of its red and its green, each with two reds of eight bits */
        {DXGI_FORMAT_R32G32_UINT,
         DXGI_FORMAT_BC4_UNORM,
         64,
         1,
         {{0x40, 0x80, 0xff, 0}, {0, 0, 0, 0}},
         {{0.251f, 0.0f}, {0.502f, 0.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
        /* 128 bits: the half with the colour is what the shader leaves nought and one */
        {DXGI_FORMAT_R32G32B32A32_UINT,
         DXGI_FORMAT_BC5_UNORM,
         128,
         1,
         {{0x40, 0x80, 0xff, 0}, {0, 0, 0, 0}},
         {{0.251f, 0.0f}, {0.502f, 0.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}}};
    const uint64_t to = COLOUR_ADDRESS + 0x3400000u;
    uint32_t* const in = (uint32_t*)(void*)(texture_memory + WORDS_PAGE * PAGE);
    uint8_t* const at = texture_memory + (WORDS_PAGE + 10u) * PAGE;
    d3d12_draw_buffer_t buffers[2];
    d3d12_draw_image_t images[2];
    d3d12_draw_sampler_t sampler;
    d3d12_draw_t draw;
    unsigned kind;
    unsigned again;
    unsigned i;
    memset(buffers, 0, sizeof(buffers));
    memset(&sampler, 0, sizeof(sampler));
    buffers[0].data = in;
    buffers[0].bytes = 256;
    texture_is_there = 1;
    memset(at, 0, 12u * PAGE);
    for (kind = 0; kind < sizeof(kinds) / sizeof(kinds[0]); kind++) {
        const uint32_t side = kinds[kind].is_block ? 16u : 4u;
        d3d12_texture_desc_t* desc;
        texture_plain(5, at + kind * PAGE, kinds[kind].written_as, kinds[kind].bits, 4, 4);
        desc = texture_plain(6, at + kind * PAGE, kinds[kind].read_as, kinds[kind].bits, 4, 4);
        desc->image.width = desc->image.height = side;
        desc->is_block = kinds[kind].is_block;
        for (i = 0; i < 2; i++) {
            texture_name(&images[i], 5u + i);
            images[i].is_plain = 1;
        }
        images[0].number_format = LIVERPOOL_NUMBER_UINT;
        if (kinds[kind].read_as == DXGI_FORMAT_BC5_UNORM) {
            /* (the bits of its one pick between two greens) */
            images[1].swizzle[1] = LIVERPOOL_SWIZZLE_ZERO;
        }
        /* Seen first, with nothing there; then written twice, as letters are added to a font */
        for (again = 0; again < 3; again++) {
            float pairs[4][2];
            memset(pairs, 0, sizeof(pairs));
            if (again != 0) {
                for (i = 0; i < 8; i++) {
                    const uint32_t word = kinds[kind].words[i / 4u][(i + again) % 4u];
                    texture_write((uint8_t*)(in + i), &word, 4);
                }
                for (i = 0; i < 4; i++) {
                    memcpy(pairs[i], kinds[kind].pairs[(i + again) % 4u], sizeof(pairs[i]));
                }
                dispatch_it(stamping, buffers, images, 1, 0, "whole numbers written");
            }
            describe(&draw, vertex[0], sampling, to);
            draw.vertex_offset = 7000;
            draw.stages[D3D12_PIPELINE_STAGE_PIXEL].images = &images[1];
            draw.stages[D3D12_PIPELINE_STAGE_PIXEL].image_count = 1;
            draw.stages[D3D12_PIPELINE_STAGE_PIXEL].samplers = &sampler;
            draw.stages[D3D12_PIPELINE_STAGE_PIXEL].sampler_count = 1;
            draw_it(&draw, "what was written as whole numbers");
            expect_pairs(to, readback, (const float(*)[2])pairs,
                         "a picture written as whole numbers and read as colours");
        }
    }
}

static void draw_dispatched(d3d12_shader_t* const* vertex, const d3d12_shader_t* pixel,
                            const d3d12_shader_t* sampling, const d3d12_shader_t* adding,
                            const d3d12_shader_t* writing, const d3d12_shader_t* halving,
                            ID3D12Resource* readback) {
    static const float pairs[4][2] = {{0.25f, 1.0f}, {0.5f, 0.0f}, {0.75f, 0.5f}, {1.0f, 0.25f}};
    static const float with_half[4][2] = {
        {0.375f, 1.125f}, {0.5f, 0.0f}, {1.0f, 0.75f}, {1.5f, 0.75f}};
    static uint32_t data_store[1024];
    static uint32_t want[256];
    const uint64_t to = COLOUR_ADDRESS + 0x3000000u;
    uint32_t* const in = (uint32_t*)(void*)(texture_memory + WORDS_PAGE * PAGE);
    uint32_t* const out = (uint32_t*)(void*)(texture_memory + (WORDS_PAGE + 1u) * PAGE + 256u);
    uint32_t* const more = (uint32_t*)(void*)(texture_memory + (WORDS_PAGE + 3u) * PAGE);
    uint32_t* const sizes = (uint32_t*)(void*)(texture_memory + (WORDS_PAGE + 4u) * PAGE + 16u);
    d3d12_draw_buffer_t buffers[2];
    d3d12_draw_image_t images[2];
    d3d12_draw_sampler_t sampler;
    d3d12_texture_desc_t* desc;
    d3d12_draw_t draw;
    uint32_t changed = 7777;
    uint32_t i;
    memset(buffers, 0, sizeof(buffers));
    memset(&sampler, 0, sizeof(sampler));
    memset(images, 0, sizeof(images));
    texture_is_there = 1;
    for (i = 0; i < 256; i++) {
        in[i] = i;
        out[i] = 1000;
        want[i] = 1000 + (i < 64 ? 2 * i : 0);
    }
    buffers[0].data = in;
    buffers[0].bytes = 256;
    buffers[1].data = out;
    buffers[1].bytes = 256;
    /* Twice, one after the other: the second is given what the first made */
    dispatch_it(adding, buffers, NULL, 0, 0, "words added to");
    dispatch_it(adding, buffers, NULL, 0, 0, "and again");
    expect_words(out, want, 256, readback, "words added to twice, and those beside them");
    check(out[1] == 1000, "the game's memory is as it was");
    /* The game writes beside them, in their page: its word comes, theirs stay */
    texture_write((uint8_t*)(out + 100), &changed, 4);
    want[100] = 7777;
    expect_words(out, want, 256, readback, "a word the game wrote beside what the GPU did");
    /* And over one of them */
    texture_write((uint8_t*)(out + 3), &changed, 4);
    want[3] = 7777;
    expect_words(out, want, 256, readback, "a word the game wrote over what the GPU did");
    /* A stretch that has some of it and more: one buffer from then on */
    buffers[0].data = out;
    buffers[1].data = out + 1000; /* on into the next page */
    for (i = 0; i < 64; i++) {
        want[i] = out[1000 + i] + want[i];
    }
    dispatch_it(adding, buffers, NULL, 0, 0, "written from what was written");
    expect_words(out + 1000, want, 64, readback, "written from what was written");
    /* A copy of the GPU's words is one of the GPU's */
    check(!d3d12_draws_copy(&draws, (uint64_t)(size_t)more, (uint64_t)(size_t)(out + 1000), 256),
          "what the GPU wrote is copied there");
    expect_words(more, want, 64, readback, "copied");
    d3d12_draws_fill(&draws, (uint64_t)(size_t)(more + 8), 16, 5);
    want[8] = want[9] = want[10] = want[11] = 5;
    expect_words(more, want, 64, readback, "filled");
    /* The data store: filled, and copied into memory that has no buffer yet; it is then a
     * dispatch's size */
    check(d3d12_draws_gds(&draws, data_store, sizeof(data_store)), "a data store");
    d3d12_draws_fill(&draws, (uint64_t)(size_t)(data_store + 4), 12, 1);
    check(
        !d3d12_draws_copy(&draws, (uint64_t)(size_t)sizes, (uint64_t)(size_t)(data_store + 4), 12),
        "the data store is copied there");
    sizes[0] = 0; /* what memory says is not looked at */
    buffers[0].data = in;
    buffers[1].data = more;
    for (i = 0; i < 64; i++) {
        want[i] += i;
    }
    dispatch_it(adding, buffers, NULL, 0, (uint64_t)(size_t)sizes, "a size the GPU wrote");
    expect_words(more, want, 64, readback, "a dispatch of a size the GPU wrote");

    /* An image of one picture, written and then sampled by a draw */
    for (i = 0; i < 4; i++) {
        memcpy(in + i, &pairs[i][0], 4);
        memcpy(in + 4 + i, &pairs[i][1], 4);
        texture_write((uint8_t*)(in + i), &pairs[i][0], 4);
        texture_write((uint8_t*)(in + 4 + i), &pairs[i][1], 4);
    }
    images[0].address = COLOUR_ADDRESS + 0x4000000u;
    images[0].width = images[0].height = 4;
    images[0].format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    images[0].number_format = LIVERPOOL_NUMBER_FLOAT;
    images[0].is_plain = 1;
    images[0].words[1] = 9;
    images[0].layer_count = images[0].mip_count = 1;
    for (i = 0; i < 4; i++) {
        images[0].swizzle[i] = (uint8_t)(LIVERPOOL_SWIZZLE_RED + i);
    }
    dispatch_it(writing, buffers, images, 1, 0, "an image written");
#define DRAW_WRITTEN(image, what)                                                                  \
    describe(&draw, vertex[0], sampling, to);                                                      \
    draw.vertex_offset = 7000;                                                                     \
    draw.stages[D3D12_PIPELINE_STAGE_PIXEL].images = (image);                                      \
    draw.stages[D3D12_PIPELINE_STAGE_PIXEL].image_count = 1;                                       \
    draw.stages[D3D12_PIPELINE_STAGE_PIXEL].samplers = &sampler;                                   \
    draw.stages[D3D12_PIPELINE_STAGE_PIXEL].sampler_count = 1;                                     \
    draw_it(&draw, what);                                                                          \
    expect_pairs(to, readback, pairs, what)
    DRAW_WRITTEN(images, "an image a shader wrote, sampled");

    /* One with two levels: the second written, from the first of it */
    desc = texture_plain(5, texture_memory + (WORDS_PAGE + 5u) * PAGE,
                         DXGI_FORMAT_R32G32B32A32_FLOAT, 128, 8, 8);
    desc->image.mip_count = 2;
    desc->levels[1].pitch = desc->levels[1].height = 4;
    desc->levels[1].offset = 1024;
    desc->bytes = 1024 + 256;
    memset(texture_memory + (WORDS_PAGE + 5u) * PAGE, 0, 1280);
    for (i = 0; i < 64; i++) {
        const float texel = (i & 7u) == 0 ? 0.25f : (i & 7u) == 1 ? 0.0f : (i & 7u) * 0.5f - 0.5f;
        memcpy(texture_memory + (WORDS_PAGE + 5u) * PAGE + i * 16u, &texel, 4);
    }
    for (i = 0; i < 2; i++) {
        texture_name(&images[i], 5);
        images[i].number_format = LIVERPOOL_NUMBER_FLOAT;
    }
    images[0].first_mip = 1;
    dispatch_it(halving, buffers, images, 2, 0, "a level made from the one before");
    describe(&draw, vertex[0], sampling, to);
    draw.vertex_offset = 7000;
    draw.stages[D3D12_PIPELINE_STAGE_PIXEL].images = images;
    draw.stages[D3D12_PIPELINE_STAGE_PIXEL].image_count = 1;
    draw.stages[D3D12_PIPELINE_STAGE_PIXEL].samplers = &sampler;
    draw.stages[D3D12_PIPELINE_STAGE_PIXEL].sampler_count = 1;
    draw_it(&draw, "that level sampled");
    expect_pairs(to, readback, with_half, "a level made from the one before");
    /* Vertices and indices the GPU wrote: the whole target's, in order */
    {
        test_vertex_t* const vertices =
            (test_vertex_t*)(void*)(texture_memory + (WORDS_PAGE + 6u) * PAGE);
        uint32_t* const indices = (uint32_t*)(void*)(texture_memory + (WORDS_PAGE + 7u) * PAGE);
        d3d12_vertex_attribute_t moved[3];
        memset(texture_memory + (WORDS_PAGE + 6u) * PAGE, 0, 2u * PAGE);
        buffers[0].data = &vertex_memory[7000];
        buffers[1].data = vertices;
        dispatch_it(adding, buffers, NULL, 0, 0, "vertices written");
        for (i = 0; i < 64; i++) {
            uint32_t index = i < 4 ? i : 0;
            texture_write((uint8_t*)(in + i), &index, 4);
        }
        buffers[0].data = in;
        buffers[1].data = indices;
        dispatch_it(adding, buffers, NULL, 0, 0, "indices written");
        describe(&draw, vertex[0], sampling, to + 0x10000u);
        memcpy(moved, attributes, sizeof(moved));
        for (i = 0; i < 2; i++) {
            moved[i].address =
                moved[i].address - (uint64_t)(size_t)vertex_memory + (uint64_t)(size_t)vertices;
            moved[i].size = 256;
        }
        draw.attributes = moved;
        draw.indices = indices;
        draw.index_size = 4;
        draw.stages[D3D12_PIPELINE_STAGE_PIXEL].images = images;
        draw.stages[D3D12_PIPELINE_STAGE_PIXEL].image_count = 1;
        draw.stages[D3D12_PIPELINE_STAGE_PIXEL].samplers = &sampler;
        draw.stages[D3D12_PIPELINE_STAGE_PIXEL].sampler_count = 1;
        draw_it(&draw, "drawn with vertices and indices the GPU wrote");
        expect_pairs(to + 0x10000u, readback, with_half,
                     "drawn with vertices and indices the GPU wrote");
    }
    /* The texture with levels drawn into, a quarter of its first: the rest is as it was */
    put_quarter(6410, 0, 0.625f);
    describe(&draw, vertex[0], pixel, desc->address);
    draw.vertex_offset = 6410;
    draw.targets[0].width = draw.targets[0].height = 8;
    draw_it(&draw, "a texture with levels drawn into");
    {
        d3d12_drawn_target_t* const target = d3d12_draws_target_at(&draws, desc->address);
        uint32_t row_pitch = 0;
        const uint8_t* const pixels = target ? look(&target->image, readback, &row_pitch) : NULL;
        float texels[2] = {0.0f, 0.0f};
        if (pixels) {
            memcpy(&texels[0], pixels + (size_t)row_pitch * 7u + 3u * 16u, 4);
            memcpy(&texels[1], pixels + (size_t)row_pitch * 7u + 5u * 16u, 4);
            ID3D12Resource_Unmap(readback, 0, NULL);
        }
        check(texels[0] == 0.625f && texels[1] == 2.0f, "a target starts as the texture there");
    }
#undef DRAW_WRITTEN
}

/* Textures of memory a shader wrote as a buffer: untiled by the GPU */
static void draw_untiled(d3d12_shader_t* const* vertex, const d3d12_shader_t* sampling,
                         const d3d12_shader_t* adding, ID3D12Resource* readback) {
    static const struct {
        const char* name;
        uint16_t format;
        uint32_t bytes; /* a texel's */
        int is_tiled;
        int is_turned;
    } kinds[6] = {{"8 bits, in tiles", DXGI_FORMAT_R8_UNORM, 1, 1, 0},
                  {"16 bits, in tiles", DXGI_FORMAT_R8G8_UNORM, 2, 1, 0},
                  {"32 bits, in tiles", DXGI_FORMAT_R8G8B8A8_UNORM, 4, 1, 0},
                  {"32 bits, in rows", DXGI_FORMAT_R8G8B8A8_UNORM, 4, 0, 0},
                  {"16 bits turned, in tiles", DXGI_FORMAT_B5G5R5A1_UNORM, 2, 1, 1},
                  {"16 bits turned, in rows", DXGI_FORMAT_B5G5R5A1_UNORM, 2, 0, 1}};
    static const uint32_t nought[64] = {0};
    uint32_t* const from = (uint32_t*)(void*)(texture_memory + 20u * PAGE);
    uint64_t to = COLOUR_ADDRESS + 0x6000000u;
    d3d12_draw_sampler_t sampler;
    unsigned kind;
    memset(&sampler, 0, sizeof(sampler));
    for (kind = 0; kind < 6; kind++) {
        const uint32_t bytes = kinds[kind].bytes;
        uint8_t* const memory = texture_memory + (21u + kind) * PAGE;
        static uint8_t tiled[256];
        static uint16_t numbers[64];
        static uint16_t places[64];
        d3d12_texture_desc_t* const desc =
            texture_plain(6, memory, kinds[kind].format, bytes * 8u, 8, 8);
        d3d12_draw_buffer_t buffers[2];
        d3d12_draw_image_t image;
        d3d12_draw_t draw;
        float pairs[4][2];
        detile_t tiling;
        detile_level_t level;
        uint32_t i;
        printf("d3d12_draws_test: a texture a shader wrote, %s\n", kinds[kind].name);
        desc->is_turned = (uint8_t)kinds[kind].is_turned;
        /* Read before, as the game has it: nought */
        texture_write(memory, nought, 256);
        texture_name(&image, 6);
        image.words[0] = kind; /* another descriptor each time */
        if (kinds[kind].is_tiled) {
            desc->is_tiled = 1;
            desc->tiling[0] = desc->tiling[1] = desc->tiling[2] = 1;
        }
#define DRAW_UNTILED(what)                                                                         \
    to += 0x10000u;                                                                                \
    describe(&draw, vertex[0], sampling, to);                                                      \
    draw.vertex_offset = 7000;                                                                     \
    draw.stages[D3D12_PIPELINE_STAGE_PIXEL].images = &image;                                       \
    draw.stages[D3D12_PIPELINE_STAGE_PIXEL].image_count = 1;                                       \
    draw.stages[D3D12_PIPELINE_STAGE_PIXEL].samplers = &sampler;                                   \
    draw.stages[D3D12_PIPELINE_STAGE_PIXEL].sampler_count = 1;                                     \
    draw_it(&draw, what)
        DRAW_UNTILED("a texture before a shader writes it");
        expect_pairs(to, readback, texel_nothing, "a texture before a shader writes it");
        /* The same four columns for every size of texel: its first bytes */
        for (i = 0; i < 64; i++) {
            numbers[i] = (uint16_t)i;
            places[i] = (uint16_t)i;
        }
        if (kinds[kind].is_tiled) {
            uint8_t whole[256];
            uint8_t rows[256];
            memset(&level, 0, sizeof(level));
            level.pitch = level.height = 8;
            check(detile_init(&tiling, bytes * 8u, 0, desc->tiling, 0), "a tiling");
            /* Where each is, by its number: the first byte of each texel */
            memset(whole, 0, sizeof(whole));
            for (i = 0; i < 64; i++) {
                whole[i * bytes] = (uint8_t)i;
            }
            detile_slice(&tiling, &level, 0, whole, 64u * bytes, 8, 8, rows, 8u * bytes);
            for (i = 0; i < 64; i++) {
                places[i] = rows[i * bytes];
            }
        }
        for (i = 0; i < 64; i++) {
            const uint32_t texel = kinds[kind].is_turned ? turned_texels[(numbers[i] & 7u) / 2u]
                                                         : texel_of((numbers[i] & 7u) / 2u);
            memcpy(tiled + (size_t)places[i] * bytes, &texel, bytes);
        }
        texture_write((uint8_t*)from, tiled, 256);
        memset(buffers, 0, sizeof(buffers));
        buffers[0].data = from;
        buffers[1].data = memory;
        buffers[0].bytes = buffers[1].bytes = 256;
        dispatch_it(adding, buffers, NULL, 0, 0, "a texture's memory written");
        memcpy(pairs, kinds[kind].is_turned ? turned_pairs : texel_pairs, sizeof(pairs));
        for (i = 0; i < 4 && bytes == 1; i++) {
            pairs[i][1] = 0.0f;
        }
        DRAW_UNTILED("a texture a shader wrote");
        expect_pairs(to, readback, pairs, "a texture a shader wrote as a buffer");
        /* Then the game writes its first two columns, beside what is left of the shader's */
        for (i = 0; i < 64; i++) {
            const uint32_t white = 0xffffffffu;
            if ((i & 7u) < 2u) {
                texture_write(memory + (size_t)places[i] * bytes, &white, bytes);
            }
        }
        pairs[0][0] = 1.0f;
        pairs[0][1] = bytes == 1 ? 0.0f : 1.0f;
        DRAW_UNTILED("a texture a shader and the game wrote");
        if (bytes == 4u) {
            /* A word is the least the two are told apart by */
            expect_pairs(to, readback, pairs, "a texture a shader and the game wrote");
        }
#undef DRAW_UNTILED
    }
}

/* --- The game's textures, put in rows by the GPU --- */

#define TILES_BYTES (12u * 1024u * 1024u)
#define TILES_READBACK (4u * 1024u * 1024u)

static uint32_t tiles_seed = 77;
static uint32_t tiles_pick(uint32_t below) {
    tiles_seed = tiles_seed * 1664525u + 1013904223u;
    return (tiles_seed >> 8) % below;
}

static void draw_tiled(void) {
    static const struct {
        uint32_t bits;
        uint16_t format;
        uint8_t is_block;
    } kinds[7] = {{8, DXGI_FORMAT_R8_UNORM, 0},
                  {16, DXGI_FORMAT_R8G8_UNORM, 0},
                  {32, DXGI_FORMAT_R8G8B8A8_UNORM, 0},
                  {64, DXGI_FORMAT_R16G16B16A16_FLOAT, 0},
                  {128, DXGI_FORMAT_R32G32B32A32_FLOAT, 0},
                  {64, DXGI_FORMAT_BC1_UNORM, 1},
                  {16, DXGI_FORMAT_B5G5R5A1_UNORM, 0}}; /* turned */
    static const uint32_t pipes[3] = {4, 10, 12};
    static d3d12_draw_image_t image;
    uint8_t* const memory = (uint8_t*)malloc(TILES_BYTES);
    uint8_t* const rows = (uint8_t*)malloc(TILES_READBACK);
    ID3D12Resource* const back = readback_create(&draws.device, TILES_READBACK);
    const uint32_t untiled = draws.textures.untiled;
    const uint32_t untile_most = draws.untile_most;
    uint32_t from_second = 0;
    uint32_t by_layers = 0;
    uint32_t wanted = 0;
    uint32_t compared = 0;
    uint32_t round;
    uint32_t i;
    texture_is_there = 1;
    check(memory && rows && back, "memory for tiled textures");
    for (i = 0; memory && i < TILES_BYTES; i++) {
        memory[i] = (uint8_t)tiles_pick(256);
    }
    for (round = 0; round < 140 && !failures; round++) {
        const unsigned kind = round % 7u;
        const uint32_t bits = kinds[kind].bits;
        const uint32_t texels = kinds[kind].is_block ? 4u : 1u;
        const int is_macro = round % 3u != 0;
        uint32_t layers = 1u + tiles_pick(3u);
        const uint32_t mips = is_macro ? 1u + tiles_pick(2u) : 1u;
        d3d12_texture_desc_t* const desc =
            texture_plain(7, memory + tiles_pick(64) * 256u, kinds[kind].format, bits, 8, 8);
        uint64_t end = 0;
        const uint8_t* all;
        uint64_t all_bytes;
        d3d12_image_t* made = NULL;
        ID3D12GraphicsCommandList* list;
        int needs_submit = 0;
        detile_t tiling;
        uint32_t mip;
        uint32_t layer;
        desc->is_tiled = 1;
        desc->is_macro_tiled = (uint8_t)is_macro;
        desc->is_block = kinds[kind].is_block;
        desc->is_turned = kind == 6;
        desc->bank_swizzle = (uint8_t)(is_macro ? tiles_pick(16) : 0);
        desc->tiling[0] = desc->tiling[2] = 1;
        desc->tiling[1] = tiles_pick(3);
        if (is_macro) {
            desc->tiling[4] = 4; /* thin, in two dimensions */
            desc->tiling[5] = pipes[tiles_pick(3)];
            desc->tiling[6] = 1u << tiles_pick(4);
            desc->tiling[7] = 1u << tiles_pick(4);
            desc->tiling[9] = 1u + tiles_pick(4);
            desc->tiling[8] = 1u << desc->tiling[9];
            desc->tiling[10] = 64u << tiles_pick(7);
            desc->tiling[11] = 1u << tiles_pick(3);
        }
        if (!detile_init(&tiling, bits, is_macro, desc->tiling, desc->bank_swizzle)) {
            continue;
        }
        tiling.is_turned = desc->is_turned;
        desc->image.width = (100u + tiles_pick(150)) * texels;
        desc->image.height = (100u + tiles_pick(150)) * texels;
        desc->image.mip_count = (uint8_t)mips;
        desc->image.depth_or_layers = (uint16_t)layers;
        for (mip = 0; mip < mips; mip++) {
            const uint32_t across = is_macro ? tiling.macro_pitch : 8u;
            const uint32_t down = is_macro ? tiling.macro_height : 8u;
            const uint32_t width = (desc->image.width / texels) >> mip;
            const uint32_t height = (desc->image.height / texels) >> mip;
            desc->levels[mip].pitch = (width + 1u + across - 1u) / across * across;
            desc->levels[mip].height = (height + 1u + down - 1u) / down * down;
            desc->levels[mip].offset = (uint32_t)end;
            end +=
                (uint64_t)desc->levels[mip].pitch * desc->levels[mip].height * (bits / 8u) * layers;
            end = (end + 65535u) & ~(uint64_t)65535u;
        }
        desc->bytes = (uint32_t)end;
        if (end > TILES_BYTES - 64u * 256u) {
            continue;
        }
        all = (const uint8_t*)(size_t)desc->address;
        all_bytes = desc->bytes;
        /* Every other one of several layers begins at its second, as a target can: where each has
         * its part of every pipe and bank to itself, as all of the console's have */
        if (mips == 1 && layers > 1 &&
            (!is_macro || desc->levels[0].pitch * desc->levels[0].height * (bits / 8u) %
                                  (256u * tiling.num_pipes * tiling.num_banks) ==
                              0)) {
            desc->levels[0].layer_bytes =
                desc->levels[0].pitch * desc->levels[0].height * (bits / 8u);
            if (round & 1u) {
                desc->first_layer = 1;
                desc->address += desc->levels[0].layer_bytes;
                desc->bytes -= desc->levels[0].layer_bytes;
                desc->image.depth_or_layers = (uint16_t)(--layers);
                from_second++;
            }
        }
        /* And half of them are too large to be copied whole */
        draws.untile_most = desc->levels[0].layer_bytes != 0 && round % 4u < 2u
                                ? desc->levels[0].layer_bytes
                                : untile_most;
        by_layers += draws.untile_most < desc->bytes;
        texture_name(&image, 7);
        image.words[0] = desc->address;
        image.words[2] = 1000u + round;
        list = d3d12_draws_list(&draws);
        for (i = 0; i < 8 && !made; i++) {
            made = d3d12_textures_get(&draws.textures, &draws.device, list, &draws.stream,
                                      image.words, draws.frame, 0, &needs_submit);
            if (!made && needs_submit) {
                d3d12_draws_submit(&draws);
                list = d3d12_draws_list(&draws);
            }
        }
        check(made != NULL, "a tiled texture");
        wanted += desc->bytes >= 32u * 1024u ? mips * layers : 0u;
        for (layer = 0; made && layer < layers; layer++) {
            for (mip = 0; mip < mips; mip++) {
                D3D12_PLACED_SUBRESOURCE_FOOTPRINT placed;
                detile_level_t level;
                D3D12_RANGE range;
                void* mapped = NULL;
                uint32_t width = desc->image.width >> mip;
                uint32_t height = desc->image.height >> mip;
                uint32_t y;
                uint32_t wrong = 0;
                width = (width + texels - 1u) / texels;
                height = (height + texels - 1u) / texels;
                list = d3d12_draws_list(&draws);
                if (d3d12_image_copy_out(made, &draws.device, list, mip, layer, back, 0, &placed) ==
                    0) {
                    check(0, "a level copied out");
                    continue;
                }
                d3d12_device_wait(&draws.device, d3d12_draws_submit(&draws));
                memset(&level, 0, sizeof(level));
                level.pitch = desc->levels[mip].pitch;
                level.height = desc->levels[mip].height;
                level.offset = desc->levels[mip].offset;
                detile_slice(&tiling, &level, desc->first_layer + layer, all, all_bytes, width,
                             height, rows, width * (bits / 8u));
                range.Begin = 0;
                range.End = (SIZE_T)placed.Footprint.RowPitch * height;
                if (FAILED(ID3D12Resource_Map(back, 0, &range, &mapped)) || !mapped) {
                    check(0, "a level looked at");
                    continue;
                }
                for (y = 0; y < height; y++) {
                    wrong +=
                        memcmp((const uint8_t*)mapped + (size_t)y * placed.Footprint.RowPitch,
                               rows + (size_t)y * width * (bits / 8u), width * (bits / 8u)) != 0;
                }
                ID3D12Resource_Unmap(back, 0, NULL);
                if (wrong) {
                    printf("d3d12_draws_test: round %u, %u bits, level %u of layer %u: %u of %u "
                           "rows differ\n",
                           (unsigned)round, (unsigned)bits, (unsigned)mip, (unsigned)layer,
                           (unsigned)wrong, (unsigned)height);
                }
                check(wrong == 0, "the GPU's rows are the CPU's");
                compared++;
            }
        }
        /* Another in the same place the next time */
        d3d12_textures_gone(&draws.textures, desc->address, desc->bytes);
        d3d12_draws_frame(&draws);
    }
    printf("d3d12_draws_test: %u levels compared, %u put in rows by the GPU\n", (unsigned)compared,
           (unsigned)(draws.textures.untiled - untiled));
    draws.untile_most = untile_most;
    check(compared > 60u, "tiled textures were compared");
    check(from_second > 8u && by_layers > 5u, "some from their second layer, some layer by layer");
    check(draws.textures.untiled - untiled >= wanted, "the GPU untiled those it should");
    if (back) {
        d3d12_device_wait(&draws.device, d3d12_draws_submit(&draws));
        ID3D12Resource_Release(back);
    }
    free(rows);
    free(memory);
}

/* --- Textures drawn into a part at a time --- */

#define LAYERED_PAGE 40u
#define LAYERED_SIDE 16u

static const d3d12_shader_t* layered_shader;
static const d3d12_shader_t* whole_layered_shader;
static const d3d12_shader_t* volume_shader;
static const d3d12_shader_t* volume_writing_shader;
static int expects_volume;                    /* expect_layers reads a volume */
static const d3d12_shader_t* layering_shader; /* a vertex shader that says which layer */
static uint64_t layered_to;

/* The layers and levels @at says, a quarter each, sampled from @image: @reds are there */
static void expect_layers(d3d12_shader_t* const* vertex, d3d12_draw_image_t* image,
                          const float (*at)[2], const float* reds, ID3D12Resource* readback,
                          const char* what) {
    d3d12_draw_sampler_t sampler;
    d3d12_draw_t draw;
    uint32_t wrong = 0;
    uint32_t row_pitch = 0;
    const d3d12_drawn_target_t* target;
    const uint8_t* pixels;
    unsigned i;
    unsigned corner;
    memset(&sampler, 0, sizeof(sampler));
    sampler.words[0] = (uint64_t)0xfffu << 44; /* no least detailed level but the image's */
    sampler.words[1] = 1u << 26;               /* the nearest */
    layered_to += 0x10000u;
    for (i = 0; i < 4; i++) {
        put_quarter(6500 + i * 4u, i, at[i][0]);
        for (corner = 0; corner < 4; corner++) {
            vertex_memory[6500 + i * 4u + corner].colour[1] = at[i][1];
        }
        describe(&draw, vertex[0],
                 expects_volume                                  ? volume_shader
                 : image->number_format == LIVERPOOL_NUMBER_UINT ? whole_layered_shader
                                                                 : layered_shader,
                 layered_to);
        draw.vertex_offset = 6500 + i * 4u;
        draw.stages[D3D12_PIPELINE_STAGE_PIXEL].images = image;
        draw.stages[D3D12_PIPELINE_STAGE_PIXEL].image_count = 1;
        draw.stages[D3D12_PIPELINE_STAGE_PIXEL].samplers = &sampler;
        draw.stages[D3D12_PIPELINE_STAGE_PIXEL].sampler_count = 1;
        draw_it(&draw, what);
    }
    target = d3d12_draws_target_at(&draws, layered_to);
    pixels = target ? look((d3d12_image_t*)&target->image, readback, &row_pitch) : NULL;
    check(pixels != NULL, what);
    for (i = 0; pixels && i < 4; i++) {
        float red;
        memcpy(&red, pixels + (size_t)row_pitch * 5u + (i * TARGET_SIZE / 4u + 1u) * 16u, 4);
        if (red - reds[i] > 0.0001f || reds[i] - red > 0.0001f) {
            printf("d3d12_draws_test: %s: layer %g, level %g is %g, not %g\n", what, at[i][0],
                   at[i][1], red, reds[i]);
            wrong++;
        }
    }
    check(wrong == 0, what);
    if (pixels) {
        ID3D12Resource_Unmap(readback, 0, NULL);
    }
}

static uint16_t part_format = DXGI_FORMAT_R32G32B32A32_FLOAT;

/* All of the target at @address, @side wide, of @red */
static void draw_part(d3d12_shader_t* const* vertex, const d3d12_shader_t* pixel, uint64_t address,
                      uint32_t side, float red, const char* what) {
    d3d12_draw_t draw;
    unsigned i;
    for (i = 0; i < 4; i++) {
        test_vertex_t* const at = &vertex_memory[6540 + i];
        at->position[0] = (i >> 1) ? 1.0f : -1.0f;
        at->position[1] = (i & 1) ? 1.0f : -1.0f;
        at->colour[0] = red;
        at->colour[1] = 0.5f;
        at->colour[2] = 0.0f;
        at->colour[3] = 1.0f;
    }
    describe(&draw, vertex[0], pixel, address);
    draw.vertex_offset = 6540;
    draw.targets[0].width = draw.targets[0].height = side;
    draw.key.target_formats[0] = part_format;
    draw.key.target_number_formats[0] =
        part_format == DXGI_FORMAT_R16_UNORM ? LIVERPOOL_NUMBER_UNORM : LIVERPOOL_NUMBER_FLOAT;
    draw.viewports[0].y = draw.viewports[0].width = (float)side;
    draw.viewports[0].height = -(float)side;
    draw.viewports[0].scissor_width = draw.viewports[0].scissor_height = side;
    draw_it(&draw, what);
}

/* Layers @first to @last of the target at @address, @layer_bytes apart, in one draw: all of each of
 * its red. With @is_depth, of the depth there, half way, all cleared to one before. */
static uint32_t at_once_side = LAYERED_SIDE;
static uint16_t at_once_depth = DXGI_FORMAT_D32_FLOAT;
static uint32_t at_once_slot; /* how memory has it is known, and nothing is cleared */

static void draw_at_once(const d3d12_shader_t* pixel, uint64_t address, uint32_t layer_bytes,
                         uint32_t first, uint32_t last, const float* reds, int is_depth,
                         const char* what) {
    static uint16_t indices[20];
    d3d12_draw_t draw;
    uint32_t layer;
    uint32_t i;
    for (layer = 0; layer < 4; layer++) {
        for (i = 0; i < 4; i++) {
            test_vertex_t* const at = &vertex_memory[6560 + layer * 4u + i];
            at->position[0] = (i >> 1) ? 1.0f : -1.0f;
            at->position[1] = (i & 1) ? 1.0f : -1.0f;
            at->colour[0] = reds[layer];
            at->colour[1] = at->colour[2] = 0.0f;
            at->colour[3] = (float)layer;
            indices[layer * 5u + i] = (uint16_t)(layer * 4u + i);
        }
        indices[layer * 5u + 4u] = 0xffffu;
    }
    describe(&draw, layering_shader, pixel, is_depth ? layered_to + 0x10000u : address);
    draw.vertex_offset = 6560;
    draw.key.strip_cut = D3D12_PIPELINE_STRIP_CUT_16;
    draw.indices = indices + first * 5u;
    draw.index_size = 2;
    draw.vertex_count = (last - first + 1u) * 5u;
    draw.targets[0].width = draw.targets[0].height = at_once_side;
    draw.targets[0].layers = 4;
    draw.targets[0].layer_bytes = is_depth ? 4096u : layer_bytes;
    if (is_depth) {
        draw.key.depth_format = at_once_depth;
        draw.key.depth_present = 1;
        draw.key.depth_control = (1u << 1) | (1u << 2) | (7u << 4);
        draw.depth.address = address;
        draw.depth.width = draw.depth.height = at_once_side;
        draw.depth.layers = 4;
        draw.depth.layer_bytes = 1;
        draw.depth_clears = at_once_slot ? 0 : D3D12_DRAW_CLEAR_DEPTH;
        draw.depth_clear_value = 1.0f;
        draw.depth.memory_slot = at_once_slot;
    } else {
        draw.targets[0].memory_slot = at_once_slot;
    }
    draw.viewports[0].y = draw.viewports[0].width = (float)at_once_side;
    draw.viewports[0].height = -(float)at_once_side;
    draw.viewports[0].scissor_width = draw.viewports[0].scissor_height = at_once_side;
    draw_it(&draw, what);
}

/* Four layers in rows at @memory, as texture @number and, from layer @first on, as the target
 * whose memory slot has @target_number */
static void layers_lie(uint8_t* memory, unsigned number, unsigned target_number, uint32_t first,
                       uint16_t format, uint32_t bits) {
    const uint32_t layer_bytes = LAYERED_SIDE * LAYERED_SIDE * bits / 8u;
    d3d12_texture_desc_t* desc =
        texture_plain(number, memory, format, bits, LAYERED_SIDE, LAYERED_SIDE);
    desc->image.depth_or_layers = 4;
    desc->levels[0].layer_bytes = layer_bytes;
    desc->bytes = 4u * layer_bytes;
    texture_descs[target_number] = *desc;
    desc = &texture_descs[target_number];
    desc->address += (uint64_t)first * layer_bytes;
    desc->bytes -= first * layer_bytes;
    desc->image.depth_or_layers = (uint16_t)(4u - first);
    desc->first_layer = first;
}

/* What memory has under layers that are drawn into, at once and by themselves, and what was drawn
 * into them the other way */
static void draw_layers_over_memory(d3d12_shader_t* const* vertex, const d3d12_shader_t* pixel,
                                    const d3d12_shader_t* adding, ID3D12Resource* readback) {
    static const float layers_at[4][2] = {{0, 0}, {1, 0}, {2, 0}, {3, 0}};
    static const float had[4] = {0.1875f, 0.3125f, 0.4375f, 0.5625f};
    static const float wrote[4] = {0.28125f, 0.40625f, 0.53125f, 0.65625f};
    float reds[4] = {0.125f, 0.25f, 0.375f, 0.5f};
    float want[4];
    d3d12_draw_image_t image;
    d3d12_draw_buffer_t buffers[2];
    unsigned round;
    uint32_t i;
    texture_is_there = 1;
    memset(buffers, 0, sizeof(buffers));
    for (round = 0; round < 3; round++) {
        uint8_t* const memory = texture_memory + (80u + 5u * round) * PAGE;
        const uint64_t base = (uint64_t)(size_t)memory;
        const int is_depth = round == 2;
        const uint32_t layer_bytes = LAYERED_SIDE * LAYERED_SIDE * (is_depth ? 4u : 16u);
        for (i = 0; i < 4u * LAYERED_SIDE * LAYERED_SIDE; i++) {
            memcpy(memory + (size_t)i * (layer_bytes / (LAYERED_SIDE * LAYERED_SIDE)),
                   &had[i / (LAYERED_SIDE * LAYERED_SIDE)], 4);
        }
        memcpy(want, had, sizeof(want));
        layers_lie(memory, 8, is_depth ? 11 : 7, 0,
                   is_depth ? DXGI_FORMAT_R32_FLOAT : DXGI_FORMAT_R32G32B32A32_FLOAT,
                   is_depth ? 32u : 128u);
        texture_name(&image, 8);
        image.number_format = LIVERPOOL_NUMBER_FLOAT;
        image.layer_count = 4;
        at_once_slot = is_depth ? D3D12_DRAW_SLOT_DEPTH : 1u;
        if (round == 1) {
            /* One by itself first: it is newer than memory when all of them are drawn into */
            want[1] = 0.8125f;
            draw_part(vertex, pixel, base + layer_bytes, LAYERED_SIDE, want[1], "one of memory's");
        }
        draw_at_once(pixel, base, layer_bytes, 3, 3, reds, is_depth, "the last, over memory");
        want[3] = is_depth ? 0.5f : reds[3];
        layered_to += is_depth ? 0x10000u : 0u;
        expect_layers(vertex, &image, layers_at, want, readback,
                      is_depth ? "layers of depth over memory" : "layers over memory");
        if (is_depth) {
            at_once_slot = 0;
            continue;
        }
        /* A quarter of the third by itself, whose memory is known as well: the rest of it is
         * what was drawn with the others */
        draw_at_once(pixel, base, layer_bytes, 2, 2, reds, 0, "the third");
        want[2] = reds[2];
        layers_lie(memory, 8, 7, 2, DXGI_FORMAT_R32G32B32A32_FLOAT, 128);
        {
            d3d12_draw_t draw;
            put_quarter(6590, 0, 0.0625f);
            describe(&draw, vertex[0], pixel, base + 2u * layer_bytes);
            draw.vertex_offset = 6590;
            draw.targets[0].memory_slot = 1;
            draw.targets[0].width = draw.targets[0].height = LAYERED_SIDE;
            draw_it(&draw, "a quarter of the third by itself");
        }
        expect_layers(vertex, &image, layers_at, want, readback,
                      "a layer by itself has what was drawn with the others, not memory");
        layers_lie(memory, 8, 7, 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 128);
        /* One that a shader writes as a buffer: the others stay as they were drawn */
        {
            static const float filled = 0.9375f;
            uint32_t word;
            memcpy(&word, &filled, 4);
            buffers[0].data = texture_memory + 95u * PAGE;
            buffers[0].bytes = 256;
            buffers[1].data = memory + layer_bytes;
            buffers[1].bytes = 256;
            dispatch_it(adding, buffers, NULL, 0, 0, "a layer written as a buffer");
            d3d12_draws_fill(&draws, base + layer_bytes, layer_bytes, word);
            want[1] = filled;
        }
        reds[0] = 0.6875f;
        want[0] = reds[0];
        draw_at_once(pixel, base, layer_bytes, 0, 0, reds, 0, "the first, after that");
        expect_layers(vertex, &image, layers_at, want, readback,
                      "a layer written as a buffer, and the others as they were");
        /* And the game's own write, which is all of them again */
        for (i = 0; i < 4u * LAYERED_SIDE * LAYERED_SIDE; i++) {
            texture_write(memory + (size_t)i * 16u, &wrote[i / (LAYERED_SIDE * LAYERED_SIDE)], 4);
        }
        memcpy(want, wrote, sizeof(want));
        want[2] = reds[2];
        draw_at_once(pixel, base, layer_bytes, 2, 2, reds, 0, "the third, after the game's write");
        expect_layers(vertex, &image, layers_at, want, readback, "layers the game wrote since");
        at_once_slot = 0;
    }
    texture_descs[7].bytes = 0;
    texture_descs[11].bytes = 0;
}

static void draw_layered(d3d12_shader_t* const* vertex, const d3d12_shader_t* pixel,
                         ID3D12Resource* readback) {
    static const float layers_at[4][2] = {{0, 0}, {1, 0}, {2, 0}, {3, 0}};
    uint8_t* const memory = texture_memory + (LAYERED_PAGE + 12u) * PAGE;
    const uint64_t base = (uint64_t)(size_t)memory;
    float reds[4] = {0.125f, 0.25f, 0.375f, 0.5f};
    float same[4];
    d3d12_texture_desc_t* desc;
    d3d12_draw_image_t image;
    d3d12_draw_image_t plain;
    d3d12_draw_t draw;
    uint32_t i;
    memset(memory, 0, 5u * PAGE);
    desc =
        texture_plain(8, memory, DXGI_FORMAT_R32G32B32A32_FLOAT, 128, LAYERED_SIDE, LAYERED_SIDE);
    desc->image.depth_or_layers = 4;
    desc->levels[0].layer_bytes = 4096;
    desc->bytes = 4u * 4096u;
    texture_name(&image, 8);
    image.number_format = LIVERPOOL_NUMBER_FLOAT;
    image.layer_count = 4;
    draw_at_once(pixel, base, 4096, 0, 3, reds, 0, "four layers in one draw");
    expect_layers(vertex, &image, layers_at, reds, readback, "four layers drawn into at once");
    /* One by itself, and then all of them again but only one drawn */
    reds[2] = 0.75f;
    draw_part(vertex, pixel, base + 2u * 4096u, LAYERED_SIDE, reds[2], "the third by itself");
    expect_layers(vertex, &image, layers_at, reds, readback, "one of them drawn by itself");
    reds[1] = 0.875f;
    draw_at_once(pixel, base, 4096, 1, 1, reds, 0, "the second, of all");
    expect_layers(vertex, &image, layers_at, reds, readback, "what was drawn by itself is kept");
    /* A quarter of one by itself: the rest of it is what was drawn with the others */
    put_quarter(6590, 0, 0.0625f);
    describe(&draw, vertex[0], pixel, base + 4096u);
    draw.vertex_offset = 6590;
    draw.targets[0].width = draw.targets[0].height = LAYERED_SIDE;
    draw_it(&draw, "a quarter of the second by itself");
    expect_layers(vertex, &image, layers_at, reds, readback, "and what was drawn with the others");
    /* A texture that begins at a layer */
    draw_at_once(pixel, base, 4096, 3, 3, reds, 0, "the last, of all");
    desc = texture_plain(9, memory + 3u * 4096u, DXGI_FORMAT_R32G32B32A32_FLOAT, 128, LAYERED_SIDE,
                         LAYERED_SIDE);
    texture_name(&plain, 9);
    plain.number_format = LIVERPOOL_NUMBER_FLOAT;
    plain.is_plain = 1;
    same[0] = same[1] = same[2] = same[3] = reds[3];
    expect_layers(vertex, &plain, layers_at, same, readback, "a texture that begins at a layer");
    /* A shader that does not say which layer draws into the first alone */
    describe(&draw, vertex[0], pixel, base);
    for (i = 0; i < 4; i++) {
        vertex_memory[6540 + i].colour[0] = 0.6875f;
    }
    draw.vertex_offset = 6540;
    draw.targets[0].width = draw.targets[0].height = LAYERED_SIDE;
    draw.targets[0].layers = 4;
    draw.targets[0].layer_bytes = 4096;
    draw_it(&draw, "no layer said");
    reds[0] = 0.6875f;
    expect_layers(vertex, &image, layers_at, reds, readback, "the first alone, no layer said");
    /* Depth */
    desc = texture_plain(10, memory + 4u * PAGE, DXGI_FORMAT_R32_FLOAT, 32, LAYERED_SIDE,
                         LAYERED_SIDE);
    desc->image.depth_or_layers = 4;
    desc->levels[0].layer_bytes = 1024;
    desc->bytes = 4096;
    draw_at_once(pixel, desc->address, 1, 1, 2, reds, 1, "two layers of depth");
    layered_to += 0x10000u;
    texture_name(&image, 10);
    image.number_format = LIVERPOOL_NUMBER_FLOAT;
    image.layer_count = 4;
    reds[0] = reds[3] = 1.0f;
    reds[1] = reds[2] = 0.5f;
    expect_layers(vertex, &image, layers_at, reds, readback, "layers of depth drawn into at once");
}

/* Layers of depth with a stencil, of 32 bits and of 16: each is sampled as a texture of its own */
static void draw_split(d3d12_shader_t* const* vertex, const d3d12_shader_t* pixel,
                       ID3D12Resource* readback) {
    static const float layers_at[4][2] = {{0, 0}, {1, 0}, {2, 0}, {3, 0}};
    static const uint32_t bits[2] = {32, 16};
    uint8_t* const memory = texture_memory + (LAYERED_PAGE + 18u) * PAGE;
    unsigned kind;
    for (kind = 0; kind < 2; kind++) {
        uint8_t* const at = memory + kind * 2u * PAGE;
        d3d12_texture_desc_t* desc =
            texture_plain(8, at, kind ? DXGI_FORMAT_R16_UNORM : DXGI_FORMAT_R32_FLOAT, bits[kind],
                          LAYERED_SIDE, LAYERED_SIDE);
        d3d12_draw_image_t image;
        d3d12_draw_t draw;
        float depths[4];
        float stencils[4];
        uint32_t i;
        desc->image.depth_or_layers = 4;
        desc->levels[0].layer_bytes = LAYERED_SIDE * LAYERED_SIDE * bits[kind] / 8u;
        desc->bytes = 4u * desc->levels[0].layer_bytes;
        desc = texture_plain(9, at + PAGE, DXGI_FORMAT_R8_UINT, 8, LAYERED_SIDE, LAYERED_SIDE);
        desc->image.depth_or_layers = 4;
        desc->levels[0].layer_bytes = LAYERED_SIDE * LAYERED_SIDE;
        desc->bytes = 4u * desc->levels[0].layer_bytes;
        for (i = 0; i < 4; i++) {
            depths[i] = 0.25f * (float)i + 0.125f;
            stencils[i] = 40.0f * (float)i + 7.0f;
            describe(&draw, vertex[0], pixel, layered_to + 0x10000u);
            draw.vertex_offset = 6540;
            draw.targets[0].width = draw.targets[0].height = LAYERED_SIDE;
            draw.key.depth_format =
                kind ? DXGI_FORMAT_D24_UNORM_S8_UINT : DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
            draw.key.depth_present = draw.key.stencil_present = 1;
            draw.key.depth_control = (1u << 1) | (7u << 4);
            draw.depth.address = (uint64_t)(size_t)at | i;
            draw.depth.stencil_address = (uint64_t)(size_t)at + PAGE;
            draw.depth.width = draw.depth.height = LAYERED_SIDE;
            draw.depth_clears = D3D12_DRAW_CLEAR_DEPTH | D3D12_DRAW_CLEAR_STENCIL;
            draw.depth_clear_value = depths[i];
            draw.stencil_clear_value = (uint32_t)stencils[i];
            draw_it(&draw, "a layer of depth and stencil");
        }
        layered_to += 0x10000u;
        texture_name(&image, 8);
        image.number_format = kind ? LIVERPOOL_NUMBER_UNORM : LIVERPOOL_NUMBER_FLOAT;
        image.layer_count = 4;
        expect_layers(vertex, &image, layers_at, depths, readback,
                      kind ? "layers of 16 bits' depth beside a stencil"
                           : "layers of depth beside a stencil");
        texture_name(&image, 9);
        image.number_format = LIVERPOOL_NUMBER_UINT;
        image.layer_count = 4;
        expect_layers(vertex, &image, layers_at, stencils, readback, "layers of stencil");
    }
    /* A layer of more samples than one, as their mean; and one of several is as large as the game
     * has it, where others of the frame's size are smaller */
    {
        static const float both_at[4][2] = {{0, 0}, {1, 0}, {1, 0}, {0, 0}};
        static const float reds[4] = {0.25f, 0.75f, 0.75f, 0.25f};
        const uint64_t base = (uint64_t)(size_t)(memory + 4u * PAGE);
        d3d12_texture_desc_t* const desc =
            texture_plain(10, memory + 4u * PAGE, DXGI_FORMAT_R32G32B32A32_FLOAT, 128, LAYERED_SIDE,
                          LAYERED_SIDE);
        d3d12_draw_image_t image;
        d3d12_draw_t draw;
        uint32_t i;
        desc->image.depth_or_layers = 2;
        desc->levels[0].layer_bytes = 4096;
        desc->bytes = 2u * 4096u;
        draw_part(vertex, pixel, base, LAYERED_SIDE, 0.25f, "a layer of one sample");
        for (i = 0; i < 4; i++) {
            vertex_memory[6540 + i].colour[0] = 0.75f;
        }
        d3d12_draws_render_size(&draws, LAYERED_SIDE / 2u, LAYERED_SIDE, LAYERED_SIDE);
        for (i = 0; i < 3; i++) {
            const uint64_t address = i == 0 ? base + 4096u : layered_to + i * 0x10000u;
            const d3d12_drawn_target_t* target;
            describe(&draw, vertex[0], pixel, address);
            draw.vertex_offset = 6540;
            draw.targets[0].width = draw.targets[0].height = LAYERED_SIDE;
            draw.targets[0].is_of_several = i != 2;
            draw.key.sample_count = i == 0 ? 4 : 1;
            draw_it(&draw, "a target of the frame's size");
            target = d3d12_draws_target_at(&draws, address);
            check(target && target->image.desc.width == (i != 2 ? LAYERED_SIDE : LAYERED_SIDE / 2u),
                  "one of several layers is not made smaller, one alone is");
        }
        d3d12_draws_render_size(&draws, LAYERED_SIDE, LAYERED_SIDE, LAYERED_SIDE);
        layered_to += 0x20000u;
        texture_name(&image, 10);
        image.number_format = LIVERPOOL_NUMBER_FLOAT;
        image.layer_count = 2;
        expect_layers(vertex, &image, both_at, reds, readback, "a layer of four samples");
    }
}

static void draw_layers(d3d12_shader_t* const* vertex, const d3d12_shader_t* pixel,
                        const d3d12_shader_t* halving, ID3D12Resource* readback) {
    static const float layers_at[4][2] = {{0, 0}, {1, 0}, {2, 0}, {3, 0}};
    static const float levels_at[4][2] = {{1, 0}, {1, 1}, {1, 2}, {3, 1}};
    static const float only_at[4][2] = {{0, 0}, {0, 0}, {0, 0}, {0, 0}};
    static const float firsts_at[4][2] = {{0, 0}, {0, 1}, {0, 0}, {0, 1}};
    uint8_t* const memory = texture_memory + LAYERED_PAGE * PAGE;
    const uint64_t base = (uint64_t)(size_t)memory;
    d3d12_texture_desc_t* desc;
    d3d12_draw_image_t image;
    float reds[4];
    uint32_t copied;
    unsigned copies_between;
    uint32_t i;
    layered_to = COLOUR_ADDRESS + 0x30000000u;
    memset(memory, 0, 16u * PAGE);
    /* Four layers of three levels: 4096 bytes a layer, 1024 and 256 */
    desc =
        texture_plain(8, memory, DXGI_FORMAT_R32G32B32A32_FLOAT, 128, LAYERED_SIDE, LAYERED_SIDE);
    desc->image.depth_or_layers = 4;
    desc->image.mip_count = 3;
    desc->bytes = 0;
    for (i = 0; i < 3; i++) {
        desc->levels[i].pitch = desc->levels[i].height = LAYERED_SIDE >> i;
        desc->levels[i].offset = desc->bytes;
        desc->levels[i].layer_bytes = 4096u >> (2u * i);
        desc->bytes += 4u * desc->levels[i].layer_bytes;
    }
    texture_name(&image, 8);
    image.number_format = LIVERPOOL_NUMBER_FLOAT;
    image.mip_count = 3;
    image.layer_count = 4;
    /* The third layer is the game's own; the others are drawn */
    for (i = 0; i < LAYERED_SIDE * LAYERED_SIDE; i++) {
        const float texel = 0.875f;
        texture_write(memory + 2u * 4096u + i * 16u, &texel, 4);
    }
    for (i = 0; i < 4; i++) {
        reds[i] = i == 2 ? 0.875f : 0.125f * (float)(i + 1u);
        if (i != 2) {
            draw_part(vertex, pixel, base + i * 4096u, LAYERED_SIDE, reds[i], "a layer drawn");
        }
    }
    expect_layers(vertex, &image, layers_at, reds, readback, "layers drawn one by one");
    copied = draws.parts_copied;
    expect_layers(vertex, &image, layers_at, reds, readback, "and sampled again");
    check(draws.parts_copied == copied, "which copies nothing");
    /* One drawn again is copied alone */
    reds[1] = 0.75f;
    draw_part(vertex, pixel, base + 4096u, LAYERED_SIDE, reds[1], "a layer drawn again");
    expect_layers(vertex, &image, layers_at, reds, readback, "a layer drawn again");
    check(draws.parts_copied == copied + 1u, "which copies that one");
    /* Its levels, each into the next: one of a layer alone is looked at where it is */
    draw_part(vertex, pixel, base + desc->levels[1].offset + 1024u, 8, 0.625f, "a level drawn");
    draw_part(vertex, pixel, base + desc->levels[2].offset + 256u, 4, 0.5f, "the last drawn");
    draw_part(vertex, pixel, base + desc->levels[1].offset + 3u * 1024u, 8, 0.375f,
              "another layer's level drawn");
    reds[1] = 0.625f;
    reds[2] = 0.5f;
    reds[3] = 0.375f;
    reds[0] = 0.75f;
    expect_layers(vertex, &image, levels_at, reds, readback, "levels drawn one by one");
    copied = draws.parts_copied;
    draw_part(vertex, pixel, base + desc->levels[1].offset + 1024u, 8, 0.6875f, "and once more");
    image.first_mip = image.first_layer = 1;
    image.mip_count = image.layer_count = 1;
    reds[0] = reds[1] = reds[2] = reds[3] = 0.6875f;
    expect_layers(vertex, &image, only_at, reds, readback, "one level of one layer");
    check(draws.parts_copied == copied, "which is looked at where it was drawn");
    /* One that was not drawn is not the first of all */
    image.first_mip = 0;
    image.first_layer = 2;
    reds[0] = reds[1] = reds[2] = reds[3] = 0.875f;
    expect_layers(vertex, &image, only_at, reds, readback, "a layer that was not drawn");

    /* The first level drawn and the next made of it by a shader: both are there after */
    desc = texture_plain(9, memory + 8u * PAGE, DXGI_FORMAT_R32G32B32A32_FLOAT, 128, 8, 8);
    desc->image.mip_count = 2;
    desc->levels[0].layer_bytes = 1024;
    desc->levels[1].pitch = desc->levels[1].height = 4;
    desc->levels[1].offset = 1024;
    desc->levels[1].layer_bytes = 256;
    desc->bytes = 1024 + 256;
    draw_part(vertex, pixel, desc->address, 8, 0.5f, "a first level drawn");
    {
        static float words[64];
        d3d12_draw_buffer_t buffers[2];
        d3d12_draw_image_t pair[2];
        memset(buffers, 0, sizeof(buffers));
        buffers[0].data = buffers[1].data = words;
        buffers[0].bytes = buffers[1].bytes = 256;
        buffers[0].is_host = buffers[1].is_host = 1;
        for (i = 0; i < 2; i++) {
            texture_name(&pair[i], 9);
            pair[i].number_format = LIVERPOOL_NUMBER_FLOAT;
        }
        pair[0].first_mip = 1;
        dispatch_it(halving, buffers, pair, 2, 0, "a level made of one that was drawn");
        pair[1].mip_count = 2;
        reds[0] = reds[2] = 0.5f;
        reds[1] = reds[3] = 0.25f;
        expect_layers(vertex, &pair[1], firsts_at, reds, readback,
                      "a level drawn and one made of it");
        draw_part(vertex, pixel, desc->address, 8, 0.75f, "the first drawn again");
        reds[0] = reds[2] = 0.75f;
        expect_layers(vertex, &pair[1], firsts_at, reds, readback,
                      "the first drawn again, the one made of it kept");
    }

    /* Depth, whose layers are told apart by a number in their address */
    desc = texture_plain(10, memory + 10u * PAGE, DXGI_FORMAT_R32_FLOAT, 32, LAYERED_SIDE,
                         LAYERED_SIDE);
    desc->image.depth_or_layers = 4;
    desc->levels[0].layer_bytes = 1024;
    desc->bytes = 4096;
    for (i = 0; i < 4; i++) {
        d3d12_draw_t draw;
        reds[i] = 0.25f * (float)(i + 1u) - 0.125f;
        describe(&draw, vertex[0], pixel, layered_to + 0x10000u);
        draw.vertex_offset = 6540;
        draw.targets[0].width = draw.targets[0].height = LAYERED_SIDE;
        draw.key.depth_format = DXGI_FORMAT_D32_FLOAT;
        draw.key.depth_present = 1;
        draw.key.depth_control = (1u << 1) | (7u << 4);
        draw.depth.address = desc->address | i;
        draw.depth.width = draw.depth.height = LAYERED_SIDE;
        draw.depth_clears = D3D12_DRAW_CLEAR_DEPTH;
        draw.depth_clear_value = reds[i];
        draw_it(&draw, "a layer of depth");
    }
    layered_to += 0x10000u;
    texture_name(&image, 10);
    image.number_format = LIVERPOOL_NUMBER_FLOAT;
    image.layer_count = 4;
    expect_layers(vertex, &image, layers_at, reds, readback, "layers of depth");
    /* A volume of four slices: three drawn into as layers, the third the game's own */
    {
        uint8_t* const slices = texture_memory + (LAYERED_PAGE + 28u) * PAGE;
        memset(slices, 0, 4u * PAGE);
        desc = texture_plain(8, slices, DXGI_FORMAT_R32G32B32A32_FLOAT, 128, LAYERED_SIDE,
                             LAYERED_SIDE);
        desc->image.dimensions = 3;
        desc->image.depth_or_layers = 4;
        desc->bytes = 4u * 4096u;
        for (i = 0; i < LAYERED_SIDE * LAYERED_SIDE; i++) {
            const float texel = 0.875f;
            texture_write(slices + 2u * 4096u + i * 16u, &texel, 4);
        }
        for (i = 0; i < 4; i++) {
            reds[i] = i == 2 ? 0.875f : 0.125f * (float)(i + 1u);
            if (i != 2) {
                draw_part(vertex, pixel, desc->address + i * 4096u, LAYERED_SIDE, reds[i],
                          "a slice drawn");
            }
        }
        texture_name(&image, 8);
        image.number_format = LIVERPOOL_NUMBER_FLOAT;
        copied = draws.parts_copied;
        expects_volume = 1;
        expect_layers(vertex, &image, layers_at, reds, readback, "a volume's slices drawn");
        check(draws.parts_copied == copied + 3u, "each copied into the volume once");
        reds[3] = 0.375f;
        /* From here as a device that does not say it copies between a volume and layers has it:
         * through a buffer, into the volume and then out of it */
        copies_between = draws.device.caps.copies_between_dimensions;
        draws.device.caps.copies_between_dimensions = 0;
        /* (as a device that records where it is lost has it: the draw says what it is) */
        draws.device.records_loss = 1;
        draw_part(vertex, pixel, desc->address + 3u * 4096u, LAYERED_SIDE, reds[3],
                  "a slice drawn again");
        draws.device.records_loss = 0;
        expect_layers(vertex, &image, layers_at, reds, readback, "a slice drawn again");
        check(draws.parts_copied == copied + 4u, "which copies that one");
        /* A shader writes the volume all over, as a game clears it; then a quarter of a slice is
         * drawn: the rest of the slice is what the shader wrote, not what was drawn before */
        {
            d3d12_dispatch_t dispatch;
            d3d12_draw_t draw;
            memset(&dispatch, 0, sizeof(dispatch));
            dispatch.shader_hash = (uint64_t)(size_t)volume_writing_shader;
            dispatch.stage.shader = volume_writing_shader;
            dispatch.stage.images = &image;
            dispatch.stage.image_count = 1;
            dispatch.groups[0] = dispatch.groups[1] = dispatch.groups[2] = 1;
            check(d3d12_draws_dispatch(&draws, &dispatch) == D3D12_DRAWN, "a volume written");
            put_quarter(6580, 0, 0.75f);
            describe(&draw, vertex[0], pixel, desc->address + 4096u);
            draw.vertex_offset = 6580;
            draw.targets[0].width = draw.targets[0].height = LAYERED_SIDE;
            draw.key.target_formats[0] = DXGI_FORMAT_R32G32B32A32_FLOAT;
            draw.key.target_number_formats[0] = LIVERPOOL_NUMBER_FLOAT;
            draw.viewports[0].y = draw.viewports[0].width = (float)LAYERED_SIDE;
            draw.viewports[0].height = -(float)LAYERED_SIDE;
            draw.viewports[0].scissor_width = draw.viewports[0].scissor_height = LAYERED_SIDE;
            draw_it(&draw, "a quarter of a slice drawn after");
            for (i = 0; i < 4; i++) {
                reds[i] = 0.0625f;
            }
            expect_layers(vertex, &image, layers_at, reds, readback,
                          "a slice drawn on has what a shader wrote of the volume");
            /* And the same again of another slice, by a device that does copy between them */
            draws.device.caps.copies_between_dimensions = 1;
            check(d3d12_draws_dispatch(&draws, &dispatch) == D3D12_DRAWN, "a volume written again");
            put_quarter(6600, 0, 0.5f);
            describe(&draw, vertex[0], pixel, desc->address + 2u * 4096u);
            draw.vertex_offset = 6600;
            draw.targets[0].width = draw.targets[0].height = LAYERED_SIDE;
            draw.key.target_formats[0] = DXGI_FORMAT_R32G32B32A32_FLOAT;
            draw.key.target_number_formats[0] = LIVERPOOL_NUMBER_FLOAT;
            draw.viewports[0].y = draw.viewports[0].width = (float)LAYERED_SIDE;
            draw.viewports[0].height = -(float)LAYERED_SIDE;
            draw.viewports[0].scissor_width = draw.viewports[0].scissor_height = LAYERED_SIDE;
            draw_it(&draw, "a quarter of another slice drawn after");
            expect_layers(vertex, &image, layers_at, reds, readback,
                          "the same by a device that copies between a volume and layers");
            draws.device.caps.copies_between_dimensions = (uint8_t)copies_between;
        }
        expects_volume = 0;
    }
    draw_split(vertex, pixel, readback);
}

/* --- Brought back to the game's memory --- */

#define LANDED_PAGES 2048u /* 128 windows: more than there are slots for */
static uint8_t landed_space[LANDED_PAGES * PAGE + 65536u];
static uint8_t* landed_memory; /* from a window's start */
static uint8_t reads_stopped[LANDED_PAGES];
static uint32_t landed_writes;

static void landed_write(uint64_t address, const void* from, uint64_t size) {
    memcpy((void*)(size_t)address, from, (size_t)size);
    landed_writes++;
}

static void landed_watch(uint64_t address, uint64_t size, int on) {
    const uint64_t base = (uint64_t)(size_t)landed_memory;
    uint64_t page;
    if (address < base || address + size > base + LANDED_PAGES * PAGE) {
        return;
    }
    for (page = (address - base) / PAGE; page <= (address + size - 1u - base) / PAGE; page++) {
        reads_stopped[page] = (uint8_t)on;
    }
}

static void expect_memory(const uint32_t* memory, const uint32_t* words, const char* what) {
    uint32_t i;
    for (i = 0; i < 64 && memory[i] == words[i]; i++) {
    }
    if (i != 64) {
        printf("d3d12_draws_test: %s: word %u is %u, not %u\n", what, i, memory[i], words[i]);
    }
    check(i == 64, what);
}

static void bring_back(const d3d12_shader_t* adding) {
    static const d3d12_landing_host_t host = {landed_write, landed_watch};
    static uint32_t data_store[64];
    static uint32_t in[64];
    uint32_t want[64];
    uint32_t* out;
    uint32_t* beside;
    d3d12_draw_buffer_t buffers[2];
    uint32_t waits;
    uint32_t i;
    landed_memory = (uint8_t*)(((size_t)landed_space + 65535u) & ~(size_t)65535u);
    out = (uint32_t*)(void*)(landed_memory + 3u * PAGE + 64u);
    beside = out + 100;
    check(d3d12_draws_readbacks(&draws, &host), "what is written is brought back");
    memset(buffers, 0, sizeof(buffers));
    for (i = 0; i < 64; i++) {
        in[i] = i + 1u;
        out[i] = 100;
        want[i] = 101u + i;
    }
    *beside = 5;
    buffers[0].data = in;
    buffers[0].is_host = 1;
    buffers[1].data = out;
    buffers[0].bytes = buffers[1].bytes = 256;
    dispatch_it(adding, buffers, NULL, 0, 0, "written to be brought back");
    check(out[0] == 100 && reads_stopped[3] && !reads_stopped[2] &&
              d3d12_landing_is_wanted(&draws.landing, (uint64_t)(size_t)out, 4),
          "the game is stopped at what is not back yet");
    /* The game writes beside it, and that stays */
    *beside = 6;
    d3d12_textures_written(&draws.textures, (uint64_t)(size_t)beside, 4);
    d3d12_draws_land(&draws, (uint64_t)(size_t)out, 4);
    expect_memory(out, want, "brought back");
    check(*beside == 6 && !reads_stopped[3] && draws.landing.waits <= 1u &&
              !d3d12_landing_is_wanted(&draws.landing, (uint64_t)(size_t)out, 4),
          "with what the game wrote beside it, and stopped at no more");
    /* The next time it is copied out unasked, and lands when the GPU is done */
    waits = draws.landing.waits;
    dispatch_it(adding, buffers, NULL, 0, 0, "written again");
    d3d12_device_wait(&draws.device, d3d12_draws_submit(&draws));
    check(reads_stopped[3], "not landed before there is a next batch");
    d3d12_draws_list(&draws);
    d3d12_draws_submit(&draws);
    for (i = 0; i < 64; i++) {
        want[i] += in[i];
    }
    expect_memory(out, want, "landed unasked");
    check(!reads_stopped[3] && draws.landing.waits == waits, "and nothing waited");
    /* Written once more after it was copied: the copy is not what is wanted */
    dispatch_it(adding, buffers, NULL, 0, 0, "written, and copied out");
    d3d12_draws_submit(&draws);
    dispatch_it(adding, buffers, NULL, 0, 0, "and written again");
    d3d12_draws_land(&draws, (uint64_t)(size_t)out, 256);
    for (i = 0; i < 64; i++) {
        want[i] += 2u * in[i];
    }
    expect_memory(out, want, "the last of two writes");
    /* The game writes over what was brought back, with what it had there once */
    d3d12_textures_written(&draws.textures, (uint64_t)(size_t)out, 256);
    for (i = 0; i < 64; i++) {
        out[i] = 100;
        want[i] = 100 + in[i];
    }
    dispatch_it(adding, buffers, NULL, 0, 0, "written after the game");
    d3d12_draws_land(&draws, (uint64_t)(size_t)out, 256);
    expect_memory(out, want, "the game's words, and then the GPU's");
    /* More than there are slots for, all of it asked for at once */
    buffers[1].data = landed_memory;
    buffers[1].bytes = LANDED_PAGES * PAGE;
    memset(landed_memory, 0, 256);
    d3d12_textures_written(&draws.textures, (uint64_t)(size_t)landed_memory, 256);
    landed_memory[LANDED_PAGES * PAGE - 1u] = 77;
    dispatch_it(adding, buffers, NULL, 0, 0, "a large buffer written");
    check(reads_stopped[LANDED_PAGES - 1u], "all of its pages");
    landed_writes = 0;
    d3d12_draws_land(&draws, (uint64_t)(size_t)landed_memory, LANDED_PAGES * PAGE);
    expect_memory((uint32_t*)(void*)landed_memory, in, "a large buffer brought back");
    for (i = 0; i < LANDED_PAGES && !reads_stopped[i]; i++) {
    }
    check(i == LANDED_PAGES && landed_writes == 1 && landed_memory[LANDED_PAGES * PAGE - 1u] == 77,
          "the words written, and no others");
    /* The data store, read by the emulated GPU itself */
    check(d3d12_draws_gds(&draws, data_store, sizeof(data_store)), "another data store");
    check(!d3d12_draws_copy(&draws, (uint64_t)(size_t)data_store, (uint64_t)(size_t)landed_memory,
                            sizeof(data_store)),
          "copied into it");
    d3d12_draws_read_gds(&draws, data_store, sizeof(data_store));
    expect_memory(data_store, in, "the data store read back");
}

/* --- Results the game reads with the CPU --- */

/* The target's quarters in memory, each texel where @places has it. @row: texels between rows */
static void expect_result(const uint8_t* memory, const uint32_t* places, uint32_t size,
                          uint32_t row, const float* reds, const char* what) {
    uint32_t wrong = 0;
    uint32_t i;
    for (i = 0; i < size * size; i++) {
        const uint32_t at = places ? places[i] : i / size * row + i % size;
        float texel[4];
        memcpy(texel, memory + (size_t)at * 16u, sizeof(texel));
        if (texel[0] != reds[i % size * 4u / size]) {
            if (wrong++ == 0) {
                printf("d3d12_draws_test: %s: texel %u is %g\n", what, i, texel[0]);
            }
        }
    }
    check(wrong == 0, what);
}

static void draw_result(d3d12_shader_t* const* vertex, const d3d12_shader_t* pixel,
                        const uint8_t* memory, uint32_t size, const float* reds, const char* what) {
    d3d12_draw_t draw;
    unsigned quarter;
    for (quarter = 0; quarter < 4; quarter++) {
        put_quarter(7200u + quarter * 100u, quarter, reds[quarter]);
        describe(&draw, vertex[0], pixel, (uint64_t)(size_t)memory);
        draw.vertex_offset = 7200u + quarter * 100u;
        draw.targets[0].memory_slot = 1;
        draw.targets[0].width = draw.targets[0].height = size;
        draw.viewports[0].y = draw.viewports[0].width = (float)size;
        draw.viewports[0].height = -(float)size;
        draw.viewports[0].scissor_width = draw.viewports[0].scissor_height = size;
        draw_it(&draw, what);
    }
}

static void bring_results(d3d12_shader_t* const* vertex, const d3d12_shader_t* pixel) {
    static const float first[4] = {0.125f, 0.25f, 0.375f, 0.5f};
    static const float second[4] = {0.625f, 0.75f, 0.875f, 1.0f};
    static const float third[4] = {2.0f, 3.0f, 4.0f, 5.0f};
    static const float game[4] = {9.0f, 9.0f, 9.0f, 9.0f};
    uint8_t* const memory = texture_memory + 66u * PAGE;
    uint8_t* const rows = texture_memory + 70u * PAGE;
    static uint32_t numbers[64 * 4];
    static uint32_t places[64 * 4];
    d3d12_texture_desc_t* desc;
    detile_level_t level;
    detile_t tiling;
    uint64_t mark;
    uint32_t uploads;
    uint32_t i;
    texture_is_there = 1;
    memset(memory, 0x11, 8u * PAGE);
    check(d3d12_draws_results(&draws, landed_write, 0), "results are brought back");
    desc = texture_plain(7, memory, DXGI_FORMAT_R32G32B32A32_FLOAT, 128, 8, 8);
    desc->is_tiled = 1;
    desc->tiling[0] = desc->tiling[1] = desc->tiling[2] = 1;
    desc->first_layer = 1; /* (thin tiles are the same in each) */
    desc->levels[0].layer_bytes = 1024;
    memset(&level, 0, sizeof(level));
    level.pitch = level.height = 8;
    for (i = 0; i < 64 * 4; i++) {
        numbers[i] = i / 4u;
    }
    check(detile_init(&tiling, 128, 0, desc->tiling, 0), "a result's tiling");
    detile_slice(&tiling, &level, 0, numbers, sizeof(numbers), 8, 8, places, 128);
    for (i = 0; i < 64; i++) {
        places[i] = places[i * 4u];
    }
    draw_result(vertex, pixel, memory, 8, first, "a result");
    check(memory[0] == 0x11, "not there before the game is told");
    d3d12_draws_bring_results(&draws);
    expect_result(memory, places, 8, 8, first, "a result in tiles");
    check(memory[64 * 16] == 0x11 && texture_watched[66], "nothing beside it");
    /* It is not taken for a write of the game's, with one beside it in the page either */
    uploads = draws.textures.uploads;
    texture_write(memory + 2048, game, sizeof(game));
    d3d12_draws_frame(&draws);
    draw_result(vertex, pixel, memory, 8, second, "a result every frame");
    check(draws.textures.uploads == uploads, "the target is not read of memory again");
    mark = d3d12_draws_submit(&draws);
    d3d12_draws_bring_results(&draws);
    expect_result(memory, places, 8, 8, first, "one drawn every frame is not brought back");
    check(draws.device.fence_submitted == mark, "and nothing is given to the GPU for it");
    for (i = 0; i < 62; i++) {
        d3d12_draws_frame(&draws);
    }
    draw_result(vertex, pixel, memory, 8, third, "a result now and then");
    d3d12_draws_bring_results(&draws);
    expect_result(memory, places, 8, 8, third, "one drawn now and then is");
    /* What the game writes over it after it was drawn is newer */
    for (i = 0; i < 62; i++) {
        d3d12_draws_frame(&draws);
    }
    draw_result(vertex, pixel, memory, 8, first, "a result the game writes over");
    for (i = 0; i < 64; i++) {
        texture_write(memory + (size_t)i * 16u, game, sizeof(game));
    }
    d3d12_draws_bring_results(&draws);
    expect_result(memory, places, 8, 8, game, "the game's own write stays");
    /* More than a few texels, in rows: only when all are asked for, and then each time */
    desc = texture_plain(7, rows, DXGI_FORMAT_R32G32B32A32_FLOAT, 128, TARGET_SIZE, TARGET_SIZE);
    desc->levels[0].pitch = 24;
    desc->levels[0].offset = 256;
    desc->bytes = 256u + 24u * TARGET_SIZE * 16u;
    draw_result(vertex, pixel, rows, TARGET_SIZE, first, "a picture in rows");
    d3d12_draws_bring_results(&draws);
    check(rows[256] == 0x11, "a larger picture is left where it was drawn");
    d3d12_results_destroy(&draws.brought);
    check(d3d12_draws_results(&draws, landed_write, 1), "all are brought back");
    draw_result(vertex, pixel, rows, TARGET_SIZE, second, "a picture in rows, wanted");
    d3d12_draws_bring_results(&draws);
    expect_result(rows + 256, NULL, TARGET_SIZE, 24, second, "a picture in rows");
    check(rows[255] == 0x11 && rows[256 + 16 * 16] == 0x11 && rows[256 + 24 * 16 - 1] == 0x11,
          "and nothing between its rows");
    draw_result(vertex, pixel, rows, TARGET_SIZE, third, "a picture in rows, again");
    d3d12_draws_bring_results(&draws);
    expect_result(rows + 256, NULL, TARGET_SIZE, 24, third, "each time");
    /* No room beside another: that one goes first */
    texture_plain(7, memory, DXGI_FORMAT_R32G32B32A32_FLOAT, 128, 8, 8)->is_tiled = 0;
    draws.brought.bytes = 256u * TARGET_SIZE;
    draw_result(vertex, pixel, rows, TARGET_SIZE, first, "one of two");
    draw_result(vertex, pixel, memory, 8, second, "two of two");
    d3d12_draws_bring_results(&draws);
    expect_result(rows + 256, NULL, TARGET_SIZE, 24, first, "the first of two");
    expect_result(memory, places, 8, 8, second, "the second of two");
    d3d12_results_destroy(&draws.brought);
    texture_descs[7].bytes = 0;
}

/* --- Indirect draws --- */

/* --- One picture under two formats --- */

#define TWIN_SIZE 8u

static uint64_t twin_to = COLOUR_ADDRESS + 0xa000000u;

/* A quarter of what is at @address drawn, as a colour of @format */
static void twin_colour(d3d12_shader_t* const* vertex, const d3d12_shader_t* pixel,
                        uint64_t address, uint16_t format, unsigned quarter, float red,
                        const char* what) {
    d3d12_draw_t draw;
    put_quarter(6560, quarter, red);
    describe(&draw, vertex[0], pixel, address);
    draw.vertex_offset = 6560;
    draw.key.target_formats[0] = format;
    draw.key.target_number_formats[0] =
        format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB ? LIVERPOOL_NUMBER_SRGB
        : format == DXGI_FORMAT_R8G8B8A8_UNORM || format == DXGI_FORMAT_R16_UNORM
            ? LIVERPOOL_NUMBER_UNORM
            : LIVERPOOL_NUMBER_FLOAT;
    draw.targets[0].width = draw.targets[0].height = TWIN_SIZE;
    draw.viewports[0].y = draw.viewports[0].width = (float)TWIN_SIZE;
    draw.viewports[0].height = -(float)TWIN_SIZE;
    draw.viewports[0].scissor_width = draw.viewports[0].scissor_height = TWIN_SIZE;
    draw_it(&draw, what);
}

/* A quarter of the depth there, always written. @slot: how memory has it is known. */
static void twin_depth(d3d12_shader_t* const* vertex, const d3d12_shader_t* pixel, uint64_t address,
                       uint16_t format, unsigned quarter, float depth, uint32_t slot,
                       const char* what) {
    d3d12_draw_t draw;
    put_quarter(6570, quarter, 0.0f);
    describe(&draw, vertex[0], pixel, twin_to + 0x800000u);
    draw.vertex_offset = 6570;
    draw.key.depth_format = format;
    draw.key.depth_present = 1;
    draw.key.depth_control = (1u << 1) | (1u << 2) | (7u << 4);
    draw.depth.address = address;
    draw.depth.memory_slot = slot;
    draw.depth.width = draw.depth.height = TWIN_SIZE;
    draw.targets[0].width = draw.targets[0].height = TWIN_SIZE;
    draw.viewports[0].y = draw.viewports[0].width = (float)TWIN_SIZE;
    draw.viewports[0].height = -(float)TWIN_SIZE;
    draw.viewports[0].scissor_width = draw.viewports[0].scissor_height = TWIN_SIZE;
    vertex_constants[1] = depth;
    draw_it(&draw, what);
    vertex_constants[1] = 0.5f;
}

/* What a texture there shows, a red for each quarter */
static void twin_expect(d3d12_shader_t* const* vertex, const d3d12_shader_t* sampling,
                        uint64_t address, uint16_t format, uint32_t size, const float* reds,
                        ID3D12Resource* readback, const char* what) {
    d3d12_draw_image_t image;
    d3d12_draw_sampler_t sampler;
    d3d12_draw_t draw;
    float pairs[4][2];
    unsigned i;
    memset(&image, 0, sizeof(image));
    memset(&sampler, 0, sizeof(sampler));
    image.address = address;
    image.width = image.height = size;
    image.format = format;
    image.number_format =
        format == DXGI_FORMAT_R32_FLOAT ? LIVERPOOL_NUMBER_FLOAT : LIVERPOOL_NUMBER_UNORM;
    image.is_plain = 1;
    image.mip_count = image.layer_count = 1;
    image.swizzle[0] = LIVERPOOL_SWIZZLE_RED;
    image.swizzle[1] = LIVERPOOL_SWIZZLE_ZERO;
    image.swizzle[2] = LIVERPOOL_SWIZZLE_ZERO;
    image.swizzle[3] = LIVERPOOL_SWIZZLE_ONE;
    for (i = 0; i < 4; i++) {
        pairs[i][0] = reds[i];
        pairs[i][1] = 0.0f;
    }
    image.words[1] = 99; /* memory is not what is read here */
    describe(&draw, vertex[0], sampling, twin_to);
    draw.vertex_offset = 7000;
    draw.stages[D3D12_PIPELINE_STAGE_PIXEL].images = &image;
    draw.stages[D3D12_PIPELINE_STAGE_PIXEL].image_count = 1;
    draw.stages[D3D12_PIPELINE_STAGE_PIXEL].samplers = &sampler;
    draw.stages[D3D12_PIPELINE_STAGE_PIXEL].sampler_count = 1;
    draw_it(&draw, what);
    expect_pairs(twin_to, readback, pairs, what);
    twin_to += 0x10000u;
}

/* The same for layers: of an array filled one by one as a colour and drawn into at once as depth,
 * and back; the last so large that a batch has not the room for all of it */
static void draw_layered_twins(d3d12_shader_t* const* vertex, const d3d12_shader_t* pixel,
                               ID3D12Resource* readback) {
    static const float layers_at[4][2] = {{0, 0}, {1, 0}, {2, 0}, {3, 0}};
    static const float reds[4] = {0.125f, 0.25f, 0.75f, 0.875f};
    static const struct {
        uint16_t colour;
        uint16_t depth;
        uint32_t bits;
        uint32_t side;
    } kinds[3] = {{DXGI_FORMAT_R32_FLOAT, DXGI_FORMAT_D32_FLOAT, 32, LAYERED_SIDE},
                  {DXGI_FORMAT_R16_UNORM, DXGI_FORMAT_D24_UNORM_S8_UINT, 16, LAYERED_SIDE},
                  {DXGI_FORMAT_R16_UNORM, DXGI_FORMAT_D24_UNORM_S8_UINT, 16, 2048}};
    uint8_t* const large = (uint8_t*)calloc(1, 4u * 2048u * 2048u * 2u + 256u);
    unsigned kind;
    check(large != NULL, "memory for large layers");
    texture_is_there = 1;
    for (kind = 0; large && kind < 3; kind++) {
        const uint32_t side = kinds[kind].side;
        const uint32_t layer_bytes = side * side * kinds[kind].bits / 8u;
        const uint64_t base = kind == 2 ? ((uint64_t)(size_t)large + 255u) & ~(uint64_t)255u
                                        : (uint64_t)(size_t)(texture_memory + (96u + kind) * PAGE);
        const uint32_t copies = draws.twins_copied;
        const uint64_t batches = draws.device.fence_submitted;
        d3d12_texture_desc_t* const desc = texture_plain(
            8, (const void*)(size_t)base, kinds[kind].colour, kinds[kind].bits, side, side);
        d3d12_draw_image_t image;
        float want[4];
        uint32_t i;
        desc->image.depth_or_layers = 4;
        desc->levels[0].layer_bytes = layer_bytes;
        desc->bytes = 4u * layer_bytes;
        texture_descs[11] = *desc;
        texture_name(&image, 8);
        image.number_format =
            kinds[kind].bits == 16 ? LIVERPOOL_NUMBER_UNORM : LIVERPOOL_NUMBER_FLOAT;
        image.layer_count = 4;
        part_format = kinds[kind].colour;
        for (i = 0; i < 4; i++) {
            draw_part(vertex, pixel, base + i * layer_bytes, side, reds[i], "a layer as a colour");
            want[i] = reds[i];
        }
        at_once_slot = D3D12_DRAW_SLOT_DEPTH;
        at_once_side = side;
        at_once_depth = kinds[kind].depth;
        draw_at_once(pixel, base, 1, 3, 3, reds, 1, "the last as depth, of all");
        want[3] = 0.5f;
        layered_to += 0x10000u;
        check(draws.twins_copied - copies >= 4u, "each layer is copied");
        if (kind == 2) {
            check(draws.device.fence_submitted - batches >= 2u, "in more batches than one");
        }
        expect_layers(vertex, &image, layers_at, want, readback, "layers as depth");
        {
            /* A quarter of the last as a colour again, that the sample is not in */
            d3d12_draw_t draw;
            put_quarter(6590, 0, 0.0625f);
            describe(&draw, vertex[0], pixel, base + 3u * layer_bytes);
            draw.vertex_offset = 6590;
            draw.key.target_formats[0] = kinds[kind].colour;
            draw.key.target_number_formats[0] = image.number_format;
            draw.targets[0].width = draw.targets[0].height = side;
            draw_it(&draw, "a quarter as a colour again");
        }
        expect_layers(vertex, &image, layers_at, want, readback, "a layer as a colour again");
        at_once_slot = 0;
        at_once_side = LAYERED_SIDE;
        at_once_depth = DXGI_FORMAT_D32_FLOAT;
        part_format = DXGI_FORMAT_R32G32B32A32_FLOAT;
        texture_descs[11].bytes = 0;
        if (kind == 2) {
            d3d12_draws_submit(&draws);
            d3d12_textures_gone(&draws.textures, base, desc->bytes);
        }
    }
    free(large);
}

/* Four samples a pixel as a colour and as depth */
static void draw_sampled_twins(d3d12_shader_t* const* vertex, const d3d12_shader_t* pixel,
                               ID3D12Resource* readback) {
    static const float both[4][2] = {{0.75f, 0.0f}, {0.0f, 0.0f}, {0.0f, 0.0f}, {0.625f, 0.0f}};
    const uint64_t at = COLOUR_ADDRESS + 0x1f000000u;
    d3d12_draw_t draw;
    put_quarter(6590, 0, 0.75f);
    describe(&draw, vertex[0], pixel, at);
    draw.vertex_offset = 6590;
    draw.key.sample_count = 4;
    draw.key.target_formats[0] = DXGI_FORMAT_R32_FLOAT;
    draw_it(&draw, "four samples as a colour");
    put_quarter(6600, 3, 0.0f);
    describe(&draw, vertex[0], pixel, at + 0x10000u);
    draw.vertex_offset = 6600;
    draw.key.sample_count = 4;
    draw.key.depth_format = DXGI_FORMAT_D32_FLOAT;
    draw.key.depth_present = 1;
    draw.key.depth_control = (1u << 1) | (1u << 2) | (7u << 4);
    draw.depth.address = at;
    draw.depth.width = draw.depth.height = TARGET_SIZE;
    vertex_constants[1] = 0.625f;
    draw_it(&draw, "four samples as depth");
    vertex_constants[1] = 0.5f;
    describe_pass(&draw, D3D12_DRAW_PASS_DEPTH_TO_COLOUR);
    draw.depth.address = at;
    draw.targets[0].address = at + 0x20000u;
    draw.key.target_write_masks[0] = 1;
    draw.pass_sample = 2;
    draw_it(&draw, "that depth to colour");
    expect_pairs(at + 0x20000u, readback, both, "four samples filled as a colour, as depth");
}

/* A colour of one sample whose components are the samples of depth. The last is so large that it
 * takes more than one batch. */
static void draw_spread(d3d12_shader_t* const* vertex, const d3d12_shader_t* pixel,
                        const d3d12_shader_t* sampling, ID3D12Resource* readback) {
    static const float parts[4] = {0.25f, 0.5f, 0.75f, 1.0f}; /* what put_quarter's are, drawn */
    static const struct {
        uint16_t colour;
        uint16_t depth;
        uint8_t number_format;
        uint8_t samples;
        uint32_t side;
    } kinds[7] = {
        {DXGI_FORMAT_R16G16B16A16_UNORM, DXGI_FORMAT_D16_UNORM, LIVERPOOL_NUMBER_UNORM, 4, 16},
        {DXGI_FORMAT_R16G16B16A16_UNORM, DXGI_FORMAT_D24_UNORM_S8_UINT, LIVERPOOL_NUMBER_UNORM, 4,
         16},
        {DXGI_FORMAT_R32G32B32A32_FLOAT, DXGI_FORMAT_D32_FLOAT, LIVERPOOL_NUMBER_FLOAT, 4, 16},
        {DXGI_FORMAT_R32G32B32A32_FLOAT, DXGI_FORMAT_D32_FLOAT_S8X24_UINT, LIVERPOOL_NUMBER_FLOAT,
         4, 16},
        {DXGI_FORMAT_R32G32_FLOAT, DXGI_FORMAT_D32_FLOAT, LIVERPOOL_NUMBER_FLOAT, 2, 16},
        {DXGI_FORMAT_R16G16_UNORM, DXGI_FORMAT_D16_UNORM, LIVERPOOL_NUMBER_UNORM, 2, 16},
        {DXGI_FORMAT_R16G16B16A16_UNORM, DXGI_FORMAT_D16_UNORM, LIVERPOOL_NUMBER_UNORM, 4, 2304}};
    const uint32_t spread_most = draws.spread_most;
    unsigned kind;
    for (kind = 0; kind < 7; kind++) {
        const uint64_t at = COLOUR_ADDRESS + 0x1f800000u + kind * 0x40000u;
        const uint64_t to = at + 0x20000u;
        const uint32_t side = kinds[kind].side;
        const uint32_t copies = draws.twins_copied;
        uint32_t sample;
        unsigned round;
        d3d12_draw_t draw;
        if (!(draws.sample_counts & kinds[kind].samples)) {
            continue;
        }
        if (kind & 1u) {
            draws.spread_most = 5u * 256u; /* a few rows at a time */
        }
        /* The third is drawn into as depth before there is a colour as well */
        for (round = kind == 2 ? 0 : 1; round < 2; round++) {
            if (round == 1) {
                put_quarter(6590, 0, 0.25f);
                describe(&draw, vertex[0], pixel, at);
                draw.vertex_offset = 6590;
                draw.key.target_formats[0] = kinds[kind].colour;
                draw.key.target_number_formats[0] = kinds[kind].number_format;
#define DRAW_SIDE()                                                                                \
    draw.targets[0].width = draw.targets[0].height = side;                                         \
    draw.viewports[0].y = draw.viewports[0].width = (float)side;                                   \
    draw.viewports[0].height = -(float)side;                                                       \
    draw.viewports[0].scissor_width = draw.viewports[0].scissor_height = side
                DRAW_SIDE();
                draw_it(&draw, "samples as a colour");
            }
            put_quarter(6600, 3, 0.0f);
            describe(&draw, vertex[0], pixel, at + 0x10000u);
            DRAW_SIDE();
            draw.vertex_offset = 6600;
            draw.key.target_formats[0] = DXGI_FORMAT_R32_FLOAT;
            draw.key.sample_count = kinds[kind].samples;
            draw.key.depth_format = kinds[kind].depth;
            draw.key.depth_present = 1;
            draw.key.stencil_present = kinds[kind].depth == DXGI_FORMAT_D24_UNORM_S8_UINT ||
                                       kinds[kind].depth == DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
            draw.key.depth_control = (1u << 1) | (1u << 2) | (7u << 4);
            draw.depth.address = at;
            draw.depth.width = draw.depth.height = side;
            vertex_constants[1] = 0.625f;
            draw_it(&draw, "that as depth of several samples");
            vertex_constants[1] = 0.5f;
        }
        check(draws.twins_copied == copies + 1u, "a colour made samples of");
        for (sample = 0; sample < kinds[kind].samples; sample++) {
            float want[4] = {0.0f, 0.0f, 0.0f, 0.625f};
            want[0] = parts[sample];
            describe_pass(&draw, D3D12_DRAW_PASS_DEPTH_TO_COLOUR);
            draw.depth.address = at;
            draw.targets[0].address = to;
            draw.targets[0].width = draw.targets[0].height = side;
            draw.key.target_formats[0] = DXGI_FORMAT_R32_FLOAT;
            draw.key.target_write_masks[0] = 1;
            draw.pass_sample = sample;
            draw_it(&draw, "a sample of that");
            twin_expect(vertex, sampling, to, DXGI_FORMAT_R32_FLOAT, side, want, readback,
                        "a sample's depth is its part of the colour");
        }
        draws.spread_most = spread_most;
    }
#undef DRAW_SIDE
}

/* What a game draws or writes under one format is there under another: drawn on in linear and then
 * in stored numbers, depth filled as a colour and read back as one, and depth as memory has it */
static void draw_twins(d3d12_shader_t* const* vertex, const d3d12_shader_t* pixel,
                       const d3d12_shader_t* sampling, const d3d12_shader_t* adding,
                       const d3d12_shader_t* writing, ID3D12Resource* readback) {
    static const uint16_t kinds[4][2] = {{DXGI_FORMAT_R32_FLOAT, DXGI_FORMAT_D32_FLOAT},
                                         {DXGI_FORMAT_R32_FLOAT, DXGI_FORMAT_D32_FLOAT_S8X24_UINT},
                                         {DXGI_FORMAT_R16_UNORM, DXGI_FORMAT_D16_UNORM},
                                         {DXGI_FORMAT_R16_UNORM, DXGI_FORMAT_D24_UNORM_S8_UINT}};
    static const float curved[4] = {1.0f, 0.502f, 0.502f, 0.25f};
    static const float filled[4] = {0.25f, 0.75f, 0.0f, 0.625f};
    static const float back[4] = {0.25f, 1.0f, 0.0f, 0.625f};
    static const float again[4] = {0.875f, 1.0f, 0.0f, 0.625f};
    static const float written[4] = {0.25f, 0.5f, 0.75f, 1.0f};
    static const float both[4] = {0.125f, 0.5f, 0.75f, 1.0f};
    static const float gone[4] = {0.0f, 0.0f, 0.375f, 0.0f};
    const uint64_t base = COLOUR_ADDRESS + 0xb000000u;
    uint8_t* const memory = texture_memory + 74u * PAGE;
    uint32_t* const in = (uint32_t*)(void*)(texture_memory + 76u * PAGE);
    d3d12_draw_buffer_t buffers[2];
    d3d12_draw_image_t image;
    uint32_t copies = draws.twins_copied;
    uint32_t targets = draws.target_count;
    unsigned kind;
    uint32_t i;
    texture_is_there = 1;
    memset(buffers, 0, sizeof(buffers));
    /* The one image for the two number formats */
    twin_colour(vertex, pixel, base, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, 0, 1.0f, "drawn linear");
    twin_colour(vertex, pixel, base, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, 1, 0.2158f, "drawn linear");
    twin_colour(vertex, pixel, base, DXGI_FORMAT_R8G8B8A8_UNORM, 2, 0.502f, "drawn as stored");
    twin_colour(vertex, pixel, base, DXGI_FORMAT_R8G8B8A8_UNORM, 3, 0.25f, "drawn as stored");
    check(draws.target_count == targets + 1u && draws.twins_copied == copies,
          "one image under two number formats, and nothing copied");
    twin_expect(vertex, sampling, base, DXGI_FORMAT_R8G8B8A8_UNORM, TWIN_SIZE, curved, readback,
                "a picture drawn on under another number format");
    for (kind = 0; kind < 4; kind++) {
        const uint64_t at = base + (kind + 1u) * 0x10000u;
        const uint16_t colour = kinds[kind][0];
        const uint16_t depth = kinds[kind][1];
        copies = draws.twins_copied;
        twin_colour(vertex, pixel, at, colour, 0, 0.25f, "depth filled as a colour");
        twin_colour(vertex, pixel, at, colour, 1, 0.75f, "depth filled as a colour");
        twin_depth(vertex, pixel, at, depth, 3, 0.625f, 0, "depth drawn on");
        twin_expect(vertex, sampling, at, colour, TWIN_SIZE, filled, readback,
                    "depth filled as a colour, and drawn on");
        twin_colour(vertex, pixel, at, colour, 1, 1.0f, "that as a colour again");
        check(draws.twins_copied == copies + 2u, "copied once each way");
        twin_expect(vertex, sampling, at, colour, TWIN_SIZE, back, readback,
                    "depth drawn on as a colour");
        twin_depth(vertex, pixel, at, depth, 0, 0.875f, 0, "and as depth");
        twin_depth(vertex, pixel, at, depth, 0, 0.875f, 0, "and as depth");
        check(draws.twins_copied == copies + 3u, "not copied when nothing was drawn between");
        twin_expect(vertex, sampling, at, colour, TWIN_SIZE, again, readback,
                    "the same, as depth again");
    }
    /* Another order of the same bits: 1.0 of 32 bits is 0, 0, 128, 63 of eight */
    {
        static const float bytes[4] = {0.0f, 0.0f, 1.0f, 0.0f};
        const uint64_t at = base + 0x60000u;
        twin_colour(vertex, pixel, at, DXGI_FORMAT_R32_FLOAT, 0, 1.0f, "bits");
        twin_colour(vertex, pixel, at, DXGI_FORMAT_R8G8B8A8_UNORM, 2, 1.0f, "the same bits");
        twin_expect(vertex, sampling, at, DXGI_FORMAT_R8G8B8A8_UNORM, TWIN_SIZE, bytes, readback,
                    "the same bits as another colour");
    }
    /* What a shader wrote as an image, as depth */
    for (i = 0; i < 4; i++) {
        texture_write((uint8_t*)(in + i), &written[i], 4);
        texture_write((uint8_t*)(in + 4u + i), &written[i], 4);
    }
    buffers[0].data = in;
    buffers[0].bytes = 256;
    buffers[1].data = in + 512;
    buffers[1].bytes = 256;
    for (kind = 0; kind < 2; kind++) {
        const uint64_t at = (uint64_t)(size_t)(memory + PAGE + kind * 1024u);
        d3d12_draw_t draw;
        texture_plain(10, (const void*)(size_t)at, DXGI_FORMAT_R32_FLOAT, 32, 4, 4);
        texture_name(&image, 10);
        image.number_format = LIVERPOOL_NUMBER_FLOAT;
        image.is_plain = kind == 0;
        dispatch_it(writing, buffers, &image, 1, 0, "depth written as an image");
        put_quarter(6570, 0, 0.0f);
        describe(&draw, vertex[0], pixel, twin_to + 0x900000u);
        draw.vertex_offset = 6570;
        draw.key.depth_format = kinds[kind][1];
        draw.key.depth_present = 1;
        draw.key.depth_control = (1u << 1) | (1u << 2) | (7u << 4);
        draw.depth.address = at;
        draw.depth.width = draw.depth.height = 4;
        draw.targets[0].width = draw.targets[0].height = 4;
        draw.viewports[0].y = draw.viewports[0].width = 4.0f;
        draw.viewports[0].height = -4.0f;
        draw.viewports[0].scissor_width = draw.viewports[0].scissor_height = 4;
        vertex_constants[1] = 0.125f;
        draw_it(&draw, "depth a shader wrote, drawn on");
        vertex_constants[1] = 0.5f;
        twin_expect(vertex, sampling, at, DXGI_FORMAT_R32_FLOAT, 4, both, readback,
                    kind ? "depth a shader wrote as a texture" : "depth a shader wrote");
    }
    /* And into one of its layers, drawn into by itself */
    {
        const uint64_t at = (uint64_t)(size_t)(memory + PAGE + 3072u);
        d3d12_texture_desc_t* const desc =
            texture_plain(10, (const void*)(size_t)at, DXGI_FORMAT_R32_FLOAT, 32, 4, 4);
        d3d12_draw_t draw;
        desc->image.depth_or_layers = 3;
        desc->levels[0].layer_bytes = 256; /* (as far apart as the console has them) */
        desc->levels[0].height = 16;
        desc->bytes = 768;
        texture_name(&image, 10);
        image.number_format = LIVERPOOL_NUMBER_FLOAT;
        image.first_layer = 1;
        dispatch_it(writing, buffers, &image, 1, 0, "a layer written as an image");
        put_quarter(6570, 0, 0.125f);
        describe(&draw, vertex[0], pixel, at + 256u);
        draw.vertex_offset = 6570;
        draw.key.target_formats[0] = DXGI_FORMAT_R32_FLOAT;
        draw.targets[0].width = draw.targets[0].height = 4;
        draw.viewports[0].y = draw.viewports[0].width = 4.0f;
        draw.viewports[0].height = -4.0f;
        draw.viewports[0].scissor_width = draw.viewports[0].scissor_height = 4;
        draw_it(&draw, "a layer a shader wrote, drawn on");
        twin_expect(vertex, sampling, at + 256u, DXGI_FORMAT_R32_FLOAT, 4, both, readback,
                    "a layer a shader wrote, drawn on");
    }
    /* Depth as memory has it: at first, when the game wrote it since, and when a shader wrote it
     * as a buffer; and not when it is cleared */
    for (kind = 0; kind < 2; kind++) {
        static const float first[4] = {0.0625f, 0.1875f, 0.3125f, 0.625f};
        static const float second[4] = {0.625f, 0.5625f, 0.6875f, 0.8125f};
        static const float third[4] = {0.625f, 0.3125f, 0.625f, 0.4375f};
        uint8_t* const at = memory + 2u * PAGE + 4096u * kind + 1024u;
        const uint64_t address = (uint64_t)(size_t)at;
        for (i = 0; i < 64; i++) {
            const float depth = i % 8u < 6u ? first[i % 8u / 2u] : 0.4375f;
            memcpy(at + i * 4u, &depth, 4);
        }
        texture_plain(11, at, DXGI_FORMAT_R32_FLOAT, 32, TWIN_SIZE, TWIN_SIZE);
        twin_depth(vertex, pixel, address, kinds[kind][1], 3, 0.625f, D3D12_DRAW_SLOT_DEPTH,
                   "depth over memory");
        twin_expect(vertex, sampling, address, DXGI_FORMAT_R32_FLOAT, TWIN_SIZE, first, readback,
                    "depth over what memory has");
        for (i = 0; i < 64; i++) {
            const float depth = i % 8u >= 2u ? second[i % 8u / 2u] : 0.4375f;
            texture_write(at + i * 4u, &depth, 4);
        }
        twin_depth(vertex, pixel, address, kinds[kind][1], 0, 0.625f, D3D12_DRAW_SLOT_DEPTH,
                   "depth over memory written since");
        twin_expect(vertex, sampling, address, DXGI_FORMAT_R32_FLOAT, TWIN_SIZE, second, readback,
                    "depth over what the game wrote since");
        /* (words are added to what is there: noughts) */
        for (i = 0; i < 64; i++) {
            const uint32_t nought = 0;
            const float depth = third[i % 8u / 2u];
            texture_write(at + i * 4u, &nought, 4);
            texture_write((uint8_t*)(in + i), &depth, 4);
        }
        buffers[1].data = at;
        dispatch_it(adding, buffers, NULL, 0, 0, "depth written as a buffer");
        twin_depth(vertex, pixel, address, kinds[kind][1], 2, 0.625f, D3D12_DRAW_SLOT_DEPTH,
                   "depth over a buffer");
        twin_expect(vertex, sampling, address, DXGI_FORMAT_R32_FLOAT, TWIN_SIZE, third, readback,
                    "depth over what a shader wrote as a buffer");
    }
    {
        /* Cleared by the draw: neither what memory has, nor what was drawn there as a colour */
        const uint64_t at = base + 0x70000u;
        d3d12_draw_t draw;
        copies = draws.twins_copied;
        twin_colour(vertex, pixel, at, DXGI_FORMAT_R32_FLOAT, 0, 0.75f, "a colour");
        put_quarter(6570, 2, 0.0f);
        describe(&draw, vertex[0], pixel, twin_to + 0x800000u);
        draw.vertex_offset = 6570;
        draw.key.depth_format = DXGI_FORMAT_D32_FLOAT;
        draw.key.depth_present = 1;
        draw.key.depth_control = (1u << 1) | (1u << 2) | (7u << 4);
        draw.depth.address = at;
        draw.depth.width = draw.depth.height = TWIN_SIZE;
        draw.depth_clears = D3D12_DRAW_CLEAR_DEPTH;
        draw.targets[0].width = draw.targets[0].height = TWIN_SIZE;
        draw.viewports[0].y = draw.viewports[0].width = (float)TWIN_SIZE;
        draw.viewports[0].height = -(float)TWIN_SIZE;
        draw.viewports[0].scissor_width = draw.viewports[0].scissor_height = TWIN_SIZE;
        vertex_constants[1] = 0.375f;
        draw_it(&draw, "depth cleared there");
        vertex_constants[1] = 0.5f;
        twin_expect(vertex, sampling, at, DXGI_FORMAT_R32_FLOAT, TWIN_SIZE, gone, readback,
                    "depth cleared where a colour was");
        check(draws.twins_copied == copies, "and nothing copied that is cleared");
    }
    texture_descs[11].bytes = 0;
}

#define ARGUMENTS_PAGE (WORDS_PAGE + 20u)

/* @count words of the game's memory, or with @adding, made those by the GPU: the game's are
 * then nought */
static void put_arguments(uint32_t* at, const uint32_t* words, uint32_t count,
                          const d3d12_shader_t* adding) {
    static const uint32_t nought[64] = {0};
    uint32_t* const from = (uint32_t*)(void*)(texture_memory + (ARGUMENTS_PAGE + 2u) * PAGE);
    if (!adding) {
        texture_write((uint8_t*)at, words, count * 4u);
    } else {
        d3d12_draw_buffer_t buffers[2];
        d3d12_draws_fill(&draws, (uint64_t)(size_t)at, 256, 0);
        memset(buffers, 0, sizeof(buffers));
        texture_write((uint8_t*)from, nought, sizeof(nought));
        texture_write((uint8_t*)from, words, count * 4u);
        buffers[0].data = from;
        buffers[0].bytes = 256;
        buffers[1].data = at;
        buffers[1].bytes = 256;
        dispatch_it(adding, buffers, NULL, 0, 0, "arguments made");
    }
}

/* How many pixels of the target at @address were drawn into */
static uint32_t drawn_pixels(uint64_t address, ID3D12Resource* readback) {
    d3d12_drawn_target_t* const target = d3d12_draws_target_at(&draws, address);
    uint32_t row_pitch = 0;
    uint32_t drawn = 0;
    uint32_t i;
    const uint8_t* const pixels = target ? look(&target->image, readback, &row_pitch) : NULL;
    for (i = 0; pixels && i < TARGET_SIZE * TARGET_SIZE; i++) {
        float pixel[4];
        memcpy(pixel, pixels + (size_t)(i / TARGET_SIZE) * row_pitch + (i % TARGET_SIZE) * 16u,
               sizeof(pixel));
        drawn += pixel[3] != 0.0f;
    }
    if (pixels) {
        ID3D12Resource_Unmap(readback, 0, NULL);
    }
    return drawn;
}

static void draw_indirect(d3d12_shader_t* const* vertex, const d3d12_shader_t* starting,
                          const d3d12_shader_t* pixel, const d3d12_shader_t* adding,
                          ID3D12Resource* readback) {
    /* Vertices, instances, first vertex, first instance: a quarter each, the last the second
     * instance's, two quarters on */
    static const uint32_t plain[12] = {4, 1, 0, 0, 4, 1, 8, 0, 4, 1, 4, 1};
    /* Indices, instances, first index, base vertex, first instance */
    static const uint32_t indexed[10] = {4, 1, 0, 8, 0, 4, 1, 4, 3, 1};
    /* Eight words on from each other; quads' corners in their order are from the sixteenth on */
    static const uint32_t apart[24] = {4, 1, 0, 0, 9, 9, 9, 9, 4, 1, 8, 0,
                                       9, 9, 9, 9, 4, 1, 4, 1, 9, 9, 9, 9};
    static const uint32_t indexed_apart[18] = {4, 1, 0, 8, 0, 9, 9, 9, 4,
                                               1, 4, 3, 1, 9, 9, 9, 9, 9};
    static const uint32_t quads[12] = {11, 1, 16, 0, 4, 1, 24, 0, 4, 1, 20, 1};
    static const uint32_t fans[12] = {4, 1, 16, 0, 4, 1, 24, 0, 4, 1, 20, 1};
    static const uint32_t indexed_quads[15] = {4, 1, 1, 16, 0, 5, 1, 5, 16, 0, 900, 1, 9, 16, 0};
    static const char* const names[2] = {"by the game", "by the GPU"};
    uint64_t to = COLOUR_ADDRESS + 0x5000000u;
    /* The first eight are for the game's words, the next for the GPU's: a page is one's */
    test_vertex_t* const vertices = (test_vertex_t*)(void*)(texture_memory + ARGUMENTS_PAGE * PAGE);
    uint32_t* const indices = (uint32_t*)(void*)(texture_memory + (ARGUMENTS_PAGE + 1u) * PAGE);
    uint32_t* const game = (uint32_t*)(void*)(texture_memory + (ARGUMENTS_PAGE + 8u) * PAGE);
    d3d12_vertex_attribute_t moved[3];
    uint32_t lines[2][2];
    unsigned way;
    uint32_t i;
    for (i = 0; i < 3; i++) {
        put_quarter(i * 4u, i, 0.25f * (float)(i + 1u));
        put_quarter(16u + i * 4u, i, 0.25f * (float)(i + 1u));
        {
            const test_vertex_t third = vertex_memory[18u + i * 4u];
            vertex_memory[18u + i * 4u] = vertex_memory[19u + i * 4u];
            vertex_memory[19u + i * 4u] = third;
        }
    }
    texture_write((uint8_t*)vertices, vertex_memory, 32u * sizeof(*vertices));
    for (i = 0; i < 13; i++) {
        /* Of quads, the first not of any; 16 bits each, and 32 */
        const uint32_t index = i == 0 ? 15u : i - 1u;
        const uint16_t half = (uint16_t)index;
        texture_write((uint8_t*)((uint16_t*)(void*)(indices + 16) + i), &half, 2);
        texture_write((uint8_t*)(indices + 32 + i), &index, 4);
    }
    for (i = 0; i < 8; i++) {
        /* With the base added, the third quarter's and the second's */
        const uint32_t index = i < 4 ? i : i - 3u;
        texture_write((uint8_t*)(indices + i), &index, 4);
    }
    memcpy(moved, attributes, sizeof(moved));
    for (i = 0; i < 2; i++) {
        moved[i].address =
            moved[i].address - (uint64_t)(size_t)vertex_memory + (uint64_t)(size_t)vertices;
        moved[i].size = 32u * sizeof(*vertices) - (i ? 2u * sizeof(float) : 0u);
    }
    for (way = 0; way < 2; way++) {
        const d3d12_shader_t* const by = way ? adding : NULL;
        uint32_t* const arguments =
            (uint32_t*)(void*)(texture_memory + (ARGUMENTS_PAGE + 3u + way * 2u) * PAGE + 16u);
        uint32_t* const counts =
            (uint32_t*)(void*)(texture_memory + (ARGUMENTS_PAGE + 4u + way * 2u) * PAGE);
        const uint32_t two = 2;
        float reds[4];
        d3d12_draw_t draw;
#define INDIRECT(shader, bytes, many)                                                              \
    to += 0x10000u;                                                                                \
    describe(&draw, shader, pixel, to);                                                            \
    draw.attributes = moved;                                                                       \
    draw.vertex_count = draw.instance_count = 0;                                                   \
    draw.arguments_address = (uint64_t)(size_t)arguments;                                          \
    draw.arguments_stride = (bytes);                                                               \
    draw.arguments_count = (many)
        printf("d3d12_draws_test: arguments written %s\n", names[way]);
        put_arguments(arguments, plain, 12, by);
        INDIRECT(vertex[0], 16, 1);
        draw_it(&draw, "one indirect draw");
        reds[0] = 0.25f;
        reds[1] = reds[2] = reds[3] = -1.0f;
        expect(to, readback, reds, 0.75f, "one indirect draw");
        INDIRECT(vertex[0], 16, 3);
        draw_it(&draw, "three indirect draws");
        reds[2] = 0.75f;
        reds[3] = 0.5f;
        expect(to, readback, reds, 0.75f, "three indirect draws, one of the second instance");
        /* As many as memory says */
        put_arguments(counts, &two, 1, by);
        INDIRECT(vertex[0], 16, 3);
        draw.count_address = (uint64_t)(size_t)counts;
        draw_it(&draw, "two of three");
        reds[3] = -1.0f;
        expect(to, readback, reds, 0.75f, "two of three indirect draws");
        /* Told where they start */
        INDIRECT(starting, 16, 3);
        vertex_buffers[2].is_draw_start = 1;
        vertex_buffers[2].bytes = 8;
        draw.stages[D3D12_PIPELINE_STAGE_VERTEX].buffer_count = 3;
        draw_it(&draw, "told where they start");
        reds[0] = 0.0f;
        reds[2] = 8.0f;
        reds[3] = 1004.0f;
        expect(to, readback, reds, 0.75f, "indirect draws whose shader knows where they start");
        /* Indexed, told as well */
        put_arguments(arguments, indexed, 10, by);
        INDIRECT(starting, 20, 2);
        draw.stages[D3D12_PIPELINE_STAGE_VERTEX].buffer_count = 3;
        draw.indices = indices;
        draw.index_size = 4;
        draw.vertex_count = 8;
        draw_it(&draw, "indexed indirect draws");
        reds[0] = reds[1] = -1.0f;
        reds[2] = 8.0f;
        reds[3] = 1003.0f;
        expect(to, readback, reds, 0.75f, "indexed indirect draws");
        INDIRECT(vertex[0], 20, 2);
        draw.indices = indices;
        draw.index_size = 4;
        draw.vertex_count = 8;
        draw_it(&draw, "indexed, all at once");
        reds[2] = 0.75f;
        reds[3] = 0.5f;
        expect(to, readback, reds, 0.75f, "indexed indirect draws, all at once");
        /* As many as memory says, made one by one */
        put_arguments(arguments, plain, 12, by);
        INDIRECT(starting, 16, 3);
        draw.stages[D3D12_PIPELINE_STAGE_VERTEX].buffer_count = 3;
        draw.count_address = (uint64_t)(size_t)counts;
        draw_it(&draw, "two of three, told where they start");
        reds[0] = 0.0f;
        reds[1] = -1.0f;
        reds[2] = 8.0f;
        reds[3] = -1.0f;
        expect(to, readback, reds, 0.75f, "two of three whose shader knows where they start");
        /* Further apart than one is long */
        put_arguments(arguments, apart, 24, by);
        INDIRECT(vertex[0], 32, 3);
        draw_it(&draw, "far apart");
        reds[0] = 0.25f;
        reds[2] = 0.75f;
        reds[3] = 0.5f;
        expect(to, readback, reds, 0.75f, "three indirect draws far apart");
        INDIRECT(vertex[0], 32, 3);
        draw.count_address = (uint64_t)(size_t)counts;
        draw_it(&draw, "two of three far apart");
        reds[3] = -1.0f;
        expect(to, readback, reds, 0.75f, "two of three indirect draws far apart");
        put_arguments(arguments, indexed_apart, 18, by);
        INDIRECT(vertex[0], 32, 2);
        draw.indices = indices;
        draw.index_size = 4;
        draw.vertex_count = 8;
        draw_it(&draw, "indexed, far apart");
        reds[0] = -1.0f;
        reds[3] = 0.5f;
        expect(to, readback, reds, 0.75f, "indexed indirect draws far apart");
        /* Quads are drawn with indices made for them */
        put_arguments(arguments, quads, 12, by);
        INDIRECT(vertex[0], 16, 1);
        draw.key.primitive_type = LIVERPOOL_PRIMITIVE_QUAD_LIST;
        draw_it(&draw, "indirect quads");
        reds[0] = 0.25f;
        reds[1] = 0.5f;
        reds[2] = reds[3] = -1.0f;
        expect(to, readback, reds, 0.75f, "two quads and a corner of a third");
        INDIRECT(vertex[0], 16, 3);
        draw.key.primitive_type = LIVERPOOL_PRIMITIVE_QUAD_LIST;
        draw_it(&draw, "three draws of quads");
        reds[2] = 0.75f;
        reds[3] = 0.5f;
        expect(to, readback, reds, 0.75f, "three indirect draws of quads");
        INDIRECT(vertex[0], 16, 3);
        draw.key.primitive_type = LIVERPOOL_PRIMITIVE_QUAD_LIST;
        draw.count_address = (uint64_t)(size_t)counts;
        draw_it(&draw, "two of three draws of quads");
        reds[3] = -1.0f;
        expect(to, readback, reds, 0.75f, "two of three indirect draws of quads");
        INDIRECT(starting, 16, 3);
        draw.key.primitive_type = LIVERPOOL_PRIMITIVE_QUAD_LIST;
        draw.stages[D3D12_PIPELINE_STAGE_VERTEX].buffer_count = 3;
        draw.count_address = (uint64_t)(size_t)counts;
        draw_it(&draw, "quads told where they start");
        reds[0] = reds[1] = 16.0f;
        reds[2] = 24.0f;
        expect(to, readback, reds, 0.75f, "two of three draws of quads that know their start");
        /* The same corners are a fan */
        INDIRECT(vertex[0], 16, 3);
        draw.key.primitive_type = LIVERPOOL_PRIMITIVE_TRIANGLE_FAN;
        put_arguments(arguments, fans, 12, by);
        draw_it(&draw, "indirect fans");
        reds[0] = 0.25f;
        reds[1] = -1.0f;
        reds[2] = 0.75f;
        reds[3] = 0.5f;
        expect(to, readback, reds, 0.75f, "three indirect fans");
        /* Of the game's indices, from one that is no multiple of four on, and past the last */
        put_arguments(arguments, indexed_quads, 15, by);
        for (i = 0; i < 2; i++) {
            INDIRECT(vertex[0], 20, 3);
            draw.key.primitive_type = LIVERPOOL_PRIMITIVE_QUAD_LIST;
            draw.indices = i ? (const void*)(indices + 16) : (const void*)(indices + 32);
            draw.index_size = i ? 2 : 4;
            draw.vertex_count = 13;
            draw_it(&draw, "indexed indirect quads");
            reds[0] = 0.25f;
            reds[1] = 0.5f;
            reds[2] = 0.75f;
            reds[3] = -1.0f;
            expect(to, readback, reds, 0.75f, "indexed indirect quads");
        }
        /* A closed line, the same whoever makes its indices */
        put_arguments(arguments, fans, 12, by);
        for (i = 0; i < 2; i++) {
            INDIRECT(vertex[0], 16, 3);
            draw.key.primitive_type =
                i ? LIVERPOOL_PRIMITIVE_LINE_LOOP : LIVERPOOL_PRIMITIVE_LINE_STRIP;
            draw_it(&draw, "indirect lines");
            lines[way][i] = drawn_pixels(to, readback);
        }
        check(lines[way][0] != 0 && lines[way][1] > lines[way][0] && lines[way][1] == lines[0][1],
              "three closed lines");
        /* The game's arguments, and as many as a shader says */
        if (way) {
            put_arguments(game, plain, 12, NULL);
            INDIRECT(starting, 16, 3);
            draw.arguments_address = (uint64_t)(size_t)game;
            draw.stages[D3D12_PIPELINE_STAGE_VERTEX].buffer_count = 3;
            draw.count_address = (uint64_t)(size_t)counts;
            draw_it(&draw, "the game's arguments and a shader's number");
            reds[0] = 0.0f;
            reds[1] = -1.0f;
            reds[2] = 8.0f;
            reds[3] = -1.0f;
            expect(to, readback, reds, 0.75f, "two of the game's three, as a shader says");
        }
    }
#undef INDIRECT
    /* Indices a shader wrote, of what is not drawn as it is */
    {
        static const uint32_t corners[8] = {0, 1, 2, 3, 4, 5, 6, 7};
        /* Nothing, the end of a strip, and a strip: 16 bits each */
        static const uint32_t strips[4] = {0, 0xffff0000u, 0x00080007u, 0x000a0009u};
        uint32_t* const made =
            (uint32_t*)(void*)(texture_memory + (ARGUMENTS_PAGE + 7u) * PAGE + 16u);
        d3d12_draw_t draw;
        float reds[4];
        put_arguments(made, corners, 8, adding);
        to += 0x10000u;
        describe(&draw, vertex[0], pixel, to);
        draw.attributes = moved;
        draw.key.primitive_type = LIVERPOOL_PRIMITIVE_QUAD_LIST;
        draw.indices = made;
        draw.index_size = 4;
        draw.vertex_count = 8;
        draw.vertex_offset = 16;
        draw.instance_count = 1;
        draw_it(&draw, "quads of a shader's indices");
        reds[0] = 0.25f;
        reds[1] = 0.5f;
        reds[2] = reds[3] = -1.0f;
        expect(to, readback, reds, 0.75f, "quads of indices a shader wrote");
        put_arguments(made, strips, 4, adding);
        to += 0x10000u;
        describe(&draw, vertex[1], pixel, to);
        draw.attributes = moved;
        draw.key.strip_cut = D3D12_PIPELINE_STRIP_CUT_16;
        draw.indices = made;
        draw.index_size = 2;
        draw.vertex_count = 8;
        draw.vertex_offset = 1;
        draw.instance_count = 1;
        draw_it(&draw, "a strip of a shader's indices");
        expect_numbers(to, readback, 2, 8.0f, "a numbered strip of indices a shader wrote");
    }
}

/* --- A mesh that stands still --- */

#define MESH_VERTICES 200u
#define MESH_INDICES 2000u

/* The quarter's four corners, and its last one over and over */
static void mesh_put(unsigned quarter, float red) {
    test_vertex_t* const mesh = (test_vertex_t*)(void*)mesh_memory;
    uint32_t i;
    put_quarter(50, quarter, red);
    for (i = 0; i < sizeof(mesh_watched); i++) {
        if (mesh_watched[i]) {
            mesh_watched[i] = 0;
            d3d12_textures_written(&draws.textures, (uint64_t)(size_t)(mesh_memory + i * PAGE), 8);
        }
    }
    for (i = 0; i < MESH_VERTICES; i++) {
        mesh[i] = vertex_memory[50u + (i < 3u ? i : 3u)];
    }
}

static void draw_standing_still(d3d12_shader_t* const* vertex, const d3d12_shader_t* pixel,
                                ID3D12Resource* readback) {
    const uint64_t to = COLOUR_ADDRESS + 0x7000000u;
    uint16_t* indices;
    uint32_t copies = 0;
    uint32_t reads = 0;
    uint32_t i;
    mesh_memory = (uint8_t*)(((size_t)mesh_space + PAGE - 1u) & ~(size_t)(PAGE - 1u));
    indices = (uint16_t*)(void*)(mesh_memory + 4u * PAGE);
    for (i = 0; i < MESH_INDICES; i++) {
        indices[i] = (uint16_t)(i < MESH_VERTICES ? i : MESH_VERTICES - 1u);
    }
    mesh_put(1, 0.25f);
    for (i = 0; i < 40; i++) {
        d3d12_draw_t draw;
        float reds[4];
        if (i == 12) {
            check(draws.still.copies == copies + 2u && draws.still.reads >= reads + 16u,
                  "a mesh that stands still is copied once, vertices and indices");
            check(mesh_watched[0] && mesh_watched[4], "and watched");
            copies = draws.still.copies;
            mesh_put(1, 0.75f); /* and is changed by the game, just before it is drawn */
        } else if (i == 0) {
            copies = draws.still.copies;
            reads = draws.still.reads;
        }
        describe(&draw, vertex[0], pixel, to + (uint64_t)i * 0x10000u);
        attributes[0].address = (uint64_t)(size_t)mesh_memory;
        attributes[1].address = (uint64_t)(size_t)mesh_memory + 2u * sizeof(float);
        attributes[0].size = MESH_VERTICES * sizeof(test_vertex_t);
        attributes[1].size = MESH_VERTICES * sizeof(test_vertex_t) - 2u * sizeof(float);
        draw.indices = indices;
        draw.index_size = 2;
        draw.vertex_count = MESH_INDICES;
        draw_it(&draw, "a mesh that stands still");
        reds[0] = reds[2] = reds[3] = -1.0f;
        reds[1] = i < 12 ? 0.25f : 0.75f;
        expect(to + (uint64_t)i * 0x10000u, readback, reds, 0.75f, "a mesh that stands still");
        d3d12_draws_frame(&draws);
    }
    check(draws.still.copies == copies + 2u, "written, it is copied once more, later");
    mesh_memory = NULL;
    make_attributes();
}

/* --- What is kept between runs --- */

#define KEPT_RECORDS 256u
static struct {
    uint64_t key_hash;
    int is_compute;
    void* record;
    size_t size;
} kept_records[KEPT_RECORDS];
static uint32_t kept_count; /* the making thread's until it has finished */
static const d3d12_shader_t* kept_before[32];
static d3d12_shader_t* kept_again[32];
static uint32_t kept_shaders;
static const d3d12_shader_t* kept_lost; /* one whose bytes are gone */

static void kept_record(uint64_t key_hash, int is_compute, void* record, size_t size) {
    if (kept_count == KEPT_RECORDS) {
        free(record);
        return;
    }
    kept_records[kept_count].key_hash = key_hash;
    kept_records[kept_count].is_compute = is_compute;
    kept_records[kept_count].record = record;
    kept_records[kept_count++].size = size;
}

static void kept_each(void (*fn)(void* ctx, const void* record, size_t size), void* ctx) {
    const uint32_t count = kept_count;
    uint32_t i;
    for (i = 0; i < count; i++) {
        fn(ctx, kept_records[i].record, kept_records[i].size);
    }
}

/* A shader's hash is where it was, here: what was packed of it, made a shader again */
static const d3d12_shader_t* kept_shader(uint64_t stage_hash) {
    const d3d12_shader_t* const before = (const d3d12_shader_t*)(size_t)stage_hash;
    uint32_t i;
    if (before == kept_lost) {
        return NULL;
    }
    for (i = 0; i < kept_shaders; i++) {
        if (kept_before[i] == before) {
            return kept_again[i];
        }
    }
    if (i < 32u) {
        const size_t size = d3d12_shader_pack(before, NULL);
        uint8_t* const packed = (uint8_t*)malloc(size + 1);
        if (packed) {
            check(d3d12_shader_pack(before, packed) == size, "a shader packed as it said");
            check(d3d12_shader_is_packed(before, packed, size), "its bytes are known again");
            kept_again[i] = d3d12_shader_unpack(packed, size);
            check(kept_again[i] && kept_again[i]->bytecode_size == before->bytecode_size &&
                      kept_again[i]->kind == before->kind &&
                      d3d12_shader_is_packed(kept_again[i], packed, size),
                  "and make the same shader");
            check(!d3d12_shader_unpack(packed, size - 1) &&
                      !d3d12_shader_unpack(packed, size + 1) && !d3d12_shader_unpack(packed, 8),
                  "bytes cut short make none");
            packed[size - 1] ^= 1u;
            check(!d3d12_shader_is_packed(before, packed, size), "another container is another");
            packed[0] ^= 1u;
            check(!d3d12_shader_unpack(packed, size), "nor do another's");
            free(packed);
        }
        kept_before[i] = before;
        kept_shaders++;
        return kept_again[i];
    }
    return NULL;
}

static const d3d12_kept_host_t kept_host = {kept_record, kept_each, kept_shader};

/* The next run: every pipeline of the one before is there at the first draw */
static void draw_next_run(d3d12_shader_t* const* vertex, const d3d12_shader_t* pixel,
                          const d3d12_shader_t* lost, ID3D12Resource* readback,
                          const d3d12_device_t* device) {
    const uint32_t records = kept_count;
    d3d12_kept_counts_t counts;
    d3d12_draw_t draw;
    float reds[4];
    uint32_t i, with_lost = 0, computes = 0;
    kept_lost = lost;
    for (i = 0; i < records; i++) {
        const d3d12_pipeline_key_t* key;
        d3d12_pipeline_driver_blob_t blob;
        int is_compute;
        check(d3d12_pipeline_record_read(kept_records[i].record, kept_records[i].size,
                                         device->adapter_identity, &key, &is_compute, &blob.bytes,
                                         &blob.size),
              "a record that can be read");
        check(key && is_compute == kept_records[i].is_compute &&
                  d3d12_pipeline_key_hash(key, is_compute) == kept_records[i].key_hash,
              "of the key it is kept under");
        computes += is_compute ? 1u : 0u;
        with_lost += key && key->stage_hashes[0] == (uint64_t)(size_t)lost;
    }
    check(records > 10 && computes > 1 && with_lost != 0, "pipelines of both kinds were kept");
    if (!d3d12_draws_create(&draws, device, DXGI_FORMAT_R8G8B8A8_UNORM)) {
        check(0, "what draws are made with, again");
        return;
    }
    /* One that is not a record at all, among them */
    kept_records[records].record = calloc(1, 64);
    kept_records[records].size = 64;
    kept_count = records + 1u;
    d3d12_draws_keep(&draws, &kept_host, &counts);
    check(counts.records == records + 1u, "every record was looked at");
    check(counts.made == records - with_lost,
          "every pipeline is made but those whose shader is gone");
    check(counts.from_driver <= counts.made, "and as many or fewer from the driver's part");
    printf("d3d12_draws_test: %u pipelines made ahead, %u from what the driver had made\n",
           (unsigned)counts.made, (unsigned)counts.from_driver);
    check(kept_count == records + 1u + counts.made - counts.from_driver,
          "what the driver had made is not kept again");
    put_quarter(0, 0, 0.25f);
    describe(&draw, vertex[0], pixel, COLOUR_ADDRESS);
    draw.instance_count = 2;
    check(d3d12_draws_draw(&draws, &draw) == D3D12_DRAWN, "the first draw is not left out");
    reds[0] = 0.25f;
    reds[1] = -1.0f;
    reds[2] = 0.25f;
    reds[3] = -1.0f;
    expect(COLOUR_ADDRESS, readback, reds, 0.75f, "a draw with a pipeline made ahead");
    d3d12_draws_destroy(&draws);
}

/* What the system's Direct3D 12 does not forgive, with the checker that knows its rules
 * (d3d12_strict.h) between the renderer and the one the tests run on */
#ifdef SHADPS4_LIBRETRO_TESTS_D3D12_STRICT_H
static void draw_strictly(d3d12_shader_t* const* vertex, const d3d12_shader_t* pixel,
                          const d3d12_shader_t* adding, const d3d12_shader_t* writing,
                          ID3D12Resource* readback) {
    const uint64_t address = COLOUR_ADDRESS + 0x900000u;
    const unsigned faults = d3d12_strict_faults();
    ID3D12GraphicsCommandList* list;
    d3d12_draw_t draw;
    d3d12_draw_buffer_t none[2];
    d3d12_draw_image_t no_image;
    char text[192];
    uint64_t words[2];
    uint32_t state = 12345;
    float reds[4];
    uint32_t i;

    /* A target that is not there before one that is: the first has a view all the same */
    put_quarter(0, 0, 0.25f);
    describe(&draw, vertex[0], pixel, 0);
    draw.key.target_count = 2;
    draw.key.target_formats[0] = DXGI_FORMAT_UNKNOWN;
    draw.key.target_formats[1] = DXGI_FORMAT_R32G32B32A32_FLOAT;
    draw.key.target_number_formats[1] = LIVERPOOL_NUMBER_FLOAT;
    draw.key.target_write_masks[1] = 0xf;
    draw.targets[1] = draw.targets[0];
    draw.targets[1].address = address;
    draw_it(&draw, "a target after a gap");

    /* Buffers and an image to write that are not there */
    memset(none, 0, sizeof(none));
    memset(&no_image, 0, sizeof(no_image));
    dispatch_it(adding, none, &no_image, 1, 0, "nothing to write to");
    dispatch_it(writing, none, &no_image, 1, 0, "no image to write to");

    /* Samplers of any words */
    for (i = 0; i < 1500; i++) {
        D3D12_GPU_DESCRIPTOR_HANDLE table;
        D3D12_SAMPLER_DESC sampler;
        unsigned part;
        for (part = 0; part < 4; part++) {
            state = state * 1664525u + 1013904223u;
            words[part / 2u] = words[part / 2u] << 32 | (state ^ state >> 13);
        }
        liverpool_d3d12_sampler(words[0], words[1], NULL, (int)(i & 1u), &sampler);
        if (!d3d12_sampler_tables_get(&draws.samplers, &draws.device, &sampler, 1, &table)) {
            d3d12_device_wait(&draws.device, d3d12_draws_submit(&draws));
            d3d12_sampler_tables_reset(&draws.samplers);
        }
    }
    check(d3d12_strict_faults() == faults, "nothing Direct3D 12 would lose the device for");

    /* A list the device refuses is not given to it. The draws after it go one by one, and are
     * all there */
    describe(&draw, vertex[0], pixel, address + 0x10000u);
    draw_it(&draw, "a draw before the refusal");
    d3d12_device_wait(&draws.device, d3d12_draws_submit(&draws));
    check(!d3d12_draws_trouble(&draws, text, sizeof(text)), "no trouble yet");
    list = d3d12_draws_list(&draws);
    d3d12_strict_expect(1);
    ID3D12GraphicsCommandList_CopyBufferRegion(list, readback, READBACK_BYTES - 4u,
                                               draws.stream.resource, 0, 64);
    d3d12_draws_submit(&draws);
    check(draws.commands.refused_lists == 1 && draws.is_apart, "a list was refused");
    check(d3d12_draws_trouble(&draws, text, sizeof(text)) && strstr(text, "refused a list"),
          "which is said");
    put_quarter(0, 1, 0.5f);
    draw_it(&draw, "a draw after the refusal");
    check(draws.list == NULL, "it has a batch of its own");
    reds[0] = 0.25f;
    reds[1] = 0.5f;
    reds[2] = reds[3] = -1.0f;
    expect(address + 0x10000u, readback, reds, 0.75f, "what was drawn before and after");

    /* A draw that is refused itself is named, and one that always is is left out */
    for (i = 0; i < 3; i++) {
        list = d3d12_draws_list(&draws);
        d3d12_strict_expect(1);
        ID3D12GraphicsCommandList_CopyBufferRegion(list, readback, READBACK_BYTES - 4u,
                                                   draws.stream.resource, 0, 64);
        check(d3d12_draws_draw(&draws, &draw) == D3D12_DRAWN, "a draw that is refused");
        check(d3d12_draws_trouble(&draws, text, sizeof(text)) && strstr(text, "refused a draw"),
              "is named");
    }
    check(d3d12_draws_draw(&draws, &draw) == D3D12_DRAW_PIPELINE_FAILED, "and then left out");
    for (i = 0; i < 2; i++) {
        d3d12_draws_frame(&draws);
    }
    check(!draws.is_apart, "draws go together again");
    check(!d3d12_device_reached(&draws.device, draws.device.fence_submitted + 1u) &&
              !draws.device.is_lost,
          "the device is still there");
    check(d3d12_strict_faults() == faults, "and nothing was given to it that it refused");
}
#endif

/* A point drawn through the geometry shader, and what it makes of it */
static void draw_geometry(d3d12_shader_t* const* vertex, const d3d12_shader_t* geometry,
                          const d3d12_shader_t* reading, ID3D12Resource* readback) {
    static const float width[4] = {0.0f, 4.0f, 0.0f, 0.0f};
    const uint64_t address = COLOUR_ADDRESS + 0x700000u;
    d3d12_draw_buffer_t buffers[2];
    d3d12_draw_t draw;
    const uint8_t* pixels;
    d3d12_drawn_target_t* target;
    uint32_t row_pitch = 0;
    uint32_t wrong = 0;
    uint32_t x;
    uint32_t y;
    vertex_memory[6300].position[0] = 2.0f;
    vertex_memory[6300].position[1] = 3.0f;
    vertex_memory[6300].colour[0] = 0.25f;
    vertex_memory[6300].colour[1] = 0.5f;
    vertex_memory[6300].colour[3] = 1.0f;
    memset(buffers, 0, sizeof(buffers));
    buffers[0].data = width;
    buffers[0].bytes = sizeof(width);
    buffers[1].data = window_constants;
    buffers[1].bytes = sizeof(window_constants);
    buffers[1].is_host = 1;
    describe(&draw, vertex[0], reading, address);
    draw.key.primitive_type = LIVERPOOL_PRIMITIVE_POINT_LIST;
    draw.key.stage_hashes[D3D12_PIPELINE_STAGE_GEOMETRY] = (uint64_t)(size_t)geometry;
    draw.stages[D3D12_PIPELINE_STAGE_GEOMETRY].shader = geometry;
    draw.stages[D3D12_PIPELINE_STAGE_GEOMETRY].buffers = buffers;
    draw.stages[D3D12_PIPELINE_STAGE_GEOMETRY].buffer_count = 2;
    draw.turns_y = 1;
    draw.viewports[0].y = 0.0f;
    draw.viewports[0].height = (float)TARGET_SIZE;
    draw.vertex_count = 1;
    draw.vertex_offset = 6300;
    draw_it(&draw, "a point through a geometry shader");
    target = d3d12_draws_target_at(&draws, address);
    pixels = target ? look(&target->image, readback, &row_pitch) : NULL;
    check(pixels != NULL, "a geometry shader's picture");
    for (y = 0; pixels && y < TARGET_SIZE; y++) {
        for (x = 0; x < TARGET_SIZE; x++) {
            const int in = ((x >= 2 && x < 4) || (x >= 8 && x < 10)) && y >= 3 && y < 10;
            float pixel[4];
            memcpy(pixel, pixels + (size_t)y * row_pitch + (size_t)x * 16u, sizeof(pixel));
            if (pixel[0] != (in ? 0.25f : 0.0f) || pixel[1] != (in ? 0.5f : 0.0f) ||
                pixel[2] != (in ? 0.75f : 0.0f)) {
                if (!wrong) {
                    printf("d3d12_draws_test: geometry: pixel %u,%u is %g %g %g\n", x, y, pixel[0],
                           pixel[1], pixel[2]);
                }
                wrong++;
            }
        }
    }
    check(wrong == 0, "a geometry shader makes two rectangles of a point, half of each clipped");
    if (pixels) {
        ID3D12Resource_Unmap(readback, 0, NULL);
    }
}

/* A patch of four points through a hull and a domain shader */
static void draw_tessellated(d3d12_shader_t* const* vertex, const d3d12_shader_t* hull,
                             const d3d12_shader_t* domain, const d3d12_shader_t* pixel,
                             ID3D12Resource* readback) {
    static const float levels[2] = {2.0f, 0.0f};
    static const uint32_t row[2] = {7, 0};
    const uint64_t address = COLOUR_ADDRESS + 0x980000u;
    d3d12_draw_buffer_t hull_buffers[1];
    d3d12_draw_buffer_t buffers[2];
    d3d12_draw_t draw;
    unsigned i;
    for (i = 0; i < 4; i++) {
        test_vertex_t* const at = &vertex_memory[6310 + i];
        at->colour[0] = i == 3 ? 12.0f : 4.0f;
        at->colour[1] = i == 3 ? 9.0f : 2.0f;
    }
    memset(hull_buffers, 0, sizeof(hull_buffers));
    memset(buffers, 0, sizeof(buffers));
    hull_buffers[0].data = levels;
    hull_buffers[0].bytes = sizeof(levels);
    buffers[0].data = row;
    buffers[0].bytes = sizeof(row);
    buffers[1].data = window_constants;
    buffers[1].bytes = sizeof(window_constants);
    buffers[1].is_host = 1;
    describe(&draw, vertex[0], pixel, address);
    draw.key.primitive_type = LIVERPOOL_PRIMITIVE_PATCH;
    draw.key.patch_control_points = 4;
    draw.key.stage_hashes[D3D12_PIPELINE_STAGE_HULL] = (uint64_t)(size_t)hull;
    draw.key.stage_hashes[D3D12_PIPELINE_STAGE_DOMAIN] = (uint64_t)(size_t)domain;
    draw.stages[D3D12_PIPELINE_STAGE_HULL].shader = hull;
    draw.stages[D3D12_PIPELINE_STAGE_HULL].buffers = hull_buffers;
    draw.stages[D3D12_PIPELINE_STAGE_HULL].buffer_count = 1;
    draw.stages[D3D12_PIPELINE_STAGE_DOMAIN].shader = domain;
    draw.stages[D3D12_PIPELINE_STAGE_DOMAIN].buffers = buffers;
    draw.stages[D3D12_PIPELINE_STAGE_DOMAIN].buffer_count = 2;
    draw.turns_y = 1;
    draw.viewports[0].y = 0.0f;
    draw.viewports[0].height = (float)TARGET_SIZE;
    draw.vertex_count = 4;
    draw.vertex_offset = 6310;
    draw_it(&draw, "a patch through a hull and a domain shader");
    expect_box(address, readback, 4, 2, 12, 9, 0.75f,
               "a patch divided as its hull shader says, placed by its domain shader");
}

/* --- A frame drawn smaller than the game takes it to be --- */

/* Every pixel of the target at @address, which is @size pixels wide and high: the place of the
 * game's pixel that it stands for, and the width of an image the game has as TARGET_SIZE */
static void expect_places(uint64_t address, ID3D12Resource* readback, uint32_t size,
                          const char* what) {
    d3d12_drawn_target_t* const target = d3d12_draws_target_at(&draws, address);
    const uint8_t* pixels;
    uint32_t row_pitch = 0;
    uint32_t wrong = 0;
    uint32_t x;
    uint32_t y;
    if (!target || target->image.desc.width != size || target->image.desc.height != size ||
        target->width != TARGET_SIZE) {
        printf("d3d12_draws_test: FAILED: %s: %u wide\n", what,
               target ? target->image.desc.width : 0u);
        failures++;
        return;
    }
    pixels = look(&target->image, readback, &row_pitch);
    for (y = 0; pixels && y < size; y++) {
        for (x = 0; x < size; x++) {
            float pixel[4];
            memcpy(pixel, pixels + (size_t)y * row_pitch + (size_t)x * 16u, sizeof(pixel));
            if (pixel[0] != (float)((2u * x + 1u) * TARGET_SIZE / (2u * size)) ||
                pixel[1] != (float)((2u * y + 1u) * TARGET_SIZE / (2u * size)) ||
                pixel[2] != (float)TARGET_SIZE || pixel[3] != 1.0f) {
                if (!wrong++) {
                    printf("d3d12_draws_test: %s: pixel %u,%u is %g %g %g %g\n", what, x, y,
                           pixel[0], pixel[1], pixel[2], pixel[3]);
                }
            }
        }
    }
    check(pixels && wrong == 0, what);
    if (pixels) {
        ID3D12Resource_Unmap(readback, 0, NULL);
    }
}

/* A picture as large as the frame, at @address */
static void frame_image(d3d12_draw_image_t* image, uint64_t address) {
    uint32_t i;
    memset(image, 0, sizeof(*image));
    image->address = address;
    image->width = image->height = TARGET_SIZE;
    image->format = DXGI_FORMAT_R32G32B32A32_FLOAT;
    image->number_format = LIVERPOOL_NUMBER_FLOAT;
    image->is_plain = 1;
    image->words[1] = 9;
    image->layer_count = image->mip_count = 1;
    for (i = 0; i < 4; i++) {
        image->swizzle[i] = (uint8_t)(LIVERPOOL_SWIZZLE_RED + i);
    }
}

static void place_it(const d3d12_shader_t* shader, const d3d12_draw_image_t* images, uint32_t count,
                     const char* what) {
    d3d12_draw_buffer_t scale;
    d3d12_dispatch_t dispatch;
    int result;
    memset(&scale, 0, sizeof(scale));
    scale.is_scale = 1;
    memset(&dispatch, 0, sizeof(dispatch));
    dispatch.shader_hash = (uint64_t)(size_t)shader;
    dispatch.stage.shader = shader;
    dispatch.stage.buffers = &scale;
    dispatch.stage.buffer_count = 1;
    dispatch.stage.images = images;
    dispatch.stage.image_count = count;
    dispatch.groups[0] = dispatch.groups[1] = TARGET_SIZE / 4u;
    dispatch.groups[2] = 1;
    result = d3d12_draws_dispatch(&draws, &dispatch);
    if (result == D3D12_DRAW_PIPELINE_WAITED) {
        d3d12_pipeline_maker_finish(&draws.maker);
        result = d3d12_draws_dispatch(&draws, &dispatch);
    }
    check(result == D3D12_DRAWN, what);
}

static d3d12_shader_t* smaller_shaders[3];

static void draw_smaller(d3d12_shader_t* const* vertex, const d3d12_shader_t* pixel,
                         ID3D12Resource* readback) {
    static const uint32_t sizes[4] = {12, 8, 11, TARGET_SIZE};
    static const float written[4] = {0.125f, 0.25f, 0.375f, 0.5f};
    const uint64_t placed = COLOUR_ADDRESS + 0x9000000u;
    uint8_t* const memory = texture_memory + 36u * PAGE;
    d3d12_shader_t* placing;
    d3d12_shader_t* copying;
    d3d12_shader_t* drawing;
    d3d12_draw_buffer_t scale;
    d3d12_draw_image_t images[2];
    d3d12_drawn_target_t* target;
    d3d12_draw_t draw;
    float reds[4];
    uint32_t i;
    build_placed_program(0, 0);
    placing = translate();
    build_placed_program(0, 1);
    copying = translate();
    build_placed_program(1, 1);
    drawing = translate();
    check(placing && copying && drawing, "shaders that count in pixels are translated");
    if (!placing || !copying || !drawing) {
        return;
    }
    memset(&scale, 0, sizeof(scale));
    scale.is_scale = 1;
    /* The whole of the picture */
    for (i = 0; i < 4; i++) {
        vertex_memory[6500 + i].position[0] = i >> 1 ? 1.0f : -1.0f;
        vertex_memory[6500 + i].position[1] = i & 1 ? 1.0f : -1.0f;
    }
    for (i = 0; i < 4; i++) {
        d3d12_draws_render_size(&draws, sizes[i], TARGET_SIZE, TARGET_SIZE);
        /* Written, copied by a compute shader, and that copied by a draw */
        frame_image(&images[0], placed);
        place_it(placing, images, 1, "a frame written by a compute shader");
        expect_places(placed, readback, sizes[i], "a smaller frame written");
        frame_image(&images[0], placed + 0x10000u);
        frame_image(&images[1], placed);
        place_it(copying, images, 2, "a frame copied by a compute shader");
        expect_places(placed + 0x10000u, readback, sizes[i], "a smaller frame copied");
        describe(&draw, vertex[0], drawing, placed + 0x20000u);
        draw.vertex_offset = 6500;
        draw.stages[D3D12_PIPELINE_STAGE_PIXEL].buffers = &scale;
        draw.stages[D3D12_PIPELINE_STAGE_PIXEL].images = &images[0];
        draw.stages[D3D12_PIPELINE_STAGE_PIXEL].image_count = 1;
        draw_it(&draw, "a frame drawn from another");
        expect_places(placed + 0x20000u, readback, sizes[i], "a smaller frame drawn");
        /* A target of another size is as it was, and what is read for it in its own place */
        d3d12_draws_frame(&draws);
    }
    /* A target whose memory the game writes is as large as that, while it does */
    d3d12_draws_render_size(&draws, 12, TARGET_SIZE, TARGET_SIZE);
    texture_is_there = 1;
    texture_plain(7, memory, DXGI_FORMAT_R32G32B32A32_FLOAT, 128, TARGET_SIZE, TARGET_SIZE);
#define DRAW_FRAME(quarter, red, what)                                                             \
    put_quarter(6510, quarter, red);                                                               \
    describe(&draw, vertex[0], pixel, (uint64_t)(size_t)memory);                                   \
    draw.targets[0].memory_slot = 1;                                                               \
    draw.vertex_offset = 6510;                                                                     \
    draw_it(&draw, what);                                                                          \
    target = d3d12_draws_target_at(&draws, (uint64_t)(size_t)memory)
    DRAW_FRAME(1, 2.0f, "a smaller target over memory");
    check(target && target->image.desc.width == 12, "it is smaller");
    picture_write(memory, written, TARGET_SIZE);
    DRAW_FRAME(2, 3.0f, "a target the game wrote");
    check(target && target->image.desc.width == TARGET_SIZE, "it is as large as the game has it");
    memcpy(reds, written, sizeof(reds));
    reds[2] = 3.0f;
    expect((uint64_t)(size_t)memory, readback, reds, 0.75f, "it has what the game wrote");
    d3d12_draws_frame(&draws);
    DRAW_FRAME(2, 3.0f, "the frame after");
    check(target && target->image.desc.width == TARGET_SIZE, "it is so a while");
    d3d12_draws_frame(&draws);
    d3d12_draws_frame(&draws);
    DRAW_FRAME(3, 4.0f, "a target the game wrote before");
    check(target && target->image.desc.width == 12, "and is smaller again");
#undef DRAW_FRAME
    texture_is_there = 0;
    d3d12_draws_render_size(&draws, 0, TARGET_SIZE, TARGET_SIZE);
    /* (they stay until no pipeline is made of them any more) */
    smaller_shaders[0] = placing;
    smaller_shaders[1] = copying;
    smaller_shaders[2] = drawing;
}

/* --- Motion vectors --- */

static float float_of_half(uint16_t half) {
    const int exponent = half >> 10 & 31;
    const float mantissa = (float)(half & 1023u) / 1024.0f;
    float value = exponent ? 1.0f + mantissa : mantissa * 2.0f;
    int i;
    for (i = exponent; i < 15; i++) {
        value *= 0.5f;
    }
    for (i = 15; i < exponent; i++) {
        value *= 2.0f;
    }
    return half & 0x8000u ? -value : value;
}

static d3d12_shader_t* moving_shader;

/* One of the frame's three draws into the depth target the motion is of */
static void draw_moving(const d3d12_shader_t* const* shaders, const d3d12_shader_t* pixel,
                        unsigned which, const char* what) {
    static const uint16_t strip[4] = {5, 6, 7, 8};
    static const uint32_t fan[4] = {0, 1, 3, 2};
    static d3d12_draw_buffer_t buffers[4];
    const uint64_t depth = DEPTH_ADDRESS + 0x9000000u;
    d3d12_draw_t draw;
    vertex_constants[1] = which == 0 ? 0.5f : 0.25f;
    describe(&draw, shaders[0], pixel, COLOUR_ADDRESS + 0xa000000u);
    draw.key.depth_format = DXGI_FORMAT_D32_FLOAT;
    draw.key.depth_present = 1;
    draw.key.depth_control = 2u | 4u | 3u << 4; /* tested, written, no farther */
    draw.depth.address = depth;
    draw.depth.meta_address = depth + 1u; /* it starts cleared to: */
    draw.depth_clear_value = 1.0f;
    draw.depth.width = draw.depth.height = TARGET_SIZE;
    draw.vertex_offset = 8000u + which * 100u;
    if (which == 0) {
        draw.key.primitive_type = LIVERPOOL_PRIMITIVE_TRIANGLE_FAN;
        draw.indices = fan;
        draw.index_size = 4;
        draw.instance_count = 2;
    } else if (which == 2) {
        draw.indices = strip;
        draw.index_size = 2;
    }
    if (d3d12_draws_motion_depth(&draws) == depth) {
        /* As the shader front does it: the variant that stores its positions */
        memcpy(buffers, vertex_buffers, sizeof(vertex_buffers));
        memset(&buffers[3], 0, sizeof(buffers[3]));
        buffers[3].is_positions = 1;
        draw.stages[D3D12_PIPELINE_STAGE_VERTEX].shader = shaders[1];
        draw.stages[D3D12_PIPELINE_STAGE_VERTEX].buffers = buffers;
        draw.stages[D3D12_PIPELINE_STAGE_VERTEX].buffer_count = 4;
        draw.key.stage_hashes[D3D12_PIPELINE_STAGE_VERTEX] = (uint64_t)(size_t)shaders[1];
        draw.stores_positions = 1;
    }
    draw_it(&draw, what);
}

/* Frames of three draws: two pictures of one that stands still, a quarter each, behind one that
 * goes to and fro across and one that goes up and down */
static void draw_motion(d3d12_shader_t* const* vertex, const d3d12_shader_t* pixel,
                        ID3D12Resource* readback) {
    const uint64_t depth = DEPTH_ADDRESS + 0x9000000u;
    const uint32_t view = d3d12_descriptor_pool_take(&draws.colour_views);
    const d3d12_shader_t* shaders[2];
    d3d12_image_view_desc_t view_desc;
    d3d12_image_desc_t desc;
    d3d12_image_t image;
    uint32_t frame;
    uint32_t known = 0;
    build_vertex_program(0, DXIL_IR_POSITION_STORED);
    program.position_run = 3;
    moving_shader = translate();
    shaders[0] = vertex[0];
    shaders[1] = moving_shader;
    check(moving_shader && moving_shader->vertex_number_added,
          "a shader that stores its positions, and has no number of the game's");
    check(d3d12_draws_motion(&draws, 1), "motion vectors can be made");
    if (failures) {
        return;
    }
    memset(&image, 0, sizeof(image));
    memset(&view_desc, 0, sizeof(view_desc));
    view_desc.view_kind = D3D12_IMAGE_VIEW_2D;
    view_desc.mip_count = 1;
    view_desc.layer_count = 1;
    for (frame = 0; frame < 16; frame++) {
        /* The last eight are drawn half as large */
        const uint32_t size = frame < 8 ? TARGET_SIZE : TARGET_SIZE / 2u;
        const float scale = (float)size / TARGET_SIZE;
        const int odd = (int)(frame & 1u);
        d3d12_drawn_target_t* target;
        const uint8_t* pixels;
        uint32_t row_pitch = 0;
        uint32_t wrong = 0;
        uint32_t x;
        uint32_t y;
        unsigned i;
        int is_known;
        if (frame == 0 || frame == 8) {
            if (image.resource) {
                d3d12_image_destroy(&image);
            }
            d3d12_draws_render_size(&draws, size, TARGET_SIZE, TARGET_SIZE);
            memset(&desc, 0, sizeof(desc));
            desc.format = D3D12_MOTION_FORMAT;
            desc.dimensions = 2;
            desc.sample_count = 1;
            desc.mip_count = 1;
            desc.usage = D3D12_IMAGE_TARGET;
            desc.depth_or_layers = 1;
            desc.width = desc.height = size;
            check(d3d12_image_create(&image, &draws.device, &desc), "an image for them");
            d3d12_image_view_target(&image, &draws.device, &view_desc,
                                    d3d12_descriptor_pool_handle(&draws.colour_views, view));
        }
        put_quarter(8000, 0, 1.0f);
        put_quarter(8100, 0, 2.0f);
        put_quarter(8205, 2, 3.0f);
        for (i = 0; odd && i < 4; i++) {
            vertex_memory[8100 + i].position[0] += 0.25f; /* two pixels to the right */
            vertex_memory[8205 + i].position[1] += 0.25f; /* and two up */
        }
        /* The game clears its depth as it does: by what describes its tiles */
        d3d12_draws_written(&draws, depth + 1u, 1);
        for (i = 0; i < 3; i++) {
            draw_moving(shaders, pixel, i, "a draw whose motion is made");
        }
        d3d12_pipeline_maker_finish(&draws.maker);
        target = d3d12_draws_motion_pick(&draws, TARGET_SIZE, TARGET_SIZE);
        is_known = target &&
                   d3d12_draws_motion_make(&draws, target, &image,
                                           d3d12_descriptor_pool_handle(&draws.colour_views, view));
        known += is_known ? 1u : 0u;
        check(is_known == (frame >= 3) || frame == 1 || frame == 2, "when motion is known");
        pixels = is_known ? look(&image, readback, &row_pitch) : NULL;
        for (y = 0; pixels && y < size; y++) {
            for (x = 0; x < size; x++) {
                const uint32_t at_x = (2u * x + 1u) * TARGET_SIZE / (2u * size);
                const uint32_t at_y = (2u * y + 1u) * TARGET_SIZE / (2u * size);
                const uint32_t from = odd ? 2u : 0u;
                float wanted[2] = {0.0f, 0.0f};
                uint16_t halves[2];
                if (at_x >= from && at_x < from + 4u) {
                    wanted[0] = (odd ? -2.0f : 2.0f) * scale;
                } else if (at_x >= 8u && at_x < 12u && at_y < TARGET_SIZE - from) {
                    wanted[1] = (odd ? 2.0f : -2.0f) * scale;
                }
                memcpy(halves, pixels + (size_t)y * row_pitch + (size_t)x * 4u, sizeof(halves));
                if (fabs(float_of_half(halves[0]) - wanted[0]) > 0.01 ||
                    fabs(float_of_half(halves[1]) - wanted[1]) > 0.01) {
                    if (!wrong++) {
                        printf("d3d12_draws_test: frame %u: pixel %u,%u moved %g %g, not %g %g\n",
                               frame, x, y, float_of_half(halves[0]), float_of_half(halves[1]),
                               wanted[0], wanted[1]);
                    }
                }
            }
        }
        check(wrong == 0, "the way back to where each pixel was");
        if (pixels) {
            ID3D12Resource_Unmap(readback, 0, NULL);
        }
        d3d12_draws_submit(&draws);
        d3d12_draws_frame(&draws);
    }
    check(known >= 12, "motion is known in the frames after the first few");
    d3d12_draws_motion(&draws, 0);
    check(d3d12_draws_motion_depth(&draws) == 0, "and none are made any more");
    d3d12_draws_render_size(&draws, 0, TARGET_SIZE, TARGET_SIZE);
    d3d12_device_wait(&draws.device, d3d12_draws_submit(&draws));
    d3d12_image_destroy(&image);
    vertex_constants[1] = 0.0f;
}

int main(void) {
    d3d12_device_t device;
    d3d12_shader_t* vertex[4];
    d3d12_shader_t* geometry;
    d3d12_shader_t* hull;
    d3d12_shader_t* domain;
    d3d12_shader_t* starting;
    d3d12_shader_t* pixel;
    const d3d12_shader_t* pixels[2];
    d3d12_shader_t* reading;
    d3d12_shader_t* whole;
    d3d12_shader_t* sampling;
    d3d12_shader_t* adding;
    d3d12_shader_t* writing;
    d3d12_shader_t* halving;
    d3d12_shader_t* stamping;
    ID3D12Resource* readback;
    uint32_t i;
    char why[96];
    why[0] = 0;
    if (!d3d12_device_create(&device, NULL, why, sizeof(why))) {
        printf("d3d12_draws_test: skipped, %s\n", why);
        return 0;
    }
    if (!d3d12_draws_create(&draws, &device, DXGI_FORMAT_R8G8B8A8_UNORM)) {
#ifdef _WIN32
        check(0, "the device gives what draws are made with");
        d3d12_device_destroy(&device);
        return 1;
#else
        printf("d3d12_draws_test: skipped, this Direct3D 12 takes no DXIL\n");
        d3d12_device_destroy(&device);
        return 0;
#endif
    }
    build_vertex_program(0, 0);
    vertex[0] = translate();
    build_vertex_program(1, 0);
    vertex[1] = translate();
    build_vertex_program(0, DXIL_IR_POSITION_WINDOW | DXIL_IR_POSITION_TURN_Y);
    vertex[2] = translate();
    build_vertex_program(0, DXIL_IR_POSITION_DEPTH_FROM_MINUS_W | DXIL_IR_POSITION_TURN_Y);
    vertex[3] = translate();
    build_vertex_program(2, 0);
    starting = translate();
    build_pixel_program(PIXEL_WORDS - 1u, 0);
    pixel = translate();
    build_pixel_program(PIXEL_WORDS - 1u, 1);
    reading = translate();
    build_pixel_program(PIXEL_WORDS - 1u, 0);
    program.target_types = DXIL_SIGNATURE_UINT32;
    whole = translate();
    build_geometry_program();
    geometry = translate();
    build_hull_program();
    hull = translate();
    build_domain_program();
    domain = translate();
    build_sampling_program();
    sampling = translate();
    build_layered_program(0);
    layered_shader = translate();
    build_layered_program(1);
    whole_layered_shader = translate();
    build_volume_program();
    volume_shader = translate();
    build_volume_writing_program();
    volume_writing_shader = translate();
    build_vertex_program(3, 0);
    layering_shader = translate();
    build_adding_program();
    adding = translate();
    build_writing_program(0);
    writing = translate();
    build_writing_program(1);
    halving = translate();
    build_writing_program(0);
    written_images[0].component = DXIL_SIGNATURE_UINT32;
    stamping = translate();
    pixels[0] = pixel;
    pixels[1] = reading;
    readback = readback_create(&device, READBACK_BYTES);
    check(vertex[0] && vertex[1] && vertex[2] && vertex[3] && pixel && reading && whole &&
              sampling && adding && writing && halving && stamping && starting && geometry &&
              hull && domain && layered_shader && layering_shader && whole_layered_shader &&
              readback,
          "the shaders translated, memory to read");
    if (!failures) {
        for (i = 0; i < VERTEX_COUNT; i++) {
            /* Out of the picture: a vertex read wrongly is seen */
            vertex_memory[i].position[0] = 40.0f;
            vertex_memory[i].position[1] = -30.0f;
        }
        vertex_constants[1] = 0.5f;
        pixel_constants[PIXEL_WORDS - 1u] = 0.75f;
        make_attributes();
        {
            d3d12_kept_counts_t counts;
            d3d12_draws_keep(&draws, &kept_host, &counts);
            check(counts.records == 0 && counts.made == 0, "nothing is kept before the first run");
        }
        draw_all(vertex, pixel, readback);
        draw_changed(vertex, pixels, readback);
        draw_geometry(vertex, geometry, reading, readback);
        draw_tessellated(vertex, hull, domain, reading, readback);
        draw_rest(vertex, pixel, sampling, readback, &device);
        draw_multisampled(vertex, pixel, whole, sampling, readback);
        draw_textures(vertex, sampling, readback);
        draw_dispatched(vertex, pixel, sampling, adding, writing, halving, readback);
        draw_renamed(vertex, sampling, stamping, readback);
        draw_untiled(vertex, sampling, adding, readback);
        draw_over_memory(vertex, pixel, sampling, adding, readback, &device);
        draw_tiled();
        draw_layers(vertex, pixel, halving, readback);
        draw_layered(vertex, pixel, readback);
        draw_layers_over_memory(vertex, pixel, adding, readback);
        draw_indirect(vertex, starting, pixel, adding, readback);
        bring_back(adding);
        bring_results(vertex, pixel);
        draw_twins(vertex, pixel, sampling, adding, writing, readback);
        draw_layered_twins(vertex, pixel, readback);
        draw_sampled_twins(vertex, pixel, readback);
        draw_spread(vertex, pixel, sampling, readback);
        draw_standing_still(vertex, pixel, readback);
        draw_smaller(vertex, pixel, readback);
        draw_motion(vertex, pixel, readback);
#ifdef SHADPS4_LIBRETRO_TESTS_D3D12_STRICT_H
        draw_strictly(vertex, pixel, adding, writing, readback);
#endif
    }
    {
        /* What became of the draws and the dispatches, as the log has it when a game is closed */
        char said[512];
        d3d12_draws_describe(&draws, said, sizeof(said));
        check(strncmp(said, "Direct3D 12 draws: drawn ", 25) == 0 &&
                  strstr(said, "; dispatches: made ") != NULL,
              "what became of the draws is said");
        /* A device that records where it is lost has each draw say what it is: drawn as ever.
         * And one that is not lost, or does not record, has nothing to say of where. */
        {
            uint32_t numbers[3];
            uint32_t number_count = 9;
            check(!d3d12_device_lost_where(&draws.device, said, sizeof(said), numbers,
                                           &number_count) &&
                      number_count == 0,
                  "nothing of where a device was lost that does not record it");
            draws.device.records_loss = 1;
            (void)d3d12_device_lost_where(&draws.device, said, sizeof(said), NULL, NULL);
            draws.device.records_loss = 0;
        }
        /* And nothing of the system's checks, which a device that does not record has not */
        check(!d3d12_draws_said(&draws, said, sizeof(said)),
              "no checks are told of by a device that does not record");
        /* The batches the GPU was given are kept, and those it was not seen done with are said
         * when the device is lost: none while it is not, all that are kept were the fence never
         * seen to move, and none were it seen at the last of them */
        check(!d3d12_draws_lost_where(&draws, said, sizeof(said)),
              "nothing of batches by a device that is not lost");
        {
            const uint64_t seen = draws.device.fence_seen;
            uint32_t lines = 0;
            uint32_t largest = 0;
            uint32_t stopped = 0;
            uint32_t memory_lines = 0;
            uint32_t slices = 0;
            uint32_t worked = 0;
            (void)d3d12_draws_submit(&draws);
            check(draws.batch_note_count >= D3D12_DRAWS_BATCH_NOTES, "(batches enough)");
            check(draws.work_count != 0, "the draws and dispatches are numbered");
            draws.device.fence_seen = 0;
            draws.lost_line = 1;
            /* (as a device's record would have it: the last one, and one no longer kept) */
            draws.lost_works[0] = draws.work_count - 1u;
            draws.lost_works[1] = draws.work_count - 1u - D3D12_DRAWS_WORK_NOTES;
            draws.lost_work_count = 2;
            draws.lost_memory[0] = (uint64_t)3000 << 20;
            draws.lost_memory[1] = (uint64_t)30000 << 20;
            while (d3d12_draws_lost_where(&draws, said, sizeof(said))) {
                check(strlen(said) < 448, "(a line fits)");
                if (strncmp(said, "When it was lost the program had 3000 MiB", 41) == 0) {
                    check(strstr(said, "30000 MiB") != NULL && draws.lost_memory[1] == 0,
                          "the adapter's memory in use is said, once");
                    memory_lines++;
                } else if (strncmp(said, "The GPU was not seen done with a batch of frame ", 48) ==
                           0) {
                    lines++;
                } else if (strncmp(said, "Of that batch of frame ", 23) == 0) {
                    check(strstr(said, "the largest: ") != NULL &&
                              (strstr(said, "a draw of ") != NULL ||
                               strstr(said, "a dispatch of ") != NULL ||
                               strstr(said, "numbers in memory") != NULL),
                          "the largest of a batch's work is said");
                    largest++;
                } else {
                    check(strncmp(said, "A list stopped at or after number ", 34) == 0 &&
                              (strstr(said, "shaders 0x") != NULL ||
                               strstr(said, "shader 0x") != NULL),
                          "the draw a list stopped at is said");
                    stopped++;
                }
            }
            check(lines == D3D12_DRAWS_BATCH_NOTES && draws.lost_line == 0,
                  "each batch that is kept, once");
            check(largest != 0 && largest <= lines, "and the largest of those that had work");
            check(memory_lines == 1, "one line of the memory in use");
            {
                uint64_t used = 9;
                uint64_t budget = 9;
                const int known = d3d12_device_memory_in_use(&draws.device, &used, &budget);
                check(known ? budget != 0 : (used == 0 && budget == 0),
                      "the memory in use is asked of the adapter, or not known");
            }
            check(stopped == 1 && draws.lost_work_count == 0,
                  "and the one draw of the record's that is still kept");
            draws.device.fence_seen = draws.device.fence_submitted;
            draws.lost_line = 1;
            check(!d3d12_draws_lost_where(&draws, said, sizeof(said)),
                  "none that the GPU was seen done with");
            draws.device.fence_seen = seen;
            for (i = 0; i < D3D12_DRAWS_BATCH_NOTES; i++) {
                slices += draws.batch_notes[i].slices_direct + draws.batch_notes[i].slices_through;
                worked += draws.batch_notes[i].work_count;
                check(draws.batch_notes[i].dispatch_count <= draws.batch_notes[i].work_count,
                      "dispatches are of the batch's work");
            }
            check(worked != 0, "the batches' draws are counted");
            (void)slices;
        }
    }
    d3d12_draws_destroy(&draws);
    if (!failures) {
        draw_next_run(vertex, pixel, halving, readback, &device);
    }
    for (i = 0; i < kept_shaders; i++) {
        d3d12_shader_free(kept_again[i]);
    }
    for (i = 0; i < kept_count; i++) {
        free(kept_records[i].record);
    }
    if (readback) {
        ID3D12Resource_Release(readback);
    }
    for (i = 0; i < 3; i++) {
        d3d12_shader_free(smaller_shaders[i]);
    }
    d3d12_shader_free(moving_shader);
    d3d12_shader_free(vertex[0]);
    d3d12_shader_free(vertex[1]);
    d3d12_shader_free(vertex[2]);
    d3d12_shader_free(vertex[3]);
    d3d12_shader_free(starting);
    d3d12_shader_free(geometry);
    d3d12_shader_free(hull);
    d3d12_shader_free(domain);
    d3d12_shader_free(reading);
    d3d12_shader_free(whole);
    d3d12_shader_free(sampling);
    d3d12_shader_free(adding);
    d3d12_shader_free(writing);
    d3d12_shader_free(halving);
    d3d12_shader_free(stamping);
    d3d12_shader_free(pixel);
    d3d12_device_destroy(&device);
    if (failures) {
        return 1;
    }
    printf("d3d12_draws_test: ok, draws described and made, and what they drew compared\n");
    return 0;
}
