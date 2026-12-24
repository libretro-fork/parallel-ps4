/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The recompiler's instructions (ir_inst.c), and the folding of constants (fold_constants.c).
 *
 * The instructions: random changes to a hundred of them, with what each operand is and the
 * order of each one's uses held against plain arrays; and a pool that is reset takes no more
 * memory for the same work.
 *
 * The folding: made-up blocks of the integer operations, on constants (0, 1 and all ones often)
 * and on inputs, are worked out by this file's own evaluator before and after. Every value a
 * block gives has to stay what it was. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common/c_bridge.h"
#include "shader_recompiler/backend/dxil/dxil_ir_opcodes.h"
#include "shader_recompiler/ir/ir_inst.h"
#include "shader_recompiler/ir/passes/fold_constants.h"

#define INSTS 100
#define PHIS 20
#define ARGS_MAX 40

typedef struct model_value {
    uint32_t type;
    uint64_t bits;
} model_value_t;

typedef struct model_use {
    int user;
    uint32_t operand;
} model_use_t;

static ir_inst_t* insts[INSTS];
static model_value_t model_args[INSTS][ARGS_MAX];
static int model_blocks[INSTS][ARGS_MAX];
static uint32_t model_num_args[INSTS];
static model_use_t model_uses[INSTS][INSTS * ARGS_MAX];
static uint32_t model_num_uses[INSTS];
static char blocks[16];
static uint32_t random_state = 1;
static int failures;

void c_unreachable(const char* file, int line, const char* func, const char* msg) {
    printf("ir_inst_test: %s:%d: %s: %s\n", file, line, func, msg);
    exit(1);
}

static uint32_t next_random(void) {
    random_state ^= random_state << 13;
    random_state ^= random_state >> 17;
    random_state ^= random_state << 5;
    return random_state >> 4;
}

static void fail(const char* what, unsigned long which) {
    if (failures++ < 10) {
        printf("ir_inst_test: %s (%lu)\n", what, which);
    }
}

static int index_of(uint64_t address) {
    int i;

    for (i = 0; i < INSTS; i++) {
        if ((uint64_t)(uintptr_t)insts[i] == address) {
            return i;
        }
    }
    return -1;
}

static void model_drop(int user, uint32_t operand) {
    const model_value_t* const value = &model_args[user][operand];

    if (value->type == IR_VALUE_INST) {
        const int used = index_of(value->bits);
        uint32_t i;

        for (i = 0; model_uses[used][i].user != user || model_uses[used][i].operand != operand;
             i++) {
        }
        memmove(&model_uses[used][i], &model_uses[used][i + 1],
                (model_num_uses[used] - i - 1) * sizeof(model_use_t));
        model_num_uses[used]--;
    }
}

static void model_set(int user, uint32_t operand, uint32_t type, uint64_t bits) {
    model_args[user][operand].type = type;
    model_args[user][operand].bits = bits;
    if (type == IR_VALUE_INST) {
        const int used = index_of(bits);
        model_use_t* const use = &model_uses[used][model_num_uses[used]++];
        use->user = user;
        use->operand = operand;
    }
}

static void compare(void) {
    int i;

    for (i = 0; i < INSTS; i++) {
        const ir_inst_t* const inst = insts[i];
        const ir_arg_t* use = inst->uses;
        uint32_t k;

        if (inst->num_args != model_num_args[i] || inst->num_uses != model_num_uses[i]) {
            fail("an instruction counts its operands or uses wrong", (unsigned long)i);
            continue;
        }
        for (k = 0; k < inst->num_args; k++) {
            if (inst->args[k].value_type != model_args[i][k].type ||
                inst->args[k].value_bits != model_args[i][k].bits ||
                ir_arg_user(&inst->args[k]) != inst) {
                fail("an operand is not what it was set to", (unsigned long)i);
            }
            if (inst->op == DXIL_IR_OP_Phi &&
                ir_inst_phi_blocks(inst)[k] != &blocks[model_blocks[i][k]]) {
                fail("a phi's block is not what it was given", (unsigned long)i);
            }
        }
        /* The latest use comes first */
        for (k = model_num_uses[i]; use && k; use = use->next_use) {
            k--;
            if (ir_arg_user(use) != insts[model_uses[i][k].user] ||
                use->operand != model_uses[i][k].operand) {
                break;
            }
        }
        if (use || k) {
            fail("the uses are not those there are, in their order", (unsigned long)i);
        }
    }
}

static model_value_t random_value(void) {
    model_value_t value;

    value.type = next_random() % 4 ? IR_VALUE_INST : IR_VALUE_U32;
    value.bits = value.type == IR_VALUE_INST ? (uint64_t)(uintptr_t)insts[next_random() % INSTS]
                                             : next_random();
    return value;
}

static void change(void) {
    const int which = (int)(next_random() % INSTS);
    ir_inst_t* const inst = insts[which];
    const model_value_t value = random_value();
    uint32_t i;

    switch (next_random() % 12) {
    case 0: { /* another in the place of its result, or a constant */
        const uint32_t uses = model_num_uses[which];
        if (value.bits == (uint64_t)(uintptr_t)inst) {
            return;
        }
        ir_inst_replace_uses(inst, value.type, value.bits);
        for (i = 0; i < uses; i++) {
            const model_use_t use = model_uses[which][uses - 1 - i];
            model_set(use.user, use.operand, value.type, value.bits);
        }
        model_num_uses[which] = 0;
        return;
    }
    case 1: /* another opcode, with more operands or fewer */
        if (which >= PHIS) {
            const uint32_t num_args = next_random() % 5;
            for (i = num_args; i < model_num_args[which]; i++) {
                model_drop(which, i);
            }
            for (i = model_num_args[which]; i < num_args; i++) {
                model_args[which][i].type = IR_VALUE_NONE;
                model_args[which][i].bits = 0;
            }
            ir_inst_replace_op(inst, DXIL_IR_OP_IAdd32, num_args);
            model_num_args[which] = num_args;
        }
        return;
    case 2:
        if (next_random() % 4 == 0) {
            ir_inst_clear_args(inst);
            for (i = 0; i < model_num_args[which]; i++) {
                model_drop(which, i);
                model_args[which][i].type = IR_VALUE_NONE;
                model_args[which][i].bits = 0;
            }
            if (which < PHIS) {
                model_num_args[which] = 0;
            }
        }
        return;
    case 3:
    case 4:
    case 5:
        if (which < PHIS && model_num_args[which] < ARGS_MAX) {
            const uint32_t operand = model_num_args[which]++;
            if (next_random() % 8 == 0) {
                ir_inst_reserve_args(inst, operand + next_random() % 9);
            }
            model_blocks[which][operand] = (int)(next_random() % sizeof(blocks));
            ir_inst_add_phi_arg(inst, &blocks[model_blocks[which][operand]], value.type,
                                value.bits);
            model_set(which, operand, value.type, value.bits);
        }
        return;
    default:
        if (model_num_args[which]) {
            const uint32_t operand = next_random() % model_num_args[which];
            ir_inst_set_arg(inst, operand, value.type, value.bits);
            model_drop(which, operand);
            model_set(which, operand, value.type, value.bits);
        }
        return;
    }
}

static void work(ir_inst_pool_t* pool) {
    int i;
    int step;

    /* More than one chunk's worth, between which the rest is made */
    for (i = 0; i < 4000; i++) {
        const ir_inst_t* const inst = ir_inst_new(pool, DXIL_IR_OP_IAdd32, 2, 0);
        if (inst->num_args != 2 || inst->uses || inst->args[1].value_type) {
            fail("a new instruction is not blank", (unsigned long)i);
        }
    }
    memset(model_args, 0, sizeof(model_args));
    memset(model_num_uses, 0, sizeof(model_num_uses));
    for (i = 0; i < INSTS; i++) {
        model_num_args[i] = i < PHIS ? 0 : (uint32_t)i % 5;
        insts[i] =
            ir_inst_new(pool, i < PHIS ? DXIL_IR_OP_Phi : DXIL_IR_OP_IAdd32, model_num_args[i], 0);
    }
    for (step = 0; step < 60000; step++) {
        change();
        if (step % 293 == 0) {
            compare();
        }
    }
    compare();
}

/* ---- the folding ---- */

typedef struct fold_op {
    uint32_t op;
    uint32_t type; /* of the result */
    uint32_t num_args;
    uint32_t arg_types[4];
} fold_op_t;

#define U1 IR_VALUE_U1
#define U32 IR_VALUE_U32
#define U64 IR_VALUE_U64
#define OP1(name, type, a) {DXIL_IR_OP_##name, type, 1, {a, 0, 0, 0}}
#define OP2(name, type, a, b) {DXIL_IR_OP_##name, type, 2, {a, b, 0, 0}}
#define OP3(name, type, a, b, c) {DXIL_IR_OP_##name, type, 3, {a, b, c, 0}}
#define OP4(name, type, a, b, c, d)                                                                \
    {                                                                                              \
        DXIL_IR_OP_##name, type, 4, {                                                              \
            a, b, c, d                                                                             \
        }                                                                                          \
    }
#define COMPARES(name) OP2(name##32, U1, U32, U32), OP2(name##64, U1, U64, U64)

static const fold_op_t fold_ops[] = {
    OP2(IAdd32, U32, U32, U32),
    OP2(IAdd32, U32, U32, U32),
    OP2(IAdd64, U64, U64, U64),
    OP2(ISub32, U32, U32, U32),
    OP2(ISub64, U64, U64, U64),
    OP2(IMul32, U32, U32, U32),
    OP2(IMul64, U64, U64, U64),
    OP2(UMulHi, U32, U32, U32),
    OP2(UDiv32, U32, U32, U32),
    OP2(UMod32, U32, U32, U32),
    OP1(INeg32, U32, U32),
    OP1(INeg64, U64, U64),
    OP1(IAbs32, U32, U32),
    OP2(ShiftLeftLogical32, U32, U32, U32),
    OP2(ShiftLeftLogical64, U64, U64, U32),
    OP2(ShiftRightLogical32, U32, U32, U32),
    OP2(ShiftRightLogical64, U64, U64, U32),
    OP2(ShiftRightArithmetic32, U32, U32, U32),
    OP2(ShiftRightArithmetic64, U64, U64, U32),
    OP2(BitwiseAnd32, U32, U32, U32),
    OP2(BitwiseAnd64, U64, U64, U64),
    OP2(BitwiseOr32, U32, U32, U32),
    OP2(BitwiseOr64, U64, U64, U64),
    OP2(BitwiseXor32, U32, U32, U32),
    OP2(BitwiseXor64, U64, U64, U64),
    OP1(BitwiseNot32, U32, U32),
    OP1(BitwiseNot64, U64, U64),
    OP3(BitFieldUExtract, U32, U32, U32, U32),
    OP3(BitFieldSExtract, U32, U32, U32, U32),
    OP4(BitFieldInsert32, U32, U32, U32, U32, U32),
    OP4(BitFieldInsert64, U64, U64, U64, U32, U32),
    OP1(BitReverse32, U32, U32),
    OP1(BitCount32, U32, U32),
    OP1(BitCount64, U32, U64),
    OP2(SMin32, U32, U32, U32),
    OP2(SMax32, U32, U32, U32),
    OP2(UMin32, U32, U32, U32),
    OP2(UMax32, U32, U32, U32),
    COMPARES(SLessThan),
    COMPARES(ULessThan),
    COMPARES(SLessThanEqual),
    COMPARES(ULessThanEqual),
    COMPARES(SGreaterThan),
    COMPARES(UGreaterThan),
    COMPARES(SGreaterThanEqual),
    COMPARES(UGreaterThanEqual),
    COMPARES(IEqual),
    COMPARES(INotEqual),
    OP2(LogicalAnd, U1, U1, U1),
    OP2(LogicalOr, U1, U1, U1),
    OP2(LogicalXor, U1, U1, U1),
    OP1(LogicalNot, U1, U1),
    OP3(SelectU1, U1, U1, U1, U1),
    OP3(SelectU32, U32, U1, U32, U32),
    OP3(SelectU64, U64, U1, U64, U64),
    OP1(ConvertU64U32, U64, U32),
};

static int less_signed(uint64_t a, uint64_t b, int bits) {
    const int a_negative = (int)(a >> (bits - 1) & 1);
    const int b_negative = (int)(b >> (bits - 1) & 1);
    return a_negative != b_negative ? a_negative : a < b;
}

static uint64_t shift_right_by_ones(uint64_t value, uint32_t shift, int bits, int is_signed) {
    const uint64_t top = is_signed ? value & (uint64_t)1 << (bits - 1) : 0;
    while (shift--) {
        value = value >> 1 | top;
    }
    return value;
}

/* What the hardware gives, a bit at a time where that is simple. @defined: cleared where a
 * GPU may give anything. */
static uint64_t evaluate(uint32_t op, const uint64_t* v, int* defined) {
    const uint64_t low = 0xFFFFFFFFu;
    uint64_t result = 0;
    uint32_t i;

#define COMPARE_CASES(name, by_sign, by_size)                                                      \
    case DXIL_IR_OP_S##name##32:                                                                   \
        return (uint64_t)(by_sign(v, 32));                                                         \
    case DXIL_IR_OP_S##name##64:                                                                   \
        return (uint64_t)(by_sign(v, 64));                                                         \
    case DXIL_IR_OP_U##name##32:                                                                   \
    case DXIL_IR_OP_U##name##64:                                                                   \
        return (uint64_t)(by_size)
#define LT(v, bits) less_signed((v)[0], (v)[1], bits)
#define LE(v, bits) !less_signed((v)[1], (v)[0], bits)
#define GT(v, bits) less_signed((v)[1], (v)[0], bits)
#define GE(v, bits) !less_signed((v)[0], (v)[1], bits)

    switch (op) {
    case DXIL_IR_OP_IAdd32:
        return (v[0] + v[1]) & low;
    case DXIL_IR_OP_IAdd64:
        return v[0] + v[1];
    case DXIL_IR_OP_ISub32:
        return (v[0] - v[1]) & low;
    case DXIL_IR_OP_ISub64:
        return v[0] - v[1];
    case DXIL_IR_OP_IMul32:
        return (v[0] * v[1]) & low;
    case DXIL_IR_OP_IMul64:
        return v[0] * v[1];
    case DXIL_IR_OP_UMulHi:
        return (v[0] * v[1]) >> 32;
    case DXIL_IR_OP_UDiv32:
    case DXIL_IR_OP_UMod32:
        if (!v[1]) {
            *defined = 0;
            return 0;
        }
        return op == DXIL_IR_OP_UDiv32 ? v[0] / v[1] : v[0] % v[1];
    case DXIL_IR_OP_INeg32:
        return (~v[0] + 1) & low;
    case DXIL_IR_OP_INeg64:
        return ~v[0] + 1;
    case DXIL_IR_OP_IAbs32:
        return v[0] >> 31 ? (~v[0] + 1) & low : v[0];
    case DXIL_IR_OP_ShiftLeftLogical32:
    case DXIL_IR_OP_ShiftRightLogical32:
    case DXIL_IR_OP_ShiftRightArithmetic32:
        if (v[1] >= 32) {
            *defined = 0;
            return 0;
        }
        return op == DXIL_IR_OP_ShiftLeftLogical32
                   ? (v[0] << v[1]) & low
                   : shift_right_by_ones(v[0], (uint32_t)v[1], 32,
                                         op == DXIL_IR_OP_ShiftRightArithmetic32);
    case DXIL_IR_OP_ShiftLeftLogical64:
    case DXIL_IR_OP_ShiftRightLogical64:
    case DXIL_IR_OP_ShiftRightArithmetic64:
        if (v[1] >= 64) {
            *defined = 0;
            return 0;
        }
        return op == DXIL_IR_OP_ShiftLeftLogical64
                   ? v[0] << v[1]
                   : shift_right_by_ones(v[0], (uint32_t)v[1], 64,
                                         op == DXIL_IR_OP_ShiftRightArithmetic64);
    case DXIL_IR_OP_BitwiseAnd32:
    case DXIL_IR_OP_BitwiseAnd64:
    case DXIL_IR_OP_LogicalAnd:
        return v[0] & v[1];
    case DXIL_IR_OP_BitwiseOr32:
    case DXIL_IR_OP_BitwiseOr64:
    case DXIL_IR_OP_LogicalOr:
        return v[0] | v[1];
    case DXIL_IR_OP_BitwiseXor32:
    case DXIL_IR_OP_BitwiseXor64:
    case DXIL_IR_OP_LogicalXor:
        return v[0] ^ v[1];
    case DXIL_IR_OP_BitwiseNot32:
        return ~v[0] & low;
    case DXIL_IR_OP_BitwiseNot64:
        return ~v[0];
    case DXIL_IR_OP_LogicalNot:
        return !v[0];
    case DXIL_IR_OP_BitFieldUExtract:
    case DXIL_IR_OP_BitFieldSExtract: {
        uint32_t last = 0;
        if (v[1] >= 32) {
            *defined = 0;
            return 0;
        }
        for (i = 0; i < v[2] && i + v[1] < 32; i++) {
            last = (uint32_t)(v[0] >> (i + v[1]) & 1);
            result |= (uint64_t)last << i;
        }
        for (; op == DXIL_IR_OP_BitFieldSExtract && i < 32; i++) {
            result |= (uint64_t)last << i;
        }
        return result;
    }
    case DXIL_IR_OP_BitFieldInsert32:
    case DXIL_IR_OP_BitFieldInsert64: {
        const uint32_t width = op == DXIL_IR_OP_BitFieldInsert32 ? 32 : 64;
        if (v[2] >= width) {
            *defined = 0;
            return 0;
        }
        result = v[0];
        for (i = 0; i < v[3] && i + v[2] < width; i++) {
            const uint64_t bit = (uint64_t)1 << (i + v[2]);
            result = v[1] >> i & 1 ? result | bit : result & ~bit;
        }
        return result;
    }
    case DXIL_IR_OP_BitReverse32:
        for (i = 0; i < 32; i++) {
            result |= (v[0] >> i & 1) << (31 - i);
        }
        return result;
    case DXIL_IR_OP_BitCount32:
    case DXIL_IR_OP_BitCount64:
        for (i = 0; i < 64; i++) {
            result += v[0] >> i & 1;
        }
        return result;
    case DXIL_IR_OP_SMin32:
        return less_signed(v[0], v[1], 32) ? v[0] : v[1];
    case DXIL_IR_OP_SMax32:
        return less_signed(v[0], v[1], 32) ? v[1] : v[0];
    case DXIL_IR_OP_UMin32:
        return v[0] < v[1] ? v[0] : v[1];
    case DXIL_IR_OP_UMax32:
        return v[0] < v[1] ? v[1] : v[0];
        COMPARE_CASES(LessThan, LT, v[0] < v[1]);
        COMPARE_CASES(LessThanEqual, LE, v[0] <= v[1]);
        COMPARE_CASES(GreaterThan, GT, v[0] > v[1]);
        COMPARE_CASES(GreaterThanEqual, GE, v[0] >= v[1]);
    case DXIL_IR_OP_IEqual32:
    case DXIL_IR_OP_IEqual64:
        return v[0] == v[1];
    case DXIL_IR_OP_INotEqual32:
    case DXIL_IR_OP_INotEqual64:
        return v[0] != v[1];
    case DXIL_IR_OP_SelectU1:
    case DXIL_IR_OP_SelectU32:
    case DXIL_IR_OP_SelectU64:
        return v[0] ? v[1] : v[2];
    case DXIL_IR_OP_ConvertU64U32:
        return v[0];
    default:
        fail("an operation this test does not know", op);
        return 0;
    }
}

#define FOLD_INPUTS 6
#define FOLD_INSTS 30
#define FOLD_ROUNDS 20000

static uint64_t constant_of(uint32_t type) {
    const uint64_t mask = type == U1 ? 1 : type == U32 ? 0xFFFFFFFFu : ~(uint64_t)0;
    switch (next_random() % 6) {
    case 0:
        return 0;
    case 1:
        return 1;
    case 2:
        return mask;
    case 3:
        return next_random() % 70 & mask;
    case 4:
        return (uint64_t)1 << next_random() % 64 & mask;
    default:
        return ((uint64_t)next_random() << 36 ^ (uint64_t)next_random() << 20 ^ next_random()) &
               mask;
    }
}

/* The values of a block's instructions, into their marks' place. Returns the sum of what is
 * stored. */
static uint64_t run_block(list_hook_t* root, uint64_t* values, uint32_t* count, int* defined) {
    uint64_t sum = 1;
    list_hook_t* hook;

    list_for_each(hook, root) {
        ir_inst_t* const inst = (ir_inst_t*)(void*)hook;
        uint64_t v[4];
        uint32_t i;

        if (inst->op == DXIL_IR_OP_Void || inst->op == DXIL_IR_OP_GetUserData) {
            continue;
        }
        for (i = 0; i < inst->num_args; i++) {
            const ir_arg_t* const arg = &inst->args[i];
            v[i] = arg->value_type == IR_VALUE_INST
                       ? values[((ir_inst_t*)(uintptr_t)arg->value_bits)->scc_index]
                       : arg->value_bits;
        }
        if (inst->op == DXIL_IR_OP_SetScalarRegister) {
            sum = (sum ^ v[0]) * 0x100000001B3u;
            continue;
        }
        if (inst->scc_index == 0) {
            inst->scc_index = (*count)++;
        }
        values[inst->scc_index] = evaluate(inst->op, v, defined);
    }
    return sum;
}

static void fold_blocks(ir_inst_pool_t* pool) {
    static uint64_t values[4 * FOLD_INSTS + FOLD_INPUTS + 1];
    unsigned long folded = 0;
    unsigned long looked_at = 0;
    int round;

    for (round = 0; round < FOLD_ROUNDS; round++) {
        ir_inst_t* made[FOLD_INPUTS + FOLD_INSTS];
        uint32_t types[FOLD_INPUTS + FOLD_INSTS];
        list_hook_t root;
        list_hook_t* hook;
        uint64_t before;
        uint64_t after;
        uint32_t count = 1;
        int defined = 1;
        uint32_t n;
        uint32_t i;

        ir_inst_pool_reset(pool);
        list_hook_init(&root);
        for (n = 0; n < FOLD_INPUTS; n++) {
            types[n] = n < 1 ? U1 : n < 4 ? U32 : U64;
            made[n] = ir_inst_new(pool, DXIL_IR_OP_GetUserData, 0, 0);
            made[n]->scc_index = count;
            values[count++] = constant_of(types[n]);
            list_hook_link_before(&made[n]->hook, &root);
        }
        for (; n < FOLD_INPUTS + FOLD_INSTS; n++) {
            const fold_op_t* const op =
                &fold_ops[next_random() % (sizeof(fold_ops) / sizeof(fold_ops[0]))];
            ir_inst_t* const inst = ir_inst_new(pool, op->op, op->num_args, 0);
            const uint32_t constants = next_random() % 4;

            for (i = 0; i < op->num_args; i++) {
                const uint32_t start = next_random() % n;
                uint32_t k = start;
                /* A result of the type wanted, made earlier */
                while (types[k] != op->arg_types[i]) {
                    k = (k + 1) % n;
                }
                if (next_random() % 4 < constants) {
                    ir_inst_set_arg(inst, i, op->arg_types[i], constant_of(op->arg_types[i]));
                } else {
                    ir_inst_set_arg(inst, i, IR_VALUE_INST, (uint64_t)(uintptr_t)made[k]);
                }
            }
            types[n] = op->type;
            made[n] = inst;
            list_hook_link_before(&inst->hook, &root);
        }
        for (i = FOLD_INPUTS; i < n; i++) {
            ir_inst_t* const store = ir_inst_new(pool, DXIL_IR_OP_SetScalarRegister, 1, 0);
            ir_inst_set_arg(store, 0, IR_VALUE_INST, (uint64_t)(uintptr_t)made[i]);
            list_hook_link_before(&store->hook, &root);
        }
        before = run_block(&root, values, &count, &defined);
        ir_fold_constants(&root);
        list_for_each(hook, &root) {
            const ir_inst_t* const inst = (const ir_inst_t*)(const void*)hook;
            folded += inst->op == DXIL_IR_OP_Void;
            if (inst->op == DXIL_IR_OP_Void && (inst->uses || inst->num_args)) {
                fail("something is left of an instruction folded away", (unsigned long)round);
            }
        }
        if (!defined) {
            continue; /* a GPU may give anything here */
        }
        looked_at++;
        after = run_block(&root, values, &count, &defined);
        if (before != after) {
            fail("a block gives something else once folded", (unsigned long)round);
        }
    }
    if (looked_at < FOLD_ROUNDS / 20 || folded < FOLD_ROUNDS) {
        fail("too little was folded to say anything", folded);
    }
}

/* What the made-up blocks have none of */
static void fold_others(ir_inst_pool_t* pool) {
    uint64_t args[4];
    uint64_t bits;
    list_hook_t root;
    ir_inst_t* vector;
    ir_inst_t* pack;
    ir_inst_t* user;
    ir_inst_t* parts[4];
    uint32_t i;

    memset(args, 0, sizeof(args));
    args[0] = 16777217; /* halfway between two floats: to the even one */
    if (ir_fold_op(DXIL_IR_OP_ConvertF32U32, args, &bits) != IR_VALUE_F32 || bits != 0x4B800000u) {
        fail("a number made a float", (unsigned long)bits);
    }
    args[0] = 0x3F800000u;
    if (ir_fold_op(DXIL_IR_OP_FPNeg32, args, &bits) != IR_VALUE_F32 || bits != 0xBF800000u) {
        fail("a float's sign", (unsigned long)bits);
    }
    if (ir_fold_op(DXIL_IR_OP_UDiv32, args, &bits) != IR_VALUE_NONE ||
        ir_fold_op(DXIL_IR_OP_UMod32, args, &bits) != IR_VALUE_NONE) {
        fail("a division by 0 has a result", 0);
    }

    /* A vector taken apart and put together again; the halves of a constant */
    ir_inst_pool_reset(pool);
    list_hook_init(&root);
    vector = ir_inst_new(pool, DXIL_IR_OP_LoadBufferU32x4, 2, 0);
    list_hook_link_before(&vector->hook, &root);
    pack = ir_inst_new(pool, DXIL_IR_OP_CompositeConstructU32x4, 4, 0);
    for (i = 0; i < 4; i++) {
        parts[i] = ir_inst_new(pool, DXIL_IR_OP_CompositeExtractU32x4, 2, 0);
        ir_inst_set_arg(parts[i], 0, IR_VALUE_INST, (uint64_t)(uintptr_t)vector);
        ir_inst_set_arg(parts[i], 1, IR_VALUE_U32, i);
        list_hook_link_before(&parts[i]->hook, &root);
        ir_inst_set_arg(pack, i, IR_VALUE_INST, (uint64_t)(uintptr_t)parts[i]);
    }
    list_hook_link_before(&pack->hook, &root);
    user = ir_inst_new(pool, DXIL_IR_OP_StoreBufferU32x4, 3, 0);
    ir_inst_set_arg(user, 2, IR_VALUE_INST, (uint64_t)(uintptr_t)pack);
    list_hook_link_before(&user->hook, &root);
    pack = ir_inst_new(pool, DXIL_IR_OP_UnpackUint2x32, 1, 0);
    ir_inst_set_arg(pack, 0, IR_VALUE_U64, (uint64_t)7 << 32 | 9);
    list_hook_link_before(&pack->hook, &root);
    parts[0] = ir_inst_new(pool, DXIL_IR_OP_CompositeExtractU32x2, 2, 0);
    ir_inst_set_arg(parts[0], 0, IR_VALUE_INST, (uint64_t)(uintptr_t)pack);
    ir_inst_set_arg(parts[0], 1, IR_VALUE_U32, 1);
    list_hook_link_before(&parts[0]->hook, &root);
    ir_inst_set_arg(user, 0, IR_VALUE_INST, (uint64_t)(uintptr_t)parts[0]);
    ir_fold_constants(&root);
    if (user->args[2].value_bits != (uint64_t)(uintptr_t)vector) {
        fail("a vector put together of its own components stays", 0);
    }
    if (user->args[0].value_type != IR_VALUE_U32 || user->args[0].value_bits != 7) {
        fail("the upper half of a constant", (unsigned long)user->args[0].value_bits);
    }
}

int main(void) {
    ir_inst_pool_t pool;
    const void* chunks;
    const void* last;
    uint32_t mark;
    int round;

    memset(&pool, 0, sizeof(pool));
    work(&pool);
    chunks = pool.kept.first_chunk;
    last = pool.kept.current_chunk;
    if (chunks == last) {
        fail("one chunk was enough: not much of a test", 0);
    }
    for (round = 0; round < 3; round++) {
        random_state = 1;
        ir_inst_pool_reset(&pool);
        work(&pool);
        if (pool.kept.first_chunk != chunks || pool.kept.current_chunk != last) {
            fail("the same work took more memory", (unsigned long)round);
        }
    }
    mark = ir_inst_pool_new_mark(&pool);
    pool.last_mark = 0xFFFFFFFFu;
    if (!mark || !ir_inst_pool_new_mark(&pool)) {
        fail("a mark is 0", 0);
    }
    fold_blocks(&pool);
    fold_others(&pool);
    ir_inst_pool_free(&pool);
    if (failures) {
        return 1;
    }
    printf("ir_inst_test: ok\n");
    return 0;
}
