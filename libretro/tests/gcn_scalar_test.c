/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The scalar unit's instructions (gcn_scalar.c) and how operands are read and results stored
 * (gcn_operands.c). Each instruction is made as code, decoded, translated, and what came of it
 * run for one lane of a wave, with registers of random contents; next to it a console written
 * down plainly here runs the same code. All registers have to be the same in the end. */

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
#define MAX_INSTS 256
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
    printf("gcn_scalar_test: %s:%d: %s: %s\n", file, line, func, msg);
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
    if (first + count > 32) {
        printf("gcn_scalar_test: bits %u to %u of a word\n", first, first + count);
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
        printf("gcn_scalar_test: register %u of %u\n", (unsigned)number, count);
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
    result_t x[4];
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
            printf("gcn_scalar_test: %s by %u\n", ir_op_name(inst->op), b);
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
        IS(FPMul32, bits_of(float_of(a) * float_of(b)));
        IS(FPMul64, wide_bits_of(double_of(x[0].v[0]) * double_of(x[1].v[0])));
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
        printf("gcn_scalar_test: %s was made\n", ir_op_name(inst->op));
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
            printf("gcn_scalar_test: too many instructions\n");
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
                printf("gcn_scalar_test: %s: word %u is %08x, not %08x\n", what, i, a[i], b[i]);
            }
            return 0;
        }
    }
    return 1;
}

/* --- The console --- */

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

static uint64_t read_64(const state_t* state, uint32_t code, uint32_t literal, int is_float) {
    if (code >= 193 && code <= 208) {
        return ~(uint64_t)0 - (code - 193);
    }
    if (code >= 240 && code <= 247) {
        return wide_bits_of(constants[code - 240]);
    }
    if (code == 255) {
        return is_float ? (uint64_t)literal << 32 : literal;
    }
    if (code >= 128 && code <= 192) {
        return code - 128;
    }
    return read_32(state, code, 0) | (uint64_t)read_32(state, code + 1, 0) << 32;
}

static void write_32(state_t* state, uint32_t code, uint32_t value) {
    if (code < NUM_SCALAR) {
        state->scalar[code] = value;
    } else if (code == 124) {
        state->m0 = value;
    } else {
        state->vcc[code - 106] = value;
    }
}

static void write_64(state_t* state, uint32_t code, uint64_t value) {
    if (code == 126) {
        state->exec = (uint32_t)value & 1;
    } else {
        write_32(state, code, (uint32_t)value);
        write_32(state, code + 1, (uint32_t)(value >> 32));
    }
}

typedef struct code {
    uint32_t to;
    uint32_t a;
    uint32_t b;
    uint32_t literal;
    uint32_t number; /* the opcode in its encoding */
    uint32_t simm;
} code_t;

enum { AND, OR, XOR };
enum { PLAIN, SECOND, RESULT };

static uint64_t bits_op(uint64_t a, uint64_t b, int op, int turned) {
    uint64_t result;

    if (turned == SECOND) {
        b = ~b;
    }
    result = op == AND ? a & b : op == OR ? a | b : a ^ b;
    return turned == RESULT ? ~result : result;
}

static int compared(uint32_t which, uint32_t a, uint32_t b) {
    const int is_signed = which < 6;
    const int64_t x = is_signed ? (int64_t)(int32_t)a : (int64_t)a;
    const int64_t y = is_signed ? (int64_t)(int32_t)b : (int64_t)b;

    switch (which % 6) {
    case 0:
        return x == y;
    case 1:
        return x != y;
    case 2:
        return x > y;
    case 3:
        return x >= y;
    case 4:
        return x < y;
    default:
        return x <= y;
    }
}

static uint64_t extracted(uint64_t value, uint32_t field, uint32_t size, int is_signed) {
    const uint32_t first = field & (size - 1);
    uint32_t count = field >> 16 & 127;
    uint64_t result = 0;
    uint32_t i;

    if (count > size - first) {
        count = size - first;
    }
    for (i = 0; i < count; i++) {
        result |= (value >> (first + i) & 1) << i;
    }
    if (is_signed && count && result >> (count - 1) & 1) {
        for (i = count; i < size; i++) {
            result |= (uint64_t)1 << i;
        }
    }
    return result;
}

/* What is not a number of 32 bits in SCC's answer about a sum */
static int is_past(int64_t sum) {
    return sum < -(int64_t)0x80000000u || sum > 0x7FFFFFFF;
}

/* 0 for those there is no translation of */
static int run_sop2(state_t* s, const code_t* c) {
    const uint32_t opcode = GCN_OP_MAP_SOP2 + c->number;
    const uint32_t a = read_32(s, c->a, c->literal);
    const uint32_t b = read_32(s, c->b, c->literal);
    const uint64_t wide_a = read_64(s, c->a, c->literal, 0);
    const uint64_t wide_b = read_64(s, c->b, c->literal, 0);
    const uint32_t scc = s->scc;
    uint64_t r;
    int op = -1;
    int turned = PLAIN;

    switch (opcode) {
    case GCN_S_ADD_U32:
    case GCN_S_ADDC_U32:
        r = (uint64_t)a + b + (opcode == GCN_S_ADDC_U32 ? scc : 0);
        write_32(s, c->to, (uint32_t)r);
        s->scc = r >> 32 != 0;
        return 1;
    case GCN_S_SUB_U32:
    case GCN_S_SUBB_U32:
        r = (uint64_t)b + (opcode == GCN_S_SUBB_U32 ? scc : 0);
        write_32(s, c->to, a - (uint32_t)r);
        s->scc = r > a;
        return 1;
    case GCN_S_ADD_I32:
        write_32(s, c->to, a + b);
        s->scc = is_past((int64_t)(int32_t)a + (int32_t)b);
        return 1;
    case GCN_S_SUB_I32:
        write_32(s, c->to, a - b);
        s->scc = is_past((int64_t)(int32_t)a - (int32_t)b);
        return 1;
    case GCN_S_MIN_I32:
    case GCN_S_MAX_I32:
    case GCN_S_MIN_U32:
    case GCN_S_MAX_U32: {
        const int is_max = opcode == GCN_S_MAX_I32 || opcode == GCN_S_MAX_U32;
        const int is_signed = opcode == GCN_S_MIN_I32 || opcode == GCN_S_MAX_I32;

        /* Equal ones are the first */
        s->scc = compared((is_signed ? 0 : 6) + (is_max ? 3 : 5), a, b);
        write_32(s, c->to, s->scc ? a : b);
        return 1;
    }
    case GCN_S_CSELECT_B32:
        write_32(s, c->to, scc ? a : b);
        return 1;
    case GCN_S_CSELECT_B64:
        write_64(s, c->to, scc ? wide_a : wide_b);
        return 1;
    case GCN_S_MUL_I32:
        write_32(s, c->to, a * b);
        return 1;
    case GCN_S_ABSDIFF_I32:
        r = whole_absolute(a - b);
        break;
    case GCN_S_BFM_B32:
        write_32(s, c->to, ((1u << (a & 31)) - 1) << (b & 31));
        return 1;
    case GCN_S_BFM_B64:
        write_64(s, c->to, (((uint64_t)1 << (a & 63)) - 1) << (b & 63));
        return 1;
    case GCN_S_BFE_U32:
    case GCN_S_BFE_I32:
        r = extracted(a, b, 32, opcode == GCN_S_BFE_I32);
        break;
    case GCN_S_BFE_U64:
    case GCN_S_BFE_I64:
        r = extracted(wide_a, b, 64, opcode == GCN_S_BFE_I64);
        write_64(s, c->to, r);
        s->scc = r != 0;
        return 1;
    case GCN_S_LSHL_B32:
        r = (uint32_t)(a << (b & 31));
        break;
    case GCN_S_LSHR_B32:
        r = a >> (b & 31);
        break;
    case GCN_S_ASHR_I32:
        r = extracted(a, (b & 31) | 32u << 16, 32, 1);
        break;
    case GCN_S_LSHL_B64:
    case GCN_S_LSHR_B64:
    case GCN_S_ASHR_I64:
        r = opcode == GCN_S_LSHL_B64   ? wide_a << (b & 63)
            : opcode == GCN_S_LSHR_B64 ? wide_a >> (b & 63)
                                       : extracted(wide_a, (b & 63) | 64u << 16, 64, 1);
        write_64(s, c->to, r);
        s->scc = r != 0;
        return 1;
    default:
        if (opcode >= GCN_S_AND_B32 && opcode <= GCN_S_XNOR_B64) {
            static const int ops[8][2] = {{AND, PLAIN}, {OR, PLAIN},   {XOR, PLAIN}, {AND, SECOND},
                                          {OR, SECOND}, {AND, RESULT}, {OR, RESULT}, {XOR, RESULT}};

            op = ops[(opcode - GCN_S_AND_B32) / 2][0];
            turned = ops[(opcode - GCN_S_AND_B32) / 2][1];
            if ((opcode - GCN_S_AND_B32) % 2) {
                /* A mask of lanes: SCC is this one's */
                r = bits_op(wide_a, wide_b, op, turned);
                write_64(s, c->to, r);
                s->scc = r & 1;
                return 1;
            }
            r = (uint32_t)bits_op(a, b, op, turned);
            break;
        }
        return 0;
    }
    write_32(s, c->to, (uint32_t)r);
    s->scc = (uint32_t)r != 0;
    return 1;
}

static int run_sopk(state_t* s, const code_t* c) {
    const uint32_t opcode = GCN_OP_MAP_SOPK + c->number;
    const uint32_t number = (uint32_t)sign_extend(c->simm, 16);
    const uint32_t old = read_32(s, c->to, 0);

    switch (opcode) {
    case GCN_S_MOVK_I32:
        write_32(s, c->to, number);
        return 1;
    case GCN_S_CMOVK_I32:
        write_32(s, c->to, s->scc ? number : old);
        return 1;
    case GCN_S_ADDK_I32:
        write_32(s, c->to, old + number);
        s->scc = is_past((int64_t)(int32_t)old + (int32_t)number);
        return 1;
    case GCN_S_MULK_I32:
        write_32(s, c->to, old * number);
        return 1;
    default:
        if (opcode < GCN_S_CMPK_EQ_I32 || opcode > GCN_S_CMPK_LE_U32) {
            return 0;
        }
        s->scc = compared(opcode - GCN_S_CMPK_EQ_I32, old,
                          opcode < GCN_S_CMPK_EQ_U32 ? number : c->simm);
        return 1;
    }
}

static int run_sop1(state_t* s, const code_t* c) {
    const uint32_t opcode = GCN_OP_MAP_SOP1 + c->number;
    const uint32_t a = read_32(s, c->a, c->literal);
    const uint64_t wide = read_64(s, c->a, c->literal, 0);
    uint64_t r;
    int i;

    switch (opcode) {
    case GCN_S_MOV_B32:
        write_32(s, c->to, a);
        return 1;
    case GCN_S_MOV_B64:
        write_64(s, c->to, wide);
        return 1;
    case GCN_S_CMOV_B32:
        if (s->scc) {
            write_32(s, c->to, a);
        }
        return 1;
    case GCN_S_CMOV_B64:
        if (s->scc) {
            write_64(s, c->to, wide);
        }
        return 1;
    case GCN_S_NOT_B32:
        r = (uint32_t)~a;
        break;
    case GCN_S_NOT_B64:
        write_64(s, c->to, ~wide);
        s->scc = ~wide & 1;
        return 1;
    case GCN_S_WQM_B64:
        return 1;
    case GCN_S_BREV_B32:
        write_32(s, c->to, reversed(a));
        return 1;
    case GCN_S_BREV_B64:
        r = 0;
        for (i = 0; i < 64; i++) {
            r |= (wide >> i & 1) << (63 - i);
        }
        write_64(s, c->to, r);
        return 1;
    case GCN_S_BCNT0_I32_B32:
        r = 32 - count_ones(a);
        break;
    case GCN_S_BCNT0_I32_B64:
        r = 64 - count_ones(wide);
        break;
    case GCN_S_BCNT1_I32_B32:
        r = count_ones(a);
        break;
    case GCN_S_BCNT1_I32_B64:
        r = count_ones(wide);
        break;
    case GCN_S_FF0_I32_B32:
        write_32(s, c->to, (uint32_t)lowest_bit((uint32_t)~a));
        return 1;
    case GCN_S_FF0_I32_B64:
        write_32(s, c->to, (uint32_t)lowest_bit(~wide));
        return 1;
    case GCN_S_FF1_I32_B32:
        write_32(s, c->to, (uint32_t)lowest_bit(a));
        return 1;
    case GCN_S_FF1_I32_B64:
        write_32(s, c->to, (uint32_t)lowest_bit(wide));
        return 1;
    case GCN_S_FLBIT_I32_B32:
    case GCN_S_FLBIT_I32_B64:
    case GCN_S_FLBIT_I32:
    case GCN_S_FLBIT_I32_I64: {
        const int size = opcode == GCN_S_FLBIT_I32_B64 || opcode == GCN_S_FLBIT_I32_I64 ? 64 : 32;
        const uint64_t value = size == 64 ? wide : a;
        const uint64_t passed =
            opcode == GCN_S_FLBIT_I32 || opcode == GCN_S_FLBIT_I32_I64 ? value >> (size - 1) : 0;

        for (i = 0; i < size && (value >> (size - 1 - i) & 1) == passed; i++) {
        }
        write_32(s, c->to, i < size ? (uint32_t)i : 0xFFFFFFFFu);
        return 1;
    }
    case GCN_S_SEXT_I32_I8:
        write_32(s, c->to, (uint32_t)sign_extend(a, 8));
        return 1;
    case GCN_S_SEXT_I32_I16:
        write_32(s, c->to, (uint32_t)sign_extend(a, 16));
        return 1;
    case GCN_S_BITSET0_B32:
        write_32(s, c->to, read_32(s, c->to, 0) & ~(1u << (a & 31)));
        return 1;
    case GCN_S_BITSET1_B32:
        write_32(s, c->to, read_32(s, c->to, 0) | 1u << (a & 31));
        return 1;
    case GCN_S_BITSET0_B64:
        write_64(s, c->to, read_64(s, c->to, 0, 0) & ~((uint64_t)1 << (a & 63)));
        return 1;
    case GCN_S_BITSET1_B64:
        write_64(s, c->to, read_64(s, c->to, 0, 0) | (uint64_t)1 << (a & 63));
        return 1;
    case GCN_S_GETPC_B64:
        write_32(s, c->to, NEXT_ADDRESS);
        write_32(s, c->to + 1, 0);
        return 1;
    case GCN_S_SETPC_B64:
        return 1;
    case GCN_S_ABS_I32:
        r = whole_absolute(a);
        break;
    default:
        if (opcode >= GCN_S_AND_SAVEEXEC_B64 && opcode <= GCN_S_XNOR_SAVEEXEC_B64) {
            static const int ops[8][2] = {{AND, PLAIN}, {OR, PLAIN},   {XOR, PLAIN}, {AND, SECOND},
                                          {OR, SECOND}, {AND, RESULT}, {OR, RESULT}, {XOR, RESULT}};
            const int* const op = ops[opcode - GCN_S_AND_SAVEEXEC_B64];
            const uint32_t exec = s->exec;

            write_64(s, c->to, exec);
            s->exec = s->scc = bits_op(wide, exec, op[0], op[1]) & 1;
            return 1;
        }
        return 0;
    }
    write_32(s, c->to, (uint32_t)r);
    s->scc = r != 0;
    return 1;
}

static int run_sopc(state_t* s, const code_t* c) {
    const uint32_t a = read_32(s, c->a, c->literal);
    const uint32_t b = read_32(s, c->b, c->literal);

    if (c->number < 12) {
        s->scc = compared(c->number, a, b);
    } else if (c->number < 14) {
        s->scc = (a >> (b & 31) & 1) == c->number - 12;
    } else if (c->number < 16) {
        s->scc = (read_64(s, c->a, c->literal, 0) >> (b & 63) & 1) == c->number - 14;
    } else {
        return 0;
    }
    return 1;
}

static int run_smrd(state_t* s, const code_t* c, uint32_t base, uint32_t offset, int is_number) {
    const int is_buffer = c->number >= 8;
    const uint32_t words = is_buffer ? 4 : 2;
    uint64_t from[4];
    uint32_t i;

    if (c->number == GCN_S_MEMTIME - GCN_OP_MAP_SMRD) {
        write_64(s, c->to, ((uint64_t)0x11223344u << 32) | 0x55667788u);
        return 1;
    }
    if (c->number > 12 || (c->number > 4 && c->number < 8)) {
        return 0;
    }
    for (i = 0; i < words; i++) {
        from[i] = s->scalar[base * 2 + i];
    }
    offset = is_number ? offset : offset == 255 ? c->literal : s->scalar[offset] >> 2;
    for (i = 0; i < 1u << (c->number & 7); i++) {
        s->scalar[c->to + i] = loaded(from, words, offset + i);
    }
    return 1;
}

static int run_sopp(state_t* s, const code_t* c) {
    switch (GCN_OP_MAP_SOPP + c->number) {
    case GCN_S_BARRIER:
        event(s, 'b');
        return 1;
    case GCN_S_SENDMSG:
        if ((c->simm & 15) == 2) {
            if ((c->simm >> 4 & 3) >= 2) {
                event(s, 'v');
            }
            if (c->simm >> 4 & 1) {
                event(s, 'p');
            }
        }
        return 1;
    case GCN_S_NOP:
    case GCN_S_ENDPGM:
    case GCN_S_BRANCH:
    case GCN_S_CBRANCH_SCC0:
    case GCN_S_CBRANCH_SCC1:
    case GCN_S_CBRANCH_VCCZ:
    case GCN_S_CBRANCH_VCCNZ:
    case GCN_S_CBRANCH_EXECZ:
    case GCN_S_CBRANCH_EXECNZ:
    case GCN_S_WAITCNT:
    case GCN_S_SLEEP:
    case GCN_S_SETPRIO:
    case GCN_S_TRAP:
        return 1;
    default:
        return 0;
    }
}

/* --- Code --- */

static int is_wide_operand; /* what random operands are for */

static uint32_t random_source(void) {
    switch (next_random() % 8) {
    case 0:
        return 128 + next_random() % 81;
    case 1:
        return 240 + next_random() % (is_wide_operand ? 8 : 9);
    case 2:
        return 255;
    case 3:
        return is_wide_operand ? 126 : next_random() % 2 ? 124 : 126 + next_random() % 2;
    case 4:
        return is_wide_operand ? 106 : 106 + next_random() % 2;
    case 5:
        return is_wide_operand ? 126 : 253;
    default:
        return next_random() % 24;
    }
}

/* Of a register, half of the time one that is read as well */
static uint32_t random_target(const code_t* code, int is_wide) {
    const uint32_t which = next_random() % 8;

    if (which == 0) {
        return 106 + (is_wide ? 0 : next_random() % 2);
    }
    if (which == 1) {
        return is_wide ? 126 : 124;
    }
    if (which < 5 && code->a < 24) {
        return code->a;
    }
    return next_random() % 24;
}

typedef struct opcode_name {
    const char* name;
    const char* map;
    uint16_t opcode;
} opcode_name_t;

#define NAMED(name, map, number) {#name, #map, (uint16_t)(GCN_OP_MAP_##map + (number))},
static const opcode_name_t opcodes[] = {GCN_OPCODES(NAMED)};
#undef NAMED

/* 0 for what the decoder has stopped at already */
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

/* The instruction, on random registers: whether both know it */
static int try_code(const opcode_name_t* which, uint32_t* made) {
    const char* const name = which->name;
    const char* const map = which->map;
    const uint32_t opcode = which->opcode;
    static state_t state;
    static state_t wanted;
    code_t code;
    gcn_inst_t inst;
    uint32_t words[2];
    uint32_t base = next_random() % 10;
    uint32_t offset = 0;
    int is_number = 0;
    int is_wide_result;
    int is_known;
    int was_translated;

    memset(&code, 0, sizeof(code));
    memset(&inst, 0, sizeof(inst));
    code.literal = interesting();
    code.simm = next_random() % 4 ? interesting() & 0xFFFF : next_random() & 3;
    is_wide_operand = strstr(name, "64") != NULL && !strstr(name, "BITSET") && !strstr(name, "BFM");
    is_wide_result = strstr(name, "64") && !strstr(name, "_I32_") && !strstr(name, "BITCMP");
    code.a = random_source();
    if (strstr(name, "SH") || strstr(name, "BFE") || strstr(name, "BITCMP")) {
        is_wide_operand = 0; /* the second is a word all the same */
    }
    do {
        code.b = random_source();
    } while (code.b == 255 && code.a == 255);
    code.to = random_target(&code, is_wide_result);
    words[1] = code.literal;
    if (!strcmp(map, "SOP2")) {
        code.number = opcode - GCN_OP_MAP_SOP2;
        words[0] = 2u << 30 | code.number << 23 | code.to << 16 | code.b << 8 | code.a;
    } else if (!strcmp(map, "SOPK")) {
        code.number = opcode - GCN_OP_MAP_SOPK;
        words[0] = 0xBu << 28 | code.number << 23 | code.to << 16 | code.simm;
    } else if (!strcmp(map, "SOPC")) {
        code.number = opcode - GCN_OP_MAP_SOPC;
        words[0] = 0x17Eu << 23 | code.number << 16 | code.b << 8 | code.a;
    } else if (!strcmp(map, "SMRD")) {
        code.number = opcode - GCN_OP_MAP_SMRD;
        is_number = next_random() % 2;
        offset = is_number ? next_random() % 256 : next_random() % 3 ? next_random() % 24 : 255;
        code.to = next_random() % 24;
        words[0] = 0x18u << 27 | code.number << 22 | code.to << 15 | base << 9 |
                   (uint32_t)is_number << 8 | offset;
    } else if (!strcmp(map, "SOPP")) {
        code.number = opcode - GCN_OP_MAP_SOPP;
        code.simm = (code.simm & 0x30) | 2 | next_random() % 2;
        words[0] = 0x17Fu << 23 | code.number << 16 | code.simm;
    } else {
        code.number = opcode - GCN_OP_MAP_SOP1;
        if (opcode == GCN_S_GETPC_B64) {
            code.to = next_random() % 24;
        }
        words[0] = 0x17Du << 23 | code.to << 16 | code.number << 8 | code.a;
    }
    if (!is_decoded(words, &inst)) {
        return 0;
    }
    if (inst.opcode != opcode) {
        printf("gcn_scalar_test: %s was decoded as %u\n", name, inst.opcode);
        exit(1);
    }
    start();
    fill(&state);
    wanted = state;
    was_translated = gcn_translate_scalar(&translator, &inst);
    is_known = !strcmp(map, "SOP2")   ? run_sop2(&wanted, &code)
               : !strcmp(map, "SOPK") ? run_sopk(&wanted, &code)
               : !strcmp(map, "SOPC") ? run_sopc(&wanted, &code)
               : !strcmp(map, "SOPP") ? run_sopp(&wanted, &code)
               : !strcmp(map, "SMRD") ? run_smrd(&wanted, &code, base, offset, is_number)
                                      : run_sop1(&wanted, &code);
    if (was_translated != is_known) {
        if (failures++ < 12) {
            printf("gcn_scalar_test: %s is%s translated\n", name, was_translated ? "" : " not");
        }
        return 0;
    }
    *made += run_block(&state);
    if (!was_translated && block->inst_list.next != &block->inst_list) {
        printf("gcn_scalar_test: %s left something behind\n", name);
        failures++;
    }
    is_same(&state, &wanted, name);
    return is_known;
}

static void test_instructions(void) {
    uint32_t known = 0;
    uint32_t unknown = 0;
    uint32_t made = 0;
    size_t i;

    for (i = 0; i < sizeof(opcodes) / sizeof(opcodes[0]); i++) {
        const uint32_t opcode = opcodes[i].opcode;
        int is_known = 0;
        int round;

        if (strncmp(opcodes[i].name, "S_", 2) || opcode == GCN_S_GETREG_B32 ||
            opcode == GCN_S_SETREG_IMM32_B32) {
            continue;
        }
        for (round = 0; round < 3000 && failures < 12; round++) {
            is_known = try_code(&opcodes[i], &made);
        }
        known += (uint32_t)is_known;
        unknown += (uint32_t)!is_known;
    }
    printf("gcn_scalar_test: %u instructions as the console's, %u there is no translation of\n",
           known, unknown);
}

/* What stops the emulator */
static int is_refused(const gcn_inst_t* inst) {
    is_refusing = 1;
    if (setjmp(refused)) {
        is_refusing = 0;
        return 1;
    }
    start();
    gcn_translate_scalar(&translator, inst);
    is_refusing = 0;
    return 0;
}

static void test_special(void) {
    state_t state;
    state_t wanted;
    gcn_inst_t inst;
    uint32_t words[2];
    uint32_t id;
    uint32_t first;
    uint32_t count;

    words[1] = 0;
    for (id = 0; id < 64; id++) {
        for (first = 0; first < 32; first++) {
            for (count = 1; count <= 32; count++) {
                const int is_read = id == 4 && first >= 13 && first + count <= 15;

                words[0] = 0xBu << 28 | (GCN_S_GETREG_B32 - GCN_OP_MAP_SOPK) << 23 | 5u << 16 |
                           (count - 1) << 11 | first << 6 | id;
                gcn_decode(words, words + 1, &inst);
                if (is_read == is_refused(&inst)) {
                    printf("gcn_scalar_test: register %u, bits %u, %u\n", id, first, count);
                    failures++;
                    return;
                }
                if (is_read) {
                    fill(&state);
                    wanted = state;
                    wanted.scalar[5] = 0;
                    run_block(&state);
                    is_same(&state, &wanted, "S_GETREG_B32");
                }
            }
        }
    }
    words[0] = 0x17Fu << 23 | (GCN_S_SENDMSG - GCN_OP_MAP_SOPP) << 16 | 1;
    gcn_decode(words, words + 1, &inst);
    if (!is_refused(&inst)) {
        printf("gcn_scalar_test: an interrupt was sent\n");
        failures++;
    }
}

/* --- Operands --- */

/* A register or a constant as the decoder gives it, and what it is by the manual */
static uint32_t random_operand(gcn_operand_t* operand, int is_wide, int is_plain) {
    static const uint8_t specials[6] = {106, 107, 124, 126, 127, 253};
    uint32_t code;

    memset(operand, 0, sizeof(*operand));
    switch (next_random() % 7) {
    case 0:
        code = 128 + next_random() % 81;
        break;
    case 1:
        code = 240 + next_random() % (is_wide ? 8 : 9);
        break;
    case 2:
        code = 255;
        break;
    case 3:
        code = is_plain ? 106 : specials[next_random() % 6];
        break;
    case 4:
        code = next_random() % 24;
        break;
    default:
        code = 256 + next_random() % (NUM_VECTOR - 1);
        break;
    }
    operand->code = code;
    if (code < NUM_SCALAR) {
        operand->field = GCN_FIELD_SGPR;
    } else if (code >= 256) {
        operand->field = GCN_FIELD_VGPR;
        operand->code = code - 256;
    } else if (code >= 129 && code <= 192) {
        operand->field = GCN_FIELD_INT_POS;
    } else if (code >= 193 && code <= 208) {
        operand->field = GCN_FIELD_INT_NEG;
    } else if (code == 255) {
        operand->field = GCN_FIELD_LITERAL;
        operand->code = interesting();
    } else {
        operand->field = (gcn_field_t)code;
    }
    operand->flags = (uint8_t)(next_random() & 31);
    return code;
}

static uint64_t result_of(ir_value_t value) {
    return value.value_type == IR_VALUE_INST ? results[ir_value_inst(value)->definition].v[0]
                                             : value.value_bits;
}

static void expect(const char* what, uint32_t code, const gcn_operand_t* operand, uint64_t is,
                   uint64_t wanted) {
    if (is != wanted && failures++ < 12) {
        printf("gcn_scalar_test: %s of %u (flags %x): %08x%08x, not %08x%08x\n", what, code,
               operand->flags, (unsigned)(is >> 32), (unsigned)is, (unsigned)(wanted >> 32),
               (unsigned)wanted);
    }
}

static uint32_t with_sign(uint32_t bits, int is_absolute, int is_negated) {
    return (is_absolute ? bits & 0x7FFFFFFFu : bits) ^ (is_negated ? 0x80000000u : 0);
}

static void test_reads(void) {
    static const uint32_t types[4] = {IR_VALUE_U32, IR_VALUE_F32, IR_VALUE_U64, IR_VALUE_F64};
    int round;

    for (round = 0; round < 60000 && failures < 12; round++) {
        static state_t state;
        const uint32_t type = types[round & 3];
        const int is_wide = type == IR_VALUE_U64 || type == IR_VALUE_F64;
        gcn_operand_t operand;
        uint32_t code = random_operand(&operand, is_wide, is_wide);
        const uint32_t literal = operand.code;
        const int is_absolute = (operand.flags & GCN_OPERAND_ABS) != 0;
        const int is_negated = (operand.flags & GCN_OPERAND_NEG) != 0;
        const int is_signed = (int)(next_random() & 1);
        ir_value_t numbers[2];
        uint64_t wanted;
        uint32_t word;
        uint32_t halves[2];
        int i;

        fill(&state);
        start();
        numbers[0] = gcn_source(&translator, &operand, type);
        run_block(&state);
        if (is_wide) {
            wanted = type == IR_VALUE_F64 && code >= 128 && code <= 208
                         ? read_64(&state, code, 0, 0)
                         : read_64(&state, code, literal, type == IR_VALUE_F64);
            wanted = (uint32_t)wanted |
                     (uint64_t)with_sign((uint32_t)(wanted >> 32), is_absolute, is_negated) << 32;
        } else {
            wanted = with_sign(read_32(&state, code, literal), is_absolute, is_negated);
        }
        expect("a number", code, &operand, result_of(numbers[0]), wanted);
        if (ir_value_type_of(numbers[0]) != type) {
            expect("the type", code, &operand, ir_value_type_of(numbers[0]), type);
        }

        /* And those of 16 bits, which not all can be */
        code = random_operand(&operand, 0, 1);
        operand.flags = (uint8_t)(next_random() & 31);
        {
            const int takes_sign = (operand.flags & GCN_OPERAND_ABS) != 0;
            const int negates = (operand.flags & GCN_OPERAND_NEG) != 0;
            const int negates_second = (operand.flags & GCN_OPERAND_NEG_HI) != 0;
            const int upper = (operand.flags & GCN_OPERAND_OP_SEL) != 0;
            const int second_upper = (operand.flags & GCN_OPERAND_OP_SEL_HI) != 0;
            const int is_kept = code < 128 || code >= 256;

            word = read_32(&state, code, operand.code);
            for (i = 0; i < 2; i++) {
                halves[i] = (i ? second_upper : upper) ? word >> 16 : word & 0xFFFF;
            }
            start();
            numbers[0] = gcn_source_int16(&translator, &operand, is_signed);
            run_block(&state);
            wanted = !is_kept ? word : is_signed ? (uint32_t)sign_extend(halves[0], 16) : halves[0];
            expect("16 bits", code, &operand, result_of(numbers[0]),
                   with_sign((uint32_t)wanted, takes_sign, negates));

            start();
            numbers[0] = gcn_source_half(&translator, &operand);
            run_block(&state);
            expect("a half", code, &operand, result_of(numbers[0]),
                   with_sign(is_kept ? bits_of_half(halves[0]) : word, takes_sign, negates));

            start();
            gcn_source_int16_pair(&translator, &operand, is_signed, numbers);
            run_block(&state);
            for (i = 0; i < 2; i++) {
                uint32_t half = !is_kept    ? (i ? second_upper : upper) ? 0 : word
                                : is_signed ? (uint32_t)sign_extend(halves[i], 16)
                                            : halves[i];

                if (i ? negates_second : negates) {
                    half = 0u - half;
                }
                expect(i ? "the second" : "the first", code, &operand, result_of(numbers[i]), half);
            }

            start();
            gcn_source_half_pair(&translator, &operand, numbers);
            run_block(&state);
            for (i = 0; i < 2; i++) {
                const uint32_t half =
                    !is_kept ? (i ? second_upper : upper) ? 0 : word : bits_of_half(halves[i]);

                expect(i ? "the second half" : "the first half", code, &operand,
                       result_of(numbers[i]), with_sign(half, 0, i ? negates_second : negates));
            }

            start();
            numbers[0] = gcn_source_mixed(&translator, &operand);
            run_block(&state);
            expect("a mixed one", code, &operand, result_of(numbers[0]),
                   with_sign(is_kept && second_upper ? bits_of_half(halves[0]) : word,
                             negates_second, negates));
        }
    }
}

/* A float to be stored: a number, sometimes past what is clamped to */
static float random_float(void) {
    return (float)((int)(next_random() % 4001) - 2000) / 512.0f;
}

static float changed(const gcn_operand_t* operand, float value, int is_multiplied) {
    static const float scales[4] = {1.0f, 2.0f, 4.0f, 0.5f};

    if (is_multiplied) {
        value *= scales[operand->omod];
    }
    return operand->flags & GCN_OPERAND_CLAMP ? (float)clamped(value, 0, 1) : value;
}

static void test_stores(void) {
    int round;

    for (round = 0; round < 60000 && failures < 12; round++) {
        static state_t state;
        static state_t wanted;
        const int is_float = (int)(next_random() & 1);
        const int is_signed = (int)(next_random() & 1);
        const int kind = (int)(next_random() % 4);
        gcn_operand_t to;
        float number[2];
        uint32_t whole[2];
        ir_value_t values[2];
        uint32_t halves[2];
        uint32_t* target;
        int i;

        memset(&to, 0, sizeof(to));
        to.code = next_random() % 20;
        to.field = next_random() & 1 ? GCN_FIELD_VGPR : GCN_FIELD_SGPR;
        to.flags = (uint8_t)(next_random() & (GCN_OPERAND_OP_SEL | GCN_OPERAND_CLAMP));
        to.omod = is_float ? next_random() & 3 : 0;
        fill(&state);
        wanted = state;
        target = to.field == GCN_FIELD_VGPR ? &wanted.vector[to.code] : &wanted.scalar[to.code];
        start();
        for (i = 0; i < 2; i++) {
            number[i] = random_float();
            whole[i] = interesting();
            values[i] = ir_value(is_float ? IR_VALUE_F32 : IR_VALUE_U32,
                                 is_float ? bits_of(number[i]) : whole[i]);
            if (is_float) {
                halves[i] = half_of_bits(bits_of(changed(&to, number[i], kind != 3)));
            } else if (to.flags & GCN_OPERAND_CLAMP) {
                halves[i] = is_signed           ? (int32_t)whole[i] < -32768  ? 0x8000u
                                                  : (int32_t)whole[i] > 32767 ? 0x7FFFu
                                                                              : whole[i] & 0xFFFF
                            : whole[i] > 0xFFFF ? 0xFFFFu
                                                : whole[i];
            } else {
                halves[i] = whole[i] & 0xFFFF;
            }
        }
        switch (kind) {
        case 0:
            *target = is_float ? bits_of(changed(&to, number[0], 1)) : whole[0];
            gcn_store(&translator, &to, values[0]);
            break;
        case 1: {
            const uint64_t bits = is_float ? wide_bits_of(changed(&to, number[0], 1))
                                           : whole[0] | (uint64_t)whole[1] << 32;

            target[0] = (uint32_t)bits;
            target[1] = (uint32_t)(bits >> 32);
            gcn_store(&translator, &to,
                      ir_value(is_float ? IR_VALUE_F64 : IR_VALUE_U64,
                               is_float ? wide_bits_of(number[0]) : bits));
            break;
        }
        case 2:
            *target = to.flags & GCN_OPERAND_OP_SEL ? (*target & 0xFFFF) | halves[0] << 16
                                                    : (*target & 0xFFFF0000u) | halves[0];
            gcn_store_16(&translator, &to, values[0], is_signed);
            break;
        default:
            *target = halves[0] | halves[1] << 16;
            gcn_store_16_pair(&translator, &to, values, is_signed);
            break;
        }
        run_block(&state);
        is_same(&state, &wanted,
                kind == 0   ? "a store"
                : kind == 1 ? "a wide store"
                : kind == 2 ? "a store of 16 bits"
                            : "a store of a pair");
    }
}

int main(void) {
    test_instructions();
    test_special();
    test_reads();
    test_stores();
    ir_inst_pool_free(&pool);
    if (failures) {
        printf("gcn_scalar_test: %d failed\n", failures);
        return 1;
    }
    printf("gcn_scalar_test: ok\n");
    return 0;
}
