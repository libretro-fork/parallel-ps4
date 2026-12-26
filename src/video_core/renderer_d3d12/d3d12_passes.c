/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "video_core/renderer_d3d12/d3d12_passes.h"

#include <stdlib.h>
#include <string.h>

#include "shader_recompiler/backend/dxil/dxil_ir.h"
#include "shader_recompiler/backend/dxil/dxil_shader.h"

#define D3D12_PASSES_INSTS 64u
#define D3D12_PASSES_ARGS 160u
#define D3D12_PASSES_CONTAINER 16384u

/* A program of one block being written */
typedef struct d3d12_passes_program {
    dxil_ir_program_t program;
    dxil_ir_node_t nodes[2];
    dxil_ir_block_t block;
    dxil_ir_image_t image;
    dxil_ir_inst_t insts[D3D12_PASSES_INSTS];
    dxil_ir_value_t args[D3D12_PASSES_ARGS];
    uint32_t inst_count;
    uint32_t arg_count;
} d3d12_passes_program_t;

/* An instruction; its operands are added after it. What it gives is known by the number
 * returned. */
static uint32_t d3d12_passes_inst(d3d12_passes_program_t* p, unsigned opcode, uint32_t type) {
    dxil_ir_inst_t* const inst = &p->insts[p->inst_count];
    inst->opcode = (uint16_t)opcode;
    inst->type = type;
    inst->first_arg = p->arg_count;
    return p->inst_count++;
}

static void d3d12_passes_arg(d3d12_passes_program_t* p, uint32_t type, uint32_t bits) {
    dxil_ir_value_t* const value = &p->args[p->arg_count++];
    value->type = type;
    value->payload = bits;
    p->insts[p->inst_count - 1u].arg_count++;
}

/* An operand another instruction gives */
static void d3d12_passes_use(d3d12_passes_program_t* p, uint32_t inst) {
    d3d12_passes_arg(p, DXIL_IR_TYPE_OPAQUE, inst);
}

static uint32_t d3d12_passes_get(d3d12_passes_program_t* p, unsigned attribute,
                                 uint32_t component) {
    const uint32_t inst = d3d12_passes_inst(p, DXIL_IR_OP_GetAttribute, DXIL_IR_TYPE_F32);
    d3d12_passes_arg(p, DXIL_IR_TYPE_ATTRIBUTE, attribute);
    d3d12_passes_arg(p, DXIL_IR_TYPE_U32, component);
    d3d12_passes_arg(p, DXIL_IR_TYPE_U32, 0);
    return inst;
}

/* @type DXIL_IR_TYPE_OPAQUE: @value is an instruction's number; otherwise a value's bits */
static void d3d12_passes_set(d3d12_passes_program_t* p, unsigned attribute, uint32_t component,
                             uint32_t type, uint32_t value) {
    d3d12_passes_inst(p, DXIL_IR_OP_SetAttribute, DXIL_IR_TYPE_VOID);
    d3d12_passes_arg(p, DXIL_IR_TYPE_ATTRIBUTE, attribute);
    d3d12_passes_arg(p, type, value);
    d3d12_passes_arg(p, DXIL_IR_TYPE_U32, component);
}

/* The instruction of one operand and, with @type not void, a second */
static uint32_t d3d12_passes_op(d3d12_passes_program_t* p, unsigned opcode, uint32_t gives,
                                uint32_t first, uint32_t type, uint32_t second) {
    const uint32_t inst = d3d12_passes_inst(p, opcode, gives);
    d3d12_passes_use(p, first);
    if (type != DXIL_IR_TYPE_VOID) {
        d3d12_passes_arg(p, type, second);
    }
    return inst;
}

/* The corners at (-1,-1), (3,-1) and (-1,3) */
static void d3d12_passes_vertex(d3d12_passes_program_t* p) {
    const uint32_t number = d3d12_passes_inst(p, DXIL_IR_OP_GetAttributeU32, DXIL_IR_TYPE_U32);
    uint32_t i;
    d3d12_passes_arg(p, DXIL_IR_TYPE_ATTRIBUTE, DXIL_IR_ATTRIBUTE_VERTEX_ID);
    d3d12_passes_arg(p, DXIL_IR_TYPE_U32, 0);
    p->program.stage = DXIL_SHADER_VERTEX;
    for (i = 0; i < 2; i++) {
        uint32_t place =
            d3d12_passes_op(p, i ? DXIL_IR_OP_ShiftRightLogical32 : DXIL_IR_OP_BitwiseAnd32,
                            DXIL_IR_TYPE_U32, number, DXIL_IR_TYPE_U32, 1);
        place = d3d12_passes_op(p, DXIL_IR_OP_ConvertF32U32, DXIL_IR_TYPE_F32, place,
                                DXIL_IR_TYPE_VOID, 0);
        place = d3d12_passes_op(p, DXIL_IR_OP_FPMul32, DXIL_IR_TYPE_F32, place, DXIL_IR_TYPE_F32,
                                0x40800000u); /* 4 */
        place = d3d12_passes_op(p, DXIL_IR_OP_FPAdd32, DXIL_IR_TYPE_F32, place, DXIL_IR_TYPE_F32,
                                0xbf800000u); /* -1 */
        d3d12_passes_set(p, DXIL_IR_ATTRIBUTE_POSITION0, i, DXIL_IR_TYPE_OPAQUE, place);
    }
    d3d12_passes_set(p, DXIL_IR_ATTRIBUTE_POSITION0, 2, DXIL_IR_TYPE_F32, 0);
    d3d12_passes_set(p, DXIL_IR_ATTRIBUTE_POSITION0, 3, DXIL_IR_TYPE_F32, 0x3f800000u);
}

static void d3d12_passes_image(d3d12_passes_program_t* p, unsigned kind, unsigned component) {
    p->image.kind = (uint8_t)kind;
    p->image.component = (uint8_t)component;
    p->program.images = &p->image;
    p->program.image_count = 1;
    p->program.stage = DXIL_SHADER_PIXEL;
}

static void d3d12_passes_show(d3d12_passes_program_t* p) {
    const uint32_t x = d3d12_passes_get(p, DXIL_IR_ATTRIBUTE_PARAM0, 0);
    const uint32_t y = d3d12_passes_get(p, DXIL_IR_ATTRIBUTE_PARAM0, 1);
    const uint32_t place = d3d12_passes_op(p, DXIL_IR_OP_CompositeConstructF32x2,
                                           DXIL_IR_TYPE_F32X2, x, DXIL_IR_TYPE_OPAQUE, y);
    const uint32_t texel =
        d3d12_passes_inst(p, DXIL_IR_OP_ImageSampleImplicitLod, DXIL_IR_TYPE_F32X4);
    uint32_t i;
    d3d12_passes_arg(p, DXIL_IR_TYPE_U32, 0);
    d3d12_passes_use(p, place);
    d3d12_passes_arg(p, DXIL_IR_TYPE_VOID, 0);
    d3d12_passes_arg(p, DXIL_IR_TYPE_VOID, 0);
    d3d12_passes_image(p, DXIL_RESOURCE_KIND_TEXTURE_2D, DXIL_SIGNATURE_FLOAT32);
    for (i = 0; i < 3; i++) {
        const uint32_t part = d3d12_passes_op(p, DXIL_IR_OP_CompositeExtractF32x4, DXIL_IR_TYPE_F32,
                                              texel, DXIL_IR_TYPE_U32, i);
        d3d12_passes_set(p, DXIL_IR_ATTRIBUTE_RENDER_TARGET0, i, DXIL_IR_TYPE_OPAQUE, part);
    }
    /* The picture is not seen through */
    d3d12_passes_set(p, DXIL_IR_ATTRIBUTE_RENDER_TARGET0, 3, DXIL_IR_TYPE_F32, 0x3f800000u);
}

/* One sample of an image of @from, written to a target of @to: every component, or
 * with @is_plane the first in all */
static void d3d12_passes_sample(d3d12_passes_program_t* p, unsigned from, unsigned to,
                                int is_plane) {
    uint32_t place[2];
    uint32_t sample;
    uint32_t texel;
    uint32_t part = 0;
    uint32_t i;
    for (i = 0; i < 2; i++) {
        place[i] = d3d12_passes_get(p, DXIL_IR_ATTRIBUTE_FRAG_COORD, i);
        place[i] = d3d12_passes_op(p, DXIL_IR_OP_ConvertU32F32, DXIL_IR_TYPE_U32, place[i],
                                   DXIL_IR_TYPE_VOID, 0);
    }
    place[0] = d3d12_passes_op(p, DXIL_IR_OP_CompositeConstructU32x2, DXIL_IR_TYPE_U32X2, place[0],
                               DXIL_IR_TYPE_OPAQUE, place[1]);
    sample = d3d12_passes_inst(p, DXIL_IR_OP_ReadConstBuffer, DXIL_IR_TYPE_U32);
    d3d12_passes_arg(p, DXIL_IR_TYPE_U32, 0);
    d3d12_passes_arg(p, DXIL_IR_TYPE_U32, 0);
    texel = d3d12_passes_inst(p, DXIL_IR_OP_ImageRead, DXIL_IR_TYPE_F32X4);
    d3d12_passes_arg(p, DXIL_IR_TYPE_U32, 0);
    d3d12_passes_use(p, place[0]);
    d3d12_passes_arg(p, DXIL_IR_TYPE_VOID, 0);
    d3d12_passes_use(p, sample);
    d3d12_passes_image(p, DXIL_RESOURCE_KIND_TEXTURE_2D_MS, from);
    p->program.target_types = to == DXIL_SIGNATURE_FLOAT32 ? 0u : to;
    for (i = 0; i < 4; i++) {
        if (i == 0 || !is_plane) {
            /* As floats, whole numbers too: their bits */
            part = d3d12_passes_op(p, DXIL_IR_OP_CompositeExtractF32x4, DXIL_IR_TYPE_F32, texel,
                                   DXIL_IR_TYPE_U32, i);
        }
        if (i == 0 && from != DXIL_SIGNATURE_FLOAT32 && to == DXIL_SIGNATURE_FLOAT32) {
            part = d3d12_passes_op(p, DXIL_IR_OP_BitCastU32F32, DXIL_IR_TYPE_U32, part,
                                   DXIL_IR_TYPE_VOID, 0);
            part = d3d12_passes_op(p, DXIL_IR_OP_ConvertF32U32, DXIL_IR_TYPE_F32, part,
                                   DXIL_IR_TYPE_VOID, 0);
            part = d3d12_passes_op(p, DXIL_IR_OP_FPMul32, DXIL_IR_TYPE_F32, part, DXIL_IR_TYPE_F32,
                                   0x3b808081u); /* 1 / 255 */
        }
        d3d12_passes_set(p, DXIL_IR_ATTRIBUTE_RENDER_TARGET0, i, DXIL_IR_TYPE_OPAQUE, part);
    }
}

/* An instruction of three operands, the first a condition */
static uint32_t d3d12_passes_select(d3d12_passes_program_t* p, unsigned opcode, uint32_t type,
                                    uint32_t condition, uint32_t value, uint32_t otherwise) {
    const uint32_t inst = d3d12_passes_inst(p, opcode, type);
    d3d12_passes_use(p, condition);
    d3d12_passes_use(p, value);
    d3d12_passes_arg(p, type, otherwise);
    return inst;
}

/* A word of buffer 0, as a float or a whole number (@type) */
static uint32_t d3d12_passes_word(d3d12_passes_program_t* p, uint32_t type, uint32_t number) {
    const uint32_t inst = d3d12_passes_inst(
        p, type == DXIL_IR_TYPE_F32 ? DXIL_IR_OP_LoadBufferF32 : DXIL_IR_OP_LoadBufferU32, type);
    d3d12_passes_arg(p, DXIL_IR_TYPE_U32, 0);
    d3d12_passes_arg(p, DXIL_IR_TYPE_U32, number);
    return inst;
}

/* The vertex from where the game's own shader stored it (dxil_ir_program_t's position_run), to
 * the bit. Buffer 0: the lowest vertex number, how many from it on, and half the viewport, its
 * height negative as y runs up. One past the count was not stored: it goes far beyond the far
 * plane, where nothing is drawn. */
static void d3d12_passes_motion_vertex(d3d12_passes_program_t* p) {
    const uint32_t lowest = d3d12_passes_word(p, DXIL_IR_TYPE_U32, 0);
    const uint32_t count = d3d12_passes_word(p, DXIL_IR_TYPE_U32, 1);
    uint32_t numbers[2];
    uint32_t runs[2];
    uint32_t is_inside;
    uint32_t place;
    uint32_t i;
    uint32_t n;
    p->program.stage = DXIL_SHADER_VERTEX;
    for (i = 0; i < 2; i++) {
        numbers[i] = d3d12_passes_inst(p, DXIL_IR_OP_GetAttributeU32, DXIL_IR_TYPE_U32);
        d3d12_passes_arg(p, DXIL_IR_TYPE_ATTRIBUTE,
                         i ? DXIL_IR_ATTRIBUTE_INSTANCE_ID : DXIL_IR_ATTRIBUTE_VERTEX_ID);
        d3d12_passes_arg(p, DXIL_IR_TYPE_U32, 0);
    }
    numbers[0] = d3d12_passes_op(p, DXIL_IR_OP_ISub32, DXIL_IR_TYPE_U32, numbers[0],
                                 DXIL_IR_TYPE_OPAQUE, lowest);
    is_inside = d3d12_passes_op(p, DXIL_IR_OP_ULessThan32, DXIL_IR_TYPE_U1, numbers[0],
                                DXIL_IR_TYPE_OPAQUE, count);
    place = d3d12_passes_op(p, DXIL_IR_OP_IMul32, DXIL_IR_TYPE_U32, numbers[1], DXIL_IR_TYPE_OPAQUE,
                            count);
    place = d3d12_passes_op(p, DXIL_IR_OP_IAdd32, DXIL_IR_TYPE_U32, place, DXIL_IR_TYPE_OPAQUE,
                            numbers[0]);
    place = d3d12_passes_op(p, DXIL_IR_OP_IAdd32, DXIL_IR_TYPE_U32, place, DXIL_IR_TYPE_U32, 1);
    place = d3d12_passes_select(p, DXIL_IR_OP_SelectU32, DXIL_IR_TYPE_U32, is_inside, place, 0);
    place = d3d12_passes_op(p, DXIL_IR_OP_IMul32, DXIL_IR_TYPE_U32, place, DXIL_IR_TYPE_U32, 4);
    for (n = 0; n < 2; n++) {
        runs[n] = d3d12_passes_inst(p, DXIL_IR_OP_LoadBufferF32x4, DXIL_IR_TYPE_F32X4);
        d3d12_passes_arg(p, DXIL_IR_TYPE_U32, n + 1u);
        d3d12_passes_use(p, place);
    }
    for (n = 0; n < 2; n++) {
        const uint32_t half = d3d12_passes_word(p, DXIL_IR_TYPE_F32, 2u + n);
        for (i = 0; i < 4; i++) {
            const uint32_t part = d3d12_passes_op(p, DXIL_IR_OP_CompositeExtractF32x4,
                                                  DXIL_IR_TYPE_F32, runs[n], DXIL_IR_TYPE_U32, i);
            if (i != 2) {
                d3d12_passes_set(p, DXIL_IR_ATTRIBUTE_PARAM0 + n, i == 3 ? 2u : i,
                                 DXIL_IR_TYPE_OPAQUE, part);
            }
            if (n == 0) {
                d3d12_passes_set(p, DXIL_IR_ATTRIBUTE_POSITION0, i, DXIL_IR_TYPE_OPAQUE,
                                 i != 2 ? part
                                        : d3d12_passes_select(p, DXIL_IR_OP_SelectF32,
                                                              DXIL_IR_TYPE_F32, is_inside, part,
                                                              0x7149f2cau)); /* 1e30 */
            }
        }
        d3d12_passes_set(p, DXIL_IR_ATTRIBUTE_PARAM0 + n, 3, DXIL_IR_TYPE_OPAQUE, half);
    }
}

/* The way back from where the surface is to where it was the frame before, in pixels, right and
 * down: nought for what was behind the eye then, and for more than a screen, which is a cut */
static void d3d12_passes_motion(d3d12_passes_program_t* p) {
    uint32_t parts[2][4];
    uint32_t moved[2];
    uint32_t is_known;
    uint32_t i;
    p->program.stage = DXIL_SHADER_PIXEL;
    for (i = 0; i < 8; i++) {
        parts[i / 4u][i % 4u] = d3d12_passes_get(p, DXIL_IR_ATTRIBUTE_PARAM0 + i / 4u, i % 4u);
    }
    is_known = d3d12_passes_op(p, DXIL_IR_OP_FPOrdGreaterThan32, DXIL_IR_TYPE_U1, parts[1][2],
                               DXIL_IR_TYPE_F32, 0);
    for (i = 0; i < 2; i++) {
        const uint32_t now = d3d12_passes_op(p, DXIL_IR_OP_FPDiv32, DXIL_IR_TYPE_F32, parts[0][i],
                                             DXIL_IR_TYPE_OPAQUE, parts[0][2]);
        const uint32_t before = d3d12_passes_op(p, DXIL_IR_OP_FPDiv32, DXIL_IR_TYPE_F32,
                                                parts[1][i], DXIL_IR_TYPE_OPAQUE, parts[1][2]);
        uint32_t is_near;
        /* In halves of the viewport: 2 is the whole screen */
        moved[i] = d3d12_passes_op(p, DXIL_IR_OP_FPSub32, DXIL_IR_TYPE_F32, before,
                                   DXIL_IR_TYPE_OPAQUE, now);
        is_near = d3d12_passes_op(p, DXIL_IR_OP_FPAbs32, DXIL_IR_TYPE_F32, moved[i],
                                  DXIL_IR_TYPE_VOID, 0);
        is_near = d3d12_passes_op(p, DXIL_IR_OP_FPOrdLessThan32, DXIL_IR_TYPE_U1, is_near,
                                  DXIL_IR_TYPE_F32, 0x40000000u);
        is_known = d3d12_passes_op(p, DXIL_IR_OP_LogicalAnd, DXIL_IR_TYPE_U1, is_known,
                                   DXIL_IR_TYPE_OPAQUE, is_near);
        moved[i] = d3d12_passes_op(p, DXIL_IR_OP_FPMul32, DXIL_IR_TYPE_F32, moved[i],
                                   DXIL_IR_TYPE_OPAQUE, parts[i][3]);
    }
    for (i = 0; i < 2; i++) {
        d3d12_passes_set(
            p, DXIL_IR_ATTRIBUTE_RENDER_TARGET0, i, DXIL_IR_TYPE_OPAQUE,
            d3d12_passes_select(p, DXIL_IR_OP_SelectF32, DXIL_IR_TYPE_F32, is_known, moved[i], 0));
    }
}

static void d3d12_passes_depth(d3d12_passes_program_t* p) {
    uint32_t place[2];
    uint32_t texel;
    uint32_t i;
    for (i = 0; i < 2; i++) {
        place[i] = d3d12_passes_get(p, DXIL_IR_ATTRIBUTE_FRAG_COORD, i);
        place[i] = d3d12_passes_op(p, DXIL_IR_OP_ConvertU32F32, DXIL_IR_TYPE_U32, place[i],
                                   DXIL_IR_TYPE_VOID, 0);
    }
    place[0] = d3d12_passes_op(p, DXIL_IR_OP_CompositeConstructU32x2, DXIL_IR_TYPE_U32X2, place[0],
                               DXIL_IR_TYPE_OPAQUE, place[1]);
    texel = d3d12_passes_inst(p, DXIL_IR_OP_ImageRead, DXIL_IR_TYPE_F32X4);
    d3d12_passes_arg(p, DXIL_IR_TYPE_U32, 0);
    d3d12_passes_use(p, place[0]);
    d3d12_passes_arg(p, DXIL_IR_TYPE_U32, 0);
    d3d12_passes_arg(p, DXIL_IR_TYPE_VOID, 0);
    d3d12_passes_image(p, DXIL_RESOURCE_KIND_TEXTURE_2D, DXIL_SIGNATURE_FLOAT32);
    texel = d3d12_passes_op(p, DXIL_IR_OP_CompositeExtractF32x4, DXIL_IR_TYPE_F32, texel,
                            DXIL_IR_TYPE_U32, 0);
    d3d12_passes_set(p, DXIL_IR_ATTRIBUTE_RENDER_TARGET0, 0, DXIL_IR_TYPE_OPAQUE, texel);
}

static void d3d12_passes_spread(d3d12_passes_program_t* p) {
    const uint32_t is_half = d3d12_passes_word(p, DXIL_IR_TYPE_U32, 3);
    uint32_t place[2];
    uint32_t number;
    uint32_t shift;
    uint32_t word;
    uint32_t half;
    uint32_t i;
    p->program.stage = DXIL_SHADER_PIXEL;
    for (i = 0; i < 2; i++) {
        place[i] = d3d12_passes_get(p, DXIL_IR_ATTRIBUTE_FRAG_COORD, i);
        place[i] = d3d12_passes_op(p, DXIL_IR_OP_ConvertU32F32, DXIL_IR_TYPE_U32, place[i],
                                   DXIL_IR_TYPE_VOID, 0);
    }
    /* Which of the row's samples */
    number = d3d12_passes_inst(p, DXIL_IR_OP_GetAttributeU32, DXIL_IR_TYPE_U32);
    d3d12_passes_arg(p, DXIL_IR_TYPE_ATTRIBUTE, DXIL_IR_ATTRIBUTE_SAMPLE_INDEX);
    d3d12_passes_arg(p, DXIL_IR_TYPE_U32, 0);
    place[0] = d3d12_passes_op(p, DXIL_IR_OP_IMul32, DXIL_IR_TYPE_U32, place[0],
                               DXIL_IR_TYPE_OPAQUE, d3d12_passes_word(p, DXIL_IR_TYPE_U32, 2));
    number = d3d12_passes_op(p, DXIL_IR_OP_IAdd32, DXIL_IR_TYPE_U32, place[0], DXIL_IR_TYPE_OPAQUE,
                             number);
    /* The word it is in, and where in that */
    place[1] = d3d12_passes_op(p, DXIL_IR_OP_ISub32, DXIL_IR_TYPE_U32, place[1],
                               DXIL_IR_TYPE_OPAQUE, d3d12_passes_word(p, DXIL_IR_TYPE_U32, 1));
    place[1] = d3d12_passes_op(p, DXIL_IR_OP_IMul32, DXIL_IR_TYPE_U32, place[1],
                               DXIL_IR_TYPE_OPAQUE, d3d12_passes_word(p, DXIL_IR_TYPE_U32, 0));
    word = d3d12_passes_op(p, DXIL_IR_OP_ShiftRightLogical32, DXIL_IR_TYPE_U32, number,
                           DXIL_IR_TYPE_OPAQUE, is_half);
    place[1] = d3d12_passes_op(p, DXIL_IR_OP_IAdd32, DXIL_IR_TYPE_U32, place[1],
                               DXIL_IR_TYPE_OPAQUE, word);
    word = d3d12_passes_inst(p, DXIL_IR_OP_LoadBufferU32, DXIL_IR_TYPE_U32);
    d3d12_passes_arg(p, DXIL_IR_TYPE_U32, 1);
    d3d12_passes_use(p, place[1]);
    shift = d3d12_passes_op(p, DXIL_IR_OP_BitwiseAnd32, DXIL_IR_TYPE_U32, number,
                            DXIL_IR_TYPE_OPAQUE, is_half);
    shift = d3d12_passes_op(p, DXIL_IR_OP_IMul32, DXIL_IR_TYPE_U32, shift, DXIL_IR_TYPE_U32, 16);
    half = d3d12_passes_op(p, DXIL_IR_OP_ShiftRightLogical32, DXIL_IR_TYPE_U32, word,
                           DXIL_IR_TYPE_OPAQUE, shift);
    half = d3d12_passes_op(p, DXIL_IR_OP_BitwiseAnd32, DXIL_IR_TYPE_U32, half, DXIL_IR_TYPE_U32,
                           0xffffu);
    half =
        d3d12_passes_op(p, DXIL_IR_OP_ConvertF32U32, DXIL_IR_TYPE_F32, half, DXIL_IR_TYPE_VOID, 0);
    half = d3d12_passes_op(p, DXIL_IR_OP_FPDiv32, DXIL_IR_TYPE_F32, half, DXIL_IR_TYPE_F32,
                           0x477fff00u); /* 65535 */
    word =
        d3d12_passes_op(p, DXIL_IR_OP_BitCastF32U32, DXIL_IR_TYPE_F32, word, DXIL_IR_TYPE_VOID, 0);
    i = d3d12_passes_op(p, DXIL_IR_OP_INotEqual32, DXIL_IR_TYPE_U1, is_half, DXIL_IR_TYPE_U32, 0);
    half = d3d12_passes_op(p, DXIL_IR_OP_SelectF32, DXIL_IR_TYPE_F32, i, DXIL_IR_TYPE_OPAQUE, half);
    d3d12_passes_use(p, word);
    d3d12_passes_set(p, DXIL_IR_ATTRIBUTE_DEPTH, 0, DXIL_IR_TYPE_OPAQUE, half);
}

/* Shaders read and write whole numbers, or floats: a component's place among the three */
static uint32_t d3d12_passes_component(unsigned component) {
    return component == DXIL_SIGNATURE_UINT32 ? 1u : component == DXIL_SIGNATURE_SINT32 ? 2u : 0u;
}

uint32_t d3d12_passes_colour(unsigned component) {
    return D3D12_PASS_COLOUR + d3d12_passes_component(component);
}

uint32_t d3d12_passes_plane(int is_stencil, unsigned component) {
    return D3D12_PASS_PLANE + (is_stencil ? 3u : 0u) + d3d12_passes_component(component);
}

/* Counted up when a shader changes: pipelines are kept by it */
#define D3D12_PASSES_VERSION 1u

uint64_t d3d12_passes_hash(uint32_t number) {
    return ((uint64_t)0x50415353u << 32) | (D3D12_PASSES_VERSION << 16) | number;
}

const d3d12_shader_t* d3d12_passes_kept(const d3d12_passes_t* passes, uint64_t stage_hash) {
    const uint64_t number = stage_hash - d3d12_passes_hash(0);
    return number < D3D12_PASS_SHADERS ? passes->shaders[number] : NULL;
}

static void d3d12_passes_write(d3d12_passes_program_t* p, uint32_t number) {
    static const uint8_t components[3] = {DXIL_SIGNATURE_FLOAT32, DXIL_SIGNATURE_UINT32,
                                          DXIL_SIGNATURE_SINT32};
    memset(p, 0, sizeof(*p));
    p->nodes[0].type = DXIL_IR_NODE_BLOCK;
    p->nodes[1].type = DXIL_IR_NODE_RETURN;
    if (number == D3D12_PASS_VERTEX) {
        d3d12_passes_vertex(p);
    } else if (number == D3D12_PASS_SHOW) {
        d3d12_passes_show(p);
    } else if (number < D3D12_PASS_PLANE) {
        const unsigned component = components[number - D3D12_PASS_COLOUR];
        d3d12_passes_sample(p, component, component, 0);
    } else if (number == D3D12_PASS_MOTION_VERTEX) {
        d3d12_passes_motion_vertex(p);
    } else if (number == D3D12_PASS_MOTION) {
        d3d12_passes_motion(p);
    } else if (number == D3D12_PASS_DEPTH) {
        d3d12_passes_depth(p);
    } else if (number == D3D12_PASS_SPREAD) {
        d3d12_passes_spread(p);
    } else {
        const uint32_t which = number - D3D12_PASS_PLANE;
        d3d12_passes_sample(p, which >= 3u ? DXIL_SIGNATURE_UINT32 : DXIL_SIGNATURE_FLOAT32,
                            components[which % 3u], 1);
    }
    p->block.inst_count = p->inst_count;
    p->program.nodes = p->nodes;
    p->program.node_count = 2;
    p->program.blocks = &p->block;
    p->program.block_count = 1;
    p->program.insts = p->insts;
    p->program.inst_count = p->inst_count;
    p->program.args = p->args;
    p->program.arg_count = p->arg_count;
    p->program.user_data_buffer = DXIL_IR_NO_BUFFER;
}

static d3d12_shader_t* d3d12_passes_translate(const dxil_ir_program_t* program,
                                              dxil_emit_result_t* result, void* container) {
    dxil_limits_t limits;
    d3d12_shader_t* shader = NULL;
    size_t storage_size;
    size_t scratch_size;
    void* storage;
    void* scratch;
    dxil_emit_limits(program, &limits);
    storage_size = dxil_module_storage(&limits);
    scratch_size = dxil_emit_scratch_size(program);
    storage = malloc(storage_size);
    scratch = malloc(scratch_size ? scratch_size : 1u);
    if (storage && scratch) {
        dxil_module_t* const module = dxil_module_init(storage, storage_size, &limits);
        if (module && dxil_emit(program, module, scratch, scratch_size, result)) {
            const size_t size =
                dxil_shader_write(container, D3D12_PASSES_CONTAINER, &result->shader, module);
            shader = size ? d3d12_shader_create(container, size, result) : NULL;
        }
    }
    free(scratch);
    free(storage);
    return shader;
}

int d3d12_passes_create(d3d12_passes_t* passes) {
    d3d12_passes_program_t* const p = (d3d12_passes_program_t*)malloc(sizeof(*p));
    dxil_emit_result_t* const result = (dxil_emit_result_t*)malloc(sizeof(*result));
    void* const container = malloc(D3D12_PASSES_CONTAINER);
    int made = p && result && container;
    uint32_t i;
    memset(passes, 0, sizeof(*passes));
    for (i = 0; made && i < D3D12_PASS_SHADERS; i++) {
        d3d12_passes_write(p, i);
        passes->shaders[i] = d3d12_passes_translate(&p->program, result, container);
        made = passes->shaders[i] != NULL;
    }
    free(container);
    free(result);
    free(p);
    if (!made) {
        d3d12_passes_destroy(passes);
    }
    return made;
}

void d3d12_passes_destroy(d3d12_passes_t* passes) {
    uint32_t i;
    for (i = 0; i < D3D12_PASS_SHADERS; i++) {
        d3d12_shader_free(passes->shaders[i]);
        passes->shaders[i] = NULL;
    }
}
