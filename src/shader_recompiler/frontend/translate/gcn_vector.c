/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The vector unit's arithmetic. Most instructions are one of the recompiler's, whose operands'
 * types say how the console's are read (plain). */

#include "shader_recompiler/frontend/translate/gcn_translate.h"

#include <stddef.h>

/* AmdGpu::NumberFormat, of two halves packed */
#define FORMAT_UNORM 0u
#define FORMAT_SNORM 1u
#define FORMAT_FLOAT 7u

#define ONE_HALF 0x3F000000u
#define SIXTEENTH 0x3D800000u
#define FLOAT_255 0x437F0000u
#define GREATEST_FLOAT 0x7F7FFFFFu
#define LEAST_FLOAT 0xFF7FFFFFu
#define SIGN_BIT 0x80000000u

static ir_value_t float_value(uint32_t bits) {
    return ir_value(IR_VALUE_F32, bits);
}

static ir_value_t word(const gcn_translator_t* translator, const gcn_operand_t* operand) {
    return gcn_source(translator, operand, IR_VALUE_U32);
}

static ir_value_t number(const gcn_translator_t* translator, const gcn_operand_t* operand) {
    return gcn_source(translator, operand, IR_VALUE_F32);
}

static ir_value_t with(ir_place_t place, uint32_t op, ir_value_t value, uint32_t constant) {
    return ir_make_2(place, op, value, ir_value_u32(constant));
}

/* The low bits of a word: how far to shift, or how many there are */
static ir_value_t low_bits(ir_place_t place, ir_value_t value, uint32_t mask) {
    return value.value_type == IR_VALUE_U32 ? ir_value_u32((uint32_t)value.value_bits & mask)
                                            : with(place, DXIL_IR_OP_BitwiseAnd32, value, mask);
}

static ir_value_t shift_left(ir_place_t place, ir_value_t value, ir_value_t count) {
    return ir_make_shift(place, DXIL_IR_OP_ShiftLeftLogical32, DXIL_IR_OP_ShiftLeftLogical64, value,
                         count);
}

static ir_value_t shift_right(ir_place_t place, ir_value_t value, ir_value_t count) {
    return ir_make_shift(place, DXIL_IR_OP_ShiftRightLogical32, DXIL_IR_OP_ShiftRightLogical64,
                         value, count);
}

static ir_value_t field_of(ir_place_t place, ir_value_t value, uint32_t first, uint32_t count,
                           int is_signed) {
    return ir_make_3(place, is_signed ? DXIL_IR_OP_BitFieldSExtract : DXIL_IR_OP_BitFieldUExtract,
                     value, ir_value_u32(first), ir_value_u32(count));
}

/* --- One of the recompiler's instructions --- */

static void plain(const gcn_translator_t* translator, const gcn_inst_t* inst, uint32_t op) {
    const uint32_t count = ir_op_operand_count(op);
    ir_value_t operands[3];
    uint32_t i;

    for (i = 0; i < count; i++) {
        operands[i] = gcn_source(translator, &inst->src[i], ir_op_operand_type(op, i));
    }
    gcn_store(translator, &inst->dst[0], ir_make(translator->place, op, 0, operands, count));
}

/* Of two operands, the second first */
static void plain_reversed(const gcn_translator_t* translator, const gcn_inst_t* inst,
                           uint32_t op) {
    const ir_value_t second = gcn_source(translator, &inst->src[0], ir_op_operand_type(op, 1));
    const ir_value_t first = gcn_source(translator, &inst->src[1], ir_op_operand_type(op, 0));

    gcn_store(translator, &inst->dst[0], ir_make_2(translator->place, op, first, second));
}

/* Of floats of 16 bits, worked out in 32 */
static void plain_half(const gcn_translator_t* translator, const gcn_inst_t* inst, uint32_t op) {
    const uint32_t count = ir_op_operand_count(op);
    ir_value_t operands[3];
    uint32_t i;

    for (i = 0; i < count; i++) {
        operands[i] = gcn_source_half(translator, &inst->src[i]);
    }
    gcn_store_16(translator, &inst->dst[0], ir_make(translator->place, op, 0, operands, count), 0);
}

/* Of whole numbers of 16 bits */
static void plain_int16(const gcn_translator_t* translator, const gcn_inst_t* inst, uint32_t op,
                        int is_signed) {
    const ir_value_t a = gcn_source_int16(translator, &inst->src[0], is_signed);
    const ir_value_t b = gcn_source_int16(translator, &inst->src[1], is_signed);

    gcn_store_16(translator, &inst->dst[0], ir_make_2(translator->place, op, a, b), is_signed);
}

/* What is done to both halves of the operands of a packed instruction */
enum { OF_FLOATS, OF_UNSIGNED, OF_SIGNED };

static void plain_pair(const gcn_translator_t* translator, const gcn_inst_t* inst, uint32_t op,
                       int of) {
    const uint32_t count = ir_op_operand_count(op);
    ir_value_t halves[3][2];
    ir_value_t results[2];
    uint32_t i;

    for (i = 0; i < count; i++) {
        if (of == OF_FLOATS) {
            gcn_source_half_pair(translator, &inst->src[i], halves[i]);
        } else {
            gcn_source_int16_pair(translator, &inst->src[i], of == OF_SIGNED, halves[i]);
        }
    }
    for (i = 0; i < 2; i++) {
        ir_value_t operands[3];
        uint32_t k;

        for (k = 0; k < count; k++) {
            operands[k] = halves[k][i];
        }
        results[i] = ir_make(translator->place, op, 0, operands, count);
    }
    gcn_store_16_pair(translator, &inst->dst[0], results, of == OF_SIGNED);
}

/* --- Floats --- */

static ir_value_t multiply_add(ir_place_t place, uint32_t type, ir_value_t a, ir_value_t b,
                               ir_value_t c) {
    const int is_float = type == IR_VALUE_F32;

    return ir_make_2(place, is_float ? DXIL_IR_OP_FPAdd32 : DXIL_IR_OP_IAdd32,
                     ir_make_2(place, is_float ? DXIL_IR_OP_FPMul32 : DXIL_IR_OP_IMul32, a, b), c);
}

/* A product and a sum, each rounded, of what is in these three */
static void mad(const gcn_translator_t* translator, const gcn_inst_t* inst, const gcn_operand_t* a,
                const gcn_operand_t* b, const gcn_operand_t* c) {
    const ir_value_t first = number(translator, a);
    const ir_value_t second = number(translator, b);

    gcn_store(translator, &inst->dst[0],
              multiply_add(translator->place, IR_VALUE_F32, first, second, number(translator, c)));
}

static void mad_mixed(const gcn_translator_t* translator, const gcn_inst_t* inst) {
    const ir_value_t a = gcn_source_mixed(translator, &inst->src[0]);
    const ir_value_t b = gcn_source_mixed(translator, &inst->src[1]);
    const ir_value_t c = gcn_source_mixed(translator, &inst->src[2]);
    const ir_value_t result = multiply_add(translator->place, IR_VALUE_F32, a, b, c);
    gcn_operand_t half = inst->dst[0];

    if (inst->opcode == GCN_V_MAD_MIX_F32) {
        gcn_store(translator, &inst->dst[0], result);
        return;
    }
    if (inst->opcode == GCN_V_MAD_MIXHI_F16) {
        half.flags |= GCN_OPERAND_OP_SEL;
    }
    gcn_store_16(translator, &half, result, 0);
}

/* A product that is 0 if either is, whatever the other: the rules of Direct3D 9. With @added,
 * that is added. */
static void multiply_legacy(const gcn_translator_t* translator, const gcn_inst_t* inst,
                            const gcn_operand_t* added) {
    const ir_place_t place = translator->place;
    const ir_value_t zero = float_value(0);
    const ir_value_t a = number(translator, &inst->src[0]);
    const ir_value_t b = number(translator, &inst->src[1]);
    const ir_value_t is_zero =
        ir_make_2(place, DXIL_IR_OP_LogicalOr, ir_make_2(place, DXIL_IR_OP_FPOrdEqual32, a, zero),
                  ir_make_2(place, DXIL_IR_OP_FPOrdEqual32, b, zero));
    ir_value_t result =
        ir_make_select(place, is_zero, zero, ir_make_2(place, DXIL_IR_OP_FPMul32, a, b));

    if (added) {
        result = ir_make_2(place, DXIL_IR_OP_FPAdd32, result, number(translator, added));
    }
    gcn_store(translator, &inst->dst[0], result);
}

/* The first if it compares so to the second, else the second: also where one is no number */
static void pick_legacy(const gcn_translator_t* translator, const gcn_inst_t* inst, uint32_t op) {
    const ir_value_t a = number(translator, &inst->src[0]);
    const ir_value_t b = number(translator, &inst->src[1]);

    gcn_store(translator, &inst->dst[0],
              ir_make_select(translator->place, ir_make_2(translator->place, op, a, b), a, b));
}

/* @op's result, but the greatest number of its sign for an infinite one. No number stays none. */
static void clamp_infinite(const gcn_translator_t* translator, const gcn_inst_t* inst,
                           uint32_t op) {
    const ir_place_t place = translator->place;
    const ir_value_t value = ir_make_1(place, op, number(translator, &inst->src[0]));
    const ir_value_t end =
        ir_make_select(place, ir_make_2(place, DXIL_IR_OP_FPOrdLessThan32, value, float_value(0)),
                       float_value(LEAST_FLOAT), float_value(GREATEST_FLOAT));

    gcn_store(translator, &inst->dst[0],
              ir_make_select(place, ir_make_1(place, DXIL_IR_OP_FPIsInf32, value), end, value));
}

/* 1 / x, but a 0 of its sign for an infinite one */
static void reciprocal_legacy(const gcn_translator_t* translator, const gcn_inst_t* inst) {
    const ir_place_t place = translator->place;
    const ir_value_t value =
        ir_make_1(place, DXIL_IR_OP_FPRecip32, number(translator, &inst->src[0]));
    const ir_value_t zero =
        ir_make_1(place, DXIL_IR_OP_BitCastF32U32,
                  with(place, DXIL_IR_OP_BitwiseAnd32,
                       ir_make_1(place, DXIL_IR_OP_BitCastU32F32, value), SIGN_BIT));

    gcn_store(translator, &inst->dst[0],
              ir_make_select(place, ir_make_1(place, DXIL_IR_OP_FPIsInf32, value), zero, value));
}

static void reciprocal_root_legacy(const gcn_translator_t* translator, const gcn_inst_t* inst) {
    const ir_place_t place = translator->place;
    const ir_value_t zero = float_value(0);
    const ir_value_t value = number(translator, &inst->src[0]);
    const ir_value_t root =
        ir_make_3(place, DXIL_IR_OP_FPClamp32, ir_make_1(place, DXIL_IR_OP_FPRecipSqrt32, value),
                  float_value(LEAST_FLOAT), float_value(GREATEST_FLOAT));

    gcn_store(
        translator, &inst->dst[0],
        ir_make_select(place, ir_make_2(place, DXIL_IR_OP_FPOrdEqual32, value, zero), zero, root));
}

/* --- Conversions --- */

static void to_half(const gcn_translator_t* translator, const gcn_inst_t* inst) {
    const ir_place_t place = translator->place;
    ir_value_t pair[2];
    ir_value_t half;

    pair[0] = number(translator, &inst->src[0]);
    if (translator->has_float16) {
        half =
            ir_make_1(place, DXIL_IR_OP_BitCastU16F16, ir_make_float_resized(place, 16, pair[0]));
        half = ir_make_int_resized(place, 32, 0, half);
    } else {
        /* The upper half of what is packed is 0 */
        pair[1] = float_value(0);
        half = ir_make_pack_16_16(place, FORMAT_FLOAT, ir_make_vector(place, pair, 2));
    }
    gcn_store(translator, &inst->dst[0], half);
}

static void from_half(const gcn_translator_t* translator, const gcn_inst_t* inst) {
    const ir_place_t place = translator->place;
    const ir_value_t bits = word(translator, &inst->src[0]);
    ir_value_t value;

    if (translator->has_float16) {
        value = ir_make_1(place, DXIL_IR_OP_BitCastF16U16, ir_make_int_resized(place, 16, 0, bits));
        value = ir_make_float_resized(place, 32, value);
    } else {
        value = ir_make_extract(place, ir_make_unpack_16_16(place, FORMAT_FLOAT, bits), 0);
    }
    gcn_store(translator, &inst->dst[0], value);
}

/* To a whole number, rounded down after @added */
static void round_down(const gcn_translator_t* translator, const gcn_inst_t* inst, uint32_t added) {
    const ir_place_t place = translator->place;
    ir_value_t value = number(translator, &inst->src[0]);

    if (added) {
        value = ir_make_2(place, DXIL_IR_OP_FPAdd32, value, float_value(added));
    }
    value = ir_make_1(place, DXIL_IR_OP_FPFloor32, value);
    gcn_store(translator, &inst->dst[0], ir_make_float_to_int(place, 32, 1, value));
}

/* The low four bits, a number from -8 to 7, in sixteenths */
static void from_sixteenths(const gcn_translator_t* translator, const gcn_inst_t* inst) {
    /* 0 to 7, and then -8 to -1 */
    static const uint32_t sixteenths[16] = {0x00000000u, 0x3D800000u, 0x3E000000u, 0x3E400000u,
                                            0x3E800000u, 0x3EA00000u, 0x3EC00000u, 0x3EE00000u,
                                            0xBF000000u, 0xBEE00000u, 0xBEC00000u, 0xBEA00000u,
                                            0xBE800000u, 0xBE400000u, 0xBE000000u, 0xBD800000u};
    const ir_place_t place = translator->place;
    ir_value_t value = word(translator, &inst->src[0]);

    if (value.value_type == IR_VALUE_U32) {
        value = float_value(sixteenths[value.value_bits & 15]);
    } else {
        value = ir_make_int_to_float(place, 32, 32, 1, field_of(place, value, 0, 4, 1));
        value = ir_make_2(place, DXIL_IR_OP_FPMul32, value, float_value(SIXTEENTH));
    }
    gcn_store(translator, &inst->dst[0], value);
}

static void from_byte(const gcn_translator_t* translator, const gcn_inst_t* inst, uint32_t byte) {
    const ir_place_t place = translator->place;
    const ir_value_t bits = field_of(place, word(translator, &inst->src[0]), byte * 8, 8, 0);

    gcn_store(translator, &inst->dst[0], ir_make_int_to_float(place, 32, 32, 0, bits));
}

/* Two floats as the halves of a word */
static void pack_floats(const gcn_translator_t* translator, const gcn_inst_t* inst,
                        uint32_t format) {
    ir_value_t pair[2];

    pair[0] = number(translator, &inst->src[0]);
    pair[1] = number(translator, &inst->src[1]);
    gcn_store(
        translator, &inst->dst[0],
        ir_make_pack_16_16(translator->place, format, ir_make_vector(translator->place, pair, 2)));
}

/* The lower halves of two words */
static void pack_words(const gcn_translator_t* translator, const gcn_inst_t* inst) {
    ir_value_t operands[4];

    operands[0] = word(translator, &inst->src[0]);
    operands[1] = word(translator, &inst->src[1]);
    operands[2] = operands[3] = ir_value_u32(16);
    gcn_store(translator, &inst->dst[0],
              ir_make(translator->place, DXIL_IR_OP_BitFieldInsert32, 0, operands, 4));
}

/* A float to a byte, 0 to 255, put in the place the second operand says in the third */
static void pack_byte(const gcn_translator_t* translator, const gcn_inst_t* inst) {
    const ir_place_t place = translator->place;
    const ir_value_t value = number(translator, &inst->src[0]);
    const ir_value_t at = word(translator, &inst->src[1]);
    ir_value_t operands[4];
    ir_value_t byte;

    operands[0] = word(translator, &inst->src[2]);
    byte = ir_make_3(place, DXIL_IR_OP_FPClamp32, ir_make_1(place, DXIL_IR_OP_FPRoundEven32, value),
                     float_value(0), float_value(FLOAT_255));
    byte =
        ir_make_select(place, ir_make_1(place, DXIL_IR_OP_FPIsNan32, value), float_value(0), byte);
    operands[1] = ir_make_float_to_int(place, 32, 0, byte);
    operands[2] = shift_left(place, low_bits(place, at, 3), ir_value_u32(3));
    if (at.value_type == IR_VALUE_U32) {
        operands[2] = ir_value_u32(((uint32_t)at.value_bits & 3) * 8);
    }
    operands[3] = ir_value_u32(8);
    gcn_store(translator, &inst->dst[0],
              ir_make(place, DXIL_IR_OP_BitFieldInsert32, 0, operands, 4));
}

/* --- Whole numbers --- */

/* What there was carried or borrowed, from the mask it is in: VCC, or the long form's own */
static ir_value_t carry_mask(const gcn_translator_t* translator, const gcn_inst_t* inst) {
    gcn_operand_t vcc;

    if (inst->src[2].field != GCN_FIELD_NONE) {
        return gcn_source(translator, &inst->src[2], IR_VALUE_U64);
    }
    vcc.code = GCN_FIELD_VCC_LO;
    vcc.field = (gcn_field_t)GCN_FIELD_VCC_LO;
    vcc.flags = vcc.omod = 0;
    return gcn_source(translator, &vcc, IR_VALUE_U64);
}

static void store_mask(const gcn_translator_t* translator, const gcn_inst_t* inst,
                       ir_value_t condition) {
    gcn_store(translator, &inst->dst[1],
              ir_make_1(translator->place, DXIL_IR_OP_Ballot, condition));
}

/* a + b, or a - b, or that the other way around; with what was carried before if @takes_carry.
 * The next goes to the mask of the second result: a sum past 32 bits is below either number. */
static void add(const gcn_translator_t* translator, const gcn_inst_t* inst, int is_sub,
                int is_reversed, int takes_carry) {
    const ir_place_t place = translator->place;
    const uint32_t op = is_sub ? DXIL_IR_OP_ISub32 : DXIL_IR_OP_IAdd32;
    const ir_value_t first = word(translator, &inst->src[0]);
    const ir_value_t second = word(translator, &inst->src[1]);
    const ir_value_t a = is_reversed ? second : first;
    const ir_value_t b = is_reversed ? first : second;
    ir_value_t before = ir_value_u32(0);
    ir_value_t result;
    ir_value_t carry;

    if (takes_carry) {
        before = ir_make_select(
            place, ir_make_1(place, DXIL_IR_OP_InverseBallot, carry_mask(translator, inst)),
            ir_value_u32(1), ir_value_u32(0));
    }
    result = ir_make_2(place, op, a, b);
    carry = is_sub ? ir_make_2(place, DXIL_IR_OP_UGreaterThan32, b, a)
                   : ir_make_2(place, DXIL_IR_OP_ULessThan32, result, a);
    if (takes_carry) {
        const ir_value_t partial = result;

        result = ir_make_2(place, op, partial, before);
        carry = ir_make_2(place, DXIL_IR_OP_LogicalOr, carry,
                          is_sub ? ir_make_2(place, DXIL_IR_OP_UGreaterThan32, before, partial)
                                 : ir_make_2(place, DXIL_IR_OP_ULessThan32, result, partial));
    }
    gcn_store(translator, &inst->dst[0], result);
    store_mask(translator, inst, carry);
}

/* A product of 64 bits and a sum, which is past them if it is below the product */
static void multiply_add_64(const gcn_translator_t* translator, const gcn_inst_t* inst) {
    const ir_place_t place = translator->place;
    const ir_value_t a = word(translator, &inst->src[0]);
    const ir_value_t b = word(translator, &inst->src[1]);
    const ir_value_t added = gcn_source(translator, &inst->src[2], IR_VALUE_U64);
    const ir_value_t product =
        ir_make_2(place, DXIL_IR_OP_IMul64, ir_make_int_resized(place, 64, 0, a),
                  ir_make_int_resized(place, 64, 0, b));
    const ir_value_t sum = ir_make_2(place, DXIL_IR_OP_IAdd64, product, added);

    gcn_store(translator, &inst->dst[0], sum);
    store_mask(translator, inst, ir_make_2(place, DXIL_IR_OP_ULessThan64, sum, product));
}

/* The lower 24 bits of the first two, multiplied; and the third added */
static void multiply_24(const gcn_translator_t* translator, const gcn_inst_t* inst, uint32_t op,
                        int is_signed, int is_added) {
    const ir_place_t place = translator->place;
    const ir_value_t a = field_of(place, word(translator, &inst->src[0]), 0, 24, is_signed);
    const ir_value_t b = field_of(place, word(translator, &inst->src[1]), 0, 24, is_signed);
    ir_value_t result = ir_make_2(place, op, a, b);

    if (is_added) {
        result = ir_make_2(place, DXIL_IR_OP_IAdd32, result, word(translator, &inst->src[2]));
    }
    gcn_store(translator, &inst->dst[0], result);
}

static void mad_16(const gcn_translator_t* translator, const gcn_inst_t* inst, uint32_t type) {
    ir_value_t operands[3];
    int i;

    for (i = 0; i < 3; i++) {
        operands[i] = type == IR_VALUE_F32 ? gcn_source_half(translator, &inst->src[i])
                                           : gcn_source_int16(translator, &inst->src[i], 1);
    }
    gcn_store_16(translator, &inst->dst[0],
                 multiply_add(translator->place, type, operands[0], operands[1], operands[2]), 1);
}

static void mad_pair(const gcn_translator_t* translator, const gcn_inst_t* inst, int is_signed) {
    ir_value_t halves[3][2];
    ir_value_t results[2];
    int i;

    for (i = 0; i < 3; i++) {
        gcn_source_int16_pair(translator, &inst->src[i], is_signed, halves[i]);
    }
    for (i = 0; i < 2; i++) {
        results[i] =
            multiply_add(translator->place, IR_VALUE_U32, halves[0][i], halves[1][i], halves[2][i]);
    }
    gcn_store_16_pair(translator, &inst->dst[0], results, is_signed);
}

/* How far apart two unsigned numbers are */
static ir_value_t distance(ir_place_t place, ir_value_t a, ir_value_t b) {
    if (a.value_type == IR_VALUE_U32 && !a.value_bits) {
        return b;
    }
    if (b.value_type == IR_VALUE_U32 && !b.value_bits) {
        return a;
    }
    return ir_make_2(place, DXIL_IR_OP_ISub32, ir_make_2(place, DXIL_IR_OP_UMax32, a, b),
                     ir_make_2(place, DXIL_IR_OP_UMin32, a, b));
}

/* The distances between the first two operands' parts of so many bits, summed, from bit @first
 * on, and the third added */
static void sum_distances(const gcn_translator_t* translator, const gcn_inst_t* inst, uint32_t bits,
                          uint32_t first) {
    const ir_place_t place = translator->place;
    const ir_value_t a = word(translator, &inst->src[0]);
    const ir_value_t b = word(translator, &inst->src[1]);
    ir_value_t sum = ir_value_u32(0);
    uint32_t at;

    for (at = 0; at < 32; at += bits) {
        const ir_value_t part = bits == 32 ? distance(place, a, b)
                                           : distance(place, field_of(place, a, at, bits, 0),
                                                      field_of(place, b, at, bits, 0));

        sum = at ? ir_make_2(place, DXIL_IR_OP_IAdd32, sum, part) : part;
    }
    sum = shift_left(place, sum, ir_value_u32(first));
    gcn_store(translator, &inst->dst[0],
              ir_make_2(place, DXIL_IR_OP_IAdd32, sum, word(translator, &inst->src[2])));
}

/* --- Bits --- */

/* The first shifted by the second, or the other way around */
static void shift(const gcn_translator_t* translator, const gcn_inst_t* inst, uint32_t op,
                  uint32_t wide_op, int is_reversed) {
    const uint32_t type = wide_op == IR_OP_NONE ? IR_VALUE_U32 : IR_VALUE_U64;
    const ir_value_t first =
        gcn_source(translator, &inst->src[0], is_reversed ? IR_VALUE_U32 : type);
    const ir_value_t second =
        gcn_source(translator, &inst->src[1], is_reversed ? type : IR_VALUE_U32);

    gcn_store(translator, &inst->dst[0],
              ir_make_shift(translator->place, op, wide_op, is_reversed ? second : first,
                            low_bits(translator->place, is_reversed ? first : second,
                                     type == IR_VALUE_U64 ? 63 : 31)));
}

/* The second shifted by the first's low four bits, of one half or of both */
static void shift_16(const gcn_translator_t* translator, const gcn_inst_t* inst, uint32_t op,
                     int is_signed, int is_pair) {
    ir_value_t counts[2];
    ir_value_t values[2];
    int i;

    if (is_pair) {
        gcn_source_int16_pair(translator, &inst->src[0], 0, counts);
        gcn_source_int16_pair(translator, &inst->src[1], is_signed, values);
    } else {
        counts[0] = gcn_source_int16(translator, &inst->src[0], 0);
        values[0] = gcn_source_int16(translator, &inst->src[1], is_signed);
    }
    for (i = 0; i <= is_pair; i++) {
        values[i] = ir_make_shift(translator->place, op, IR_OP_NONE, values[i],
                                  low_bits(translator->place, counts[i], 15));
    }
    if (is_pair) {
        gcn_store_16_pair(translator, &inst->dst[0], values, is_signed);
    } else {
        gcn_store_16(translator, &inst->dst[0], values[0], is_signed);
    }
}

/* As many ones as the first says, from the bit the second does on */
static void make_mask(const gcn_translator_t* translator, const gcn_inst_t* inst) {
    const ir_place_t place = translator->place;
    const ir_value_t count = low_bits(place, word(translator, &inst->src[0]), 31);
    const ir_value_t first = low_bits(place, word(translator, &inst->src[1]), 31);
    const ir_value_t ones =
        with(place, DXIL_IR_OP_ISub32, shift_left(place, ir_value_u32(1), count), 1);

    gcn_store(translator, &inst->dst[0], shift_left(place, ones, first));
}

static void extract_bits(const gcn_translator_t* translator, const gcn_inst_t* inst,
                         int is_signed) {
    const ir_place_t place = translator->place;
    const ir_value_t value = word(translator, &inst->src[0]);
    const ir_value_t first = low_bits(place, word(translator, &inst->src[1]), 31);
    ir_value_t count = low_bits(place, word(translator, &inst->src[2]), 31);

    if (first.value_type == IR_VALUE_U32 && count.value_type == IR_VALUE_U32 &&
        first.value_bits + count.value_bits > 32) {
        /* Past the end of the register, where a GPU may give anything */
        count = ir_value_u32(32 - (uint32_t)first.value_bits);
    }
    gcn_store(translator, &inst->dst[0],
              ir_make_3(place,
                        is_signed ? DXIL_IR_OP_BitFieldSExtract : DXIL_IR_OP_BitFieldUExtract,
                        value, first, count));
}

/* How many ones a mask has from bit 0 on, if it has none after */
static uint32_t low_ones(uint32_t mask) {
    uint32_t count = 0;

    if (mask & (mask + 1)) {
        return 0;
    }
    while (mask) {
        mask >>= 1;
        count++;
    }
    return count;
}

/* The second's bits where the first has ones, and the third's where it has none */
static void choose_bits(const gcn_translator_t* translator, const gcn_inst_t* inst) {
    const ir_place_t place = translator->place;
    const ir_value_t mask = word(translator, &inst->src[0]);
    const ir_value_t ones = word(translator, &inst->src[1]);
    const ir_value_t zeroes = word(translator, &inst->src[2]);
    ir_value_t result;

    if (mask.value_type == IR_VALUE_U32) {
        /* One part and the other: the lower is put into the upper */
        const uint32_t bits = (uint32_t)mask.value_bits;
        const uint32_t count = low_ones(bits);
        const uint32_t other_count = low_ones(~bits);

        if (count || other_count) {
            ir_value_t operands[4];

            operands[0] = count ? zeroes : ones;
            operands[1] = count ? ones : zeroes;
            operands[2] = ir_value_u32(0);
            operands[3] = ir_value_u32(count ? count : other_count);
            gcn_store(translator, &inst->dst[0],
                      operands[3].value_bits == 32
                          ? operands[1]
                          : ir_make(place, DXIL_IR_OP_BitFieldInsert32, 0, operands, 4));
            return;
        }
    }
    result = ir_make_2(place, DXIL_IR_OP_BitwiseAnd32, mask, ones);
    gcn_store(translator, &inst->dst[0],
              ir_make_2(place, DXIL_IR_OP_BitwiseOr32, result,
                        ir_make_2(place, DXIL_IR_OP_BitwiseAnd32,
                                  mask.value_type == IR_VALUE_U32
                                      ? ir_value_u32(~(uint32_t)mask.value_bits)
                                      : ir_make_1(place, DXIL_IR_OP_BitwiseNot32, mask),
                                  zeroes)));
}

/* 32 bits of the first two one behind the other, from the bit (or byte) the third says on */
static void align(const gcn_translator_t* translator, const gcn_inst_t* inst, int is_bytes) {
    const ir_place_t place = translator->place;
    const ir_value_t high = word(translator, &inst->src[0]);
    const ir_value_t low = word(translator, &inst->src[1]);
    ir_value_t count = low_bits(place, word(translator, &inst->src[2]), is_bytes ? 3 : 31);

    if (count.value_type == IR_VALUE_U32) {
        const uint32_t bits = (uint32_t)count.value_bits * (is_bytes ? 8 : 1);

        gcn_store(translator, &inst->dst[0],
                  bits ? ir_make_2(place, DXIL_IR_OP_BitwiseOr32,
                                   shift_right(place, low, ir_value_u32(bits)),
                                   shift_left(place, high, ir_value_u32(32 - bits)))
                       : low);
        return;
    }
    if (is_bytes) {
        count = shift_left(place, count, ir_value_u32(3));
    }
    /* By 32 less that, in two steps, as that can be 32 */
    gcn_store(translator, &inst->dst[0],
              ir_make_2(place, DXIL_IR_OP_BitwiseOr32, shift_right(place, low, count),
                        shift_left(place, shift_left(place, high, ir_value_u32(1)),
                                   ir_make_2(place, DXIL_IR_OP_ISub32, ir_value_u32(31), count))));
}

/* The first two put together by @op, and that and the third by the other */
static void two_ops(const gcn_translator_t* translator, const gcn_inst_t* inst, uint32_t op,
                    uint32_t other_op) {
    const ir_place_t place = translator->place;
    const ir_value_t a = word(translator, &inst->src[0]);
    const ir_value_t b = word(translator, &inst->src[1]);
    const ir_value_t c = word(translator, &inst->src[2]);
    const ir_value_t first = op == DXIL_IR_OP_ShiftLeftLogical32
                                 ? shift_left(place, a, low_bits(place, b, 31))
                                 : ir_make_2(place, op, a, b);

    gcn_store(translator, &inst->dst[0],
              other_op == DXIL_IR_OP_ShiftLeftLogical32
                  ? shift_left(place, first, low_bits(place, c, 31))
                  : ir_make_2(place, other_op, first, c));
}

static void highest_bit(const gcn_translator_t* translator, const gcn_inst_t* inst, uint32_t op) {
    const ir_place_t place = translator->place;

    gcn_store(translator, &inst->dst[0],
              gcn_from_top(place, ir_make_1(place, op, word(translator, &inst->src[0])), 31));
}

/* --- Moves --- */

/* The second where the mask has this lane, else the first */
static void select_by_mask(const gcn_translator_t* translator, const gcn_inst_t* inst) {
    const ir_place_t place = translator->place;
    const ir_value_t is_second =
        ir_make_1(place, DXIL_IR_OP_InverseBallot, carry_mask(translator, inst));
    const ir_value_t second = number(translator, &inst->src[1]);

    gcn_store(translator, &inst->dst[0],
              ir_make_select(place, is_second, second, number(translator, &inst->src[0])));
}

/* From or to the register M0 behind the operand's, or both. Which that is is not known here:
 * each it can be is asked for. Past the last there is the first to read, and none to write. */
static void move_relative(const gcn_translator_t* translator, const gcn_inst_t* inst, int from_any,
                          int to_any) {
    const ir_place_t place = translator->place;
    const uint32_t from = inst->src[0].code;
    const uint32_t to = inst->dst[0].code;
    ir_value_t value;
    ir_value_t behind;
    uint32_t i;

    value = from_any ? gcn_vector_register(translator, 0) : word(translator, &inst->src[0]);
    behind = ir_make_0(place, DXIL_IR_OP_GetM0);
    for (i = from; from_any && i < translator->vector_count; i++) {
        value = ir_make_select(place, with(place, DXIL_IR_OP_IEqual32, behind, i - from),
                               gcn_vector_register(translator, i), value);
    }
    if (!to_any) {
        gcn_store(translator, &inst->dst[0], value);
        return;
    }
    for (i = to; i < translator->vector_count; i++) {
        gcn_set_vector_register(translator, i,
                                ir_make_select(place,
                                               with(place, DXIL_IR_OP_IEqual32, behind, i - to),
                                               value, gcn_vector_register(translator, i)));
    }
}

/* --- Comparisons --- */

/* By the low bits of the opcode: never, <, ==, <=, >, !=, >=; for whole numbers then always, for
 * floats whether both are numbers, whether one is none, and each comparison turned around, which
 * is also so where one is no number, and always */
enum { COMPARE_NEVER = 0, COMPARE_NUMBERS = 7, COMPARE_NO_NUMBERS = 8, COMPARE_ALWAYS = 15 };

static ir_value_t compare_floats(ir_place_t place, uint32_t which, ir_value_t a, ir_value_t b) {
    static const uint16_t ops[15][2] = {
        {0, 0},
        {DXIL_IR_OP_FPOrdLessThan32, DXIL_IR_OP_FPOrdLessThan64},
        {DXIL_IR_OP_FPOrdEqual32, DXIL_IR_OP_FPOrdEqual64},
        {DXIL_IR_OP_FPOrdLessThanEqual32, DXIL_IR_OP_FPOrdLessThanEqual64},
        {DXIL_IR_OP_FPOrdGreaterThan32, DXIL_IR_OP_FPOrdGreaterThan64},
        {DXIL_IR_OP_FPOrdNotEqual32, DXIL_IR_OP_FPOrdNotEqual64},
        {DXIL_IR_OP_FPOrdGreaterThanEqual32, DXIL_IR_OP_FPOrdGreaterThanEqual64},
        {0, 0},
        {0, 0},
        {DXIL_IR_OP_FPUnordLessThan32, DXIL_IR_OP_FPUnordLessThan64},
        {DXIL_IR_OP_FPUnordEqual32, DXIL_IR_OP_FPUnordEqual64},
        {DXIL_IR_OP_FPUnordLessThanEqual32, DXIL_IR_OP_FPUnordLessThanEqual64},
        {DXIL_IR_OP_FPUnordGreaterThan32, DXIL_IR_OP_FPUnordGreaterThan64},
        {DXIL_IR_OP_FPUnordNotEqual32, DXIL_IR_OP_FPUnordNotEqual64},
        {DXIL_IR_OP_FPUnordGreaterThanEqual32, DXIL_IR_OP_FPUnordGreaterThanEqual64}};
    const int is_wide = ir_value_type_of(a) == IR_VALUE_F64;
    const uint32_t is_none = is_wide ? DXIL_IR_OP_FPIsNan64 : DXIL_IR_OP_FPIsNan32;
    ir_value_t result;

    if (which != COMPARE_NUMBERS && which != COMPARE_NO_NUMBERS) {
        return ir_make_2(place, ops[which][is_wide], a, b);
    }
    result = ir_make_2(place, DXIL_IR_OP_LogicalOr, ir_make_1(place, is_none, a),
                       ir_make_1(place, is_none, b));
    return which == COMPARE_NUMBERS ? ir_make_1(place, DXIL_IR_OP_LogicalNot, result) : result;
}

static ir_value_t compare_words(ir_place_t place, uint32_t which, int is_signed, ir_value_t a,
                                ir_value_t b) {
    static const uint16_t ops[7][2][2] = {
        {{0, 0}, {0, 0}},
        {{DXIL_IR_OP_ULessThan32, DXIL_IR_OP_ULessThan64},
         {DXIL_IR_OP_SLessThan32, DXIL_IR_OP_SLessThan64}},
        {{DXIL_IR_OP_IEqual32, DXIL_IR_OP_IEqual64}, {DXIL_IR_OP_IEqual32, DXIL_IR_OP_IEqual64}},
        {{DXIL_IR_OP_ULessThanEqual32, DXIL_IR_OP_ULessThanEqual64},
         {DXIL_IR_OP_SLessThanEqual32, DXIL_IR_OP_SLessThanEqual64}},
        {{DXIL_IR_OP_UGreaterThan32, DXIL_IR_OP_UGreaterThan64},
         {DXIL_IR_OP_SGreaterThan32, DXIL_IR_OP_SGreaterThan64}},
        {{DXIL_IR_OP_INotEqual32, DXIL_IR_OP_INotEqual64},
         {DXIL_IR_OP_INotEqual32, DXIL_IR_OP_INotEqual64}},
        {{DXIL_IR_OP_UGreaterThanEqual32, DXIL_IR_OP_UGreaterThanEqual64},
         {DXIL_IR_OP_SGreaterThanEqual32, DXIL_IR_OP_SGreaterThanEqual64}}};

    return ir_make_2(place, ops[which][is_signed][ir_value_type_of(a) == IR_VALUE_U64], a, b);
}

/* What the operands are by the upper bits of the opcode, two rows of 16 each: the second row
 * also narrows EXEC to where it is so. The upper eight of a row of whole numbers' are others. */
static int compare(const gcn_translator_t* translator, const gcn_inst_t* inst) {
    static const uint32_t types[8] = {IR_VALUE_F32, IR_VALUE_F64, IR_VALUE_F32, IR_VALUE_F64,
                                      IR_VALUE_U32, IR_VALUE_U64, IR_VALUE_U32, IR_VALUE_U64};
    const ir_place_t place = translator->place;
    const uint32_t code = inst->opcode - GCN_OP_MAP_VOPC;
    const uint32_t row = code >> 5;
    const int is_whole = row >= 4;
    const int is_signed = row < 6;
    const gcn_operand_t* const src = inst->src;
    uint32_t which = code & 15;
    ir_value_t result;
    ir_value_t a;

    if (!is_whole || which < 8) {
        if (which == COMPARE_NEVER || which == (is_whole ? 7u : COMPARE_ALWAYS)) {
            result = ir_value(IR_VALUE_U1, which != COMPARE_NEVER);
        } else {
            a = gcn_source(translator, &src[0], types[row]);
            result = is_whole ? compare_words(place, which, is_signed, a,
                                              gcn_source(translator, &src[1], types[row]))
                              : compare_floats(place, which, a,
                                               gcn_source(translator, &src[1], types[row]));
        }
    } else if (inst->opcode == GCN_V_CMP_CLASS_F32 || inst->opcode == GCN_V_CMPX_CLASS_F32) {
        /* Which classes are asked for is known once constants are (ir_lower_intrinsics) */
        a = number(translator, &src[0]);
        result = ir_make_2(place, DXIL_IR_OP_FPCmpClass32, a, word(translator, &src[1]));
    } else if (inst->opcode >= GCN_V_CMP_F_F16 && inst->opcode <= GCN_V_CMP_O_F16) {
        which -= 8;
        if (which == COMPARE_NEVER) {
            result = ir_value(IR_VALUE_U1, 0);
        } else {
            a = gcn_source_half(translator, &src[0]);
            result = compare_floats(place, which, a, gcn_source_half(translator, &src[1]));
        }
    } else if ((inst->opcode >= GCN_V_CMP_LT_I16 && inst->opcode <= GCN_V_CMP_GE_I16) ||
               (inst->opcode >= GCN_V_CMP_LT_U16 && inst->opcode <= GCN_V_CMP_GE_U16)) {
        const int is_signed_16 = inst->opcode <= GCN_V_CMP_GE_I16;

        a = gcn_source_int16(translator, &src[0], is_signed_16);
        result = compare_words(place, which - 8, is_signed_16, a,
                               gcn_source_int16(translator, &src[1], is_signed_16));
    } else {
        return 0;
    }
    if (code & 16) {
        /* Only of the lanes that run: the others' bits are 0 in both */
        result =
            ir_make_2(place, DXIL_IR_OP_LogicalAnd, ir_make_0(place, DXIL_IR_OP_GetExec), result);
        ir_make_1(place, DXIL_IR_OP_SetExec, result);
    }
    store_mask(translator, inst, result);
    return 1;
}

/* --- */

int gcn_translate_vector(const gcn_translator_t* translator, const gcn_inst_t* inst) {
#define PLAIN(name, op)                                                                            \
    case GCN_V_##name:                                                                             \
        plain(translator, inst, DXIL_IR_OP_##op);                                                  \
        return 1
#define HALF(name, op)                                                                             \
    case GCN_V_##name:                                                                             \
        plain_half(translator, inst, DXIL_IR_OP_##op);                                             \
        return 1
#define PAIR(name, op, of)                                                                         \
    case GCN_V_PK_##name:                                                                          \
        plain_pair(translator, inst, DXIL_IR_OP_##op, of);                                         \
        return 1
#define DO(name, call)                                                                             \
    case GCN_V_##name:                                                                             \
        call;                                                                                      \
        return 1
    const gcn_operand_t* const src = inst->src;

    if (inst->opcode >= GCN_OP_MAP_VOPC && inst->opcode <= GCN_V_CMPX_T_U64) {
        return compare(translator, inst);
    }
    switch (inst->opcode) {
        DO(NOP, (void)0);
        DO(READLANE_B32, gcn_translate_lane(translator, inst));
        DO(WRITELANE_B32, gcn_translate_lane(translator, inst));
        DO(READFIRSTLANE_B32, gcn_translate_lane(translator, inst));
        DO(CNDMASK_B32, select_by_mask(translator, inst));
        DO(MOV_B32, gcn_store(translator, &inst->dst[0], number(translator, &src[0])));
        DO(MOVRELD_B32, move_relative(translator, inst, 0, 1));
        DO(MOVRELS_B32, move_relative(translator, inst, 1, 0));
        DO(MOVRELSD_B32, move_relative(translator, inst, 1, 1));

        /* Floats */
        PLAIN(ADD_F32, FPAdd32);
        PLAIN(SUB_F32, FPSub32);
        DO(SUBREV_F32, plain_reversed(translator, inst, DXIL_IR_OP_FPSub32));
        PLAIN(MUL_F32, FPMul32);
        DO(MUL_LEGACY_F32, multiply_legacy(translator, inst, NULL));
        DO(MAC_LEGACY_F32, multiply_legacy(translator, inst, &inst->dst[0]));
        DO(MAD_LEGACY_F32, multiply_legacy(translator, inst, &src[2]));
        DO(MAC_F32, mad(translator, inst, &src[0], &src[1], &inst->dst[0]));
        DO(MADMK_F32, mad(translator, inst, &src[0], &src[2], &src[1]));
        DO(MADAK_F32, mad(translator, inst, &src[0], &src[1], &src[2]));
        DO(MAD_F32, mad(translator, inst, &src[0], &src[1], &src[2]));
        PLAIN(FMA_F32, FPFma32);
        PLAIN(MIN_F32, FPMin32);
        PLAIN(MAX_F32, FPMax32);
        DO(MIN_LEGACY_F32, pick_legacy(translator, inst, DXIL_IR_OP_FPOrdLessThan32));
        DO(MAX_LEGACY_F32, pick_legacy(translator, inst, DXIL_IR_OP_FPOrdGreaterThanEqual32));
        PLAIN(MIN3_F32, FPMinTri32);
        PLAIN(MAX3_F32, FPMaxTri32);
        PLAIN(MED3_F32, FPMedTri32);
        PLAIN(LDEXP_F32, FPLdexp);
        PLAIN(FRACT_F32, FPFract32);
        PLAIN(TRUNC_F32, FPTrunc32);
        PLAIN(CEIL_F32, FPCeil32);
        PLAIN(RNDNE_F32, FPRoundEven32);
        PLAIN(FLOOR_F32, FPFloor32);
        PLAIN(EXP_F32, FPExp2);
        PLAIN(EXP_LEGACY_F32, FPExp2);
        PLAIN(LOG_F32, FPLog2);
        PLAIN(LOG_LEGACY_F32, FPLog2);
        DO(LOG_CLAMP_F32, clamp_infinite(translator, inst, DXIL_IR_OP_FPLog2));
        PLAIN(RCP_F32, FPRecip32);
        PLAIN(RCP_IFLAG_F32, FPRecip32);
        DO(RCP_CLAMP_F32, clamp_infinite(translator, inst, DXIL_IR_OP_FPRecip32));
        DO(RCP_LEGACY_F32, reciprocal_legacy(translator, inst));
        PLAIN(RSQ_F32, FPRecipSqrt32);
        DO(RSQ_CLAMP_F32, clamp_infinite(translator, inst, DXIL_IR_OP_FPRecipSqrt32));
        DO(RSQ_LEGACY_F32, reciprocal_root_legacy(translator, inst));
        PLAIN(SQRT_F32, FPSqrt);
        PLAIN(SIN_F32, FPSin);
        PLAIN(COS_F32, FPCos);
        PLAIN(FREXP_EXP_I32_F32, FPFrexpExp32);
        PLAIN(FREXP_MANT_F32, FPFrexpSig32);
        PLAIN(CUBEID_F32, CubeFaceIndex);
        PLAIN(CUBESC_F32, CubeFaceCoordS);
        PLAIN(CUBETC_F32, CubeFaceCoordT);
        PLAIN(CUBEMA_F32, CubeFaceMajorAxis);

        /* Doubles */
        PLAIN(ADD_F64, FPAdd64);
        PLAIN(MUL_F64, FPMul64);
        PLAIN(FMA_F64, FPFma64);
        PLAIN(MIN_F64, FPMin64);
        PLAIN(MAX_F64, FPMax64);
        PLAIN(TRUNC_F64, FPTrunc64);
        PLAIN(CEIL_F64, FPCeil64);
        PLAIN(RNDNE_F64, FPRoundEven64);
        PLAIN(FLOOR_F64, FPFloor64);
        PLAIN(FRACT_F64, FPFract64);
        PLAIN(RCP_F64, FPRecip64);
        PLAIN(RSQ_F64, FPRecipSqrt64);
        PLAIN(FREXP_EXP_I32_F64, FPFrexpExp64);
        PLAIN(FREXP_MANT_F64, FPFrexpSig64);

        /* Conversions */
        PLAIN(CVT_I32_F64, ConvertS32F64);
        PLAIN(CVT_F64_I32, ConvertF64S32);
        PLAIN(CVT_F64_U32, ConvertF64U32);
        PLAIN(CVT_F32_I32, ConvertF32S32);
        PLAIN(CVT_F32_U32, ConvertF32U32);
        PLAIN(CVT_U32_F32, ConvertU32F32);
        PLAIN(CVT_I32_F32, ConvertS32F32);
        PLAIN(CVT_F32_F64, ConvertF32F64);
        PLAIN(CVT_F64_F32, ConvertF64F32);
        DO(CVT_F16_F32, to_half(translator, inst));
        DO(CVT_F32_F16, from_half(translator, inst));
        DO(CVT_RPI_I32_F32, round_down(translator, inst, ONE_HALF));
        DO(CVT_FLR_I32_F32, round_down(translator, inst, 0));
        DO(CVT_OFF_F32_I4, from_sixteenths(translator, inst));
        DO(CVT_F32_UBYTE0, from_byte(translator, inst, 0));
        DO(CVT_F32_UBYTE1, from_byte(translator, inst, 1));
        DO(CVT_F32_UBYTE2, from_byte(translator, inst, 2));
        DO(CVT_F32_UBYTE3, from_byte(translator, inst, 3));
        DO(CVT_PKNORM_U16_F32, pack_floats(translator, inst, FORMAT_UNORM));
        DO(CVT_PKNORM_I16_F32, pack_floats(translator, inst, FORMAT_SNORM));
        DO(CVT_PKRTZ_F16_F32, pack_floats(translator, inst, FORMAT_FLOAT));
        DO(CVT_PK_U16_U32, pack_words(translator, inst));
        DO(CVT_PK_I16_I32, pack_words(translator, inst));
        DO(CVT_PK_U8_F32, pack_byte(translator, inst));

        /* Whole numbers */
        DO(ADD_I32, add(translator, inst, 0, 0, 0));
        DO(SUB_I32, add(translator, inst, 1, 0, 0));
        DO(SUBREV_I32, add(translator, inst, 1, 1, 0));
        DO(ADDC_U32, add(translator, inst, 0, 0, 1));
        DO(SUBB_U32, add(translator, inst, 1, 0, 1));
        DO(SUBBREV_U32, add(translator, inst, 1, 1, 1));
        PLAIN(MUL_LO_U32, IMul32);
        PLAIN(MUL_LO_I32, IMul32);
        PLAIN(MUL_HI_U32, UMulHi);
        PLAIN(MUL_HI_I32, SMulHi);
        DO(MUL_I32_I24, multiply_24(translator, inst, DXIL_IR_OP_IMul32, 1, 0));
        DO(MUL_U32_U24, multiply_24(translator, inst, DXIL_IR_OP_IMul32, 0, 0));
        DO(MUL_HI_I32_I24, multiply_24(translator, inst, DXIL_IR_OP_SMulHi, 1, 0));
        DO(MUL_HI_U32_U24, multiply_24(translator, inst, DXIL_IR_OP_UMulHi, 0, 0));
        DO(MAD_I32_I24, multiply_24(translator, inst, DXIL_IR_OP_IMul32, 1, 1));
        DO(MAD_U32_U24, multiply_24(translator, inst, DXIL_IR_OP_IMul32, 0, 1));
        DO(MAD_U64_U32, multiply_add_64(translator, inst));
        PLAIN(MIN_I32, SMin32);
        PLAIN(MAX_I32, SMax32);
        PLAIN(MIN_U32, UMin32);
        PLAIN(MAX_U32, UMax32);
        PLAIN(MIN3_I32, SMinTri32);
        PLAIN(MIN3_U32, UMinTri32);
        PLAIN(MAX3_I32, SMaxTri32);
        PLAIN(MAX3_U32, UMaxTri32);
        PLAIN(MED3_I32, SMedTri32);
        PLAIN(MED3_U32, UMedTri32);
        DO(SAD_U32, sum_distances(translator, inst, 32, 0));
        DO(SAD_U16, sum_distances(translator, inst, 16, 0));
        DO(SAD_U8, sum_distances(translator, inst, 8, 0));
        DO(SAD_HI_U8, sum_distances(translator, inst, 8, 16));
        DO(ADD3_U32, two_ops(translator, inst, DXIL_IR_OP_IAdd32, DXIL_IR_OP_IAdd32));

        /* Bits */
        PLAIN(AND_B32, BitwiseAnd32);
        PLAIN(OR_B32, BitwiseOr32);
        PLAIN(XOR_B32, BitwiseXor32);
        PLAIN(NOT_B32, BitwiseNot32);
        PLAIN(BFREV_B32, BitReverse32);
        PLAIN(FFBL_B32, FindILsb32);
        DO(FFBH_U32, highest_bit(translator, inst, DXIL_IR_OP_FindUMsb32));
        DO(FFBH_I32, highest_bit(translator, inst, DXIL_IR_OP_FindSMsb32));
        DO(LSHR_B32, shift(translator, inst, DXIL_IR_OP_ShiftRightLogical32, IR_OP_NONE, 0));
        DO(LSHRREV_B32, shift(translator, inst, DXIL_IR_OP_ShiftRightLogical32, IR_OP_NONE, 1));
        DO(ASHR_I32, shift(translator, inst, DXIL_IR_OP_ShiftRightArithmetic32, IR_OP_NONE, 0));
        DO(ASHRREV_I32, shift(translator, inst, DXIL_IR_OP_ShiftRightArithmetic32, IR_OP_NONE, 1));
        DO(LSHL_B32, shift(translator, inst, DXIL_IR_OP_ShiftLeftLogical32, IR_OP_NONE, 0));
        DO(LSHLREV_B32, shift(translator, inst, DXIL_IR_OP_ShiftLeftLogical32, IR_OP_NONE, 1));
        DO(LSHR_B64, shift(translator, inst, DXIL_IR_OP_ShiftRightLogical32,
                           DXIL_IR_OP_ShiftRightLogical64, 0));
        DO(ASHR_I64, shift(translator, inst, DXIL_IR_OP_ShiftRightArithmetic32,
                           DXIL_IR_OP_ShiftRightArithmetic64, 0));
        DO(LSHL_B64, shift(translator, inst, DXIL_IR_OP_ShiftLeftLogical32,
                           DXIL_IR_OP_ShiftLeftLogical64, 0));
        DO(BFM_B32, make_mask(translator, inst));
        DO(BFE_U32, extract_bits(translator, inst, 0));
        DO(BFE_I32, extract_bits(translator, inst, 1));
        DO(BFI_B32, choose_bits(translator, inst));
        DO(ALIGNBIT_B32, align(translator, inst, 0));
        DO(ALIGNBYTE_B32, align(translator, inst, 1));
        DO(LSHL_ADD_U32,
           two_ops(translator, inst, DXIL_IR_OP_ShiftLeftLogical32, DXIL_IR_OP_IAdd32));
        DO(ADD_LSHL_U32,
           two_ops(translator, inst, DXIL_IR_OP_IAdd32, DXIL_IR_OP_ShiftLeftLogical32));
        DO(LSHL_OR_B32,
           two_ops(translator, inst, DXIL_IR_OP_ShiftLeftLogical32, DXIL_IR_OP_BitwiseOr32));
        DO(AND_OR_B32, two_ops(translator, inst, DXIL_IR_OP_BitwiseAnd32, DXIL_IR_OP_BitwiseOr32));
        DO(OR3_B32, two_ops(translator, inst, DXIL_IR_OP_BitwiseOr32, DXIL_IR_OP_BitwiseOr32));

        /* 16 bits */
        HALF(ADD_F16, FPAdd32);
        HALF(SUB_F16, FPSub32);
        HALF(MUL_F16, FPMul32);
        HALF(MAX_F16, FPMax32);
        HALF(MIN_F16, FPMin32);
        HALF(RCP_F16, FPRecip32);
        HALF(SQRT_F16, FPSqrt);
        HALF(MIN3_F16, FPMinTri32);
        HALF(MAX3_F16, FPMaxTri32);
        HALF(MED3_F16, FPMedTri32);
        DO(MAD_F16, mad_16(translator, inst, IR_VALUE_F32));
        DO(MAD_I16, mad_16(translator, inst, IR_VALUE_U32));
        DO(ADD_NC_U16, plain_int16(translator, inst, DXIL_IR_OP_IAdd32, 0));
        DO(ADD_NC_I16, plain_int16(translator, inst, DXIL_IR_OP_IAdd32, 1));
        DO(SUB_NC_I16, plain_int16(translator, inst, DXIL_IR_OP_ISub32, 1));
        DO(LSHLREV_B16, shift_16(translator, inst, DXIL_IR_OP_ShiftLeftLogical32, 0, 0));
        DO(LSHRREV_B16, shift_16(translator, inst, DXIL_IR_OP_ShiftRightLogical32, 0, 0));
        DO(ASHRREV_I16, shift_16(translator, inst, DXIL_IR_OP_ShiftRightArithmetic32, 1, 0));
        DO(MAD_MIX_F32, mad_mixed(translator, inst));
        DO(MAD_MIXLO_F16, mad_mixed(translator, inst));
        DO(MAD_MIXHI_F16, mad_mixed(translator, inst));

        /* Twice 16 bits */
        PAIR(ADD_F16, FPAdd32, OF_FLOATS);
        PAIR(MUL_F16, FPMul32, OF_FLOATS);
        PAIR(MIN_F16, FPMin32, OF_FLOATS);
        PAIR(MAX_F16, FPMax32, OF_FLOATS);
        PAIR(FMA_F16, FPFma32, OF_FLOATS);
        PAIR(ADD_I16, IAdd32, OF_SIGNED);
        PAIR(SUB_I16, ISub32, OF_SIGNED);
        PAIR(MIN_I16, SMin32, OF_SIGNED);
        PAIR(MAX_I16, SMax32, OF_SIGNED);
        PAIR(ADD_U16, IAdd32, OF_UNSIGNED);
        PAIR(SUB_U16, ISub32, OF_UNSIGNED);
        PAIR(MIN_U16, UMin32, OF_UNSIGNED);
        PAIR(MAX_U16, UMax32, OF_UNSIGNED);
        PAIR(MUL_LO_U16, IMul32, OF_UNSIGNED);
        DO(PK_MAD_I16, mad_pair(translator, inst, 1));
        DO(PK_MAD_U16, mad_pair(translator, inst, 0));
        DO(PK_LSHLREV_B16, shift_16(translator, inst, DXIL_IR_OP_ShiftLeftLogical32, 0, 1));
        DO(PK_LSHRREV_B16, shift_16(translator, inst, DXIL_IR_OP_ShiftRightLogical32, 0, 1));
        DO(PK_ASHRREV_I16, shift_16(translator, inst, DXIL_IR_OP_ShiftRightArithmetic32, 1, 1));

    case GCN_V_SUBREV_F16: {
        const ir_value_t b = gcn_source_half(translator, &src[0]);
        const ir_value_t a = gcn_source_half(translator, &src[1]);

        gcn_store_16(translator, &inst->dst[0],
                     ir_make_2(translator->place, DXIL_IR_OP_FPSub32, a, b), 0);
        return 1;
    }
    case GCN_V_LDEXP_F16: {
        const ir_value_t value = gcn_source_half(translator, &src[0]);
        const ir_value_t power = gcn_source_int16(translator, &src[1], 1);

        gcn_store_16(translator, &inst->dst[0],
                     ir_make_2(translator->place, DXIL_IR_OP_FPLdexp, value, power), 0);
        return 1;
    }
    case GCN_V_BCNT_U32_B32: {
        const ir_value_t bits = word(translator, &src[0]);
        const ir_value_t added = word(translator, &src[1]);

        gcn_store(translator, &inst->dst[0],
                  ir_make_2(translator->place, DXIL_IR_OP_IAdd32,
                            ir_make_1(translator->place, DXIL_IR_OP_BitCount32, bits), added));
        return 1;
    }
    case GCN_V_MBCNT_LO_U32_B32:
    case GCN_V_MBCNT_HI_U32_B32: {
        const ir_value_t bits = word(translator, &src[0]);
        const ir_value_t added = word(translator, &src[1]);

        gcn_store(translator, &inst->dst[0],
                  ir_make_3(translator->place, DXIL_IR_OP_MaskedBitCount32, bits, added,
                            ir_value(IR_VALUE_U1, inst->opcode == GCN_V_MBCNT_HI_U32_B32)));
        return 1;
    }
    default:
        return 0;
    }
#undef PLAIN
#undef HALF
#undef PAIR
#undef DO
}
