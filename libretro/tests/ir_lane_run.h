/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* For the tests of the shader translator: what it made of an instruction, run for one lane of a
 * wave on registers of random contents. A test has OTHER_OPS defined before for the instructions
 * that are not here: (inst, operands, result, state), 0 if it does not know it either; or else
 * a function run_other; and TEST_NAME. */

#ifndef SHADPS4_LIBRETRO_TESTS_IR_LANE_RUN_H
#define SHADPS4_LIBRETRO_TESTS_IR_LANE_RUN_H

#include <math.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common/c_bridge.h"
#include "shader_recompiler/frontend/translate/gcn_translate.h"
#include "shader_recompiler/ir/ir_names.h"

#define NUM_SCALAR 104
#define NUM_VECTOR 24
#define MAX_INSTS 512
#define NEXT_ADDRESS 0x1234u

typedef struct state {
    uint32_t scalar[NUM_SCALAR];
    uint32_t vector[NUM_VECTOR];
    uint32_t vcc[2];
    uint32_t m0;
    uint32_t scc;
    uint32_t exec;
    char events[16]; /* what else was done */
} state_t;

typedef struct result {
    uint64_t v[4];
} result_t;

#ifndef OTHER_OPS
static int run_other(const ir_inst_t* inst, const result_t* x, result_t* out, state_t* state);
#define OTHER_OPS run_other
#endif

static ir_inst_pool_t pool;
static ir_block_t* block;
static gcn_translator_t translator;
static uint32_t random_state = 77;
static int failures;
static int is_refusing;
static jmp_buf refused;

void c_unreachable(const char* file, int line, const char* func, const char* msg) {
    if (is_refusing) {
        longjmp(refused, 1);
    }
    printf(TEST_NAME ": %s:%d: %s: %s\n", file, line, func, msg);
    exit(1);
}

void c_assert_fail(const char* file, int line, const char* func, const char* msg) {
    c_unreachable(file, line, func, msg);
}

void c_log(enum c_log_class log_class, enum c_log_level level, const char* func, const char* fmt,
           ...) {
    (void)log_class;
    (void)level;
    (void)func;
    (void)fmt;
}

static uint32_t next_random(void) {
    random_state ^= random_state << 13;
    random_state ^= random_state >> 17;
    random_state ^= random_state << 5;
    return random_state * 0x9E3779B1u ^ random_state >> 15;
}

/* A word such as finds mistakes: often small, all ones, one bit, or near a sign's edge */
static uint32_t interesting(void) {
    const uint32_t word = next_random();

    switch (next_random() % 9) {
    case 0:
        return 0;
    case 1:
        return 0xFFFFFFFFu;
    case 2:
        return 1u << (word & 31);
    case 3:
        return word & 63;
    case 4:
        return 0x7FFFFFFFu + (word & 3);
    case 5:
        return word & 0xFFFF;
    default:
        return word;
    }
}

/* --- Numbers --- */

static float float_of(uint64_t bits) {
    const uint32_t word = (uint32_t)bits;
    float number;

    memcpy(&number, &word, 4);
    return number;
}

static uint32_t bits_of(float number) {
    uint32_t bits;

    memcpy(&bits, &number, 4);
    return bits;
}

static double double_of(uint64_t bits) {
    double number;

    memcpy(&number, &bits, 8);
    return number;
}

static uint64_t wide_bits_of(double number) {
    uint64_t bits;

    memcpy(&bits, &number, 8);
    return bits;
}

/* What is worked out: where that is no number, always the same one of them */
static uint32_t number_bits(float number) {
    return number == number ? bits_of(number) : 0x7FC00000u;
}

static uint64_t number_wide_bits(double number) {
    return number == number ? wide_bits_of(number) : (uint64_t)0x7FF80000u << 32;
}

static uint32_t bits_of_half(uint32_t half) {
    const uint32_t sign = (half & 0x8000u) << 16;
    const uint32_t exponent = half >> 10 & 31;
    const uint32_t mantissa = half & 0x3FF;

    if (exponent == 31) {
        return sign | 0x7F800000u | mantissa << 13;
    }
    return sign | bits_of(exponent ? (float)ldexp(1024 + mantissa, (int)exponent - 25)
                                   : (float)ldexp(mantissa, -24));
}

/* Towards zero, and what is too great or no number as such */
static uint32_t half_of_bits(uint32_t bits) {
    const uint32_t sign = bits >> 16 & 0x8000u;
    const int exponent = (int)(bits >> 23 & 255) - 112;
    const uint32_t mantissa = bits >> 13 & 0x3FF;

    if (exponent >= 31) {
        return sign | 0x7C00u | ((bits & 0x7FFFFFFFu) > 0x7F800000u ? 0x200u : 0);
    }
    return exponent <= 0 ? sign : sign | (uint32_t)exponent << 10 | mantissa;
}

static int64_t sign_extend(uint64_t value, unsigned bits) {
    const uint64_t sign = (uint64_t)1 << (bits - 1);

    value &= sign | (sign - 1);
    return (int64_t)((value ^ sign) - sign);
}

static uint64_t field_of(uint64_t value, uint32_t first, uint32_t count, int is_signed) {
#ifdef FIELDS_ARE_CUT
    /* As GPUs do it, though SPIR-V does not say so */
    count = first + count > 32 ? 32 - first : count;
#endif
    if (first + count > 32) {
        printf(TEST_NAME ": bits %u to %u of a word\n", first, first + count);
        failures++;
        return 0;
    }
    if (!count) {
        return 0;
    }
    value = value >> first & (((uint64_t)1 << count) - 1);
    return is_signed ? (uint32_t)sign_extend(value, count) : value;
}

static uint32_t loaded(const uint64_t* base, uint32_t words, uint32_t offset) {
    uint32_t sum = offset * 0x01000193u;
    uint32_t i;

    for (i = 0; i < words; i++) {
        sum = (sum ^ (uint32_t)base[i]) * 0x01000193u;
    }
    return sum ^ words;
}

/* --- What was made, run --- */

static uint64_t whole_absolute(uint32_t value) {
    return value & 0x80000000u ? 0u - value : value;
}

static void event(state_t* state, char what) {
    const size_t length = strlen(state->events);

    if (length + 1 < sizeof(state->events)) {
        state->events[length] = what;
        state->events[length + 1] = 0;
    }
}

static void check_register(uint64_t number, uint32_t count) {
    if (number >= count) {
        printf(TEST_NAME ": register %u of %u\n", (unsigned)number, count);
        exit(1);
    }
}

static int highest_bit(uint64_t value) {
    int at = 63;

    while (at >= 0 && !(value >> at & 1)) {
        at--;
    }
    return at;
}

static int lowest_bit(uint64_t value) {
    int at = 0;

    while (at < 64 && !(value >> at & 1)) {
        at++;
    }
    return at < 64 ? at : -1;
}

static uint32_t count_ones(uint64_t value) {
    uint32_t count = 0;

    for (; value; value &= value - 1) {
        count++;
    }
    return count;
}

static uint32_t reversed(uint32_t value) {
    uint32_t result = 0;
    int i;

    for (i = 0; i < 32; i++) {
        result |= (value >> i & 1) << (31 - i);
    }
    return result;
}

static double clamped(double value, double least, double most) {
    return value > least ? value < most ? value : most : least;
}

static void run_inst(const ir_inst_t* inst, state_t* state, result_t* out, const result_t* all) {
    result_t x[6];
    uint32_t a;
    uint32_t b;
    uint32_t i;

    memset(x, 0, sizeof(x));
    memset(out, 0, sizeof(*out));
    for (i = 0; i < inst->num_args; i++) {
        const ir_value_t value = ir_arg_value(inst, i);

        if (value.value_type == IR_VALUE_INST) {
            x[i] = all[ir_value_inst(value)->definition];
        } else {
            x[i].v[0] = value.value_bits;
        }
    }
    a = (uint32_t)x[0].v[0];
    b = (uint32_t)x[1].v[0];
#define IS(name, value)                                                                            \
    case DXIL_IR_OP_##name:                                                                        \
        out->v[0] = (value);                                                                       \
        break
    switch (inst->op) {
    case DXIL_IR_OP_GetScalarRegister:
        check_register(x[0].v[0], NUM_SCALAR);
        out->v[0] = state->scalar[a];
        break;
    case DXIL_IR_OP_SetScalarRegister:
        check_register(x[0].v[0], NUM_SCALAR);
        state->scalar[a] = b;
        break;
    case DXIL_IR_OP_GetVectorRegister:
        check_register(x[0].v[0], NUM_VECTOR);
        out->v[0] = state->vector[a];
        break;
    case DXIL_IR_OP_SetVectorRegister:
        check_register(x[0].v[0], NUM_VECTOR);
        state->vector[a] = b;
        break;
        IS(GetVccLo, state->vcc[0]);
        IS(GetVccHi, state->vcc[1]);
        IS(GetM0, state->m0);
        IS(GetScc, state->scc);
        IS(GetExec, state->exec);
        IS(SetVccLo, state->vcc[0] = a);
        IS(SetVccHi, state->vcc[1] = a);
        IS(SetM0, state->m0 = a);
        IS(SetScc, state->scc = a);
        IS(SetExec, state->exec = a);
        /* This is the wave's first lane, and its only one */
        IS(Ballot, a & 1);
        IS(InverseBallot, a & 1);
        IS(BallotFindLsb, (uint32_t)lowest_bit(x[0].v[0]));
        IS(BitCastF32U32, a);
        IS(BitCastU32F32, a);
        IS(BitCastU16F16, a);
        IS(ConvertU32U16, a & 0xFFFF);
        IS(ConvertF16F32, half_of_bits(a));
    case DXIL_IR_OP_UnpackUint2x32:
    case DXIL_IR_OP_UnpackDouble2x32:
        out->v[0] = a;
        out->v[1] = x[0].v[0] >> 32;
        break;
        IS(PackUint2x32, x[0].v[0] | x[0].v[1] << 32);
        IS(PackDouble2x32, x[0].v[0] | x[0].v[1] << 32);
    case DXIL_IR_OP_UnpackHalf2x16:
        out->v[0] = bits_of_half(a & 0xFFFF);
        out->v[1] = bits_of_half(a >> 16);
        break;
        IS(PackHalf2x16, half_of_bits(a) | half_of_bits((uint32_t)x[0].v[1]) << 16);
    case DXIL_IR_OP_CompositeConstructU32x2:
    case DXIL_IR_OP_CompositeConstructU32x4:
    case DXIL_IR_OP_CompositeConstructF32x2:
        for (i = 0; i < inst->num_args; i++) {
            out->v[i] = x[i].v[0];
        }
        break;
        IS(CompositeExtractU32x2, x[0].v[b]);
        IS(CompositeExtractF32x2, x[0].v[b]);
        IS(SelectU32, a ? b : x[2].v[0]);
        IS(SelectU64, a ? x[1].v[0] : x[2].v[0]);
        IS(IAdd32, a + b);
        IS(ISub32, a - b);
        IS(ISub64, x[0].v[0] - x[1].v[0]);
        IS(IMul32, a * b);
        IS(INeg32, 0u - a);
        IS(IAbs32, whole_absolute(a));
        IS(SMin32, (int32_t)a < (int32_t)b ? a : b);
        IS(SMax32, (int32_t)a > (int32_t)b ? a : b);
        IS(UMin32, a < b ? a : b);
        IS(UMax32, a > b ? a : b);
        IS(SClamp32,
           (int32_t)a<(int32_t)b ? b : (int32_t)a>(int32_t)(uint32_t) x[2].v[0] ? x[2].v[0] : a);
        IS(IEqual32, a == b);
        IS(INotEqual32, a != b);
        IS(INotEqual64, x[0].v[0] != x[1].v[0]);
        IS(ULessThan32, a < b);
        IS(ULessThanEqual32, a <= b);
        IS(UGreaterThan32, a > b);
        IS(UGreaterThanEqual32, a >= b);
        IS(SLessThan32, (int32_t)a < (int32_t)b);
        IS(SLessThanEqual32, (int32_t)a <= (int32_t)b);
        IS(SGreaterThan32, (int32_t)a > (int32_t)b);
        IS(SGreaterThanEqual32, (int32_t)a >= (int32_t)b);
        IS(LogicalAnd, a & b);
        IS(LogicalOr, a | b);
        IS(BitwiseAnd32, a & b);
        IS(BitwiseAnd64, x[0].v[0] & x[1].v[0]);
        IS(BitwiseOr32, a | b);
        IS(BitwiseOr64, x[0].v[0] | x[1].v[0]);
        IS(BitwiseXor32, a ^ b);
        IS(BitwiseXor64, x[0].v[0] ^ x[1].v[0]);
        IS(BitwiseNot32, ~a);
        IS(BitwiseNot64, ~x[0].v[0]);
        IS(BitFieldUExtract, field_of(a, b, (uint32_t)x[2].v[0], 0));
        IS(BitFieldSExtract, field_of(a, b, (uint32_t)x[2].v[0], 1));
    case DXIL_IR_OP_BitFieldInsert32:
    case DXIL_IR_OP_BitFieldInsert64: {
        const uint64_t mask = (((uint64_t)1 << x[3].v[0]) - 1) << x[2].v[0];

        out->v[0] = (x[0].v[0] & ~mask) | (x[1].v[0] << x[2].v[0] & mask);
        break;
    }
        IS(BitReverse32, reversed(a));
        IS(BitCount32, count_ones(a));
        IS(BitCount64, count_ones(x[0].v[0]));
        IS(FindILsb32, (uint32_t)lowest_bit(a));
        IS(FindUMsb32, (uint32_t)highest_bit(a));
        IS(FindUMsb64, (uint32_t)highest_bit(x[0].v[0]));
    case DXIL_IR_OP_ShiftLeftLogical32:
    case DXIL_IR_OP_ShiftRightLogical32:
    case DXIL_IR_OP_ShiftRightArithmetic32:
    case DXIL_IR_OP_ShiftLeftLogical64:
    case DXIL_IR_OP_ShiftRightLogical64:
    case DXIL_IR_OP_ShiftRightArithmetic64: {
        const int is_wide = inst->op == DXIL_IR_OP_ShiftLeftLogical64 ||
                            inst->op == DXIL_IR_OP_ShiftRightLogical64 ||
                            inst->op == DXIL_IR_OP_ShiftRightArithmetic64;
        const int is_signed = inst->op == DXIL_IR_OP_ShiftRightArithmetic32 ||
                              inst->op == DXIL_IR_OP_ShiftRightArithmetic64;
        const uint32_t size = is_wide ? 64 : 32;

        if (x[1].v[0] >= size) {
            printf(TEST_NAME ": %s by %u\n", ir_op_name(inst->op), b);
            failures++;
            break;
        }
        if (inst->op == DXIL_IR_OP_ShiftLeftLogical32 ||
            inst->op == DXIL_IR_OP_ShiftLeftLogical64) {
            out->v[0] = x[0].v[0] << b;
        } else {
            out->v[0] = x[0].v[0] >> b;
            if (is_signed && b && x[0].v[0] >> (size - 1) & 1) {
                out->v[0] |= ~(uint64_t)0 << (size - b);
            }
        }
        if (!is_wide) {
            out->v[0] &= 0xFFFFFFFFu;
        }
        break;
    }
        IS(FPAbs32, a & 0x7FFFFFFFu);
        IS(FPNeg32, a ^ 0x80000000u);
        IS(FPAbs64, x[0].v[0] & ~((uint64_t)1 << 63));
        IS(FPNeg64, x[0].v[0] ^ (uint64_t)1 << 63);
        IS(FPMul32, number_bits(float_of(a) * float_of(b)));
        IS(FPMul64, number_wide_bits(double_of(x[0].v[0]) * double_of(x[1].v[0])));
        IS(FPSaturate32, bits_of((float)clamped(float_of(a), 0, 1)));
        IS(FPSaturate64, wide_bits_of(clamped(double_of(x[0].v[0]), 0, 1)));
        /* What a host makes of no number here is its own: the tests do without */
        IS(FPClamp32, bits_of((float)clamped(float_of(a), float_of(b), float_of(x[2].v[0]))));
        IS(FPClamp64,
           wide_bits_of(clamped(double_of(x[0].v[0]), double_of(x[1].v[0]), double_of(x[2].v[0]))));
        IS(ReadConst, loaded(x[0].v, 2, b));
        IS(ReadConstBuffer, loaded(x[0].v, 4, b));
        IS(Memtime, ((uint64_t)0x11223344u << 32) | 0x55667788u);
        IS(GetPcLo, a);
    case DXIL_IR_OP_Barrier:
        event(state, 'b');
        break;
    case DXIL_IR_OP_EmitVertex:
        event(state, 'v');
        break;
    case DXIL_IR_OP_EmitPrimitive:
        event(state, 'p');
        break;
    default:
        if (OTHER_OPS(inst, x, out, state)) {
            break;
        }
        printf(TEST_NAME ": %s was made\n", ir_op_name(inst->op));
        exit(1);
    }
#undef IS
    if (ir_inst_result_type(inst) & (IR_VALUE_U32 | IR_VALUE_F32)) {
        out->v[0] &= 0xFFFFFFFFu;
    }
}

static result_t results[MAX_INSTS];

/* Runs the block's instructions. Gives how many there are. */
static uint32_t run_block(state_t* state) {
    list_hook_t* hook;
    uint32_t count = 0;

    for (hook = block->inst_list.next; hook != &block->inst_list; hook = hook->next) {
        ir_inst_t* const inst = (ir_inst_t*)hook;

        if (count == MAX_INSTS) {
            printf(TEST_NAME ": too many instructions\n");
            exit(1);
        }
        inst->definition = count;
        run_inst(inst, state, &results[count], results);
        count++;
    }
    return count;
}

static void start(void) {
    ir_inst_pool_reset(&pool);
    block = ir_block_new(&pool);
    translator.place.block = block;
    translator.place.before = &block->inst_list;
    translator.next_address = NEXT_ADDRESS;
    translator.clamps_nan = next_random() & 1;
}

static void fill(state_t* state) {
    uint32_t i;

    memset(state, 0, sizeof(*state));
    for (i = 0; i < NUM_SCALAR; i++) {
        state->scalar[i] = interesting();
    }
    for (i = 0; i < NUM_VECTOR; i++) {
        state->vector[i] = interesting();
    }
    state->vcc[0] = interesting();
    state->vcc[1] = interesting();
    state->m0 = interesting();
    state->scc = next_random() & 1;
    state->exec = next_random() & 1;
}

static int is_same(const state_t* made, const state_t* wanted, const char* what) {
    const uint32_t* const a = (const uint32_t*)made;
    const uint32_t* const b = (const uint32_t*)wanted;
    uint32_t i;

    for (i = 0; i < sizeof(state_t) / 4; i++) {
        if (a[i] != b[i]) {
            if (failures++ < 12) {
                printf(TEST_NAME ": %s: word %u is %08x, not %08x\n", what, i, a[i], b[i]);
            }
            return 0;
        }
    }
    return 1;
}

static const float constants[9] = {0.5f, -0.5f, 1.0f, -1.0f, 2.0f, -2.0f, 4.0f, -4.0f, 0.15915494f};

/* An operand's 9 bits as the manual has them */
static uint32_t read_32(const state_t* state, uint32_t code, uint32_t literal) {
    if (code < NUM_SCALAR) {
        return state->scalar[code];
    }
    if (code >= 256) {
        return state->vector[code - 256];
    }
    if (code >= 128 && code <= 192) {
        return code - 128;
    }
    if (code >= 193 && code <= 208) {
        return 192 - code;
    }
    if (code >= 240 && code <= 248) {
        return bits_of(constants[code - 240]);
    }
    switch (code) {
    case 106:
    case 107:
        return state->vcc[code - 106];
    case 124:
        return state->m0;
    case 126:
        return state->exec;
    case 127:
        return 0;
    case 253:
        return state->scc;
    default:
        return literal;
    }
}

#endif /* SHADPS4_LIBRETRO_TESTS_IR_LANE_RUN_H */
