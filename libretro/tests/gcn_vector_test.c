/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The vector unit's arithmetic (gcn_vector.c). Each instruction is made as code, in its short
 * and in its long form with all that can be said there of its operands, decoded and translated,
 * and what came of it run for one lane; next to it a console written down plainly here runs the
 * same. All registers have to be the same in the end. Functions like the sine are only the same
 * ones on both sides: how near a host's are is not asked. */

#define TEST_NAME "gcn_vector_test"
#define FIELDS_ARE_CUT
#include "ir_lane_run.h"

#define VECTORS_IN_USE 20 /* and M0 may lead past them */

static int is_nan(uint32_t bits) {
    return (bits & 0x7FFFFFFFu) > 0x7F800000u;
}

static int is_infinite(uint32_t bits) {
    return (bits & 0x7FFFFFFFu) == 0x7F800000u;
}

/* --- What a host's instructions do --- */

/* The lesser or the greater. If one is no number, the other. */
static double lesser(double a, double b) {
    return a != a ? b : b != b ? a : a < b ? a : b;
}

static double greater(double a, double b) {
    return a != a ? b : b != b ? a : a > b ? a : b;
}

static double middle(double a, double b, double c) {
    if (a != a || b != b || c != c) {
        return lesser(a, lesser(b, c));
    }
    return greater(lesser(a, b), lesser(greater(a, b), c));
}

static double round_even(double value) {
    const double down = floor(value);

    if (value != value || value - down < 0.5 || value - down > 0.5) {
        return value - down < 0.5 ? down : value - down > 0.5 ? down + 1 : value;
    }
    return fmod(down, 2) == 0 ? down : down + 1;
}

static double truncated(double value) {
    return value < 0 ? ceil(value) : floor(value);
}

static uint32_t to_int(double value) {
    return value != value          ? 0
           : value <= -2147483648. ? 0x80000000u
           : value >= 2147483647.  ? 0x7FFFFFFFu
                                   : (uint32_t)(int32_t)value;
}

static uint32_t to_unsigned(double value) {
    return !(value > 0) ? 0 : value >= 4294967295. ? 0xFFFFFFFFu : (uint32_t)value;
}

static uint32_t to_norm(float value, int is_signed) {
    const double scale = is_signed ? 32767 : 65535;
    const double least = is_signed ? -1 : 0;

    return to_int(round_even(clamped(value, least, 1) * scale)) & 0xFFFF;
}

static double fraction_of(double value) {
    int exponent;

    return value != value || value - value != 0 ? value : frexp(value, &exponent);
}

static uint32_t exponent_of(double value) {
    int exponent = 0;

    if (value == value && value - value == 0) {
        frexp(value, &exponent);
    }
    return (uint32_t)exponent;
}

/* Some function of three numbers, for those of a cube's faces */
static float cube_number(uint32_t which, float x, float y, float z) {
    return x + y * 3 + z * 7 + (float)which;
}

static uint64_t high_product(uint32_t a, uint32_t b, int is_signed) {
    uint32_t high = (uint32_t)((uint64_t)a * b >> 32);

    if (is_signed) {
        high -= (a >> 31 ? b : 0) + (b >> 31 ? a : 0);
    }
    return high;
}

static uint32_t least_int(uint32_t a, uint32_t b, int is_signed) {
    const uint32_t turn = is_signed ? 0x80000000u : 0;

    return (a ^ turn) < (b ^ turn) ? a : b;
}

static uint32_t most_int(uint32_t a, uint32_t b, int is_signed) {
    return least_int(a, b, is_signed) == a ? b : a;
}

static uint32_t middle_int(uint32_t a, uint32_t b, uint32_t c, int is_signed) {
    return most_int(least_int(a, b, is_signed), least_int(most_int(a, b, is_signed), c, is_signed),
                    is_signed);
}

/* -1, 0 or 1, or 2 if one is no number */
static int order_of(double a, double b) {
    return a < b ? -1 : a > b ? 1 : a == b ? 0 : 2;
}

static int order_of_words(uint64_t a, uint64_t b, int is_signed) {
    const uint64_t turn = is_signed ? (uint64_t)1 << 63 : 0;

    a ^= turn;
    b ^= turn;
    return a < b ? -1 : a > b;
}

/* @which of <, ==, <=, >, !=, >=, from 1 on */
static int holds(int order, uint32_t which) {
    return order != 2 &&
           ((which & 1 && order < 0) || (which & 2 && order == 0) || (which & 4 && order > 0));
}

static int run_other(const ir_inst_t* inst, const result_t* x, result_t* out, state_t* state) {
    const uint32_t a = (uint32_t)x[0].v[0];
    const uint32_t b = (uint32_t)x[1].v[0];
    const uint32_t c = (uint32_t)x[2].v[0];
    const float fa = float_of(a);
    const float fb = float_of(b);
    const float fc = float_of(c);
    const double da = double_of(x[0].v[0]);
    const double db = double_of(x[1].v[0]);
    const double dc = double_of(x[2].v[0]);

    (void)state;
#define FLOAT(name, value)                                                                         \
    case DXIL_IR_OP_##name:                                                                        \
        out->v[0] = number_bits((float)(value));                                                   \
        return 1
#define DOUBLE(name, value)                                                                        \
    case DXIL_IR_OP_##name:                                                                        \
        out->v[0] = number_wide_bits(value);                                                       \
        return 1
#define WORD(name, value)                                                                          \
    case DXIL_IR_OP_##name:                                                                        \
        out->v[0] = (value);                                                                       \
        return 1
/* The comparisons that are not so, and those that are so, where one is no number */
#define COMPARE(name, which)                                                                       \
    WORD(FPOrd##name##32, holds(order_of(fa, fb), which));                                         \
    WORD(FPOrd##name##64, holds(order_of(da, db), which));                                         \
    WORD(FPUnord##name##32, order_of(fa, fb) == 2 || holds(order_of(fa, fb), which));              \
    WORD(FPUnord##name##64, order_of(da, db) == 2 || holds(order_of(da, db), which))
#define COMPARE_64(name, which, is_signed)                                                         \
    WORD(name, holds(order_of_words(x[0].v[0], x[1].v[0], is_signed), which))
    switch (inst->op) {
        FLOAT(FPAdd32, fa + fb);
        FLOAT(FPSub32, fa - fb);
        FLOAT(FPFma32, fa * fb + fc);
        FLOAT(FPMin32, lesser(fa, fb));
        FLOAT(FPMax32, greater(fa, fb));
        FLOAT(FPMinTri32, lesser(fa, lesser(fb, fc)));
        FLOAT(FPMaxTri32, greater(fa, greater(fb, fc)));
        FLOAT(FPMedTri32, middle(fa, fb, fc));
        FLOAT(FPLdexp, ldexp(fa, (int32_t)b > 300 ? 300 : (int32_t)b < -300 ? -300 : (int32_t)b));
        FLOAT(FPFract32, fa - floor(fa));
        FLOAT(FPTrunc32, truncated(fa));
        FLOAT(FPCeil32, ceil(fa));
        FLOAT(FPRoundEven32, round_even(fa));
        FLOAT(FPFloor32, floor(fa));
        FLOAT(FPExp2, pow(2, fa));
        FLOAT(FPLog2, log(fa) / log(2));
        FLOAT(FPRecip32, 1 / fa);
        FLOAT(FPRecipSqrt32, 1 / sqrt(fa));
        FLOAT(FPSqrt, sqrt(fa));
        FLOAT(FPSin, sin(fa));
        FLOAT(FPCos, cos(fa));
        FLOAT(FPFrexpSig32, fraction_of(fa));
        FLOAT(CubeFaceIndex, cube_number(0, fa, fb, fc));
        FLOAT(CubeFaceCoordS, cube_number(1, fa, fb, fc));
        FLOAT(CubeFaceCoordT, cube_number(2, fa, fb, fc));
        FLOAT(CubeFaceMajorAxis, cube_number(3, fa, fb, fc));
        FLOAT(ConvertF32S32, (float)(int32_t)a);
        FLOAT(ConvertF32U32, (float)a);
        FLOAT(ConvertF32F64, da);
        DOUBLE(ConvertF64S32, (double)(int32_t)a);
        DOUBLE(ConvertF64U32, (double)a);
        DOUBLE(ConvertF64F32, (double)fa);
        DOUBLE(FPAdd64, da + db);
        DOUBLE(FPFma64, da * db + dc);
        DOUBLE(FPMin64, lesser(da, db));
        DOUBLE(FPMax64, greater(da, db));
        DOUBLE(FPTrunc64, truncated(da));
        DOUBLE(FPCeil64, ceil(da));
        DOUBLE(FPRoundEven64, round_even(da));
        DOUBLE(FPFloor64, floor(da));
        DOUBLE(FPFract64, da - floor(da));
        DOUBLE(FPRecip64, 1 / da);
        DOUBLE(FPRecipSqrt64, 1 / sqrt(da));
        DOUBLE(FPFrexpSig64, fraction_of(da));
        WORD(FPFrexpExp32, exponent_of(fa));
        WORD(FPFrexpExp64, exponent_of(da));
        WORD(SelectF32, a ? x[1].v[0] : x[2].v[0]);
        WORD(FPIsNan32, is_nan(a));
        WORD(FPIsInf32, is_infinite(a));
        WORD(FPIsNan64, da != da);
        WORD(FPIsInf64, da == da && da - da != 0);
        WORD(FPCmpClass32, (a ^ b * 5) >> 3 & 1);
        WORD(LogicalNot, !a);
        WORD(ConvertS32F32, to_int(fa));
        WORD(ConvertU32F32, to_unsigned(fa));
        WORD(ConvertS32F64, to_int(da));
        WORD(ConvertU16U32, a & 0xFFFF);
        WORD(ConvertU64U32, a);
        WORD(BitCastF16U16, a);
        WORD(ConvertF32F16, bits_of_half(a));
        WORD(PackUnorm2x16, to_norm(fa, 0) | to_norm(float_of(x[0].v[1]), 0) << 16);
        WORD(PackSnorm2x16, to_norm(fa, 1) | to_norm(float_of(x[0].v[1]), 1) << 16);
        WORD(IAdd64, x[0].v[0] + x[1].v[0]);
        WORD(IMul64, x[0].v[0] * x[1].v[0]);
        WORD(SMulHi, high_product(a, b, 1));
        WORD(UMulHi, high_product(a, b, 0));
        WORD(SMinTri32, least_int(a, least_int(b, c, 1), 1));
        WORD(UMinTri32, least_int(a, least_int(b, c, 0), 0));
        WORD(SMaxTri32, most_int(a, most_int(b, c, 1), 1));
        WORD(UMaxTri32, most_int(a, most_int(b, c, 0), 0));
        WORD(SMedTri32, middle_int(a, b, c, 1));
        WORD(UMedTri32, middle_int(a, b, c, 0));
        /* Of the lanes below this one, the wave's first: none */
        WORD(MaskedBitCount32, b);
        WORD(FindSMsb32, (uint32_t)highest_bit(a >> 31 ? (uint32_t)~a : a));
        COMPARE(LessThan, 1);
        COMPARE(Equal, 2);
        COMPARE(LessThanEqual, 3);
        COMPARE(GreaterThan, 4);
        COMPARE(NotEqual, 5);
        COMPARE(GreaterThanEqual, 6);
        WORD(IEqual64, x[0].v[0] == x[1].v[0]);
        COMPARE_64(SLessThan64, 1, 1);
        COMPARE_64(SLessThanEqual64, 3, 1);
        COMPARE_64(SGreaterThan64, 4, 1);
        COMPARE_64(SGreaterThanEqual64, 6, 1);
        COMPARE_64(ULessThan64, 1, 0);
        COMPARE_64(ULessThanEqual64, 3, 0);
        COMPARE_64(UGreaterThan64, 4, 0);
        COMPARE_64(UGreaterThanEqual64, 6, 0);
    default:
        return 0;
    }
#undef FLOAT
#undef DOUBLE
#undef WORD
#undef COMPARE
#undef COMPARE_64
}

/* --- The console --- */

/* An instruction as its code has it, on the registers */
typedef struct code {
    state_t* s;
    uint32_t src[3]; /* 9 bits each */
    uint32_t literal;
    uint32_t flags;    /* the long form's: neg 0-2, abs 3-5, clamp 6, op_sel 7-10, */
    uint32_t flags_hi; /* op_sel_hi 0-2, neg_hi 3-5 */
    uint32_t omod;
    uint32_t to;
    uint32_t mask_to;
    uint32_t mask_from; /* the carry's or the selection's */
} code_t;

#define NEGATED(c, i) ((c)->flags >> (i) & 1u)
#define ABSOLUTE(c, i) ((c)->flags >> (3 + (i)) & 1u)
#define CLAMPED(c) ((c)->flags >> 6 & 1u)
#define UPPER(c, i) ((c)->flags >> (7 + (i)) & 1u)

static uint32_t read_raw(const code_t* c, int i) {
    return read_32(c->s, c->src[i], c->literal);
}

static uint32_t with_sign(uint32_t bits, uint32_t is_absolute, uint32_t is_negated) {
    return (is_absolute ? bits & 0x7FFFFFFFu : bits) ^ (is_negated ? 0x80000000u : 0);
}

/* The uppermost bit changes the same way for whole numbers */
static uint32_t read_word(const code_t* c, int i) {
    return with_sign(read_raw(c, i), ABSOLUTE(c, i), NEGATED(c, i));
}

static float read_float(const code_t* c, int i) {
    return float_of(read_word(c, i));
}

static uint64_t read_wide(const code_t* c, int i, int is_float) {
    const uint32_t code = c->src[i];
    uint64_t value;

    if (code >= 193 && code <= 208) {
        value = ~(uint64_t)0 - (code - 193);
    } else if (code >= 240 && code <= 247) {
        value = wide_bits_of(constants[code - 240]);
    } else if (code == 255) {
        value = is_float ? (uint64_t)c->literal << 32 : c->literal;
    } else if (code >= 128 && code <= 192) {
        value = code - 128;
    } else {
        value = read_32(c->s, code, 0) | (uint64_t)read_32(c->s, code + 1, 0) << 32;
    }
    return (uint32_t)value |
           (uint64_t)with_sign((uint32_t)(value >> 32), ABSOLUTE(c, i), NEGATED(c, i)) << 32;
}

static double read_double(const code_t* c, int i) {
    return double_of(read_wide(c, i, 1));
}

static int is_register(uint32_t code) {
    return code < 128 || code >= 256;
}

static float read_half(const code_t* c, int i) {
    uint32_t bits = read_raw(c, i);

    if (is_register(c->src[i])) {
        bits = bits_of_half(UPPER(c, i) ? bits >> 16 : bits & 0xFFFF);
    }
    return float_of(with_sign(bits, ABSOLUTE(c, i), NEGATED(c, i)));
}

static uint32_t read_int16(const code_t* c, int i, int is_signed) {
    uint32_t bits = read_raw(c, i);

    if (is_register(c->src[i])) {
        bits = UPPER(c, i) ? bits >> 16 : bits & 0xFFFF;
        bits = is_signed ? (uint32_t)sign_extend(bits, 16) : bits;
    }
    return with_sign(bits, ABSOLUTE(c, i), NEGATED(c, i));
}

/* Of a packed instruction, the lower or the upper of its two */
static uint32_t read_part(const code_t* c, int i, int is_second, int* is_negated) {
    const uint32_t bits = read_raw(c, i);
    const uint32_t is_upper = is_second ? c->flags_hi >> i & 1 : UPPER(c, i);

    *is_negated = (int)(is_second ? c->flags_hi >> (3 + i) & 1 : NEGATED(c, i));
    return is_register(c->src[i]) ? (is_upper ? bits >> 16 : bits & 0xFFFF) | 0x80000000u
           : is_upper             ? 0
                                  : bits;
}

static float part_float(const code_t* c, int i, int is_second) {
    int is_negated;
    uint32_t bits = read_part(c, i, is_second, &is_negated);

    if (is_register(c->src[i])) {
        bits = bits_of_half(bits & 0xFFFF);
    }
    return float_of(with_sign(bits, 0, (uint32_t)is_negated));
}

static uint32_t part_int(const code_t* c, int i, int is_second, int is_signed) {
    int is_negated;
    uint32_t bits = read_part(c, i, is_second, &is_negated);

    if (is_register(c->src[i])) {
        bits = is_signed ? (uint32_t)sign_extend(bits & 0xFFFF, 16) : bits & 0xFFFF;
    }
    return is_negated ? 0u - bits : bits;
}

static float read_mixed(const code_t* c, int i) {
    uint32_t bits = read_raw(c, i);

    if (is_register(c->src[i]) && c->flags_hi >> i & 1) {
        bits = bits_of_half(UPPER(c, i) ? bits >> 16 : bits & 0xFFFF);
    }
    return float_of(with_sign(bits, c->flags_hi >> (3 + i) & 1, NEGATED(c, i)));
}

static const float scales[4] = {1.0f, 2.0f, 4.0f, 0.5f};

static void write_word(const code_t* c, uint32_t value) {
    c->s->vector[c->to] = value;
}

static void write_wide(const code_t* c, uint64_t value) {
    c->s->vector[c->to] = (uint32_t)value;
    c->s->vector[c->to + 1] = (uint32_t)(value >> 32);
}

static uint32_t changed(const code_t* c, uint32_t bits) {
    if (c->omod) {
        bits = number_bits(float_of(bits) * scales[c->omod]);
    }
    return CLAMPED(c) ? bits_of((float)clamped(float_of(bits), 0, 1)) : bits;
}

/* A result that is one of the operands as it is */
static void write_bits(const code_t* c, uint32_t bits) {
    write_word(c, changed(c, bits));
}

static void write_float(const code_t* c, double value) {
    write_bits(c, number_bits((float)value));
}

static void write_double(const code_t* c, double value) {
    value = double_of(number_wide_bits(value));
    if (c->omod) {
        value = double_of(number_wide_bits(value * scales[c->omod]));
    }
    write_wide(c, wide_bits_of(CLAMPED(c) ? clamped(value, 0, 1) : value));
}

static void write_part(const code_t* c, uint32_t half) {
    uint32_t* const to = &c->s->vector[c->to];

    *to = UPPER(c, 3) ? (*to & 0xFFFF) | half << 16 : (*to & 0xFFFF0000u) | (half & 0xFFFF);
}

static uint32_t clamped_16(const code_t* c, uint32_t value, int is_signed) {
    if (CLAMPED(c)) {
        value = is_signed ? least_int(most_int(value, (uint32_t)-32768, 1), 32767, 1)
                          : least_int(value, 0xFFFF, 0);
    }
    return value & 0xFFFF;
}

static void write_half(const code_t* c, double value) {
    write_part(c, half_of_bits(changed(c, number_bits((float)value))));
}

static void write_int16(const code_t* c, uint32_t value, int is_signed) {
    write_part(c, clamped_16(c, value, is_signed));
}

static void write_mask(const code_t* c, int condition) {
    if (c->mask_to == 106) {
        c->s->vcc[0] = (uint32_t)condition;
        c->s->vcc[1] = 0;
    } else {
        c->s->scalar[c->mask_to] = (uint32_t)condition;
        c->s->scalar[c->mask_to + 1] = 0;
    }
}

static uint32_t read_mask(const code_t* c) {
    return (c->mask_from == 106 ? c->s->vcc[0] : c->s->scalar[c->mask_from]) & 1;
}

static void run_clamped(const code_t* c, double value) {
    const double least = -3.4028234663852886e38;

    value = (float)value;
    if (value == value && value - value != 0) {
        value = value < 0 ? least : -least;
    }
    write_float(c, value);
}

static double legacy_product(const code_t* c) {
    const float a = read_float(c, 0);
    const float b = read_float(c, 1);

    return a == 0 || b == 0 ? 0 : (double)float_of(number_bits(a * b));
}

static uint32_t part_distance(const code_t* c, uint32_t bits) {
    const uint32_t a = read_word(c, 0);
    const uint32_t b = read_word(c, 1);
    const uint32_t mask = bits == 32 ? 0xFFFFFFFFu : (1u << bits) - 1;
    uint32_t sum = 0;
    uint32_t at;

    for (at = 0; at < 32; at += bits) {
        const uint32_t x = a >> at & mask;
        const uint32_t y = b >> at & mask;

        sum += x > y ? x - y : y - x;
    }
    return sum;
}

static uint32_t shifted_right(uint32_t value, uint32_t count) {
    return value >> 31 && count ? value >> count | ~(0xFFFFFFFFu >> count) : value >> count;
}

/* What of the carry was added is the same in all six */
static void run_add(const code_t* c, uint32_t a, uint32_t b, uint32_t before, int is_sub) {
    const uint64_t other = (uint64_t)b + before;

    write_word(c, is_sub ? a - (uint32_t)other : a + (uint32_t)other);
    write_mask(c, is_sub ? other > a : ((uint64_t)a + other) >> 32 != 0);
}

/* A packed instruction's two results */
static void write_floats(const code_t* c, const float* values) {
    code_t plain = *c;

    plain.omod = 0;
    write_word(c, half_of_bits(changed(&plain, number_bits(values[0]))) |
                      half_of_bits(changed(&plain, number_bits(values[1]))) << 16);
}

static int run_packed(const code_t* c, uint32_t opcode) {
    const int is_signed = opcode <= GCN_V_PK_MIN_I16;
    float floats[2];
    uint32_t words[2];
    int k;

    if (opcode >= GCN_V_MAD_MIX_F32) {
        const float value = float_of(number_bits(
            float_of(number_bits(read_mixed(c, 0) * read_mixed(c, 1))) + read_mixed(c, 2)));
        code_t to = *c;

        to.omod = 0;
        if (opcode == GCN_V_MAD_MIX_F32) {
            write_float(&to, value);
        } else {
            to.flags = (c->flags & 0x7F) | (opcode == GCN_V_MAD_MIXHI_F16 ? 1u << 10 : 0);
            write_half(&to, value);
        }
        return 1;
    }
    for (k = 0; k < 2; k++) {
        const int is_count = opcode == GCN_V_PK_LSHLREV_B16 || opcode == GCN_V_PK_LSHRREV_B16 ||
                             opcode == GCN_V_PK_ASHRREV_I16;
        const float fa = part_float(c, 0, k);
        const float fb = part_float(c, 1, k);
        const uint32_t a = part_int(c, 0, k, is_signed && !is_count);
        const uint32_t b = part_int(c, 1, k,
                                    is_count ? opcode == GCN_V_PK_ASHRREV_I16
                                             : is_signed && opcode != GCN_V_PK_MUL_LO_U16);

        switch (opcode) {
        case GCN_V_PK_ADD_F16:
            floats[k] = fa + fb;
            break;
        case GCN_V_PK_MUL_F16:
            floats[k] = fa * fb;
            break;
        case GCN_V_PK_MIN_F16:
            floats[k] = (float)lesser(fa, fb);
            break;
        case GCN_V_PK_MAX_F16:
            floats[k] = (float)greater(fa, fb);
            break;
        case GCN_V_PK_FMA_F16:
            floats[k] = fa * fb + part_float(c, 2, k);
            break;
        case GCN_V_PK_MUL_LO_U16:
            words[k] = part_int(c, 0, k, 0) * b;
            break;
        case GCN_V_PK_ADD_I16:
        case GCN_V_PK_ADD_U16:
            words[k] = a + b;
            break;
        case GCN_V_PK_SUB_I16:
        case GCN_V_PK_SUB_U16:
            words[k] = a - b;
            break;
        case GCN_V_PK_MIN_I16:
        case GCN_V_PK_MIN_U16:
            words[k] = least_int(a, b, is_signed);
            break;
        case GCN_V_PK_MAX_I16:
        case GCN_V_PK_MAX_U16:
            words[k] = most_int(a, b, is_signed);
            break;
        case GCN_V_PK_MAD_I16:
        case GCN_V_PK_MAD_U16:
            words[k] = a * b + part_int(c, 2, k, is_signed);
            break;
        case GCN_V_PK_LSHLREV_B16:
            words[k] = b << (a & 15);
            break;
        case GCN_V_PK_LSHRREV_B16:
            words[k] = b >> (a & 15);
            break;
        case GCN_V_PK_ASHRREV_I16:
            words[k] = shifted_right(b, a & 15);
            break;
        default:
            return 0;
        }
    }
    if (opcode >= GCN_V_PK_FMA_F16) {
        write_floats(c, floats);
    } else {
        const int clamps_signed = is_signed && opcode != GCN_V_PK_MUL_LO_U16 &&
                                  opcode != GCN_V_PK_LSHLREV_B16 && opcode != GCN_V_PK_LSHRREV_B16;

        write_word(c, clamped_16(c, words[0], clamps_signed) |
                          clamped_16(c, words[1], clamps_signed) << 16);
    }
    return 1;
}

static int run_compare(const code_t* c, uint32_t number) {
    const uint32_t row = number >> 5;
    uint32_t which = number & 15;
    int result;
    int order;

    if (number == 136 || number == 152) {
        result = (int)((read_word(c, 0) ^ read_word(c, 1) * 5) >> 3 & 1);
    } else {
        if (row < 4) {
            order = row & 1 ? order_of(read_double(c, 0), read_double(c, 1))
                            : order_of(read_float(c, 0), read_float(c, 1));
        } else if (which < 8) {
            order = row & 1 ? order_of_words(read_wide(c, 0, 0), read_wide(c, 1, 0), row < 6)
                            : order_of_words(row < 6 ? (uint64_t)(int64_t)(int32_t)read_word(c, 0)
                                                     : read_word(c, 0),
                                             row < 6 ? (uint64_t)(int64_t)(int32_t)read_word(c, 1)
                                                     : read_word(c, 1),
                                             row < 6);
        } else if (number >= 137 && number <= 142) {
            order = order_of((int32_t)read_int16(c, 0, 1), (int32_t)read_int16(c, 1, 1));
            which -= 8;
        } else if (number >= 169 && number <= 174) {
            order = order_of(read_int16(c, 0, 0), read_int16(c, 1, 0));
            which -= 8;
        } else if (number >= 200 && number <= 207) {
            order = order_of(read_half(c, 0), read_half(c, 1));
            which -= 8;
        } else {
            return 0;
        }
        /* The upper eight are the lower turned around: so where those are not */
        result = which < 8 ? which == 7 ? order != 2 : holds(order, which)
                           : which == 15 || !(which == 8 ? order != 2 : holds(order, 15 - which));
        if (which > 8 && which < 15) {
            static const uint8_t opposite[6] = {6, 5, 4, 3, 2, 1};

            result = !holds(order, opposite[which - 9]);
        }
    }
    if (number & 16) {
        result &= (int)c->s->exec;
        c->s->exec = (uint32_t)result;
    }
    write_mask(c, result);
    return 1;
}

static int run_vector(const code_t* c, uint32_t opcode) {
    state_t* const s = c->s;
    const uint32_t a = read_word(c, 0);
    const uint32_t b = read_word(c, 1);
    const uint32_t d = read_word(c, 2);
    const float fa = float_of(a);
    const float fb = float_of(b);
    const float fd = float_of(d);
    const double da = read_double(c, 0);
    const double db = read_double(c, 1);
    uint32_t i;

    if (opcode >= GCN_OP_MAP_VOPC && opcode < GCN_OP_MAP_VOPC + 248u) {
        return run_compare(c, opcode - GCN_OP_MAP_VOPC);
    }
    if (opcode >= GCN_V_PK_MAD_I16 && opcode <= GCN_V_MAD_MIXHI_F16) {
        return run_packed(c, opcode);
    }
#define IS(name, call)                                                                             \
    case GCN_V_##name:                                                                             \
        call;                                                                                      \
        return 1
#define F(name, value) IS(name, write_float(c, (float)(value)))
#define D(name, value) IS(name, write_double(c, value))
#define W(name, value) IS(name, write_word(c, value))
#define H(name, value) IS(name, write_half(c, (float)(value)))
#define PRODUCT(x, y) float_of(number_bits((x) * (y)))
    switch (opcode) {
        IS(NOP, (void)0);
        IS(CNDMASK_B32, write_bits(c, read_mask(c) ? b : a));
        IS(MOV_B32, write_bits(c, a));
        F(ADD_F32, fa + fb);
        F(SUB_F32, fa - fb);
        F(SUBREV_F32, fb - fa);
        F(MUL_F32, fa * fb);
        F(MUL_LEGACY_F32, legacy_product(c));
        F(MAC_LEGACY_F32, (float)legacy_product(c) + float_of(s->vector[c->to]));
        F(MAD_LEGACY_F32, (float)legacy_product(c) + fd);
        F(MAC_F32, PRODUCT(fa, fb) + float_of(s->vector[c->to]));
        F(MADMK_F32, PRODUCT(fa, float_of(c->literal)) + fb);
        F(MADAK_F32, PRODUCT(fa, fb) + float_of(c->literal));
        F(MAD_F32, PRODUCT(fa, fb) + fd);
        F(FMA_F32, fa * fb + fd);
        F(MIN_F32, lesser(fa, fb));
        F(MAX_F32, greater(fa, fb));
        IS(MIN_LEGACY_F32, write_bits(c, fa < fb ? a : b));
        IS(MAX_LEGACY_F32, write_bits(c, fa >= fb ? a : b));
        F(MIN3_F32, lesser(fa, lesser(fb, fd)));
        F(MAX3_F32, greater(fa, greater(fb, fd)));
        F(MED3_F32, middle(fa, fb, fd));
        F(LDEXP_F32, ldexp(fa, (int32_t)b > 300 ? 300 : (int32_t)b < -300 ? -300 : (int32_t)b));
        F(FRACT_F32, fa - floor(fa));
        F(TRUNC_F32, truncated(fa));
        F(CEIL_F32, ceil(fa));
        F(RNDNE_F32, round_even(fa));
        F(FLOOR_F32, floor(fa));
        F(EXP_F32, pow(2, fa));
        F(EXP_LEGACY_F32, pow(2, fa));
        F(LOG_F32, log(fa) / log(2));
        F(LOG_LEGACY_F32, log(fa) / log(2));
        IS(LOG_CLAMP_F32, run_clamped(c, log(fa) / log(2)));
        F(RCP_F32, 1 / fa);
        F(RCP_IFLAG_F32, 1 / fa);
        IS(RCP_CLAMP_F32, run_clamped(c, 1 / fa));
        IS(RCP_LEGACY_F32,
           write_bits(c, is_infinite(bits_of(1 / fa)) ? a & 0x80000000u : number_bits(1 / fa)));
        F(RSQ_F32, 1 / sqrt(fa));
        IS(RSQ_CLAMP_F32, run_clamped(c, 1 / sqrt(fa)));
        F(RSQ_LEGACY_F32, fa == 0              ? 0
                          : fa != fa || fa < 0 ? -3.4028234663852886e38
                                               : (double)(float)(1 / sqrt(fa)));
        F(SQRT_F32, sqrt(fa));
        F(SIN_F32, sin(fa));
        F(COS_F32, cos(fa));
        W(FREXP_EXP_I32_F32, exponent_of(fa));
        F(FREXP_MANT_F32, fraction_of(fa));
        F(CUBEID_F32, cube_number(0, fa, fb, fd));
        F(CUBESC_F32, cube_number(1, fa, fb, fd));
        F(CUBETC_F32, cube_number(2, fa, fb, fd));
        F(CUBEMA_F32, cube_number(3, fa, fb, fd));
        D(ADD_F64, da + db);
        D(MUL_F64, da * db);
        D(FMA_F64, da * db + read_double(c, 2));
        D(MIN_F64, lesser(da, db));
        D(MAX_F64, greater(da, db));
        D(TRUNC_F64, truncated(da));
        D(CEIL_F64, ceil(da));
        D(RNDNE_F64, round_even(da));
        D(FLOOR_F64, floor(da));
        D(FRACT_F64, da - floor(da));
        D(RCP_F64, 1 / da);
        D(RSQ_F64, 1 / sqrt(da));
        W(FREXP_EXP_I32_F64, exponent_of(da));
        D(FREXP_MANT_F64, fraction_of(da));
        W(CVT_I32_F64, to_int(da));
        D(CVT_F64_I32, (double)(int32_t)a);
        D(CVT_F64_U32, (double)a);
        F(CVT_F32_I32, (float)(int32_t)a);
        F(CVT_F32_U32, (float)a);
        W(CVT_U32_F32, to_unsigned(fa));
        W(CVT_I32_F32, to_int(fa));
        F(CVT_F32_F64, da);
        D(CVT_F64_F32, fa);
        W(CVT_F16_F32, half_of_bits(a));
        IS(CVT_F32_F16, write_bits(c, bits_of_half(a & 0xFFFF)));
        W(CVT_RPI_I32_F32, to_int(floor(fa + 0.5f)));
        W(CVT_FLR_I32_F32, to_int(floor(fa)));
        F(CVT_OFF_F32_I4, (float)sign_extend(a, 4) / 16);
        F(CVT_F32_UBYTE0, a & 255);
        F(CVT_F32_UBYTE1, a >> 8 & 255);
        F(CVT_F32_UBYTE2, a >> 16 & 255);
        F(CVT_F32_UBYTE3, a >> 24);
        W(CVT_PKNORM_U16_F32, to_norm(fa, 0) | to_norm(fb, 0) << 16);
        W(CVT_PKNORM_I16_F32, to_norm(fa, 1) | to_norm(fb, 1) << 16);
        W(CVT_PKRTZ_F16_F32, half_of_bits(a) | half_of_bits(b) << 16);
        W(CVT_PK_U16_U32, (a & 0xFFFF) | b << 16);
        W(CVT_PK_I16_I32, (a & 0xFFFF) | b << 16);
        W(CVT_PK_U8_F32, (d & ~(255u << (b & 3) * 8)) | to_unsigned(clamped(round_even(fa), 0, 255))
                                                            << (b & 3) * 8);
        IS(ADD_I32, run_add(c, a, b, 0, 0));
        IS(SUB_I32, run_add(c, a, b, 0, 1));
        IS(SUBREV_I32, run_add(c, b, a, 0, 1));
        IS(ADDC_U32, run_add(c, a, b, read_mask(c), 0));
        IS(SUBB_U32, run_add(c, a, b, read_mask(c), 1));
        IS(SUBBREV_U32, run_add(c, b, a, read_mask(c), 1));
        W(MUL_LO_U32, a * b);
        W(MUL_LO_I32, a * b);
        W(MUL_HI_U32, (uint32_t)high_product(a, b, 0));
        W(MUL_HI_I32, (uint32_t)high_product(a, b, 1));
        W(MUL_I32_I24, (uint32_t)(sign_extend(a, 24) * sign_extend(b, 24)));
        W(MUL_U32_U24, (a & 0xFFFFFF) * (b & 0xFFFFFF));
        W(MUL_HI_I32_I24, (uint32_t)((uint64_t)(sign_extend(a, 24) * sign_extend(b, 24)) >> 32));
        W(MUL_HI_U32_U24, (uint32_t)((uint64_t)(a & 0xFFFFFF) * (b & 0xFFFFFF) >> 32));
        W(MAD_I32_I24, (uint32_t)(sign_extend(a, 24) * sign_extend(b, 24)) + d);
        W(MAD_U32_U24, (a & 0xFFFFFF) * (b & 0xFFFFFF) + d);
        W(MIN_I32, least_int(a, b, 1));
        W(MAX_I32, most_int(a, b, 1));
        W(MIN_U32, least_int(a, b, 0));
        W(MAX_U32, most_int(a, b, 0));
        W(MIN3_I32, least_int(a, least_int(b, d, 1), 1));
        W(MIN3_U32, least_int(a, least_int(b, d, 0), 0));
        W(MAX3_I32, most_int(a, most_int(b, d, 1), 1));
        W(MAX3_U32, most_int(a, most_int(b, d, 0), 0));
        W(MED3_I32, middle_int(a, b, d, 1));
        W(MED3_U32, middle_int(a, b, d, 0));
        W(SAD_U32, part_distance(c, 32) + d);
        W(SAD_U16, part_distance(c, 16) + d);
        W(SAD_U8, part_distance(c, 8) + d);
        W(SAD_HI_U8, (part_distance(c, 8) << 16) + d);
        W(ADD3_U32, a + b + d);
        W(AND_B32, a & b);
        W(OR_B32, a | b);
        W(XOR_B32, a ^ b);
        W(NOT_B32, ~a);
        W(BFREV_B32, reversed(a));
        W(FFBL_B32, (uint32_t)lowest_bit(a));
        W(LSHR_B32, a >> (b & 31));
        W(LSHRREV_B32, b >> (a & 31));
        W(ASHR_I32, shifted_right(a, b & 31));
        W(ASHRREV_I32, shifted_right(b, a & 31));
        W(LSHL_B32, a << (b & 31));
        W(LSHLREV_B32, b << (a & 31));
        IS(LSHR_B64, write_wide(c, read_wide(c, 0, 0) >> (b & 63)));
        IS(LSHL_B64, write_wide(c, read_wide(c, 0, 0) << (b & 63)));
        W(BFM_B32, ((1u << (a & 31)) - 1) << (b & 31));
        W(BFI_B32, (a & b) | (~a & d));
        W(ALIGNBIT_B32, (uint32_t)(((uint64_t)a << 32 | b) >> (d & 31)));
        W(ALIGNBYTE_B32, (uint32_t)(((uint64_t)a << 32 | b) >> (d & 3) * 8));
        W(LSHL_ADD_U32, (a << (b & 31)) + d);
        W(ADD_LSHL_U32, (a + b) << (d & 31));
        W(LSHL_OR_B32, a << (b & 31) | d);
        W(AND_OR_B32, (a & b) | d);
        W(OR3_B32, a | b | d);
        W(BCNT_U32_B32, count_ones(a) + b);
        W(MBCNT_LO_U32_B32, b);
        W(MBCNT_HI_U32_B32, b);
        H(ADD_F16, read_half(c, 0) + read_half(c, 1));
        H(SUB_F16, read_half(c, 0) - read_half(c, 1));
        H(SUBREV_F16, read_half(c, 1) - read_half(c, 0));
        H(MUL_F16, read_half(c, 0) * read_half(c, 1));
        H(MAX_F16, greater(read_half(c, 0), read_half(c, 1)));
        H(MIN_F16, lesser(read_half(c, 0), read_half(c, 1)));
        H(RCP_F16, 1 / read_half(c, 0));
        H(SQRT_F16, sqrt(read_half(c, 0)));
        H(MIN3_F16, lesser(read_half(c, 0), lesser(read_half(c, 1), read_half(c, 2))));
        H(MAX3_F16, greater(read_half(c, 0), greater(read_half(c, 1), read_half(c, 2))));
        H(MED3_F16, middle(read_half(c, 0), read_half(c, 1), read_half(c, 2)));
        H(MAD_F16, PRODUCT(read_half(c, 0), read_half(c, 1)) + read_half(c, 2));
        IS(MAD_I16,
           write_int16(c, read_int16(c, 0, 1) * read_int16(c, 1, 1) + read_int16(c, 2, 1), 1));
        IS(ADD_NC_U16, write_int16(c, read_int16(c, 0, 0) + read_int16(c, 1, 0), 0));
        IS(ADD_NC_I16, write_int16(c, read_int16(c, 0, 1) + read_int16(c, 1, 1), 1));
        IS(SUB_NC_I16, write_int16(c, read_int16(c, 0, 1) - read_int16(c, 1, 1), 1));
        IS(LSHLREV_B16, write_int16(c, read_int16(c, 1, 0) << (read_int16(c, 0, 0) & 15), 0));
        IS(LSHRREV_B16, write_int16(c, read_int16(c, 1, 0) >> (read_int16(c, 0, 0) & 15), 0));
        IS(ASHRREV_I16,
           write_int16(c, shifted_right(read_int16(c, 1, 1), read_int16(c, 0, 0) & 15), 1));
    case GCN_V_LDEXP_F16: {
        const int32_t power = (int32_t)read_int16(c, 1, 1);

        write_half(c, (float)ldexp(read_half(c, 0), power > 300    ? 300
                                                    : power < -300 ? -300
                                                                   : power));
        return 1;
    }
    case GCN_V_FFBH_U32:
    case GCN_V_FFBH_I32: {
        const uint32_t passed = opcode == GCN_V_FFBH_I32 ? a >> 31 : 0;

        for (i = 0; i < 32 && (a >> (31 - i) & 1) == passed; i++) {
        }
        write_word(c, i < 32 ? i : 0xFFFFFFFFu);
        return 1;
    }
    case GCN_V_BFE_U32:
    case GCN_V_BFE_I32: {
        const uint32_t first = b & 31;
        uint32_t count = d & 31;

        if (first + count > 32) {
            count = 32 - first;
        }
        write_word(c, (uint32_t)field_of(a, first, count, opcode == GCN_V_BFE_I32));
        return 1;
    }
    case GCN_V_ASHR_I64: {
        const uint64_t value = read_wide(c, 0, 0);
        const uint32_t count = b & 63;

        write_wide(c, count && value >> 63 ? value >> count | ~(~(uint64_t)0 >> count)
                                           : value >> count);
        return 1;
    }
    case GCN_V_MAD_U64_U32: {
        const uint64_t product = (uint64_t)a * b;
        const uint64_t sum = product + read_wide(c, 2, 0);

        write_wide(c, sum);
        write_mask(c, sum < product);
        return 1;
    }
    case GCN_V_MOVRELS_B32:
    case GCN_V_MOVRELSD_B32: {
        const uint32_t from = s->m0 < 100 ? c->src[0] - 256 + s->m0 : 100;

        i = s->vector[from < VECTORS_IN_USE ? from : 0];
        if (opcode == GCN_V_MOVRELS_B32) {
            write_word(c, i);
        } else if (s->m0 < 100 && c->to + s->m0 < VECTORS_IN_USE) {
            s->vector[c->to + s->m0] = i;
        }
        return 1;
    }
    case GCN_V_MOVRELD_B32:
        if (s->m0 < 100 && c->to + s->m0 < VECTORS_IN_USE) {
            s->vector[c->to + s->m0] = a;
        }
        return 1;
    default:
        return 0;
    }
#undef IS
#undef F
#undef D
#undef W
#undef H
#undef PRODUCT
}

/* --- Code --- */

typedef struct opcode_name {
    const char* name;
    const char* map;
    uint16_t opcode;
    uint16_t number;
} opcode_name_t;

#define NAMED(name, map, number) {#name, #map, (uint16_t)(GCN_OP_MAP_##map + (number)), number},
static const opcode_name_t opcodes[] = {GCN_OPCODES(NAMED)};
#undef NAMED

static int is_decoded(const uint32_t* words, gcn_inst_t* inst) {
    is_refusing = 1;
    if (setjmp(refused)) {
        is_refusing = 0;
        return 0;
    }
    gcn_decode(words, words + 2, inst);
    is_refusing = 0;
    return 1;
}

/* A word that is a float of some size more often than not */
static uint32_t random_word(void) {
    static const uint32_t edges[8] = {0,           0x80000000u, 0x7F800000u, 0xFF800000u,
                                      0x7FC01234u, 0x3F800000u, 0x7F7FFFFFu, 0x00800000u};

    switch (next_random() % 6) {
    case 0:
        return edges[next_random() & 7];
    case 1:
        return interesting();
    case 2:
        /* Two halves */
        return (0x3000 + next_random() % 0x2000) | (0xB000 + next_random() % 0x2000) << 16;
    default:
        return bits_of((float)((int)(next_random() % 20001) - 10000) / 64.0f);
    }
}

static uint32_t random_source(int is_scalar_too) {
    switch (next_random() % 6) {
    case 0:
        return 128 + next_random() % 81;
    case 1:
        return 240 + next_random() % 8;
    case 2:
        return is_scalar_too ? next_random() % 24 : 256 + next_random() % (VECTORS_IN_USE - 1);
    default:
        return 256 + next_random() % (VECTORS_IN_USE - 1);
    }
}

static int is_same_but_nan(const state_t* made, const state_t* should, const char* name,
                           const uint32_t* words) {
    const uint32_t* const x = (const uint32_t*)made;
    const uint32_t* const y = (const uint32_t*)should;
    uint32_t i;

    for (i = 0; i < sizeof(state_t) / 4; i++) {
        if (x[i] != y[i]) {
            if (failures++ < 12) {
                printf("gcn_vector_test: %s (%08x %08x): word %u is %08x, not %08x\n", name,
                       words[0], words[1], i, x[i], y[i]);
            }
            return 0;
        }
    }
    return 1;
}

/* 1 if it was translated, 0 if not, -1 if there is no such code */
static int try_code(const opcode_name_t* which, int is_long) {
    static state_t state;
    static state_t wanted;
    const uint32_t opcode = which->opcode;
    const uint32_t number = which->number;
    const int is_packed = !strcmp(which->map, "VOP3P");
    const int is_compare = !strcmp(which->map, "VOPC");
    const int is_vop1 = !strcmp(which->map, "VOP1");
    const int has_constant = opcode == GCN_V_MADMK_F32 || opcode == GCN_V_MADAK_F32;
    const int has_carry = opcode >= GCN_V_ADD_I32 && opcode <= GCN_V_SUBBREV_U32;
    const int has_mask = has_carry || opcode == GCN_V_MAD_U64_U32;
    const int takes_mask =
        opcode == GCN_V_CNDMASK_B32 || (opcode >= GCN_V_ADDC_U32 && opcode <= GCN_V_SUBBREV_U32);
    gcn_inst_t inst;
    code_t code;
    uint32_t words[2];
    uint32_t i;
    int was_translated;
    int is_known;

    memset(&code, 0, sizeof(code));
    memset(&inst, 0, sizeof(inst));
    code.s = &wanted;
    code.to = next_random() % (VECTORS_IN_USE - 1);
    code.mask_to = code.mask_from = 106;
    code.literal = random_word();
    for (i = 0; i < 3; i++) {
        code.src[i] = random_source(is_long || i == 0);
    }
    if (is_long) {
        const uint32_t encoded = is_compare                    ? number
                                 : !strcmp(which->map, "VOP2") ? number + 256
                                 : is_vop1                     ? number + 384
                                                               : number;

        code.flags = next_random() & 0x7FF;
        code.omod = next_random() & 3;
        if (takes_mask) {
            code.mask_from = code.src[2] = next_random() % 24;
        }
        if (is_packed) {
            code.flags_hi = next_random() & 0x3F;
            code.flags &= 0x7u | 1u << 6 | 7u << 7;
            code.omod = 0;
            words[0] = 0x33u << 26 | number << 16 | CLAMPED(&code) << 15 |
                       (code.flags_hi >> 2 & 1) << 14 | (code.flags >> 7 & 7) << 11 |
                       (code.flags_hi >> 3 & 7) << 8 | code.to;
            words[1] = (code.flags_hi & 3) << 27;
        } else {
            words[0] = 0x34u << 26 | (encoded & 511) << 17 | encoded >> 9 << 16 |
                       (code.flags >> 7 & 15) << 12 | CLAMPED(&code) << 11 |
                       (code.flags >> 3 & 7) << 8 | code.to;
            words[1] = code.omod << 27;
            if (has_mask) {
                /* Its register is where the others have abs, clamp and op_sel */
                code.mask_to = next_random() % 24;
                words[0] = 0x34u << 26 | (encoded & 511) << 17 | encoded >> 9 << 16 |
                           code.mask_to << 8 | code.to;
                code.flags = (code.flags & 7) | (code.mask_to >> 4 & 7) << 7;
            }
            if (is_compare) {
                code.mask_to = code.to = next_random() % 24;
                words[0] = (words[0] & ~255u) | code.to;
            }
        }
        words[1] |= code.src[0] | code.src[1] << 9 | code.src[2] << 18 | (code.flags & 7) << 29;
    } else {
        code.src[1] = 256 + next_random() % (VECTORS_IN_USE - 1);
        code.src[2] = 128;
        if (has_constant || next_random() % 4 == 0) {
            code.src[0] = has_constant && next_random() & 1 ? code.src[0] : 255;
        }
        words[0] = is_vop1 ? 0x3Fu << 25 | code.to << 17 | number << 9 | code.src[0]
                   : is_compare
                       ? 0x3Eu << 25 | number << 17 | (code.src[1] - 256) << 9 | code.src[0]
                       : number << 25 | code.to << 17 | (code.src[1] - 256) << 9 | code.src[0];
        words[1] = code.literal;
    }
    if (opcode == GCN_V_MOVRELS_B32 || opcode == GCN_V_MOVRELSD_B32) {
        code.src[0] = 256 + next_random() % VECTORS_IN_USE;
        words[is_long] = (words[is_long] & ~511u) | code.src[0];
    }
    if (!is_decoded(words, &inst) || inst.category != GCN_CATEGORY_VECTOR_ALU) {
        return -1;
    }
    if (inst.opcode != opcode) {
        printf("gcn_vector_test: %s was decoded as %u\n", which->name, inst.opcode);
        exit(1);
    }
    start();
    fill(&state);
    for (i = 0; i < NUM_VECTOR; i++) {
        state.vector[i] = random_word();
    }
    for (i = 0; i < 26; i++) {
        state.scalar[i] = random_word();
    }
    if (next_random() & 1) {
        /* Doubles worth the name, of odd registers and of even */
        const uint32_t first = next_random() & 1;

        for (i = first; i + 1 < NUM_VECTOR; i += 2) {
            const uint64_t bits =
                wide_bits_of((double)((int)(next_random() % 20001) - 10000) / 64.0);

            state.vector[i] = (uint32_t)bits;
            state.vector[i + 1] = (uint32_t)(bits >> 32);
        }
    }
    state.m0 = next_random() % 30;
    wanted = state;
    translator.vector_count = VECTORS_IN_USE;
    translator.has_float16 = (int)(next_random() & 1);
    was_translated = gcn_translate_vector(&translator, &inst);
    is_known = run_vector(&code, opcode);
    if (was_translated != is_known) {
        if (failures++ < 12) {
            printf("gcn_vector_test: %s is%s translated\n", which->name,
                   was_translated ? "" : " not");
        }
        return 0;
    }
    run_block(&state);
    is_same_but_nan(&state, &wanted, which->name, words);
    return is_known;
}

int main(void) {
    uint32_t known = 0;
    size_t i;

    for (i = 0; i < sizeof(opcodes) / sizeof(opcodes[0]); i++) {
        const opcode_name_t* const which = &opcodes[i];
        const int is_only_long = !strcmp(which->map, "VOP3") || !strcmp(which->map, "VOP3P");
        int answer = -1;
        int round;

        if ((strcmp(which->map, "VOP1") && strcmp(which->map, "VOP2") &&
             strcmp(which->map, "VOPC") && !is_only_long) ||
            strstr(which->name, "LANE_B32")) {
            continue;
        }
        for (round = 0; round < 3000 && failures < 12; round++) {
            const int is_constant =
                which->opcode == GCN_V_MADMK_F32 || which->opcode == GCN_V_MADAK_F32;
            const int is_long = is_only_long || (round & 1 && !is_constant);
            const int now = try_code(which, is_long);

            if (now >= 0) {
                answer = now;
            }
        }
        known += answer == 1;
        if (answer == 0 && !failures) {
            printf("gcn_vector_test: there is no %s\n", which->name);
        }
    }
    ir_inst_pool_free(&pool);
    if (failures) {
        printf("gcn_vector_test: %d failed\n", failures);
        return 1;
    }
    printf("gcn_vector_test: ok, %u instructions as the console's\n", known);
    return 0;
}
