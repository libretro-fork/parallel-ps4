/* SPDX-FileCopyrightText: Copyright 2021 yuzu Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "shader_recompiler/ir/passes/fold_constants.h"

#include <string.h>

#include "shader_recompiler/backend/dxil/dxil_ir_opcodes.h"

#define ALL_ONES_32 0xFFFFFFFFu
#define ALL_ONES_64 (~(uint64_t)0)

/* Two's complement, whatever the compiler makes of signed overflow */
static uint32_t shift_right_signed_32(uint32_t value, uint32_t shift) {
    const uint32_t sign = 0u - (value >> 31);
    return (value ^ sign) >> shift ^ sign;
}

static uint64_t shift_right_signed_64(uint64_t value, uint32_t shift) {
    const uint64_t sign = (uint64_t)0 - (value >> 63);
    return (value ^ sign) >> shift ^ sign;
}

/* Signed numbers in the order of unsigned ones */
static uint32_t ordered_32(uint64_t value) {
    return (uint32_t)value ^ 0x80000000u;
}

static uint64_t ordered_64(uint64_t value) {
    return value ^ (uint64_t)1 << 63;
}

static uint32_t count_bits(uint64_t value) {
    uint32_t count = 0;

    for (; value; value &= value - 1) {
        count++;
    }
    return count;
}

static uint32_t reverse_bits(uint32_t value) {
    value = (value & 0x55555555u) << 1 | (value >> 1 & 0x55555555u);
    value = (value & 0x33333333u) << 2 | (value >> 2 & 0x33333333u);
    value = (value & 0x0F0F0F0Fu) << 4 | (value >> 4 & 0x0F0F0F0Fu);
    value = (value & 0x00FF00FFu) << 8 | (value >> 8 & 0x00FF00FFu);
    return value << 16 | value >> 16;
}

/* The bits of the field that are there: the hardware leaves out what lies past the end */
static uint32_t field_bits(uint32_t offset, uint32_t bits, uint32_t width) {
    return bits > width - offset ? width - offset : bits;
}

static uint32_t extract_bits(uint32_t base, uint32_t offset, uint32_t bits, int is_signed) {
    bits = field_bits(offset, bits, 32);
    if (!bits) {
        return 0;
    }
    base <<= 32 - offset - bits;
    return is_signed ? shift_right_signed_32(base, 32 - bits) : base >> (32 - bits);
}

static uint64_t insert_bits(uint64_t base, uint64_t insert, uint32_t offset, uint32_t bits,
                            uint32_t width) {
    uint64_t mask;

    bits = field_bits(offset, bits, width);
    if (!bits) {
        return base;
    }
    mask = ALL_ONES_64 >> (64 - bits) << offset;
    return (base & ~mask) | (insert << offset & mask);
}

#define GIVE(type, value)                                                                          \
    *result_bits = (value);                                                                        \
    return IR_VALUE_##type
#define GIVE_IF(condition, type, value)                                                            \
    if (!(condition)) {                                                                            \
        return IR_VALUE_NONE;                                                                      \
    }                                                                                              \
    GIVE(type, value)

uint32_t ir_fold_op(uint32_t op, const uint64_t* args, uint64_t* result_bits) {
    const uint64_t a = args[0];
    const uint64_t b = args[1];
    const uint32_t a32 = (uint32_t)a;
    const uint32_t b32 = (uint32_t)b;

    switch (op) {
    case DXIL_IR_OP_IAdd32:
        GIVE(U32, (uint32_t)(a32 + b32));
    case DXIL_IR_OP_IAdd64:
        GIVE(U64, a + b);
    case DXIL_IR_OP_ISub32:
        GIVE(U32, (uint32_t)(a32 - b32));
    case DXIL_IR_OP_ISub64:
        GIVE(U64, a - b);
    case DXIL_IR_OP_IMul32:
        GIVE(U32, (uint32_t)(a32 * b32));
    case DXIL_IR_OP_IMul64:
        GIVE(U64, a * b);
    case DXIL_IR_OP_UMulHi:
        GIVE(U32, a * b >> 32);
    case DXIL_IR_OP_UDiv32:
        GIVE_IF(b32, U32, a32 / b32);
    case DXIL_IR_OP_UMod32:
        GIVE_IF(b32, U32, a32 % b32);
    case DXIL_IR_OP_INeg32:
        GIVE(U32, (uint32_t)(0u - a32));
    case DXIL_IR_OP_INeg64:
        GIVE(U64, (uint64_t)0 - a);
    case DXIL_IR_OP_IAbs32:
        GIVE(U32, a32 >> 31 ? (uint32_t)(0u - a32) : a32);
    case DXIL_IR_OP_ShiftLeftLogical32:
        GIVE_IF(b32 < 32, U32, (uint32_t)(a32 << b32));
    case DXIL_IR_OP_ShiftLeftLogical64:
        GIVE_IF(b32 < 64, U64, a << b32);
    case DXIL_IR_OP_ShiftRightLogical32:
        GIVE_IF(b32 < 32, U32, a32 >> b32);
    case DXIL_IR_OP_ShiftRightLogical64:
        GIVE_IF(b32 < 64, U64, a >> b32);
    case DXIL_IR_OP_ShiftRightArithmetic32:
        GIVE_IF(b32 < 32, U32, shift_right_signed_32(a32, b32));
    case DXIL_IR_OP_ShiftRightArithmetic64:
        GIVE_IF(b32 < 64, U64, shift_right_signed_64(a, b32));
    case DXIL_IR_OP_BitwiseAnd32:
        GIVE(U32, a & b);
    case DXIL_IR_OP_BitwiseAnd64:
        GIVE(U64, a & b);
    case DXIL_IR_OP_BitwiseOr32:
        GIVE(U32, a | b);
    case DXIL_IR_OP_BitwiseOr64:
        GIVE(U64, a | b);
    case DXIL_IR_OP_BitwiseXor32:
        GIVE(U32, a ^ b);
    case DXIL_IR_OP_BitwiseXor64:
        GIVE(U64, a ^ b);
    case DXIL_IR_OP_BitwiseNot32:
        GIVE(U32, (uint32_t)~a32);
    case DXIL_IR_OP_BitwiseNot64:
        GIVE(U64, ~a);
    case DXIL_IR_OP_BitFieldUExtract:
        GIVE_IF(b32 < 32, U32, extract_bits(a32, b32, (uint32_t)args[2], 0));
    case DXIL_IR_OP_BitFieldSExtract:
        GIVE_IF(b32 < 32, U32, extract_bits(a32, b32, (uint32_t)args[2], 1));
    case DXIL_IR_OP_BitFieldInsert32:
        GIVE_IF((uint32_t)args[2] < 32, U32,
                insert_bits(a, b, (uint32_t)args[2], (uint32_t)args[3], 32));
    case DXIL_IR_OP_BitFieldInsert64:
        GIVE_IF((uint32_t)args[2] < 64, U64,
                insert_bits(a, b, (uint32_t)args[2], (uint32_t)args[3], 64));
    case DXIL_IR_OP_BitReverse32:
        GIVE(U32, reverse_bits(a32));
    case DXIL_IR_OP_BitCount32:
    case DXIL_IR_OP_BitCount64:
        GIVE(U32, count_bits(a));
    case DXIL_IR_OP_SMin32:
        GIVE(U32, ordered_32(a) < ordered_32(b) ? a : b);
    case DXIL_IR_OP_SMax32:
        GIVE(U32, ordered_32(a) < ordered_32(b) ? b : a);
    case DXIL_IR_OP_UMin32:
        GIVE(U32, a < b ? a : b);
    case DXIL_IR_OP_UMax32:
        GIVE(U32, a < b ? b : a);
    case DXIL_IR_OP_SLessThan32:
        GIVE(U1, ordered_32(a) < ordered_32(b));
    case DXIL_IR_OP_SLessThan64:
        GIVE(U1, ordered_64(a) < ordered_64(b));
    case DXIL_IR_OP_ULessThan32:
    case DXIL_IR_OP_ULessThan64:
        GIVE(U1, a < b);
    case DXIL_IR_OP_SLessThanEqual32:
        GIVE(U1, ordered_32(a) <= ordered_32(b));
    case DXIL_IR_OP_SLessThanEqual64:
        GIVE(U1, ordered_64(a) <= ordered_64(b));
    case DXIL_IR_OP_ULessThanEqual32:
    case DXIL_IR_OP_ULessThanEqual64:
        GIVE(U1, a <= b);
    case DXIL_IR_OP_SGreaterThan32:
        GIVE(U1, ordered_32(a) > ordered_32(b));
    case DXIL_IR_OP_SGreaterThan64:
        GIVE(U1, ordered_64(a) > ordered_64(b));
    case DXIL_IR_OP_UGreaterThan32:
    case DXIL_IR_OP_UGreaterThan64:
        GIVE(U1, a > b);
    case DXIL_IR_OP_SGreaterThanEqual32:
        GIVE(U1, ordered_32(a) >= ordered_32(b));
    case DXIL_IR_OP_SGreaterThanEqual64:
        GIVE(U1, ordered_64(a) >= ordered_64(b));
    case DXIL_IR_OP_UGreaterThanEqual32:
    case DXIL_IR_OP_UGreaterThanEqual64:
        GIVE(U1, a >= b);
    case DXIL_IR_OP_IEqual32:
    case DXIL_IR_OP_IEqual64:
        GIVE(U1, a == b);
    case DXIL_IR_OP_INotEqual32:
    case DXIL_IR_OP_INotEqual64:
        GIVE(U1, a != b);
    case DXIL_IR_OP_LogicalAnd:
        GIVE(U1, a & b);
    case DXIL_IR_OP_LogicalOr:
        GIVE(U1, a | b);
    case DXIL_IR_OP_LogicalXor:
        GIVE(U1, a ^ b);
    case DXIL_IR_OP_LogicalNot:
        GIVE(U1, a ^ 1);
    case DXIL_IR_OP_FPNeg32:
        GIVE(F32, a32 ^ 0x80000000u);
    case DXIL_IR_OP_BitCastF32U32:
        GIVE(F32, a);
    case DXIL_IR_OP_BitCastU32F32:
        GIVE(U32, a);
    case DXIL_IR_OP_ConvertU64U32:
        GIVE(U64, a);
    case DXIL_IR_OP_ConvertF32U32: {
        const float value = (float)a32;
        uint32_t bits;
        memcpy(&bits, &value, sizeof(bits));
        GIVE(F32, bits);
    }
    default:
        return IR_VALUE_NONE;
    }
}

static int is_constant(const ir_arg_t* arg) {
    return arg->value_type != IR_VALUE_INST;
}

static const ir_inst_t* arg_inst(const ir_arg_t* arg) {
    return (const ir_inst_t*)(uintptr_t)arg->value_bits;
}

static void give(ir_inst_t* inst, uint32_t value_type, uint64_t value_bits) {
    ir_inst_replace_uses(inst, value_type, value_bits);
    ir_inst_replace_op(inst, DXIL_IR_OP_Void, 0);
}

static void give_arg(ir_inst_t* inst, const ir_arg_t* arg) {
    give(inst, arg->value_type, arg->value_bits);
}

/* If every operand is a constant: whether the result was found */
static int fold_all(ir_inst_t* inst) {
    uint64_t args[4];
    uint64_t result_bits;
    uint32_t value_type;
    uint32_t i;

    if (inst->num_args > 4) {
        return 0;
    }
    args[0] = 0;
    args[1] = 0;
    for (i = 0; i < inst->num_args; i++) {
        if (is_constant(&inst->args[i]) == 0) {
            return 0;
        }
        args[i] = inst->args[i].value_bits;
    }
    value_type = ir_fold_op(inst->op, args, &result_bits);
    if (value_type == IR_VALUE_NONE) {
        return 0;
    }
    give(inst, value_type, result_bits);
    return 1;
}

/* Of an operation that can be done in any order: a constant goes last, and is joined with that
 * of the operation the other operand came from */
static void join_constants(ir_inst_t* inst) {
    ir_arg_t* const args = inst->args;
    const ir_inst_t* inner;
    uint64_t both[2];
    uint64_t joined;
    uint32_t value_type;

    if (is_constant(&args[0])) {
        const ir_arg_t constant = args[0];
        ir_inst_set_arg(inst, 0, args[1].value_type, args[1].value_bits);
        ir_inst_set_arg(inst, 1, constant.value_type, constant.value_bits);
    }
    if (is_constant(&args[0]) || !is_constant(&args[1])) {
        return;
    }
    inner = arg_inst(&args[0]);
    if (inner->op != inst->op || !is_constant(&inner->args[1])) {
        return;
    }
    both[0] = args[1].value_bits;
    both[1] = inner->args[1].value_bits;
    value_type = ir_fold_op(inst->op, both, &joined);
    ir_inst_set_arg(inst, 0, inner->args[0].value_type, inner->args[0].value_bits);
    ir_inst_set_arg(inst, 1, value_type, joined);
}

/* @index: which operand is a constant. Whether the operation then does nothing to the other
 * (it is given in its place), or has one result whatever the other is */
static int fold_one_constant(ir_inst_t* inst, uint32_t index) {
    const ir_arg_t* const constant = &inst->args[index];
    const ir_arg_t* const other = &inst->args[1 - index];
    const uint64_t bits = constant->value_bits;
    uint64_t keeps = 0; /* the constant that leaves the other as it is */
    uint64_t rules = 0; /* the one the result is, whatever the other is */
    int has_rule = 0;

    switch (inst->op) {
    case DXIL_IR_OP_IAdd32:
    case DXIL_IR_OP_IAdd64:
    case DXIL_IR_OP_BitwiseXor32:
    case DXIL_IR_OP_BitwiseXor64:
    case DXIL_IR_OP_LogicalXor:
        break;
    case DXIL_IR_OP_ISub32:
    case DXIL_IR_OP_ISub64:
    case DXIL_IR_OP_ShiftLeftLogical32:
    case DXIL_IR_OP_ShiftLeftLogical64:
    case DXIL_IR_OP_ShiftRightLogical32:
    case DXIL_IR_OP_ShiftRightLogical64:
    case DXIL_IR_OP_ShiftRightArithmetic32:
    case DXIL_IR_OP_ShiftRightArithmetic64:
        if (index == 0) {
            return 0;
        }
        break;
    case DXIL_IR_OP_IMul32:
    case DXIL_IR_OP_IMul64:
    case DXIL_IR_OP_LogicalAnd:
        keeps = 1;
        has_rule = 1;
        break;
    case DXIL_IR_OP_BitwiseAnd32:
    case DXIL_IR_OP_UMin32:
        keeps = ALL_ONES_32;
        has_rule = 1;
        break;
    case DXIL_IR_OP_BitwiseAnd64:
        keeps = ALL_ONES_64;
        has_rule = 1;
        break;
    case DXIL_IR_OP_BitwiseOr32:
    case DXIL_IR_OP_UMax32:
        rules = ALL_ONES_32;
        has_rule = 1;
        break;
    case DXIL_IR_OP_BitwiseOr64:
        rules = ALL_ONES_64;
        has_rule = 1;
        break;
    case DXIL_IR_OP_LogicalOr:
        rules = 1;
        has_rule = 1;
        break;
    default:
        return 0;
    }
    if (bits == keeps) {
        give_arg(inst, other);
        return 1;
    }
    if (has_rule && bits == rules) {
        give_arg(inst, constant);
        return 1;
    }
    return 0;
}

static void fold_integer(ir_inst_t* inst) {
    if (fold_all(inst) || inst->num_args != 2) {
        return;
    }
    switch (inst->op) {
    case DXIL_IR_OP_IAdd32:
    case DXIL_IR_OP_IAdd64:
    case DXIL_IR_OP_IMul32:
    case DXIL_IR_OP_IMul64:
    case DXIL_IR_OP_LogicalAnd:
    case DXIL_IR_OP_LogicalOr:
        join_constants(inst);
        break;
    default:
        break;
    }
    if (is_constant(&inst->args[1])) {
        fold_one_constant(inst, 1);
    } else if (is_constant(&inst->args[0])) {
        fold_one_constant(inst, 0);
    }
}

/* A bit field at a known place */
static void fold_extract_bits(ir_inst_t* inst) {
    uint32_t offset;
    uint32_t bits;

    if (fold_all(inst) || !is_constant(&inst->args[1]) || !is_constant(&inst->args[2])) {
        return;
    }
    offset = (uint32_t)inst->args[1].value_bits;
    if (offset >= 32) {
        return;
    }
    /* A field past the end is nothing a GPU has to give anything for */
    bits = field_bits(offset, (uint32_t)inst->args[2].value_bits, 32);
    if (bits == 0) {
        give(inst, IR_VALUE_U32, 0);
    } else if (bits == 32) {
        give_arg(inst, &inst->args[0]);
    } else if (bits != inst->args[2].value_bits) {
        ir_inst_set_arg(inst, 2, IR_VALUE_U32, bits);
    }
}

/* An operation on the result of its opposite */
static void fold_opposite(ir_inst_t* inst, uint32_t opposite) {
    const ir_arg_t* const arg = &inst->args[0];

    if (!is_constant(arg) && arg_inst(arg)->op == opposite) {
        give_arg(inst, &arg_inst(arg)->args[0]);
    }
}

/* The two halves of a constant */
static void fold_unpack_64(ir_inst_t* inst, uint32_t opposite) {
    const uint64_t bits = inst->args[0].value_bits;
    ir_inst_t* halves;

    if (!is_constant(&inst->args[0])) {
        fold_opposite(inst, opposite);
        return;
    }
    halves = ir_inst_new(inst->pool, DXIL_IR_OP_CompositeConstructU32x2, 2, 0);
    memcpy(halves->reg_tag, inst->reg_tag, sizeof(halves->reg_tag));
    halves->parent = inst->parent;
    ir_arg_init(&halves->args[0], IR_VALUE_U32, (uint32_t)bits);
    ir_arg_init(&halves->args[1], IR_VALUE_U32, bits >> 32);
    list_hook_link_before(&halves->hook, &inst->hook);
    give(inst, IR_VALUE_INST, (uintptr_t)halves);
}

/* A component of a vector that was put together, or had components set, just before */
static void fold_component(ir_inst_t* inst, uint32_t construct, uint32_t insert) {
    const ir_arg_t* vector = &inst->args[0];
    uint32_t component;

    if (!is_constant(&inst->args[1])) {
        return;
    }
    component = (uint32_t)inst->args[1].value_bits;
    while (!is_constant(vector)) {
        const ir_inst_t* const from = arg_inst(vector);

        if (from->op == construct) {
            give_arg(inst, &from->args[component]);
            return;
        }
        if (from->op != insert || !is_constant(&from->args[2])) {
            return;
        }
        if ((uint32_t)from->args[2].value_bits == component) {
            give_arg(inst, &from->args[1]);
            return;
        }
        vector = &from->args[0];
    }
}

/* A vector put together of all the components of another, each in its place */
static void fold_construct(ir_inst_t* inst, uint32_t extract) {
    const ir_arg_t* whole = NULL;
    uint32_t i;

    for (i = 0; i < inst->num_args; i++) {
        const ir_arg_t* const arg = &inst->args[i];
        const ir_inst_t* from;

        if (is_constant(arg)) {
            return;
        }
        from = arg_inst(arg);
        if (from->op != extract || !is_constant(&from->args[1]) || from->args[1].value_bits != i) {
            return;
        }
        if (!whole) {
            whole = &from->args[0];
        } else if (whole->value_type != from->args[0].value_type ||
                   whole->value_bits != from->args[0].value_bits) {
            return;
        }
    }
    if (whole) {
        give_arg(inst, whole);
    }
}

static void fold_select(ir_inst_t* inst) {
    const ir_arg_t* const args = inst->args;

    if (is_constant(&args[0])) {
        give_arg(inst, args[0].value_bits ? &args[1] : &args[2]);
    } else if (args[1].value_type == args[2].value_type &&
               args[1].value_bits == args[2].value_bits) {
        give_arg(inst, &args[1]);
    } else if (inst->op == DXIL_IR_OP_SelectU1 && is_constant(&args[1]) && is_constant(&args[2])) {
        if (args[1].value_bits) {
            give_arg(inst, &args[0]);
        } else {
            ir_inst_replace_op(inst, DXIL_IR_OP_LogicalNot, 1);
        }
    }
}

static void fold_inverse_ballot(ir_inst_t* inst) {
    const ir_arg_t* const lanes = &inst->args[0];

    if (!is_constant(lanes)) {
        fold_opposite(inst, DXIL_IR_OP_Ballot);
    } else if (lanes->value_bits == 0 || lanes->value_bits == ALL_ONES_64) {
        give(inst, IR_VALUE_U1, lanes->value_bits & 1);
    }
}

#define FOLD_PAIR(one, other)                                                                      \
    case DXIL_IR_OP_##one:                                                                         \
        fold_opposite(inst, DXIL_IR_OP_##other);                                                   \
        break;                                                                                     \
    case DXIL_IR_OP_##other:                                                                       \
        fold_opposite(inst, DXIL_IR_OP_##one);                                                     \
        break
#define FOLD_COMPONENTS(type)                                                                      \
    case DXIL_IR_OP_CompositeExtract##type:                                                        \
        fold_component(inst, DXIL_IR_OP_CompositeConstruct##type,                                  \
                       DXIL_IR_OP_CompositeInsert##type);                                          \
        break

static void fold_inst(ir_inst_t* inst) {
    switch (inst->op) {
    case DXIL_IR_OP_Phi:
    case DXIL_IR_OP_Void:
        break;
    case DXIL_IR_OP_DiscardCond:
        if (is_constant(&inst->args[0])) {
            ir_inst_replace_op(inst,
                               inst->args[0].value_bits ? DXIL_IR_OP_Discard : DXIL_IR_OP_Void, 0);
        }
        break;
    case DXIL_IR_OP_SelectU1:
    case DXIL_IR_OP_SelectU32:
    case DXIL_IR_OP_SelectF32:
    case DXIL_IR_OP_SelectU64:
        fold_select(inst);
        break;
    case DXIL_IR_OP_InverseBallot:
        fold_inverse_ballot(inst);
        break;
    case DXIL_IR_OP_UnpackUint2x32:
        fold_unpack_64(inst, DXIL_IR_OP_PackUint2x32);
        break;
    case DXIL_IR_OP_UnpackDouble2x32:
        fold_unpack_64(inst, DXIL_IR_OP_PackDouble2x32);
        break;
    case DXIL_IR_OP_PackUint2x32:
        fold_opposite(inst, DXIL_IR_OP_UnpackUint2x32);
        break;
    case DXIL_IR_OP_PackDouble2x32:
        fold_opposite(inst, DXIL_IR_OP_UnpackDouble2x32);
        break;
    case DXIL_IR_OP_LogicalNot:
        if (!fold_all(inst)) {
            fold_opposite(inst, DXIL_IR_OP_LogicalNot);
        }
        break;
    case DXIL_IR_OP_BitCastF32U32:
        if (!fold_all(inst)) {
            fold_opposite(inst, DXIL_IR_OP_BitCastU32F32);
        }
        break;
    case DXIL_IR_OP_BitCastU32F32:
        if (!fold_all(inst)) {
            fold_opposite(inst, DXIL_IR_OP_BitCastF32U32);
        }
        break;
        FOLD_PAIR(ConvertF32F16, ConvertF16F32);
        FOLD_PAIR(PackUnorm2x16, UnpackUnorm2x16);
        FOLD_PAIR(PackSnorm2x16, UnpackSnorm2x16);
        FOLD_PAIR(PackUint2x16, UnpackUint2x16);
        FOLD_PAIR(PackSint2x16, UnpackSint2x16);
        FOLD_PAIR(PackHalf2x16, UnpackHalf2x16);
        FOLD_PAIR(PackUnorm4x8, UnpackUnorm4x8);
        FOLD_PAIR(PackSnorm4x8, UnpackSnorm4x8);
        FOLD_PAIR(PackUint4x8, UnpackUint4x8);
        FOLD_PAIR(PackSint4x8, UnpackSint4x8);
        FOLD_PAIR(PackUfloat10_11_11, UnpackUfloat10_11_11);
        FOLD_PAIR(PackUnorm2_10_10_10, UnpackUnorm2_10_10_10);
        FOLD_PAIR(PackSnorm2_10_10_10, UnpackSnorm2_10_10_10);
        FOLD_PAIR(PackUint2_10_10_10, UnpackUint2_10_10_10);
        FOLD_PAIR(PackSint2_10_10_10, UnpackSint2_10_10_10);
        FOLD_COMPONENTS(U32x2);
        FOLD_COMPONENTS(U32x3);
        FOLD_COMPONENTS(U32x4);
        FOLD_COMPONENTS(F32x2);
        FOLD_COMPONENTS(F32x3);
        FOLD_COMPONENTS(F32x4);
    case DXIL_IR_OP_CompositeConstructU32x2:
        fold_construct(inst, DXIL_IR_OP_CompositeExtractU32x2);
        break;
    case DXIL_IR_OP_CompositeConstructU32x3:
        fold_construct(inst, DXIL_IR_OP_CompositeExtractU32x3);
        break;
    case DXIL_IR_OP_CompositeConstructU32x4:
        fold_construct(inst, DXIL_IR_OP_CompositeExtractU32x4);
        break;
    case DXIL_IR_OP_BitFieldUExtract:
    case DXIL_IR_OP_BitFieldSExtract:
        fold_extract_bits(inst);
        break;
    case DXIL_IR_OP_FPNeg32:
    case DXIL_IR_OP_ConvertF32U32:
    case DXIL_IR_OP_ConvertU64U32:
        fold_all(inst);
        break;
    default:
        if (inst->op >= DXIL_IR_OP_IAdd32 && inst->op <= DXIL_IR_OP_LogicalXor) {
            fold_integer(inst);
        }
        break;
    }
}

void ir_fold_constants(list_hook_t* root) {
    list_hook_t* hook;

    list_for_each(hook, root) {
        fold_inst((ir_inst_t*)(void*)hook);
    }
}
