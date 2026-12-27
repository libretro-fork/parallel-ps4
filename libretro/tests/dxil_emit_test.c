/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The IR to DXIL (dxil_emit.c), on programs laid flat by hand as the recompiler will lay a
 * game's: a pixel shader with a branch and a phi, and a vertex shader with a loop, integer
 * arithmetic, vectors made and taken apart, and conversions. Checked here: each is translated
 * and makes a container that holds together; a program with something not translated yet is
 * refused, with the instruction named; too little working memory is refused. With a directory
 * as argument the containers are written out: run.sh gives them to Microsoft's validator and
 * to dxil-spirv where those are to be had, and looks for what the shaders have to come out
 * as. */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "shader_recompiler/backend/dxil/dxil_container.h"
#include "shader_recompiler/backend/dxil/dxil_emit.h"
#include "shader_recompiler/backend/dxil/dxil_hull.h"
#include "shader_recompiler/backend/dxil/dxil_ir_file.h"
#include "shader_recompiler/backend/dxil/dxil_shader.h"

#include "dxil_bitcode_walk.h"

static int failures;

static void check(int ok, const char* what) {
    if (!ok) {
        printf("dxil_emit_test: %s\n", what);
        failures++;
    }
}

/* A program being put together */
static dxil_ir_value_t args[512];
static dxil_ir_inst_t insts[128];
static dxil_ir_block_t blocks[8];
static dxil_ir_node_t nodes[16];
static dxil_ir_program_t program;

static dxil_ir_value_t value_of(uint32_t type, uint64_t payload) {
    dxil_ir_value_t v;
    v.type = type;
    v.reserved = 0;
    v.payload = payload;
    return v;
}

#define INST(index) value_of(DXIL_IR_TYPE_OPAQUE, index)
#define U1(v) value_of(DXIL_IR_TYPE_U1, v)
#define U32(v) value_of(DXIL_IR_TYPE_U32, v)
#define F32(bits) value_of(DXIL_IR_TYPE_F32, bits)
#define ATTRIBUTE(a) value_of(DXIL_IR_TYPE_ATTRIBUTE, a)
#define PATCH(p) value_of(DXIL_IR_TYPE_PATCH, p)
#define FROM(block) value_of(DXIL_IR_TYPE_VOID, block)

#define HALF 0x3f000000u
#define QUARTER 0x3e800000u
#define ONE 0x3f800000u

static void begin(enum dxil_shader_kind stage) {
    memset(&program, 0, sizeof(program));
    program.stage = stage;
    program.nodes = nodes;
    program.blocks = blocks;
    program.insts = insts;
    program.args = args;
}

/* An instruction with @count operands, at the end of the block being filled; its place */
static uint32_t add(unsigned opcode, uint32_t type, unsigned count, ...) {
    dxil_ir_inst_t* const inst = &insts[program.inst_count];
    va_list list;
    unsigned i;
    inst->opcode = (uint16_t)opcode;
    inst->arg_count = (uint16_t)count;
    inst->type = type;
    inst->first_arg = program.arg_count;
    inst->flags = 0;
    va_start(list, count);
    for (i = 0; i < count; i++) {
        args[program.arg_count++] = va_arg(list, dxil_ir_value_t);
    }
    va_end(list);
    blocks[program.block_count - 1].inst_count++;
    return program.inst_count++;
}

static uint32_t block(void) {
    blocks[program.block_count].first_inst = program.inst_count;
    blocks[program.block_count].inst_count = 0;
    return program.block_count++;
}

static void node(unsigned type, uint32_t a, uint32_t merge, uint32_t other,
                 dxil_ir_value_t condition) {
    dxil_ir_node_t* const n = &nodes[program.node_count++];
    n->type = type;
    n->block = a;
    n->merge = merge;
    n->other = other;
    n->condition = condition;
}

/* A pixel shader: a branch, and a value that comes one of two ways */
static void build_pixel(void) {
    uint32_t t, u, m, c, root, phi, mag;
    begin(DXIL_SHADER_PIXEL);
    block();
    t = add(DXIL_IR_OP_GetAttribute, DXIL_IR_TYPE_F32, 3,
            ATTRIBUTE(DXIL_IR_ATTRIBUTE_PARAM0 + 2), U32(0), U32(0));
    u = add(DXIL_IR_OP_GetAttribute, DXIL_IR_TYPE_F32, 3,
            ATTRIBUTE(DXIL_IR_ATTRIBUTE_PARAM0 + 2), U32(1), U32(0));
    m = add(DXIL_IR_OP_FPAdd32, DXIL_IR_TYPE_F32, 2, INST(t), INST(u));
    m = add(DXIL_IR_OP_FPMul32, DXIL_IR_TYPE_F32, 2, INST(m), F32(HALF));
    c = add(DXIL_IR_OP_FPOrdGreaterThan32, DXIL_IR_TYPE_U1, 2, INST(m), F32(QUARTER));
    block();
    root = add(DXIL_IR_OP_FPSqrt, DXIL_IR_TYPE_F32, 1, INST(m));
    block();
    phi = add(DXIL_IR_OP_Phi, DXIL_IR_TYPE_F32, 4, FROM(0), INST(m), FROM(1), INST(root));
    add(DXIL_IR_OP_SetAttribute, DXIL_IR_TYPE_VOID, 3,
        ATTRIBUTE(DXIL_IR_ATTRIBUTE_RENDER_TARGET0), INST(phi), U32(0));
    mag = add(DXIL_IR_OP_FPAbs32, DXIL_IR_TYPE_F32, 1, INST(t));
    add(DXIL_IR_OP_SetAttribute, DXIL_IR_TYPE_VOID, 3,
        ATTRIBUTE(DXIL_IR_ATTRIBUTE_RENDER_TARGET0), INST(mag), U32(1));
    add(DXIL_IR_OP_DiscardCond, DXIL_IR_TYPE_VOID, 1,
        INST(add(DXIL_IR_OP_FPIsNan32, DXIL_IR_TYPE_U1, 1, INST(u))));
    add(DXIL_IR_OP_SetAttribute, DXIL_IR_TYPE_VOID, 3,
        ATTRIBUTE(DXIL_IR_ATTRIBUTE_RENDER_TARGET0), F32(0), U32(2));
    add(DXIL_IR_OP_SetAttribute, DXIL_IR_TYPE_VOID, 3,
        ATTRIBUTE(DXIL_IR_ATTRIBUTE_RENDER_TARGET0), F32(ONE), U32(3));
    node(DXIL_IR_NODE_BLOCK, 0, 0, 0, U1(0));
    node(DXIL_IR_NODE_IF, 1, 2, 0, INST(c));
    node(DXIL_IR_NODE_BLOCK, 1, 0, 0, U1(0));
    node(DXIL_IR_NODE_END_IF, 0, 2, 0, U1(0));
    node(DXIL_IR_NODE_BLOCK, 2, 0, 0, U1(0));
    node(DXIL_IR_NODE_RETURN, 0, 0, 0, U1(0));
}

/* A vertex shader: a loop over integers, a vector made and taken apart, conversions */
static void build_vertex(void) {
    uint32_t id, i, acc, acc2, done, i2, rem, f, vec, vec2, x, neg;
    begin(DXIL_SHADER_VERTEX);
    block();
    id = add(DXIL_IR_OP_GetAttributeU32, DXIL_IR_TYPE_U32, 2,
             ATTRIBUTE(DXIL_IR_ATTRIBUTE_VERTEX_ID), U32(0));
    /* Three inputs, each to have a register of its own: a parameter, and both numbers */
    id = add(DXIL_IR_OP_IAdd32, DXIL_IR_TYPE_U32, 2, INST(id),
             INST(add(DXIL_IR_OP_GetAttributeU32, DXIL_IR_TYPE_U32, 2,
                      ATTRIBUTE(DXIL_IR_ATTRIBUTE_INSTANCE_ID), U32(0))));
    id = add(DXIL_IR_OP_IAdd32, DXIL_IR_TYPE_U32, 2, INST(id),
             INST(add(DXIL_IR_OP_ConvertU32F32, DXIL_IR_TYPE_U32, 1,
                      INST(add(DXIL_IR_OP_GetAttribute, DXIL_IR_TYPE_F32, 3,
                               ATTRIBUTE(DXIL_IR_ATTRIBUTE_PARAM0 + 5), U32(2), U32(0))))));
    block();
    /* The phis name values made further on: instructions 9 (the sum) and 11 (the count) */
    i = add(DXIL_IR_OP_Phi, DXIL_IR_TYPE_U32, 4, FROM(0), U32(0), FROM(2), INST(11));
    acc = add(DXIL_IR_OP_Phi, DXIL_IR_TYPE_U32, 4, FROM(0), INST(id), FROM(2), INST(9));
    acc2 = add(DXIL_IR_OP_IMul32, DXIL_IR_TYPE_U32, 2, INST(i), U32(3));
    acc2 = add(DXIL_IR_OP_IAdd32, DXIL_IR_TYPE_U32, 2, INST(acc), INST(acc2));
    done = add(DXIL_IR_OP_UGreaterThanEqual32, DXIL_IR_TYPE_U1, 2, INST(i), U32(4));
    block();
    i2 = add(DXIL_IR_OP_IAdd32, DXIL_IR_TYPE_U32, 2, INST(i), U32(1));
    block();
    rem = add(DXIL_IR_OP_SMod32, DXIL_IR_TYPE_U32, 2, INST(acc2), U32(7));
    f = add(DXIL_IR_OP_ConvertF32U32, DXIL_IR_TYPE_F32, 1, INST(rem));
    neg = add(DXIL_IR_OP_FPNeg32, DXIL_IR_TYPE_F32, 1, INST(f));
    vec = add(DXIL_IR_OP_CompositeConstructF32x4, DXIL_IR_TYPE_F32X4, 4, INST(f), INST(neg),
              F32(0), F32(ONE));
    vec2 = add(DXIL_IR_OP_CompositeInsertF32x4, DXIL_IR_TYPE_F32X4, 3, INST(vec), F32(HALF),
               U32(2));
    for (x = 0; x < 4; x++) {
        const uint32_t part = add(DXIL_IR_OP_CompositeExtractF32x4, DXIL_IR_TYPE_F32, 2,
                                  INST(vec2), U32(x));
        add(DXIL_IR_OP_SetAttribute, DXIL_IR_TYPE_VOID, 3,
            ATTRIBUTE(DXIL_IR_ATTRIBUTE_POSITION0), INST(part), U32(x));
    }
    add(DXIL_IR_OP_SetAttribute, DXIL_IR_TYPE_VOID, 3, ATTRIBUTE(DXIL_IR_ATTRIBUTE_PARAM0 + 2),
        INST(add(DXIL_IR_OP_BitCastF32U32, DXIL_IR_TYPE_F32, 1,
                 INST(add(DXIL_IR_OP_BitwiseNot32, DXIL_IR_TYPE_U32, 1, INST(id))))),
        U32(0));
    add(DXIL_IR_OP_SetAttribute, DXIL_IR_TYPE_VOID, 3, ATTRIBUTE(DXIL_IR_ATTRIBUTE_PARAM0 + 2),
        INST(add(DXIL_IR_OP_SelectF32, DXIL_IR_TYPE_F32, 3, INST(done), INST(f), INST(neg))),
        U32(1));
    check(i == 6 && acc2 == 9 && i2 == 11, "the instructions the loop's phis name");
    node(DXIL_IR_NODE_BLOCK, 0, 0, 0, U1(0));
    node(DXIL_IR_NODE_LOOP, 1, 3, 2, U1(0));
    node(DXIL_IR_NODE_BLOCK, 1, 0, 0, U1(0));
    node(DXIL_IR_NODE_BREAK, 0, 3, 2, INST(done));
    node(DXIL_IR_NODE_BLOCK, 2, 0, 0, U1(0));
    node(DXIL_IR_NODE_REPEAT, 1, 3, 0, U1(1));
    node(DXIL_IR_NODE_BLOCK, 3, 0, 0, U1(0));
    node(DXIL_IR_NODE_RETURN, 0, 0, 0, U1(0));
}

/* A pixel shader that reads: constants a word at a time, a vector from a buffer, and the
 * arithmetic real shaders were first stopped by */
static void build_buffers(void) {
    uint32_t word, scale, vec, x, y, hi, bits, mid, value;
    begin(DXIL_SHADER_PIXEL);
    block();
    word = add(DXIL_IR_OP_ReadConstBuffer, DXIL_IR_TYPE_U32, 2, U32(1), U32(52));
    scale = add(DXIL_IR_OP_BitCastF32U32, DXIL_IR_TYPE_F32, 1, INST(word));
    vec = add(DXIL_IR_OP_LoadBufferF32x4, DXIL_IR_TYPE_F32X4, 2, U32(4), INST(word));
    x = add(DXIL_IR_OP_CompositeExtractF32x4, DXIL_IR_TYPE_F32, 2, INST(vec), U32(0));
    y = add(DXIL_IR_OP_CompositeExtractF32x4, DXIL_IR_TYPE_F32, 2, INST(vec), U32(3));
    value = add(DXIL_IR_OP_FPFma32, DXIL_IR_TYPE_F32, 3, INST(x), INST(scale), INST(y));
    add(DXIL_IR_OP_SetAttribute, DXIL_IR_TYPE_VOID, 3,
        ATTRIBUTE(DXIL_IR_ATTRIBUTE_RENDER_TARGET0 + 1), INST(value), U32(0));
    hi = add(DXIL_IR_OP_UMulHi, DXIL_IR_TYPE_U32, 2, U32(0xcccccccdu), INST(word));
    bits = add(DXIL_IR_OP_BitFieldUExtract, DXIL_IR_TYPE_U32, 3, INST(hi), U32(2), U32(5));
    /* A width that may be all 32 bits */
    hi = add(DXIL_IR_OP_UMin32, DXIL_IR_TYPE_U32, 2, INST(word), U32(32));
    bits = add(DXIL_IR_OP_BitFieldSExtract, DXIL_IR_TYPE_U32, 3, INST(bits), U32(0), INST(hi));
    add(DXIL_IR_OP_SetAttribute, DXIL_IR_TYPE_VOID, 3,
        ATTRIBUTE(DXIL_IR_ATTRIBUTE_RENDER_TARGET0 + 1),
        INST(add(DXIL_IR_OP_ConvertF32U32, DXIL_IR_TYPE_F32, 1, INST(bits))), U32(1));
    mid = add(DXIL_IR_OP_FPMedTri32, DXIL_IR_TYPE_F32, 3, F32(ONE), INST(x), F32(0));
    add(DXIL_IR_OP_SetAttribute, DXIL_IR_TYPE_VOID, 3,
        ATTRIBUTE(DXIL_IR_ATTRIBUTE_RENDER_TARGET0 + 1), INST(mid), U32(2));
    add(DXIL_IR_OP_SetAttribute, DXIL_IR_TYPE_VOID, 3,
        ATTRIBUTE(DXIL_IR_ATTRIBUTE_RENDER_TARGET0 + 1),
        INST(add(DXIL_IR_OP_FPRecip32, DXIL_IR_TYPE_F32, 1, INST(y))), U32(3));
    node(DXIL_IR_NODE_BLOCK, 0, 0, 0, U1(0));
    node(DXIL_IR_NODE_RETURN, 0, 0, 0, U1(0));
}

/* A pixel shader that interpolates for itself: a parameter read at each of the triangle's
 * vertices and put together with the barycentric weights, as the console's shaders do */
static void build_weights(void) {
    uint32_t i, j, p0, p1, p2, value;
    begin(DXIL_SHADER_PIXEL);
    block();
    i = add(DXIL_IR_OP_GetAttribute, DXIL_IR_TYPE_F32, 3,
            ATTRIBUTE(DXIL_IR_ATTRIBUTE_BARY_COORD_SMOOTH), U32(0), U32(0));
    j = add(DXIL_IR_OP_GetAttribute, DXIL_IR_TYPE_F32, 3,
            ATTRIBUTE(DXIL_IR_ATTRIBUTE_BARY_COORD_SMOOTH), U32(1), U32(0));
    p0 = add(DXIL_IR_OP_GetAttribute, DXIL_IR_TYPE_F32, 3,
             ATTRIBUTE(DXIL_IR_ATTRIBUTE_PARAM0 + 1), U32(2), U32(0));
    p1 = add(DXIL_IR_OP_GetAttribute, DXIL_IR_TYPE_F32, 3,
             ATTRIBUTE(DXIL_IR_ATTRIBUTE_PARAM0 + 1), U32(2), U32(1));
    p2 = add(DXIL_IR_OP_GetAttribute, DXIL_IR_TYPE_F32, 3,
             ATTRIBUTE(DXIL_IR_ATTRIBUTE_PARAM0 + 1), U32(2), U32(2));
    p1 = add(DXIL_IR_OP_FPSub32, DXIL_IR_TYPE_F32, 2, INST(p1), INST(p0));
    p2 = add(DXIL_IR_OP_FPSub32, DXIL_IR_TYPE_F32, 2, INST(p2), INST(p0));
    value = add(DXIL_IR_OP_FPFma32, DXIL_IR_TYPE_F32, 3, INST(p1), INST(i), INST(p0));
    value = add(DXIL_IR_OP_FPFma32, DXIL_IR_TYPE_F32, 3, INST(p2), INST(j), INST(value));
    add(DXIL_IR_OP_SetAttribute, DXIL_IR_TYPE_VOID, 3,
        ATTRIBUTE(DXIL_IR_ATTRIBUTE_RENDER_TARGET0), INST(value), U32(0));
    /* The other set of weights too: a shader can have two */
    add(DXIL_IR_OP_SetAttribute, DXIL_IR_TYPE_VOID, 3,
        ATTRIBUTE(DXIL_IR_ATTRIBUTE_RENDER_TARGET0),
        INST(add(DXIL_IR_OP_GetAttribute, DXIL_IR_TYPE_F32, 3,
                 ATTRIBUTE(DXIL_IR_ATTRIBUTE_BARY_COORD_NO_PERSP), U32(1), U32(0))),
        U32(1));
    node(DXIL_IR_NODE_BLOCK, 0, 0, 0, U1(0));
    node(DXIL_IR_NODE_RETURN, 0, 0, 0, U1(0));
}

/* A pixel shader whose parameters each come to it in a way of their own, the last read at a
 * vertex: the others are not, though it asks for the weights too. Each is the parameter of the
 * stage before that the game says, the second and a sixth the same one. */
static void build_ways(void) {
    static const uint8_t ways[5] = {
        DXIL_INTERPOLATION_LINEAR, DXIL_INTERPOLATION_LINEAR_NOPERSPECTIVE_CENTROID,
        DXIL_INTERPOLATION_CONSTANT, DXIL_INTERPOLATION_LINEAR_NOPERSPECTIVE,
        DXIL_IR_INPUT_PER_VERTEX};
    uint32_t value;
    unsigned i;
    begin(DXIL_SHADER_PIXEL);
    block();
    value = add(DXIL_IR_OP_GetAttribute, DXIL_IR_TYPE_F32, 3,
                ATTRIBUTE(DXIL_IR_ATTRIBUTE_BARY_COORD_SMOOTH), U32(0), U32(0));
    program.input_parameters[5] = 7 + 1;
    value = add(DXIL_IR_OP_FPAdd32, DXIL_IR_TYPE_F32, 2, INST(value),
                INST(add(DXIL_IR_OP_GetAttribute, DXIL_IR_TYPE_F32, 3,
                         ATTRIBUTE(DXIL_IR_ATTRIBUTE_PARAM0 + 5), U32(3), U32(0))));
    for (i = 0; i < 5; i++) {
        static const uint8_t parameters[5] = {3, 7, 0, 9, 1};
        program.input_ways[i] = ways[i];
        program.input_parameters[i] = (uint8_t)(parameters[i] + 1);
        value = add(DXIL_IR_OP_FPAdd32, DXIL_IR_TYPE_F32, 2, INST(value),
                    INST(add(DXIL_IR_OP_GetAttribute, DXIL_IR_TYPE_F32, 3,
                             ATTRIBUTE(DXIL_IR_ATTRIBUTE_PARAM0 + i), U32(1), U32(i == 4 ? 2 : 0))));
    }
    add(DXIL_IR_OP_SetAttribute, DXIL_IR_TYPE_VOID, 3,
        ATTRIBUTE(DXIL_IR_ATTRIBUTE_RENDER_TARGET0), INST(value), U32(0));
    node(DXIL_IR_NODE_BLOCK, 0, 0, 0, U1(0));
    node(DXIL_IR_NODE_RETURN, 0, 0, 0, U1(0));
}

/* A pixel shader that samples: a 2D texture with the filter's own level and with a bias, a
 * layered one at a level with an offset in whole texels, and a cube */
static dxil_ir_image_t sampled_images[3];

static void build_samples(void) {
    uint32_t uv, layered, direction, offset, first, second, third, fourth;
    unsigned c;
    begin(DXIL_SHADER_PIXEL);
    sampled_images[0].kind = DXIL_RESOURCE_KIND_TEXTURE_2D;
    sampled_images[0].component = DXIL_SIGNATURE_FLOAT32;
    sampled_images[1].kind = DXIL_RESOURCE_KIND_TEXTURE_2D_ARRAY;
    sampled_images[1].component = DXIL_SIGNATURE_FLOAT32;
    sampled_images[2].kind = DXIL_RESOURCE_KIND_TEXTURE_CUBE;
    sampled_images[2].component = DXIL_SIGNATURE_FLOAT32;
    program.images = sampled_images;
    program.image_count = 3;
    block();
    uv = add(DXIL_IR_OP_CompositeConstructF32x2, DXIL_IR_TYPE_F32X2, 2,
             INST(add(DXIL_IR_OP_GetAttribute, DXIL_IR_TYPE_F32, 3,
                      ATTRIBUTE(DXIL_IR_ATTRIBUTE_PARAM0), U32(0), U32(0))),
             INST(add(DXIL_IR_OP_GetAttribute, DXIL_IR_TYPE_F32, 3,
                      ATTRIBUTE(DXIL_IR_ATTRIBUTE_PARAM0), U32(1), U32(0))));
    layered = add(DXIL_IR_OP_CompositeConstructF32x3, DXIL_IR_TYPE_F32X3, 3, F32(HALF),
                  F32(QUARTER), F32(0x40000000u));
    direction = add(DXIL_IR_OP_CompositeConstructF32x3, DXIL_IR_TYPE_F32X3, 3, F32(0),
                    F32(ONE), F32(0));
    offset = add(DXIL_IR_OP_CompositeConstructU32x2, DXIL_IR_TYPE_U32X2, 2, U32(1),
                 U32(0xffffffffu));
    /* Image 0 with sampler 0, no bias; then with sampler 1 and a bias */
    first = add(DXIL_IR_OP_ImageSampleImplicitLod, DXIL_IR_TYPE_F32X4, 4, U32(0), INST(uv),
                FROM(0), FROM(0));
    second = add(DXIL_IR_OP_ImageSampleImplicitLod, DXIL_IR_TYPE_F32X4, 4, U32(0x10000u),
                 INST(uv), F32(HALF), FROM(0));
    /* Image 1 at level 2, a texel right and one up; image 2, a cube, at level 0 */
    third = add(DXIL_IR_OP_ImageSampleExplicitLod, DXIL_IR_TYPE_F32X4, 4, U32(1), INST(layered),
                F32(0x40000000u), INST(offset));
    fourth = add(DXIL_IR_OP_ImageSampleExplicitLod, DXIL_IR_TYPE_F32X4, 4, U32(0x10002u),
                 INST(direction), F32(0), FROM(0));
    for (c = 0; c < 4; c++) {
        static const unsigned takes[4] = {0, 1, 2, 3};
        const uint32_t from = c == 0 ? first : c == 1 ? second : c == 2 ? third : fourth;
        add(DXIL_IR_OP_SetAttribute, DXIL_IR_TYPE_VOID, 3,
            ATTRIBUTE(DXIL_IR_ATTRIBUTE_RENDER_TARGET0),
            INST(add(DXIL_IR_OP_CompositeExtractF32x4, DXIL_IR_TYPE_F32, 2, INST(from),
                     U32(takes[c]))),
            U32(c));
    }
    node(DXIL_IR_NODE_BLOCK, 0, 0, 0, U1(0));
    node(DXIL_IR_NODE_RETURN, 0, 0, 0, U1(0));
}

/* A pixel shader that reads texels by whole coordinates (of floats at a level, of integers,
 * one sample of a multisampled texture), takes packed words apart, and asks which way the
 * triangle faces */
static dxil_ir_image_t read_images[3];

static void build_reads(void) {
    uint32_t at, texel, whole, sample, word, halves, norms, bytes, front, value;
    uint32_t direction[3];
    unsigned i;
    static const uint16_t cube[4] = {DXIL_IR_OP_CubeFaceIndex, DXIL_IR_OP_CubeFaceCoordS,
                                     DXIL_IR_OP_CubeFaceCoordT, DXIL_IR_OP_CubeFaceMajorAxis};
    begin(DXIL_SHADER_PIXEL);
    read_images[0].kind = DXIL_RESOURCE_KIND_TEXTURE_2D;
    read_images[0].component = DXIL_SIGNATURE_FLOAT32;
    read_images[1].kind = DXIL_RESOURCE_KIND_TEXTURE_2D_ARRAY;
    read_images[1].component = DXIL_SIGNATURE_UINT32;
    read_images[2].kind = DXIL_RESOURCE_KIND_TEXTURE_2D_MS;
    read_images[2].component = DXIL_SIGNATURE_FLOAT32;
    program.images = read_images;
    program.image_count = 3;
    block();
    at = add(DXIL_IR_OP_CompositeConstructU32x3, DXIL_IR_TYPE_U32X3, 3, U32(5), U32(6), U32(2));
    texel = add(DXIL_IR_OP_ImageRead, DXIL_IR_TYPE_F32X4, 4, U32(0), INST(at), U32(3), FROM(0));
    whole = add(DXIL_IR_OP_ImageRead, DXIL_IR_TYPE_F32X4, 4, U32(1), INST(at), FROM(0),
                FROM(0));
    sample = add(DXIL_IR_OP_ImageRead, DXIL_IR_TYPE_F32X4, 4, U32(2), INST(at), FROM(0),
                 U32(1));
    word = add(DXIL_IR_OP_BitCastU32F32, DXIL_IR_TYPE_U32, 1,
               INST(add(DXIL_IR_OP_CompositeExtractF32x4, DXIL_IR_TYPE_F32, 2, INST(whole),
                        U32(0))));
    halves = add(DXIL_IR_OP_UnpackHalf2x16, DXIL_IR_TYPE_F32X2, 1, INST(word));
    norms = add(DXIL_IR_OP_UnpackSnorm2x16, DXIL_IR_TYPE_F32X2, 1, INST(word));
    bytes = add(DXIL_IR_OP_UnpackUnorm4x8, DXIL_IR_TYPE_F32X4, 1, INST(word));
    front = add(DXIL_IR_OP_GetAttributeU1, DXIL_IR_TYPE_U1, 2,
                ATTRIBUTE(DXIL_IR_ATTRIBUTE_IS_FRONT_FACE), U32(0));
    value = add(DXIL_IR_OP_SelectF32, DXIL_IR_TYPE_F32, 3, INST(front),
                INST(add(DXIL_IR_OP_CompositeExtractF32x4, DXIL_IR_TYPE_F32, 2, INST(texel),
                         U32(1))),
                INST(add(DXIL_IR_OP_CompositeExtractF32x4, DXIL_IR_TYPE_F32, 2, INST(sample),
                         U32(2))));
    add(DXIL_IR_OP_SetAttribute, DXIL_IR_TYPE_VOID, 3,
        ATTRIBUTE(DXIL_IR_ATTRIBUTE_RENDER_TARGET0), INST(value), U32(0));
    add(DXIL_IR_OP_SetAttribute, DXIL_IR_TYPE_VOID, 3,
        ATTRIBUTE(DXIL_IR_ATTRIBUTE_RENDER_TARGET0),
        INST(add(DXIL_IR_OP_CompositeExtractF32x2, DXIL_IR_TYPE_F32, 2, INST(halves), U32(1))),
        U32(1));
    add(DXIL_IR_OP_SetAttribute, DXIL_IR_TYPE_VOID, 3,
        ATTRIBUTE(DXIL_IR_ATTRIBUTE_RENDER_TARGET0),
        INST(add(DXIL_IR_OP_CompositeExtractF32x2, DXIL_IR_TYPE_F32, 2, INST(norms), U32(0))),
        U32(2));
    add(DXIL_IR_OP_SetAttribute, DXIL_IR_TYPE_VOID, 3,
        ATTRIBUTE(DXIL_IR_ATTRIBUTE_RENDER_TARGET0),
        INST(add(DXIL_IR_OP_CompositeExtractF32x4, DXIL_IR_TYPE_F32, 2, INST(bytes), U32(3))),
        U32(3));
    /* A direction as a cube's face and the place on it, and the middle one of three
     * integers */
    for (i = 0; i < 3; i++) {
        direction[i] = add(DXIL_IR_OP_GetAttribute, DXIL_IR_TYPE_F32, 3,
                           ATTRIBUTE(DXIL_IR_ATTRIBUTE_PARAM0 + 3), U32(i), U32(0));
    }
    for (i = 0; i < 4; i++) {
        add(DXIL_IR_OP_SetAttribute, DXIL_IR_TYPE_VOID, 3,
            ATTRIBUTE(DXIL_IR_ATTRIBUTE_RENDER_TARGET0 + 1),
            INST(add(cube[i], DXIL_IR_TYPE_F32, 3, INST(direction[0]), INST(direction[1]),
                     INST(direction[2]))),
            U32(i));
    }
    add(DXIL_IR_OP_SetAttribute, DXIL_IR_TYPE_VOID, 3,
        ATTRIBUTE(DXIL_IR_ATTRIBUTE_RENDER_TARGET0 + 2),
        INST(add(DXIL_IR_OP_BitCastF32U32, DXIL_IR_TYPE_F32, 1,
                 INST(add(DXIL_IR_OP_SMedTri32, DXIL_IR_TYPE_U32, 3, INST(word), U32(5),
                          U32(9))))),
        U32(0));
    /* A parameter too, so that the front face has a register to come after */
    add(DXIL_IR_OP_DiscardCond, DXIL_IR_TYPE_VOID, 1,
        INST(add(DXIL_IR_OP_FPIsNan32, DXIL_IR_TYPE_U1, 1,
                 INST(add(DXIL_IR_OP_GetAttribute, DXIL_IR_TYPE_F32, 3,
                          ATTRIBUTE(DXIL_IR_ATTRIBUTE_PARAM0 + 3), U32(0), U32(0))))));
    node(DXIL_IR_NODE_BLOCK, 0, 0, 0, U1(0));
    node(DXIL_IR_NODE_RETURN, 0, 0, 0, U1(0));
}

/* Images that were something else on the console: a 1D image and a 1D array sampled, a cube
 * sampled with the console's cube arithmetic's numbers, and a cube of integers read */
static dxil_ir_image_t lowered_images[4];

static void build_lowered(void) {
    uint32_t x, pair, triple, whole, level, sample;
    static const uint8_t was[4] = {DXIL_IR_IMAGE_FROM_1D, DXIL_IR_IMAGE_FROM_1D_ARRAY,
                                   DXIL_IR_IMAGE_FROM_CUBE, DXIL_IR_IMAGE_FROM_CUBE};
    unsigned i;
    begin(DXIL_SHADER_PIXEL);
    for (i = 0; i < 4; i++) {
        lowered_images[i].kind = i == 0 ? DXIL_RESOURCE_KIND_TEXTURE_2D
                                        : DXIL_RESOURCE_KIND_TEXTURE_2D_ARRAY;
        lowered_images[i].component = i == 3 ? DXIL_SIGNATURE_UINT32 : DXIL_SIGNATURE_FLOAT32;
        lowered_images[i].written = 0;
        lowered_images[i].lowered = was[i];
    }
    program.images = lowered_images;
    program.image_count = 4;
    block();
    x = add(DXIL_IR_OP_GetAttribute, DXIL_IR_TYPE_F32, 3, ATTRIBUTE(DXIL_IR_ATTRIBUTE_PARAM0),
            U32(0), U32(0));
    pair = add(DXIL_IR_OP_CompositeConstructF32x2, DXIL_IR_TYPE_F32X2, 2, INST(x),
               F32(0x40400000u));
    triple = add(DXIL_IR_OP_CompositeConstructF32x3, DXIL_IR_TYPE_F32X3, 3, INST(x),
                 F32(0x3fc00000u), F32(0x41200000u));
    whole = add(DXIL_IR_OP_CompositeConstructU32x3, DXIL_IR_TYPE_U32X3, 3, U32(7), U32(8),
                U32(4));
    level = add(DXIL_IR_OP_ImageSampleExplicitLod, DXIL_IR_TYPE_F32X4, 4, U32(0), INST(x),
                F32(0), FROM(0));
    add(DXIL_IR_OP_SetAttribute, DXIL_IR_TYPE_VOID, 3,
        ATTRIBUTE(DXIL_IR_ATTRIBUTE_RENDER_TARGET0),
        INST(add(DXIL_IR_OP_CompositeExtractF32x4, DXIL_IR_TYPE_F32, 2, INST(level), U32(0))),
        U32(0));
    sample = add(DXIL_IR_OP_ImageSampleExplicitLod, DXIL_IR_TYPE_F32X4, 4, U32(1), INST(pair),
                 F32(0), FROM(0));
    add(DXIL_IR_OP_SetAttribute, DXIL_IR_TYPE_VOID, 3,
        ATTRIBUTE(DXIL_IR_ATTRIBUTE_RENDER_TARGET0),
        INST(add(DXIL_IR_OP_CompositeExtractF32x4, DXIL_IR_TYPE_F32, 2, INST(sample), U32(1))),
        U32(1));
    sample = add(DXIL_IR_OP_ImageSampleExplicitLod, DXIL_IR_TYPE_F32X4, 4, U32(2),
                 INST(triple), F32(0), FROM(0));
    add(DXIL_IR_OP_SetAttribute, DXIL_IR_TYPE_VOID, 3,
        ATTRIBUTE(DXIL_IR_ATTRIBUTE_RENDER_TARGET0),
        INST(add(DXIL_IR_OP_CompositeExtractF32x4, DXIL_IR_TYPE_F32, 2, INST(sample), U32(2))),
        U32(2));
    sample = add(DXIL_IR_OP_ImageRead, DXIL_IR_TYPE_F32X4, 4, U32(3), INST(whole), U32(0),
                 FROM(0));
    add(DXIL_IR_OP_SetAttribute, DXIL_IR_TYPE_VOID, 3,
        ATTRIBUTE(DXIL_IR_ATTRIBUTE_RENDER_TARGET0),
        INST(add(DXIL_IR_OP_CompositeExtractF32x4, DXIL_IR_TYPE_F32, 2, INST(sample), U32(3))),
        U32(3));
    node(DXIL_IR_NODE_BLOCK, 0, 0, 0, U1(0));
    node(DXIL_IR_NODE_RETURN, 0, 0, 0, U1(0));
}

/* The rest of what is done with a sampler, and an image asked its size: a sample compared
 * (at the filter's level and at the first), one at given rates of change, the four texels
 * gathered (of floats, of integers with an offset worked out, compared), the level a sample
 * would come from, and sizes */
static dxil_ir_image_t asked_images[3];

static void build_asked(void) {
    uint32_t uv, layered, rates, moved, value, sizes;
    unsigned c;
    begin(DXIL_SHADER_PIXEL);
    asked_images[0].kind = DXIL_RESOURCE_KIND_TEXTURE_2D;
    asked_images[0].component = DXIL_SIGNATURE_FLOAT32;
    asked_images[1].kind = DXIL_RESOURCE_KIND_TEXTURE_2D_ARRAY;
    asked_images[1].component = DXIL_SIGNATURE_UINT32;
    asked_images[2].kind = DXIL_RESOURCE_KIND_TEXTURE_2D_ARRAY;
    asked_images[2].component = DXIL_SIGNATURE_FLOAT32;
    asked_images[2].lowered = DXIL_IR_IMAGE_FROM_1D_ARRAY;
    program.images = asked_images;
    program.image_count = 3;
    block();
    uv = add(DXIL_IR_OP_CompositeConstructF32x2, DXIL_IR_TYPE_F32X2, 2,
             INST(add(DXIL_IR_OP_GetAttribute, DXIL_IR_TYPE_F32, 3,
                      ATTRIBUTE(DXIL_IR_ATTRIBUTE_PARAM0), U32(0), U32(0))),
             INST(add(DXIL_IR_OP_GetAttribute, DXIL_IR_TYPE_F32, 3,
                      ATTRIBUTE(DXIL_IR_ATTRIBUTE_PARAM0), U32(1), U32(0))));
    layered = add(DXIL_IR_OP_CompositeConstructF32x3, DXIL_IR_TYPE_F32X3, 3, F32(HALF),
                  F32(0x3e800000u), F32(0x40000000u));
    rates = add(DXIL_IR_OP_CompositeConstructF32x2, DXIL_IR_TYPE_F32X2, 2, F32(0x3c000000u),
                F32(0x3c800000u));
    sizes = add(DXIL_IR_OP_ImageQueryDimensions, DXIL_IR_TYPE_U32X4, 3, U32(2), U32(1), U1(1));
    moved = add(DXIL_IR_OP_CompositeConstructU32x2, DXIL_IR_TYPE_U32X2, 2,
                INST(add(DXIL_IR_OP_CompositeExtractU32x4, DXIL_IR_TYPE_U32, 2, INST(sizes),
                         U32(1))),
                U32(1));
    /* Sampler 1 both ways: compared here, filtering in the gradient below */
    value = add(DXIL_IR_OP_ImageSampleDrefImplicitLod, DXIL_IR_TYPE_F32X4, 5,
                U32(0u | (1u << 16)), INST(uv), F32(HALF), FROM(0), FROM(0));
    c = add(DXIL_IR_OP_CompositeExtractF32x4, DXIL_IR_TYPE_F32, 2, INST(value), U32(0));
    value = add(DXIL_IR_OP_ImageSampleDrefExplicitLod, DXIL_IR_TYPE_F32X4, 5,
                U32(0u | (1u << 16)), INST(uv), F32(0x3e800000u), F32(0), U32(2));
    c = add(DXIL_IR_OP_FPAdd32, DXIL_IR_TYPE_F32, 2, INST(c),
            INST(add(DXIL_IR_OP_CompositeExtractF32x4, DXIL_IR_TYPE_F32, 2, INST(value),
                     U32(0))));
    value = add(DXIL_IR_OP_ImageGatherDref, DXIL_IR_TYPE_F32X4, 4, U32(0u | (1u << 16)),
                INST(uv), FROM(0), F32(HALF));
    c = add(DXIL_IR_OP_FPAdd32, DXIL_IR_TYPE_F32, 2, INST(c),
            INST(add(DXIL_IR_OP_CompositeExtractF32x4, DXIL_IR_TYPE_F32, 2, INST(value),
                     U32(3))));
    add(DXIL_IR_OP_SetAttribute, DXIL_IR_TYPE_VOID, 3,
        ATTRIBUTE(DXIL_IR_ATTRIBUTE_RENDER_TARGET0), INST(c), U32(0));
    value = add(DXIL_IR_OP_ImageGradient, DXIL_IR_TYPE_F32X4, 6, U32(0u | (1u << 16)),
                INST(uv), INST(rates), INST(rates), FROM(0), F32(ONE));
    add(DXIL_IR_OP_SetAttribute, DXIL_IR_TYPE_VOID, 3,
        ATTRIBUTE(DXIL_IR_ATTRIBUTE_RENDER_TARGET0),
        INST(add(DXIL_IR_OP_CompositeExtractF32x4, DXIL_IR_TYPE_F32, 2, INST(value), U32(1))),
        U32(1));
    /* The third channel of an integer texture's four texels, moved by what was worked out */
    value = add(DXIL_IR_OP_ImageGather, DXIL_IR_TYPE_F32X4, 3, U32(1u | (0u << 16)),
                INST(layered), INST(moved));
    insts[value].flags = 2u << 6;
    add(DXIL_IR_OP_SetAttribute, DXIL_IR_TYPE_VOID, 3,
        ATTRIBUTE(DXIL_IR_ATTRIBUTE_RENDER_TARGET0),
        INST(add(DXIL_IR_OP_CompositeExtractF32x4, DXIL_IR_TYPE_F32, 2, INST(value), U32(2))),
        U32(2));
    value = add(DXIL_IR_OP_ImageQueryLod, DXIL_IR_TYPE_F32X4, 2, U32(0u | (0u << 16)),
                INST(uv));
    add(DXIL_IR_OP_SetAttribute, DXIL_IR_TYPE_VOID, 3,
        ATTRIBUTE(DXIL_IR_ATTRIBUTE_RENDER_TARGET0),
        INST(add(DXIL_IR_OP_FPAdd32, DXIL_IR_TYPE_F32, 2,
                 INST(add(DXIL_IR_OP_CompositeExtractF32x4, DXIL_IR_TYPE_F32, 2, INST(value),
                          U32(0))),
                 INST(add(DXIL_IR_OP_CompositeExtractF32x4, DXIL_IR_TYPE_F32, 2, INST(value),
                          U32(1))))),
        U32(3));
    /* A 2D texture's size with no levels asked for */
    sizes = add(DXIL_IR_OP_ImageQueryDimensions, DXIL_IR_TYPE_U32X4, 3, U32(0), U32(0), U1(0));
    add(DXIL_IR_OP_SetAttribute, DXIL_IR_TYPE_VOID, 3,
        ATTRIBUTE(DXIL_IR_ATTRIBUTE_RENDER_TARGET0 + 1),
        INST(add(DXIL_IR_OP_ConvertF32U32, DXIL_IR_TYPE_F32, 1,
                 INST(add(DXIL_IR_OP_CompositeExtractU32x4, DXIL_IR_TYPE_U32, 2, INST(sizes),
                          U32(1))))),
        U32(0));
    node(DXIL_IR_NODE_BLOCK, 0, 0, 0, U1(0));
    node(DXIL_IR_NODE_RETURN, 0, 0, 0, U1(0));
}

/* Images the program writes: a texel read from one and written back changed, integers
 * written to a layered one, and one asked its size. @pixel 0: the same writes from a vertex
 * shader, which a device has to allow. */
static dxil_ir_image_t written_images[2];

static void build_written(int pixel) {
    uint32_t at, layered, texel, values, sizes;
    begin(pixel ? DXIL_SHADER_PIXEL : DXIL_SHADER_VERTEX);
    written_images[0].kind = DXIL_RESOURCE_KIND_TEXTURE_2D;
    written_images[0].component = DXIL_SIGNATURE_FLOAT32;
    written_images[0].written = 1;
    written_images[1].kind = DXIL_RESOURCE_KIND_TEXTURE_2D_ARRAY;
    written_images[1].component = DXIL_SIGNATURE_UINT32;
    written_images[1].written = 1;
    program.images = written_images;
    program.image_count = 2;
    block();
    at = add(DXIL_IR_OP_CompositeConstructU32x2, DXIL_IR_TYPE_U32X2, 2, U32(3), U32(4));
    layered = add(DXIL_IR_OP_CompositeConstructU32x3, DXIL_IR_TYPE_U32X3, 3, U32(5), U32(6),
                  U32(1));
    values = add(DXIL_IR_OP_CompositeConstructF32x4, DXIL_IR_TYPE_F32X4, 4, F32(ONE),
                 F32(HALF), F32(0), F32(ONE));
    if (pixel) {
        texel = add(DXIL_IR_OP_ImageRead, DXIL_IR_TYPE_F32X4, 4, U32(0), INST(at), U32(0),
                    FROM(0));
        sizes = add(DXIL_IR_OP_ImageQueryDimensions, DXIL_IR_TYPE_U32X4, 3, U32(0), U32(0),
                    U1(1));
        values = add(DXIL_IR_OP_CompositeInsertF32x4, DXIL_IR_TYPE_F32X4, 3, INST(texel),
                     INST(add(DXIL_IR_OP_ConvertF32U32, DXIL_IR_TYPE_F32, 1,
                              INST(add(DXIL_IR_OP_CompositeExtractU32x4, DXIL_IR_TYPE_U32, 2,
                                       INST(sizes), U32(3))))),
                     U32(2));
    }
    add(DXIL_IR_OP_ImageWrite, DXIL_IR_TYPE_VOID, 5, U32(0), INST(at), U32(0), FROM(0),
        INST(values));
    add(DXIL_IR_OP_ImageWrite, DXIL_IR_TYPE_VOID, 5, U32(1), INST(layered), FROM(0), FROM(0),
        INST(values));
    if (pixel) {
        add(DXIL_IR_OP_SetAttribute, DXIL_IR_TYPE_VOID, 3,
            ATTRIBUTE(DXIL_IR_ATTRIBUTE_RENDER_TARGET0), F32(ONE), U32(0));
    } else {
        unsigned c;
        for (c = 0; c < 4; c++) {
            add(DXIL_IR_OP_SetAttribute, DXIL_IR_TYPE_VOID, 3,
                ATTRIBUTE(DXIL_IR_ATTRIBUTE_POSITION0), F32(ONE), U32(c));
        }
    }
    node(DXIL_IR_NODE_BLOCK, 0, 0, 0, U1(0));
    node(DXIL_IR_NODE_RETURN, 0, 0, 0, U1(0));
}

/* Values narrower and wider than 32 bits: a byte, a 16-bit value and a 64-bit one read from
 * a buffer, the conversions between the widths, and a half float there and back */
static void build_widths(void) {
    uint32_t place, byte, narrow, wide, halves, half;
    begin(DXIL_SHADER_PIXEL);
    block();
    place = add(DXIL_IR_OP_ConvertU32F32, DXIL_IR_TYPE_U32, 1,
                INST(add(DXIL_IR_OP_GetAttribute, DXIL_IR_TYPE_F32, 3,
                         ATTRIBUTE(DXIL_IR_ATTRIBUTE_PARAM0), U32(0), U32(0))));
    byte = add(DXIL_IR_OP_LoadBufferU8, DXIL_IR_TYPE_U8, 2, U32(2), INST(place));
    add(DXIL_IR_OP_SetAttribute, DXIL_IR_TYPE_VOID, 3,
        ATTRIBUTE(DXIL_IR_ATTRIBUTE_RENDER_TARGET0),
        INST(add(DXIL_IR_OP_ConvertF32S32, DXIL_IR_TYPE_F32, 1,
                 INST(add(DXIL_IR_OP_ConvertS32S8, DXIL_IR_TYPE_U32, 1, INST(byte))))),
        U32(0));
    narrow = add(DXIL_IR_OP_LoadBufferU16, DXIL_IR_TYPE_U16, 2, U32(2), INST(place));
    add(DXIL_IR_OP_SetAttribute, DXIL_IR_TYPE_VOID, 3,
        ATTRIBUTE(DXIL_IR_ATTRIBUTE_RENDER_TARGET0),
        INST(add(DXIL_IR_OP_ConvertF32U16, DXIL_IR_TYPE_F32, 1, INST(narrow))), U32(1));
    wide = add(DXIL_IR_OP_LoadBufferU64, DXIL_IR_TYPE_U64, 2, U32(2), INST(place));
    halves = add(DXIL_IR_OP_UnpackUint2x32, DXIL_IR_TYPE_U32X2, 1, INST(wide));
    add(DXIL_IR_OP_SetAttribute, DXIL_IR_TYPE_VOID, 3,
        ATTRIBUTE(DXIL_IR_ATTRIBUTE_RENDER_TARGET0),
        INST(add(DXIL_IR_OP_ConvertF32U32, DXIL_IR_TYPE_F32, 1,
                 INST(add(DXIL_IR_OP_CompositeExtractU32x2, DXIL_IR_TYPE_U32, 2, INST(halves),
                          U32(1))))),
        U32(2));
    /* A 16-bit value's two bytes as integers: floats to the program, holding their bits */
    add(DXIL_IR_OP_DiscardCond, DXIL_IR_TYPE_VOID, 1,
        INST(add(DXIL_IR_OP_FPIsNan32, DXIL_IR_TYPE_U1, 1,
                 INST(add(DXIL_IR_OP_CompositeExtractF32x2, DXIL_IR_TYPE_F32, 2,
                          INST(add(DXIL_IR_OP_UnpackUint2x16, DXIL_IR_TYPE_F32X2, 1,
                                   INST(add(DXIL_IR_OP_ConvertU32U16, DXIL_IR_TYPE_U32, 1,
                                            INST(narrow))))),
                          U32(1))))));
    /* A float as a half float, cut to 16 bits (which it is already), and back */
    half = add(DXIL_IR_OP_ConvertF16F32, DXIL_IR_TYPE_F16, 1, F32(HALF));
    half = add(DXIL_IR_OP_ConvertU16U32, DXIL_IR_TYPE_U16, 1,
               INST(add(DXIL_IR_OP_ConvertU32U16, DXIL_IR_TYPE_U32, 1,
                        INST(add(DXIL_IR_OP_BitCastU16F16, DXIL_IR_TYPE_U16, 1, INST(half))))));
    add(DXIL_IR_OP_SetAttribute, DXIL_IR_TYPE_VOID, 3,
        ATTRIBUTE(DXIL_IR_ATTRIBUTE_RENDER_TARGET0),
        INST(add(DXIL_IR_OP_ConvertF32F16, DXIL_IR_TYPE_F32, 1,
                 INST(add(DXIL_IR_OP_BitCastF16U16, DXIL_IR_TYPE_F16, 1, INST(half))))),
        U32(3));
    node(DXIL_IR_NODE_BLOCK, 0, 0, 0, U1(0));
    node(DXIL_IR_NODE_RETURN, 0, 0, 0, U1(0));
}

/* The lanes a pixel shader is run in together, and the layer it draws to: a value as the
 * lane with this one's number changed has it, as the first lane has it, as one of the four
 * pixels drawn together has it; and the render target's index read */
static void build_lanes(void) {
    uint32_t lane, value, other;
    begin(DXIL_SHADER_PIXEL);
    block();
    value = add(DXIL_IR_OP_BitCastU32F32, DXIL_IR_TYPE_U32, 1,
                INST(add(DXIL_IR_OP_GetAttribute, DXIL_IR_TYPE_F32, 3,
                         ATTRIBUTE(DXIL_IR_ATTRIBUTE_PARAM0), U32(0), U32(0))));
    lane = add(DXIL_IR_OP_LaneId, DXIL_IR_TYPE_U32, 0);
    other = add(DXIL_IR_OP_Shuffle, DXIL_IR_TYPE_U32, 2, INST(value),
                INST(add(DXIL_IR_OP_BitwiseXor32, DXIL_IR_TYPE_U32, 2, INST(lane), U32(1))));
    add(DXIL_IR_OP_SetAttribute, DXIL_IR_TYPE_VOID, 3,
        ATTRIBUTE(DXIL_IR_ATTRIBUTE_RENDER_TARGET0),
        INST(add(DXIL_IR_OP_BitCastF32U32, DXIL_IR_TYPE_F32, 1, INST(other))), U32(0));
    other = add(DXIL_IR_OP_ShuffleXor, DXIL_IR_TYPE_U32, 2, INST(value), U32(2));
    add(DXIL_IR_OP_SetAttribute, DXIL_IR_TYPE_VOID, 3,
        ATTRIBUTE(DXIL_IR_ATTRIBUTE_RENDER_TARGET0),
        INST(add(DXIL_IR_OP_BitCastF32U32, DXIL_IR_TYPE_F32, 1, INST(other))), U32(1));
    other = add(DXIL_IR_OP_ReadFirstLane, DXIL_IR_TYPE_U32, 1, INST(value));
    add(DXIL_IR_OP_SetAttribute, DXIL_IR_TYPE_VOID, 3,
        ATTRIBUTE(DXIL_IR_ATTRIBUTE_RENDER_TARGET0),
        INST(add(DXIL_IR_OP_BitCastF32U32, DXIL_IR_TYPE_F32, 1, INST(other))), U32(2));
    other = add(DXIL_IR_OP_QuadBroadcast, DXIL_IR_TYPE_U32, 2, INST(value), U32(3));
    other = add(DXIL_IR_OP_IAdd32, DXIL_IR_TYPE_U32, 2, INST(other),
                INST(add(DXIL_IR_OP_GetAttributeU32, DXIL_IR_TYPE_U32, 2,
                         ATTRIBUTE(DXIL_IR_ATTRIBUTE_RENDER_TARGET_INDEX), U32(0))));
    add(DXIL_IR_OP_SetAttribute, DXIL_IR_TYPE_VOID, 3,
        ATTRIBUTE(DXIL_IR_ATTRIBUTE_RENDER_TARGET0),
        INST(add(DXIL_IR_OP_BitCastF32U32, DXIL_IR_TYPE_F32, 1, INST(other))), U32(3));
    node(DXIL_IR_NODE_BLOCK, 0, 0, 0, U1(0));
    node(DXIL_IR_NODE_RETURN, 0, 0, 0, U1(0));
}

/* A buffer the program writes: words and floats stored (a vector in one go), a 64-bit value
 * as its two words, and a word read back from the same buffer; beside it a buffer that is
 * only read */
static void build_stores(void) {
    uint32_t word, pair, wide;
    begin(DXIL_SHADER_PIXEL);
    block();
    word = add(DXIL_IR_OP_LoadBufferU32, DXIL_IR_TYPE_U32, 2, U32(1), U32(6));
    pair = add(DXIL_IR_OP_CompositeConstructU32x2, DXIL_IR_TYPE_U32X2, 2, INST(word), U32(9));
    add(DXIL_IR_OP_StoreBufferU32x2, DXIL_IR_TYPE_VOID, 3, U32(1), U32(2), INST(pair));
    add(DXIL_IR_OP_StoreBufferF32, DXIL_IR_TYPE_VOID, 3, U32(1), INST(word), F32(HALF));
    wide = add(DXIL_IR_OP_LoadBufferU64, DXIL_IR_TYPE_U64, 2, U32(3), U32(1));
    add(DXIL_IR_OP_StoreBufferU64, DXIL_IR_TYPE_VOID, 3, U32(1), U32(5), INST(wide));
    add(DXIL_IR_OP_SetAttribute, DXIL_IR_TYPE_VOID, 3,
        ATTRIBUTE(DXIL_IR_ATTRIBUTE_RENDER_TARGET0), F32(ONE), U32(0));
    node(DXIL_IR_NODE_BLOCK, 0, 0, 0, U1(0));
    node(DXIL_IR_NODE_RETURN, 0, 0, 0, U1(0));
}

/* A compute shader: no signatures, a group's size, and which thread it is four ways; it
 * writes a texel and a word by them */
static dxil_ir_image_t compute_images[1];

static void build_compute(void) {
    uint32_t at, x, sum;
    begin(DXIL_SHADER_COMPUTE);
    program.group_size[0] = 8;
    program.group_size[1] = 4;
    program.group_size[2] = 1;
    compute_images[0].kind = DXIL_RESOURCE_KIND_TEXTURE_2D;
    compute_images[0].component = DXIL_SIGNATURE_FLOAT32;
    compute_images[0].written = 1;
    program.images = compute_images;
    program.image_count = 1;
    block();
    x = add(DXIL_IR_OP_GetAttributeU32, DXIL_IR_TYPE_U32, 2,
            ATTRIBUTE(DXIL_IR_ATTRIBUTE_GLOBAL_INVOCATION_ID), U32(0));
    at = add(DXIL_IR_OP_CompositeConstructU32x2, DXIL_IR_TYPE_U32X2, 2, INST(x),
             INST(add(DXIL_IR_OP_GetAttributeU32, DXIL_IR_TYPE_U32, 2,
                      ATTRIBUTE(DXIL_IR_ATTRIBUTE_GLOBAL_INVOCATION_ID), U32(1))));
    add(DXIL_IR_OP_ImageWrite, DXIL_IR_TYPE_VOID, 5, U32(0), INST(at), U32(0), FROM(0),
        INST(add(DXIL_IR_OP_CompositeConstructF32x4, DXIL_IR_TYPE_F32X4, 4, F32(ONE), F32(HALF),
                 F32(0), F32(ONE))));
    sum = add(DXIL_IR_OP_IAdd32, DXIL_IR_TYPE_U32, 2,
              INST(add(DXIL_IR_OP_GetAttributeU32, DXIL_IR_TYPE_U32, 2,
                       ATTRIBUTE(DXIL_IR_ATTRIBUTE_WORKGROUP_ID), U32(2))),
              INST(add(DXIL_IR_OP_GetAttributeU32, DXIL_IR_TYPE_U32, 2,
                       ATTRIBUTE(DXIL_IR_ATTRIBUTE_LOCAL_INVOCATION_ID), U32(1))));
    add(DXIL_IR_OP_StoreBufferU32, DXIL_IR_TYPE_VOID, 3, U32(0),
        INST(add(DXIL_IR_OP_GetAttributeU32, DXIL_IR_TYPE_U32, 2,
                 ATTRIBUTE(DXIL_IR_ATTRIBUTE_LOCAL_INVOCATION_INDEX), U32(0))),
        INST(sum));
    node(DXIL_IR_NODE_BLOCK, 0, 0, 0, U1(0));
    node(DXIL_IR_NODE_RETURN, 0, 0, 0, U1(0));
}

/* A geometry shader: a triangle given, read a vertex at a time, and given back as a strip
 * with only some of its position said, on the layer one of its parameters holds */
static void build_geometry(void) {
    unsigned vertex;
    begin(DXIL_SHADER_GEOMETRY);
    program.geometry_input = DXIL_IR_GEOMETRY_INPUT_TRIANGLE;
    program.geometry_output = DXIL_IR_GEOMETRY_OUTPUT_TRIANGLE_STRIP;
    program.geometry_max_vertices = 3;
    program.geometry_instances = 2;
    block();
    for (vertex = 0; vertex < 3; vertex++) {
        add(DXIL_IR_OP_SetAttribute, DXIL_IR_TYPE_VOID, 3, ATTRIBUTE(DXIL_IR_ATTRIBUTE_POSITION0),
            INST(add(DXIL_IR_OP_GetAttribute, DXIL_IR_TYPE_F32, 3,
                     ATTRIBUTE(DXIL_IR_ATTRIBUTE_POSITION0), U32(1), U32(vertex))),
            U32(0));
        add(DXIL_IR_OP_SetAttribute, DXIL_IR_TYPE_VOID, 3, ATTRIBUTE(DXIL_IR_ATTRIBUTE_POSITION0),
            INST(add(DXIL_IR_OP_GetAttribute, DXIL_IR_TYPE_F32, 3,
                     ATTRIBUTE(DXIL_IR_ATTRIBUTE_PARAM0), U32(2), U32(vertex))),
            U32(1));
        add(DXIL_IR_OP_SetAttribute, DXIL_IR_TYPE_VOID, 3,
            ATTRIBUTE(DXIL_IR_ATTRIBUTE_PARAM0 + 4), F32(HALF), U32(3));
        add(DXIL_IR_OP_SetAttribute, DXIL_IR_TYPE_VOID, 3,
            ATTRIBUTE(DXIL_IR_ATTRIBUTE_RENDER_TARGET_INDEX),
            INST(add(DXIL_IR_OP_GetAttribute, DXIL_IR_TYPE_F32, 3,
                     ATTRIBUTE(DXIL_IR_ATTRIBUTE_PARAM0 + 1), U32(0), U32(vertex))),
            U32(0));
        add(DXIL_IR_OP_EmitVertex, DXIL_IR_TYPE_VOID, 0);
    }
    add(DXIL_IR_OP_EmitPrimitive, DXIL_IR_TYPE_VOID, 0);
    node(DXIL_IR_NODE_BLOCK, 0, 0, 0, U1(0));
    node(DXIL_IR_NODE_RETURN, 0, 0, 0, U1(0));
}

#define SET(attribute, number, value)                                                             \
    add(DXIL_IR_OP_SetAttribute, DXIL_IR_TYPE_VOID, 3, ATTRIBUTE(attribute), value, U32(number))
#define GET(type, attribute, number, vertex)                                                      \
    INST(add((type) == DXIL_IR_TYPE_F32  ? DXIL_IR_OP_GetAttribute                               \
             : (type) == DXIL_IR_TYPE_U1 ? DXIL_IR_OP_GetAttributeU1                             \
                                         : DXIL_IR_OP_GetAttributeU32,                           \
             type, 3, ATTRIBUTE(attribute), U32(number), U32(vertex)))
#define AS_FLOAT(value) INST(add(DXIL_IR_OP_BitCastF32U32, DXIL_IR_TYPE_F32, 1, value))

/* A pixel shader that gives its depth, its stencil value and its samples; and takes all there is
 * to know of itself, the weights in more ways than Direct3D has */
static void build_extras(int no_stencil) {
    dxil_ir_value_t sum;
    begin(DXIL_SHADER_PIXEL);
    program.pixel_ways =
        DXIL_IR_PIXEL_TESTED_BEFORE | (no_stencil ? DXIL_IR_PIXEL_NO_STENCIL : 0u);
    block();
    sum = GET(DXIL_IR_TYPE_U32, DXIL_IR_ATTRIBUTE_SAMPLE_INDEX, 0, 0);
    sum = INST(add(DXIL_IR_OP_IAdd32, DXIL_IR_TYPE_U32, 2, sum,
                   GET(DXIL_IR_TYPE_U32, DXIL_IR_ATTRIBUTE_SAMPLE_MASK, 0, 0)));
    sum = INST(add(DXIL_IR_OP_IAdd32, DXIL_IR_TYPE_U32, 2, sum,
                   GET(DXIL_IR_TYPE_U32, DXIL_IR_ATTRIBUTE_SUBGROUP_LT_MASK, 0, 0)));
    sum = INST(add(DXIL_IR_OP_IAdd32, DXIL_IR_TYPE_U32, 2, sum,
                   GET(DXIL_IR_TYPE_U32, DXIL_IR_ATTRIBUTE_SUBGROUP_LT_MASK, 1, 0)));
    SET(DXIL_IR_ATTRIBUTE_RENDER_TARGET0, 0, AS_FLOAT(sum));
    sum = GET(DXIL_IR_TYPE_F32, DXIL_IR_ATTRIBUTE_BARY_COORD_PULL_MODEL, 0, 0);
    sum = INST(add(DXIL_IR_OP_FPAdd32, DXIL_IR_TYPE_F32, 2, sum,
                   GET(DXIL_IR_TYPE_F32, DXIL_IR_ATTRIBUTE_BARY_COORD_PULL_MODEL, 2, 0)));
    sum = INST(add(DXIL_IR_OP_FPAdd32, DXIL_IR_TYPE_F32, 2, sum,
                   GET(DXIL_IR_TYPE_F32, DXIL_IR_ATTRIBUTE_BARY_COORD_SMOOTH + 1, 1, 0)));
    sum = INST(add(DXIL_IR_OP_FPAdd32, DXIL_IR_TYPE_F32, 2, sum,
                   GET(DXIL_IR_TYPE_F32, DXIL_IR_ATTRIBUTE_BARY_COORD_NO_PERSP + 2, 0, 0)));
    SET(DXIL_IR_ATTRIBUTE_RENDER_TARGET0, 1, sum);
    sum = INST(add(DXIL_IR_OP_SelectF32, DXIL_IR_TYPE_F32, 3,
                   GET(DXIL_IR_TYPE_U1, DXIL_IR_ATTRIBUTE_IS_HELPER, 0, 0), F32(ONE),
                   F32(HALF)));
    SET(DXIL_IR_ATTRIBUTE_RENDER_TARGET0, 2, sum);
    SET(DXIL_IR_ATTRIBUTE_RENDER_TARGET0, 3, INST(add(DXIL_IR_OP_UndefF32, DXIL_IR_TYPE_F32, 0)));
    if (!no_stencil) {
        SET(DXIL_IR_ATTRIBUTE_DEPTH, 0, sum);
    }
    SET(DXIL_IR_ATTRIBUTE_STENCIL_REFERENCE, 0, F32(7));
    SET(DXIL_IR_ATTRIBUTE_SAMPLE_MASK, 0, F32(3));
    SET(DXIL_IR_ATTRIBUTE_NULL, 0, F32(3));
    node(DXIL_IR_NODE_BLOCK, 0, 0, 0, U1(0));
    node(DXIL_IR_NODE_RETURN, 0, 0, 0, U1(0));
}

/* What a vertex or a geometry shader gives the rasterizer beside the position: clip and cull
 * distances whose numbers have gaps, a layer, a viewport. The geometry shader reads a parameter
 * the stage before does not write and does not write one the pixel shader reads, and all its
 * position's changes are made. */
static void build_rasterizer(int geometry) {
    unsigned i;
    begin(geometry ? DXIL_SHADER_GEOMETRY : DXIL_SHADER_VERTEX);
    if (geometry) {
        program.geometry_input = DXIL_IR_GEOMETRY_INPUT_LINE;
        program.geometry_output = DXIL_IR_GEOMETRY_OUTPUT_LINE_STRIP;
        program.geometry_max_vertices = 2;
        program.geometry_instances = 4;
        program.absent_parameters = 1u << 2;
        program.extra_parameters = 1u << 5;
        program.position_changes =
            DXIL_IR_POSITION_DEPTH_FROM_MINUS_W | DXIL_IR_POSITION_WINDOW | DXIL_IR_POSITION_TURN_Y;
        program.position_buffer = 3;
    }
    block();
    for (i = 0; i < (geometry ? 2u : 1u); i++) {
        SET(DXIL_IR_ATTRIBUTE_CLIP_DISTANCE, 0, F32(ONE));
        SET(DXIL_IR_ATTRIBUTE_CLIP_DISTANCE, 3, F32(HALF));
        SET(DXIL_IR_ATTRIBUTE_CLIP_DISTANCE, 7, F32(HALF));
        SET(DXIL_IR_ATTRIBUTE_CULL_DISTANCE, 1, F32(ONE));
        SET(DXIL_IR_ATTRIBUTE_CULL_DISTANCE, 5, F32(ONE));
        SET(DXIL_IR_ATTRIBUTE_VIEWPORT_INDEX, 0, F32(1));
        if (geometry) {
            SET(DXIL_IR_ATTRIBUTE_RENDER_TARGET_INDEX, 0,
                AS_FLOAT(GET(DXIL_IR_TYPE_U32, DXIL_IR_ATTRIBUTE_PRIMITIVE_ID, 0, 0)));
            SET(DXIL_IR_ATTRIBUTE_PARAM0, 0,
                AS_FLOAT(GET(DXIL_IR_TYPE_U32, DXIL_IR_ATTRIBUTE_INVOCATION_ID, 0, 0)));
            SET(DXIL_IR_ATTRIBUTE_PARAM0, 1,
                GET(DXIL_IR_TYPE_F32, DXIL_IR_ATTRIBUTE_PARAM0 + 2, 1, i));
            SET(DXIL_IR_ATTRIBUTE_PARAM0, 2,
                GET(DXIL_IR_TYPE_F32, DXIL_IR_ATTRIBUTE_PARAM0 + 1, 1, i));
        } else {
            SET(DXIL_IR_ATTRIBUTE_RENDER_TARGET_INDEX, 0, AS_FLOAT(U32(2)));
        }
        SET(DXIL_IR_ATTRIBUTE_POSITION0, 0, F32(HALF));
        SET(DXIL_IR_ATTRIBUTE_POSITION0, 1, F32(HALF));
        if (geometry) {
            add(DXIL_IR_OP_EmitVertex, DXIL_IR_TYPE_VOID, 0);
        }
    }
    if (geometry) {
        add(DXIL_IR_OP_EmitPrimitive, DXIL_IR_TYPE_VOID, 0);
    }
    node(DXIL_IR_NODE_BLOCK, 0, 0, 0, U1(0));
    node(DXIL_IR_NODE_RETURN, 0, 0, 0, U1(0));
}

/* What dxil_emit says of those */
static void check_extras(const dxil_emit_result_t* result, int no_stencil) {
    unsigned i;
    unsigned sets = 0;
    for (i = 0; i < result->shader.input_count; i++) {
        sets += result->inputs[i].semantic == DXIL_SEMANTIC_BARYCENTRICS;
    }
    /* The centroid's weights with perspective are those of the pull model's, at the pixel */
    check(sets == 2, "extras: a set of weights of each kind");
    check(result->shader.sample_frequency && result->shader.depth_output == !no_stencil &&
              result->shader.tested_before == no_stencil &&
              ((result->shader.features & DXIL_SHADER_FEATURE_STENCIL_REF) != 0) == !no_stencil &&
              result->shader.output_count == (no_stencil ? 2u : 4u),
          "extras: depth, the samples and the stencil's value, where the device takes that");
}

static void check_rasterizer(const dxil_emit_result_t* result, int geometry) {
    const dxil_signature_element_t* const out = result->outputs;
    const unsigned at = geometry ? 3 : 1; /* behind the position and two parameters */
    /* Clip distances 0, 3 and 7 are 0 to 2 of the first register, cull distance 1 its last and
     * cull distance 5 the next one's first */
    check(result->shader.output_count == at + 5 &&
              out[at].semantic == DXIL_SEMANTIC_CLIP_DISTANCE && out[at].columns == 3 &&
              out[at].row == 29 && out[at].first_column == 0 && out[at].used == 7 &&
              out[at + 1].semantic == DXIL_SEMANTIC_CULL_DISTANCE && out[at + 1].columns == 1 &&
              out[at + 1].row == 29 && out[at + 1].first_column == 3 && out[at + 1].index == 0 &&
              out[at + 2].semantic == DXIL_SEMANTIC_CULL_DISTANCE && out[at + 2].row == 30 &&
              out[at + 2].first_column == 0 && out[at + 2].index == 1,
          "rasterizer: the distances one after the other in two registers");
    check(out[at + 3].semantic == DXIL_SEMANTIC_RENDER_TARGET_ARRAY_INDEX &&
              out[at + 4].semantic == DXIL_SEMANTIC_VIEWPORT_ARRAY_INDEX &&
              out[at + 3].row == 31 && out[at + 4].row == 31 && out[at + 4].first_column == 1 &&
              ((result->shader.features & DXIL_SHADER_FEATURE_LAYER_FROM_VERTEX) != 0) ==
                  !geometry,
          "rasterizer: the layer and the viewport in one register");
    if (geometry) {
        check(out[2].index == 5 && out[2].used == 15, "a parameter only the pixel shader has");
        check(result->shader.input_count == 2 && result->inputs[0].index == 1 &&
                  result->inputs[1].semantic == DXIL_SEMANTIC_PRIMITIVE_ID,
              "the parameter that is not written before is not read");
    }
}

/* A hull shader the way the console's compilers write one: every run gives its point on, then the
 * first alone, after all of them, reads the points in a loop and says how much to divide.
 *
 *   0: the point's number out of the packed register; its parameters; is it the first?
 *   1: (if it is) the loop's start   2: adds a point's number up, round again below four
 *   3: the levels and a number for the domain shader   4: the end
 *
 * @every: every run does that. @worked_out: which parameter is read is worked out too, and which
 * of its numbers. */
static void build_hull(int every, int worked_out) {
    uint32_t id, value, first, sum, i, next, more, component;
    begin(DXIL_SHADER_HULL);
    program.tess_domain = DXIL_IR_TESS_DOMAIN_TRIANGLE;
    program.tess_partitioning = DXIL_IR_TESS_PARTITIONING_ODD;
    program.tess_output = DXIL_IR_TESS_OUTPUT_TRIANGLE_CCW;
    program.tess_points_in = 3;
    program.tess_points_out = 4;
    program.tess_parameters_in = 2;
    program.tess_parameters_out = 3;
    block();
    id = add(DXIL_IR_OP_GetAttributeU32, DXIL_IR_TYPE_U32, 2,
             ATTRIBUTE(DXIL_IR_ATTRIBUTE_PACKED_HULL_INVOCATION), U32(0));
    id = add(DXIL_IR_OP_BitFieldUExtract, DXIL_IR_TYPE_U32, 3, INST(id), U32(8), U32(5));
    for (component = 0; component < 4; component++) {
        value = add(DXIL_IR_OP_GetTessGenericAttribute, DXIL_IR_TYPE_F32, 3, INST(id),
                    worked_out ? INST(add(DXIL_IR_OP_BitwiseAnd32, DXIL_IR_TYPE_U32, 2, INST(id),
                                          U32(1)))
                               : U32(1),
                    worked_out ? INST(add(DXIL_IR_OP_BitwiseXor32, DXIL_IR_TYPE_U32, 2,
                                          INST(add(DXIL_IR_OP_BitwiseAnd32, DXIL_IR_TYPE_U32, 2,
                                                   INST(id), U32(3))),
                                          U32(component)))
                               : U32(component));
        add(DXIL_IR_OP_SetTcsGenericAttribute, DXIL_IR_TYPE_VOID, 3, INST(value), U32(0),
            U32(component));
    }
    add(DXIL_IR_OP_SetTcsGenericAttribute, DXIL_IR_TYPE_VOID, 3, F32(HALF),
        worked_out ? INST(add(DXIL_IR_OP_IAdd32, DXIL_IR_TYPE_U32, 2,
                              INST(add(DXIL_IR_OP_BitwiseAnd32, DXIL_IR_TYPE_U32, 2, INST(id),
                                       U32(1))),
                              U32(1)))
                   : U32(2),
        U32(1));
    first = add(DXIL_IR_OP_IEqual32, DXIL_IR_TYPE_U1, 2, INST(id), every ? INST(id) : U32(0));
    if (every) {
        first = add(DXIL_IR_OP_ULessThan32, DXIL_IR_TYPE_U1, 2, INST(id), U32(3));
    }
    add(DXIL_IR_OP_Barrier, DXIL_IR_TYPE_VOID, 0);
    block();
    block();
    sum = add(DXIL_IR_OP_Phi, DXIL_IR_TYPE_F32, 4, FROM(1), F32(0), FROM(2), F32(0));
    i = add(DXIL_IR_OP_Phi, DXIL_IR_TYPE_U32, 4, FROM(1), U32(0), FROM(2), U32(0));
    value = add(DXIL_IR_OP_ReadTcsGenericOuputAttribute, DXIL_IR_TYPE_F32, 3, INST(i), U32(0),
                U32(2));
    value = add(DXIL_IR_OP_FPAdd32, DXIL_IR_TYPE_F32, 2, INST(sum), INST(value));
    next = add(DXIL_IR_OP_IAdd32, DXIL_IR_TYPE_U32, 2, INST(i), U32(1));
    more = add(DXIL_IR_OP_ULessThan32, DXIL_IR_TYPE_U1, 2, INST(next), U32(4));
    args[insts[sum].first_arg + 3] = INST(value);
    args[insts[i].first_arg + 3] = INST(next);
    block();
    for (component = 0; component < 3; component++) {
        add(DXIL_IR_OP_SetPatch, DXIL_IR_TYPE_VOID, 2, PATCH(component), INST(value));
    }
    add(DXIL_IR_OP_SetPatch, DXIL_IR_TYPE_VOID, 2, PATCH(DXIL_IR_PATCH_LEVEL_INSIDE), F32(ONE));
    value = add(DXIL_IR_OP_GetAttributeU32, DXIL_IR_TYPE_U32, 2,
                ATTRIBUTE(DXIL_IR_ATTRIBUTE_PRIMITIVE_ID), U32(0));
    value = add(DXIL_IR_OP_ConvertF32U32, DXIL_IR_TYPE_F32, 1, INST(value));
    add(DXIL_IR_OP_SetPatch, DXIL_IR_TYPE_VOID, 2, PATCH(DXIL_IR_PATCH_COMPONENT_0 + 6),
        INST(value));
    block();
    node(DXIL_IR_NODE_BLOCK, 0, 0, 0, U1(0));
    node(DXIL_IR_NODE_IF, 1, 4, 0, INST(first));
    node(DXIL_IR_NODE_BLOCK, 1, 0, 0, U1(0));
    node(DXIL_IR_NODE_LOOP, 2, 3, 2, U1(0));
    node(DXIL_IR_NODE_BLOCK, 2, 0, 0, U1(0));
    node(DXIL_IR_NODE_REPEAT, 2, 3, 0, INST(more));
    node(DXIL_IR_NODE_BLOCK, 3, 0, 0, U1(0));
    node(DXIL_IR_NODE_END_IF, 0, 4, 0, U1(0));
    node(DXIL_IR_NODE_BLOCK, 4, 0, 0, U1(0));
    node(DXIL_IR_NODE_RETURN, 0, 0, 0, U1(0));
}

/* What of it each of Direct3D's two functions takes, and which runs write for the patch */
static void check_hull_split(int every) {
    static uint32_t working[4096];
    uint8_t for_insts[128];
    uint8_t for_nodes[16];
    uint32_t i;
    int right = 1;
    check(dxil_hull_scratch_size(&program) <= sizeof(working) &&
              dxil_hull_split(&program, for_insts, for_nodes, working),
          "hull: split in two");
    for (i = 0; i < program.inst_count; i++) {
        switch (insts[i].opcode) {
        case DXIL_IR_OP_GetTessGenericAttribute:
        case DXIL_IR_OP_SetTcsGenericAttribute:
            right &= for_insts[i] == DXIL_HULL_POINT;
            break;
        case DXIL_IR_OP_Phi:
        case DXIL_IR_OP_ReadTcsGenericOuputAttribute:
        case DXIL_IR_OP_SetPatch:
            right &= for_insts[i] == DXIL_HULL_PATCH;
            break;
        case DXIL_IR_OP_BitFieldUExtract:
            right &= for_insts[i] == (DXIL_HULL_POINT | DXIL_HULL_PATCH);
            break;
        case DXIL_IR_OP_Barrier:
            right &= for_insts[i] == 0;
            break;
        default:
            break;
        }
    }
    check(right, "hull: the points for one function, the patch for the other");
    check(for_nodes[1] == DXIL_HULL_PATCH && for_nodes[3] == DXIL_HULL_PATCH &&
              for_nodes[5] == DXIL_HULL_PATCH,
          "hull: the branch and the loop are the patch's");
    check(dxil_hull_writers(&program, for_insts, 4, working) == (every ? 7u : 1u),
          "hull: the runs that write for the patch");
}

static void check_hull(const dxil_emit_result_t* result, int worked_out) {
    const dxil_signature_element_t* const patches = result->patches;
    check(result->shader.patch_count == 3 &&
              patches[0].semantic == DXIL_SEMANTIC_TESS_FACTOR && patches[0].row == 0 &&
              patches[0].more_rows == 2 && patches[0].first_column == 3 &&
              patches[1].semantic == DXIL_SEMANTIC_INSIDE_TESS_FACTOR && patches[1].row == 3 &&
              patches[1].more_rows == 0 && patches[2].index == 1 && patches[2].row == 5,
          "hull: three edges, an inside, and the second four of numbers behind them");
    if (worked_out) {
        check(result->shader.input_count == 1 && result->inputs[0].row == 1 &&
                  result->inputs[0].more_rows == 1 && result->shader.output_count == 1 &&
                  result->outputs[0].row == 1 && result->outputs[0].more_rows == 2,
              "hull: parameters by a number that is worked out are rows of one element");
    } else {
        check(result->shader.input_count == 1 && result->inputs[0].row == 2 &&
                  result->shader.output_count == 3 && result->outputs[2].row == 3 &&
                  result->outputs[1].used == 0xf,
              "hull: every parameter of its points has a value");
    }
}

/* A domain shader: a point of a line, between two control points; levels and the patch's numbers
 * read, one four of them not there */
static void build_domain(void) {
    uint32_t u, v, a, b, id;
    begin(DXIL_SHADER_DOMAIN);
    program.tess_domain = DXIL_IR_TESS_DOMAIN_ISOLINE;
    program.tess_points_in = 2;
    program.tess_parameters_in = 1;
    program.absent_patches = 1u << 3;
    program.extra_parameters = 1u << 4;
    block();
    u = add(DXIL_IR_OP_GetAttribute, DXIL_IR_TYPE_F32, 3,
            ATTRIBUTE(DXIL_IR_ATTRIBUTE_TESS_POINT_U), U32(0), U32(0));
    v = add(DXIL_IR_OP_GetAttribute, DXIL_IR_TYPE_F32, 3,
            ATTRIBUTE(DXIL_IR_ATTRIBUTE_TESS_POINT_U + 1), U32(0), U32(0));
    a = add(DXIL_IR_OP_GetTessGenericAttribute, DXIL_IR_TYPE_F32, 3, U32(0), U32(0), U32(3));
    id = add(DXIL_IR_OP_GetAttributeU32, DXIL_IR_TYPE_U32, 2,
             ATTRIBUTE(DXIL_IR_ATTRIBUTE_PRIMITIVE_ID), U32(0));
    id = add(DXIL_IR_OP_BitwiseAnd32, DXIL_IR_TYPE_U32, 2, INST(id), U32(1));
    b = add(DXIL_IR_OP_GetTessGenericAttribute, DXIL_IR_TYPE_F32, 3, INST(id), U32(0), U32(3));
    a = add(DXIL_IR_OP_FPMul32, DXIL_IR_TYPE_F32, 2, INST(a), INST(u));
    b = add(DXIL_IR_OP_FPMul32, DXIL_IR_TYPE_F32, 2, INST(b), INST(v));
    add(DXIL_IR_OP_SetAttribute, DXIL_IR_TYPE_VOID, 3, ATTRIBUTE(DXIL_IR_ATTRIBUTE_POSITION0),
        INST(a), U32(0));
    add(DXIL_IR_OP_SetAttribute, DXIL_IR_TYPE_VOID, 3, ATTRIBUTE(DXIL_IR_ATTRIBUTE_POSITION0),
        INST(b), U32(1));
    a = add(DXIL_IR_OP_GetPatch, DXIL_IR_TYPE_F32, 1, PATCH(1));
    b = add(DXIL_IR_OP_GetPatch, DXIL_IR_TYPE_F32, 1, PATCH(DXIL_IR_PATCH_COMPONENT_0 + 13));
    a = add(DXIL_IR_OP_FPAdd32, DXIL_IR_TYPE_F32, 2, INST(a), INST(b));
    add(DXIL_IR_OP_SetAttribute, DXIL_IR_TYPE_VOID, 3, ATTRIBUTE(DXIL_IR_ATTRIBUTE_PARAM0),
        INST(a), U32(0));
    a = add(DXIL_IR_OP_GetPatch, DXIL_IR_TYPE_F32, 1, PATCH(DXIL_IR_PATCH_COMPONENT_0 + 2));
    add(DXIL_IR_OP_SetAttribute, DXIL_IR_TYPE_VOID, 3, ATTRIBUTE(DXIL_IR_ATTRIBUTE_PARAM0),
        INST(a), U32(1));
    node(DXIL_IR_NODE_BLOCK, 0, 0, 0, U1(0));
    node(DXIL_IR_NODE_RETURN, 0, 0, 0, U1(0));
}

static void check_domain(const dxil_emit_result_t* result) {
    check(result->shader.patch_count == 2 && result->patches[0].more_rows == 1 &&
              result->patches[1].index == 0 && result->patches[1].row == 2,
          "domain: a line's two levels, and the numbers that are there");
    check(result->shader.input_count == 1 && result->inputs[0].used == 8 &&
              result->shader.output_count == 3 &&
              result->outputs[0].semantic == DXIL_SEMANTIC_POSITION &&
              result->outputs[0].used == 0xf && result->outputs[2].index == 4 &&
              result->outputs[2].used == 0xf,
          "domain: a position, and a parameter only the pixel shader has");
}

/* A compute shader that reads the console's user data registers and a constant through
 * them, and changes words of a buffer and a texel of an image in single steps */
static dxil_ir_image_t counted_images[1];

static void build_atomics(void) {
    uint32_t reg, constant, was, at;
    begin(DXIL_SHADER_COMPUTE);
    program.group_size[0] = 4;
    program.group_size[1] = 1;
    program.group_size[2] = 1;
    program.user_data_buffer = 5;
    counted_images[0].kind = DXIL_RESOURCE_KIND_TEXTURE_2D;
    counted_images[0].component = DXIL_SIGNATURE_UINT32;
    counted_images[0].written = 1;
    program.images = counted_images;
    program.image_count = 1;
    block();
    reg = add(DXIL_IR_OP_GetUserData, DXIL_IR_TYPE_U32, 1,
              value_of(DXIL_IR_TYPE_SCALAR_REG, 3));
    constant = add(DXIL_IR_OP_ReadConst, DXIL_IR_TYPE_U32, 2, U32(0), U32(0));
    insts[constant].flags = 9;
    was = add(DXIL_IR_OP_BufferAtomicIAdd32, DXIL_IR_TYPE_U32, 3, U32(2), INST(reg),
              INST(constant));
    was = add(DXIL_IR_OP_BufferAtomicISub32, DXIL_IR_TYPE_U32, 3, U32(2), U32(1), INST(was));
    was = add(DXIL_IR_OP_BufferAtomicUMax32, DXIL_IR_TYPE_U32, 3, U32(2), U32(1), INST(was));
    was = add(DXIL_IR_OP_BufferAtomicCmpSwap32, DXIL_IR_TYPE_U32, 4, U32(2), U32(3), INST(was),
              U32(7));
    add(DXIL_IR_OP_BufferAtomicInc32, DXIL_IR_TYPE_U32, 2, U32(2), INST(was));
    at = add(DXIL_IR_OP_CompositeConstructU32x2, DXIL_IR_TYPE_U32X2, 2, U32(1), U32(2));
    was = add(DXIL_IR_OP_ImageAtomicOr32, DXIL_IR_TYPE_U32, 3, U32(0), INST(at), INST(was));
    add(DXIL_IR_OP_ImageAtomicExchange32, DXIL_IR_TYPE_U32, 3, U32(0), INST(at), INST(was));
    node(DXIL_IR_NODE_BLOCK, 0, 0, 0, U1(0));
    node(DXIL_IR_NODE_RETURN, 0, 0, 0, U1(0));
}

/* The program as a file and back: the same program, so the same shader; and bytes that are
 * not a program are not taken for one */
static void round_trip(const char* dir, const char* file, dxil_module_t* module, void* scratch,
                       size_t scratch_size, const unsigned char* shader, size_t shader_size) {
    static uint64_t words[4096];
    static uint64_t damaged[4096];
    static unsigned char again[8192];
    static dxil_emit_result_t result;
    dxil_ir_program_t read;
    char name[64];
    const size_t size = dxil_ir_file_size(&program);
    size_t written;
    check(size != 0 && size <= sizeof(words) && (size & 7u) == 0, "a file's size");
    check(dxil_ir_file_write(&program, words, size - 1) == 0, "too little room is refused");
    memset(words, 0xee, sizeof(words));
    written = dxil_ir_file_write(&program, words, sizeof(words));
    check(written == size && ((const unsigned char*)words)[size] == 0xee,
          "the file is written, and no further");
    check(dxil_ir_file_read(words, size, &read) && read.stage == program.stage &&
              read.node_count == program.node_count &&
              read.block_count == program.block_count &&
              read.inst_count == program.inst_count && read.arg_count == program.arg_count &&
              read.image_count == program.image_count &&
              memcmp(read.insts, program.insts, read.inst_count * sizeof(*read.insts)) == 0 &&
              memcmp(read.args, program.args, read.arg_count * sizeof(*read.args)) == 0 &&
              (const void*)read.nodes == (const void*)((const unsigned char*)words + 120),
          "the file read back is the program, its arrays the file's own bytes");
    dxil_module_reset(module);
    if (!dxil_emit(&read, module, scratch, scratch_size, &result)) {
        check(0, "the program read back translates");
    } else {
        const size_t again_size = dxil_shader_write(again, sizeof(again), &result.shader, module);
        check(again_size == shader_size && memcmp(again, shader, shader_size) == 0,
              "the program read back makes the same shader, byte for byte");
    }
    if (strlen(file) + 12 < sizeof(name)) {
        sprintf(name, "%s", file);
        sprintf(name + strlen(name) - 5, ".irflat.bin");
        check(save(dir, name, (const unsigned char*)words, size), "the program is written out");
    }

    check(!dxil_ir_file_read(words, size - 8, &read), "a file cut short is refused");
    check(!dxil_ir_file_read((const unsigned char*)words + 4, size - 4, &read),
          "bytes not at a multiple of 8 are refused");
    memcpy(damaged, words, size);
    ((unsigned char*)damaged)[0] ^= 1;
    check(!dxil_ir_file_read(damaged, size, &read), "another file's first bytes are refused");
    memcpy(damaged, words, size);
    {
        /* The count of operands is the header's eighth word */
        uint32_t count;
        memcpy(&count, (unsigned char*)damaged + 28, sizeof(count));
        count += 0x10000000u;
        memcpy((unsigned char*)damaged + 28, &count, sizeof(count));
    }
    check(!dxil_ir_file_read(damaged, size, &read), "more operands than the file has room for");
    memcpy(damaged, words, size);
    {
        /* The first operand that is an instruction's result made to name one past the end */
        dxil_ir_value_t* const values =
            (dxil_ir_value_t*)(void*)((unsigned char*)damaged +
                                      ((const unsigned char*)read.args -
                                       (const unsigned char*)words));
        uint32_t i;
        for (i = 0; i < program.arg_count; i++) {
            if (values[i].type == DXIL_IR_TYPE_OPAQUE) {
                values[i].payload = program.inst_count;
                break;
            }
        }
        check(i < program.arg_count && !dxil_ir_file_read(damaged, size, &read),
              "an operand naming an instruction the program has not is refused");
    }
    memcpy(damaged, words, size);
    {
        dxil_ir_block_t* const file_blocks =
            (dxil_ir_block_t*)(void*)((unsigned char*)damaged + 120 +
                                      program.node_count * sizeof(dxil_ir_node_t));
        file_blocks[0].inst_count = program.inst_count + 1;
        check(!dxil_ir_file_read(damaged, size, &read),
              "a block with more instructions than the program is refused");
    }
}

static const dxil_limits_t limits = {48, 128, 32, 192, 256, 512, 8, 256, 1024, 16, 2048};

static void translate(const char* dir, const char* file, int pixel, int which) {
    const int buffers = which == 1;
    const int weights = which == 2;
    const int samples = which == 3;
    const int reads = which == 4;
    const int lowered = which == 5;
    const int asked = which == 6;
    const int written = which == 7;
    const int widths = which == 8;
    const int lanes = which == 9;
    const int stores = which == 10;
    const int compute = which == 11 || which == 13;
    const int extras = which == 14 || which == 15;
    const int rasterizer = which == 16;
    const int geometry = which == 12 || (rasterizer && program.stage == DXIL_SHADER_GEOMETRY);
    const int atomics = which == 13;
    const int hull = which == 17 || which == 18;
    const int domain = which == 19;
    static unsigned char out[8192];
    static dxil_emit_result_t result;
    const size_t storage_size = dxil_module_storage(&limits);
    void* const storage = malloc(storage_size);
    const size_t scratch_size = dxil_emit_scratch_size(&program);
    void* const scratch = malloc(scratch_size ? scratch_size : 1);
    dxil_module_t* module;
    size_t size;
    if (!storage || !scratch) {
        printf("dxil_emit_test: no memory\n");
        exit(1);
    }
    module = dxil_module_init(storage, storage_size, &limits);
    check(module != NULL, "a module");
    check(dxil_emit(&program, module, scratch, scratch_size - 1, &result) == 0,
          "too little working memory is refused");
    dxil_module_reset(module);
    if (!dxil_emit(&program, module, scratch, scratch_size, &result)) {
        printf("dxil_emit_test: %s refused at instruction %u, opcode %u\n", file,
               (unsigned)result.refused_inst, (unsigned)result.refused_opcode);
        failures++;
    } else {
        memset(out, 0xee, sizeof(out));
        size = dxil_shader_write(out, sizeof(out) - 1, &result.shader, module);
        check(size != 0 && dxil_container_valid(out, size) && out[size] == 0xee,
              "the translated shader makes a container that holds together");
        check(result.shader.kind ==
                  (compute    ? DXIL_SHADER_COMPUTE
                   : hull     ? DXIL_SHADER_HULL
                   : domain   ? DXIL_SHADER_DOMAIN
                   : geometry ? DXIL_SHADER_GEOMETRY
                   : pixel    ? DXIL_SHADER_PIXEL
                              : DXIL_SHADER_VERTEX),
              "the stage");
        if (extras) {
            check_extras(&result, which == 15);
        } else if (rasterizer) {
            check_rasterizer(&result, geometry);
        } else if (hull) {
            check_hull(&result, which == 18);
        } else if (domain) {
            check_domain(&result);
        } else if (geometry) {
            /* Read: the position and parameters 0 and 1. Written: the position (all four,
             * two of them filled in), parameter 4, and the layer in the last register. */
            check(result.shader.input_count == 3 && result.inputs[0].row == 0 &&
                      result.inputs[0].semantic == DXIL_SEMANTIC_POSITION &&
                      result.inputs[1].row == 1 && result.inputs[2].row == 2 &&
                      result.shader.output_count == 3 &&
                      result.outputs[0].semantic == DXIL_SEMANTIC_POSITION &&
                      result.outputs[0].used == 0xf && result.outputs[1].row == 5 &&
                      result.outputs[2].semantic == DXIL_SEMANTIC_RENDER_TARGET_ARRAY_INDEX &&
                      result.outputs[2].row == 31 && result.shader.geometry_max_vertices == 3 &&
                      result.shader.geometry_instances == 2,
                  "geometry: what a triangle's vertices are read as and given back as");
        } else if (atomics) {
            /* The buffer changed is written; the user data's is read; the image is written */
            check(result.shader.resource_count == 3 &&
                      result.resources[0].type == DXIL_RESOURCE_UAV_RAW &&
                      result.resources[0].lower == 2 &&
                      result.resources[1].type == DXIL_RESOURCE_SRV_RAW &&
                      result.resources[1].lower == 5 &&
                      result.resources[2].type == DXIL_RESOURCE_UAV_TYPED,
                  "atomics: the buffer changed, the user data's buffer, the image");
        } else if (compute) {
            check(result.shader.input_count == 0 && result.shader.output_count == 0 &&
                      result.shader.resource_count == 2 && result.shader.group_size[0] == 8 &&
                      result.shader.group_size[1] == 4 && result.shader.group_size[2] == 1 &&
                      result.resources[0].type == DXIL_RESOURCE_UAV_RAW &&
                      result.resources[1].type == DXIL_RESOURCE_UAV_TYPED,
                  "compute: no signatures, the group's size, a buffer and a texture written");
        } else if (stores) {
            check(result.shader.resource_count == 2 &&
                      result.resources[0].type == DXIL_RESOURCE_UAV_RAW &&
                      result.resources[0].lower == 1 &&
                      result.resources[1].type == DXIL_RESOURCE_SRV_RAW &&
                      result.resources[1].lower == 3,
                  "stores: the buffer written among what is written, the other read");
        } else if (lanes) {
            /* Parameter 0 in register 1, the layer in the register every stage has it in */
            check(result.shader.input_count == 2 && result.inputs[0].row == 1 &&
                      result.inputs[1].semantic == DXIL_SEMANTIC_RENDER_TARGET_ARRAY_INDEX &&
                      result.inputs[1].row == 31 &&
                      result.shader.features == DXIL_SHADER_FEATURE_WAVE_OPS,
                  "lanes: the layer in the last register, and the lanes said to be used");
        } else if (widths) {
            check(result.shader.resource_count == 1 &&
                      result.resources[0].type == DXIL_RESOURCE_SRV_RAW &&
                      result.resources[0].lower == 2,
                  "widths: every width read from the one raw buffer");
        } else if (written) {
            /* Both in what is written; reading one of four values a texel is a feature */
            check(result.shader.resource_count == 2 &&
                      result.resources[0].type == DXIL_RESOURCE_UAV_TYPED &&
                      result.resources[0].space == 1 && result.resources[0].lower == 0 &&
                      result.resources[1].type == DXIL_RESOURCE_UAV_TYPED &&
                      result.resources[1].lower == 1 &&
                      result.shader.features ==
                          (pixel ? (uint32_t)DXIL_SHADER_FEATURE_TYPED_UAV_LOAD : 0u),
                  "written: two textures in the registers of what is written");
        } else if (asked) {
            /* Three textures; samplers 0 and 1 that filter; sampler 1 again, comparing, in
             * the space of those */
            check(result.shader.resource_count == 6 &&
                      result.resources[3].type == DXIL_RESOURCE_SAMPLER &&
                      result.resources[3].space == 0 && result.resources[3].component == 0 &&
                      result.resources[4].lower == 1 && result.resources[4].space == 0 &&
                      result.resources[5].type == DXIL_RESOURCE_SAMPLER &&
                      result.resources[5].space == 1 && result.resources[5].lower == 1 &&
                      result.resources[5].component == 1,
                  "asked: a sampler used both ways is two, one of them comparing");
        } else if (lowered) {
            check(result.shader.resource_count == 5 &&
                      result.resources[0].kind == DXIL_RESOURCE_KIND_TEXTURE_2D &&
                      result.resources[2].kind == DXIL_RESOURCE_KIND_TEXTURE_2D_ARRAY &&
                      result.resources[3].component == DXIL_SIGNATURE_UINT32 &&
                      result.resources[4].type == DXIL_RESOURCE_SAMPLER,
                  "lowered: four textures of the kinds bound, and a sampler");
        } else if (reads) {
            /* Parameter 3 in register 4, and the front face in the one after it */
            check(result.shader.resource_count == 3 && result.shader.input_count == 2 &&
                      result.inputs[0].row == 4 &&
                      result.inputs[1].semantic == DXIL_SEMANTIC_IS_FRONT_FACE &&
                      result.inputs[1].row == 5 && result.inputs[1].columns == 1 &&
                      result.resources[1].component == DXIL_SIGNATURE_UINT32 &&
                      result.resources[2].kind == DXIL_RESOURCE_KIND_TEXTURE_2D_MS,
                  "reads: three textures, and the front face after the parameter");
        } else if (samples) {
            /* The three textures in the images' space, then the two samplers */
            check(result.shader.resource_count == 5 &&
                      result.resources[0].type == DXIL_RESOURCE_SRV_TYPED &&
                      result.resources[0].space == 1 &&
                      result.resources[1].kind == DXIL_RESOURCE_KIND_TEXTURE_2D_ARRAY &&
                      result.resources[1].lower == 1 &&
                      result.resources[2].kind == DXIL_RESOURCE_KIND_TEXTURE_CUBE &&
                      result.resources[3].type == DXIL_RESOURCE_SAMPLER &&
                      result.resources[3].space == 0 && result.resources[4].lower == 1,
                  "samples: three textures and two samplers");
        } else if (weights) {
            /* The parameter in its register, not interpolated; the weights in none, numbered
             * in the order of their attributes, the second and third of each used */
            check(result.shader.input_count == 3 && result.inputs[0].row == 2 &&
                      result.inputs[0].interpolation == DXIL_INTERPOLATION_CONSTANT &&
                      result.inputs[0].used == 4 && result.inputs[1].no_register &&
                      result.inputs[1].semantic == DXIL_SEMANTIC_BARYCENTRICS &&
                      result.inputs[1].index == 0 && result.inputs[1].used == 4 &&
                      result.inputs[1].interpolation ==
                          DXIL_INTERPOLATION_LINEAR_NOPERSPECTIVE &&
                      result.inputs[2].index == 1 && result.inputs[2].used == 6 &&
                      result.inputs[2].interpolation == DXIL_INTERPOLATION_LINEAR &&
                      result.shader.features == DXIL_SHADER_FEATURE_BARYCENTRICS,
                  "weights: a parameter read at the vertices, and both sets of weights");
        } else if (which == 20) {
            check(result.inputs[0].index == 3 && result.inputs[0].row == 4 &&
                      result.inputs[1].index == 7 && result.inputs[1].row == 8 &&
                      result.inputs[1].used == (2u | 8u) && result.inputs[2].index == 0 &&
                      result.inputs[2].row == 1 && result.inputs[3].index == 9 &&
                      result.inputs[4].index == 1 && result.inputs[4].row == 2,
                  "ways: each parameter is the one of the stage before that the game says");
            check(result.shader.input_count == 6 &&
                      result.inputs[0].interpolation == DXIL_INTERPOLATION_LINEAR &&
                      result.inputs[1].interpolation ==
                          DXIL_INTERPOLATION_LINEAR_NOPERSPECTIVE_CENTROID &&
                      result.inputs[2].interpolation == DXIL_INTERPOLATION_CONSTANT &&
                      result.inputs[3].interpolation == DXIL_INTERPOLATION_LINEAR_NOPERSPECTIVE &&
                      result.inputs[4].interpolation == DXIL_INTERPOLATION_CONSTANT &&
                      result.shader.features == DXIL_SHADER_FEATURE_BARYCENTRICS,
                  "ways: each parameter as it is said to come");
        } else if (buffers) {
            check(result.shader.resource_count == 2 &&
                      result.resources[0].type == DXIL_RESOURCE_SRV_RAW &&
                      result.resources[0].lower == 1 && result.resources[0].upper == 1 &&
                      result.resources[1].lower == 4 && result.shader.input_count == 0 &&
                      result.shader.output_count == 1 && result.outputs[0].row == 1,
                  "buffers: the two it reads, each in the register of its number");
        } else if (pixel) {
            check(result.shader.input_count == 1 && result.inputs[0].row == 3 &&
                      result.inputs[0].index == 2 && result.inputs[0].used == 3 &&
                      result.shader.output_count == 1 && result.outputs[0].used == 0xf,
                  "pixel: parameter 2 in register 3 with two columns read, one target");
        } else {
            check(result.shader.input_count == 3 && result.inputs[0].row == 0 &&
                      result.inputs[0].index == 5 && result.inputs[1].row == 1 &&
                      result.inputs[1].semantic == DXIL_SEMANTIC_VERTEX_ID &&
                      result.inputs[2].row == 2 &&
                      result.inputs[2].semantic == DXIL_SEMANTIC_INSTANCE_ID &&
                      result.shader.output_count == 2 &&
                      result.outputs[0].semantic == DXIL_SEMANTIC_POSITION &&
                      result.outputs[1].row == 3 && result.outputs[1].used == 3,
                  "vertex: three inputs a register each, the position and parameter 2 out");
        }
        check(save(dir, file, out, size), "the container is written out");
        round_trip(dir, file, module, scratch, scratch_size, out, size);
    }
    free(scratch);
    free(storage);
}

/* What is not translated is refused, and says where */
static void refusals(void) {
    static dxil_emit_result_t result;
    const size_t storage_size = dxil_module_storage(&limits);
    void* const storage = malloc(storage_size);
    void* scratch;
    dxil_module_t* module;
    uint32_t at;
    if (!storage) {
        exit(1);
    }
    module = dxil_module_init(storage, storage_size, &limits);
    begin(DXIL_SHADER_PIXEL);
    block();
    add(DXIL_IR_OP_SetAttribute, DXIL_IR_TYPE_VOID, 3,
        ATTRIBUTE(DXIL_IR_ATTRIBUTE_RENDER_TARGET0), F32(ONE), U32(0));
    at = add(DXIL_IR_OP_ImageSampleImplicitLod, DXIL_IR_TYPE_F32X4, 1, U32(0));
    node(DXIL_IR_NODE_BLOCK, 0, 0, 0, U1(0));
    node(DXIL_IR_NODE_RETURN, 0, 0, 0, U1(0));
    scratch = malloc(dxil_emit_scratch_size(&program));
    check(dxil_emit(&program, module, scratch, dxil_emit_scratch_size(&program), &result) == 0 &&
              result.refused_inst == at &&
              result.refused_opcode == DXIL_IR_OP_ImageSampleImplicitLod,
          "an instruction not translated yet is refused and named");
    free(scratch);

    /* An output the stage does not have */
    dxil_module_reset(module);
    begin(DXIL_SHADER_VERTEX);
    block();
    add(DXIL_IR_OP_SetAttribute, DXIL_IR_TYPE_VOID, 3,
        ATTRIBUTE(DXIL_IR_ATTRIBUTE_RENDER_TARGET0), F32(ONE), U32(0));
    node(DXIL_IR_NODE_BLOCK, 0, 0, 0, U1(0));
    node(DXIL_IR_NODE_RETURN, 0, 0, 0, U1(0));
    scratch = malloc(dxil_emit_scratch_size(&program));
    check(dxil_emit(&program, module, scratch, dxil_emit_scratch_size(&program), &result) == 0 &&
              result.refused_opcode == DXIL_IR_OP_COUNT &&
              result.refused_attribute == DXIL_IR_ATTRIBUTE_RENDER_TARGET0 &&
              result.refused_attribute_output == 1,
          "a vertex shader writing a render target is refused, and the attribute named");
    free(scratch);

    /* A block left without an ending */
    dxil_module_reset(module);
    begin(DXIL_SHADER_PIXEL);
    block();
    add(DXIL_IR_OP_SetAttribute, DXIL_IR_TYPE_VOID, 3,
        ATTRIBUTE(DXIL_IR_ATTRIBUTE_RENDER_TARGET0), F32(ONE), U32(0));
    node(DXIL_IR_NODE_BLOCK, 0, 0, 0, U1(0));
    scratch = malloc(dxil_emit_scratch_size(&program));
    check(dxil_emit(&program, module, scratch, dxil_emit_scratch_size(&program), &result) == 0,
          "a program that does not end is refused");
    free(scratch);
    free(storage);
}

int main(int argc, char** argv) {
    const char* const dir = argc > 1 ? argv[1] : NULL;
    (void)for_llvm; /* the shared reader's, for the tests that give llvm-dis a module */
    build_pixel();
    translate(dir, "branch_ps.dxil", 1, 0);
    build_vertex();
    translate(dir, "loop_vs.dxil", 0, 0);
    build_buffers();
    translate(dir, "buffers_ps.dxil", 1, 1);
    build_weights();
    translate(dir, "weights_ps.dxil", 1, 2);
    build_ways();
    translate(dir, "ways_ps.dxil", 1, 20);
    build_samples();
    translate(dir, "samples_ps.dxil", 1, 3);
    build_reads();
    translate(dir, "reads_ps.dxil", 1, 4);
    build_lowered();
    translate(dir, "lowered_ps.dxil", 1, 5);
    build_asked();
    translate(dir, "asked_ps.dxil", 1, 6);
    build_written(1);
    translate(dir, "written_ps.dxil", 1, 7);
    build_written(0);
    translate(dir, "written_vs.dxil", 0, 7);
    build_widths();
    translate(dir, "widths_ps.dxil", 1, 8);
    build_lanes();
    translate(dir, "lanes_ps.dxil", 1, 9);
    build_stores();
    translate(dir, "stores_ps.dxil", 1, 10);
    build_geometry();
    translate(dir, "strip_gs.dxil", 0, 12);
    build_extras(0);
    translate(dir, "extras_ps.dxil", 1, 14);
    build_extras(1);
    translate(dir, "extras_no_stencil_ps.dxil", 1, 15);
    build_rasterizer(0);
    translate(dir, "rasterizer_vs.dxil", 0, 16);
    build_rasterizer(1);
    translate(dir, "rasterizer_gs.dxil", 0, 16);
    /* The position changed every way, and stored for the motion vectors */
    build_rasterizer(0);
    program.position_changes = DXIL_IR_POSITION_DEPTH_FROM_MINUS_W | DXIL_IR_POSITION_WINDOW |
                               DXIL_IR_POSITION_TURN_Y | DXIL_IR_POSITION_STORED;
    program.position_buffer = 3;
    program.position_run = 5;
    translate(dir, "stored_vs.dxil", 0, 16);
    build_hull(0, 0);
    check_hull_split(0);
    translate(dir, "first_hs.dxil", 0, 17);
    build_hull(1, 0);
    check_hull_split(1);
    translate(dir, "every_hs.dxil", 0, 17);
    build_hull(1, 1);
    translate(dir, "worked_out_hs.dxil", 0, 18);
    build_domain();
    translate(dir, "line_ds.dxil", 0, 19);
    build_atomics();
    translate(dir, "atomics_cs.dxil", 0, 13);
    build_compute();
    translate(dir, "threads_cs.dxil", 0, 11);
    /* A group Direct3D does not run is refused whole */
    program.group_size[2] = 0;
    {
        static dxil_emit_result_t refused;
        dxil_limits_t sized;
        dxil_module_t* module;
        void* room;
        void* working = malloc(dxil_emit_scratch_size(&program));
        dxil_emit_limits(&program, &sized);
        room = malloc(dxil_module_storage(&sized));
        module = room ? dxil_module_init(room, dxil_module_storage(&sized), &sized) : NULL;
        check(module != NULL && working != NULL, "room by the translator's own sizing");
        check(module != NULL && working != NULL &&
                  !dxil_emit(&program, module, working, dxil_emit_scratch_size(&program),
                             &refused),
              "a compute shader with no group size is refused");
        program.group_size[2] = 1;
        if (module) {
            dxil_module_reset(module);
        }
        check(module != NULL && working != NULL &&
                  dxil_emit(&program, module, working, dxil_emit_scratch_size(&program),
                            &refused),
              "and with one it is translated, in a module of that size");
        free(working);
        free(room);
    }
    refusals();
    if (failures) {
        return 1;
    }
    printf("dxil_emit_test: ok\n");
    return 0;
}
