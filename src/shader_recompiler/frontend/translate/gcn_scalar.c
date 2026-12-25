/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The scalar unit's instructions. A mask of 64 bits has one for each lane of the wave; whether it
 * is 0, which SCC says after some, is asked of each lane's own bit (InverseBallot). */

#include "shader_recompiler/frontend/translate/gcn_translate.h"

#include <stdio.h>

#include "common/c_bridge.h"

/* An smrd's offset that stands for the literal behind it */
#define SMRD_LITERAL 0xFFu

static ir_value_t source_word(const gcn_translator_t* translator, const gcn_operand_t* operand) {
    return gcn_source(translator, operand, IR_VALUE_U32);
}

static void set_scc(const gcn_translator_t* translator, ir_value_t condition) {
    ir_make_1(translator->place, DXIL_IR_OP_SetScc, condition);
}

/* Stores a result, and in SCC whether it is not 0 */
static void store_counting(const gcn_translator_t* translator, const gcn_inst_t* inst,
                           ir_value_t result) {
    const int is_wide = ir_value_type_of(result) == IR_VALUE_U64;

    gcn_store(translator, &inst->dst[0], result);
    set_scc(translator,
            ir_make_2(translator->place, is_wide ? DXIL_IR_OP_INotEqual64 : DXIL_IR_OP_INotEqual32,
                      result, is_wide ? ir_value_u64(0) : ir_value_u32(0)));
}

/* --- Arithmetic --- */

static ir_value_t sign_of(ir_place_t place, ir_value_t value) {
    return ir_make_2(place, DXIL_IR_OP_ShiftRightLogical32, value, ir_value_u32(31));
}

/* a + b or a - b of signed numbers, and in SCC whether it is past what 32 bits hold: the signs
 * are such that it can be, and the result's is not the first one's */
static void add_signed(const gcn_translator_t* translator, const gcn_inst_t* inst, ir_value_t a,
                       ir_value_t b, int is_sub) {
    const ir_place_t place = translator->place;
    const ir_value_t result =
        ir_make_2(place, is_sub ? DXIL_IR_OP_ISub32 : DXIL_IR_OP_IAdd32, a, b);
    ir_value_t can_be;
    ir_value_t is_turned;
    ir_value_t sign;

    gcn_store(translator, &inst->dst[0], result);
    sign = sign_of(place, a);
    can_be = ir_make_2(place, is_sub ? DXIL_IR_OP_INotEqual32 : DXIL_IR_OP_IEqual32, sign,
                       sign_of(place, b));
    is_turned = ir_make_2(place, DXIL_IR_OP_INotEqual32, sign, sign_of(place, result));
    set_scc(translator, ir_make_2(place, DXIL_IR_OP_LogicalAnd, can_be, is_turned));
}

/* a + b or a - b of unsigned numbers, with what was carried or borrowed before if @takes_carry.
 * The next is in SCC: a sum past 32 bits is below either number. */
static void add_unsigned(const gcn_translator_t* translator, const gcn_inst_t* inst, int is_sub,
                         int takes_carry) {
    const ir_place_t place = translator->place;
    const uint32_t op = is_sub ? DXIL_IR_OP_ISub32 : DXIL_IR_OP_IAdd32;
    const ir_value_t a = source_word(translator, &inst->src[0]);
    const ir_value_t b = source_word(translator, &inst->src[1]);
    const ir_value_t first = ir_make_2(place, op, a, b);
    ir_value_t result = first;
    ir_value_t carry = is_sub ? ir_make_2(place, DXIL_IR_OP_UGreaterThan32, b, a)
                              : ir_make_2(place, DXIL_IR_OP_ULessThan32, first, a);

    if (takes_carry) {
        const ir_value_t before = ir_make_select(place, ir_make_0(place, DXIL_IR_OP_GetScc),
                                                 ir_value_u32(1), ir_value_u32(0));
        ir_value_t second;

        result = ir_make_2(place, op, first, before);
        second = is_sub ? ir_make_2(place, DXIL_IR_OP_UGreaterThan32, before, first)
                        : ir_make_2(place, DXIL_IR_OP_ULessThan32, result, first);
        carry = ir_make_2(place, DXIL_IR_OP_LogicalOr, carry, second);
    }
    gcn_store(translator, &inst->dst[0], result);
    set_scc(translator, carry);
}

/* The lesser or the greater, and in SCC whether that is the first */
static void pick(const gcn_translator_t* translator, const gcn_inst_t* inst, uint32_t op) {
    const ir_place_t place = translator->place;
    const ir_value_t a = source_word(translator, &inst->src[0]);
    const ir_value_t result = ir_make_2(place, op, a, source_word(translator, &inst->src[1]));

    gcn_store(translator, &inst->dst[0], result);
    set_scc(translator, ir_make_2(place, DXIL_IR_OP_IEqual32, result, a));
}

static void multiply(const gcn_translator_t* translator, const gcn_inst_t* inst, ir_value_t a,
                     ir_value_t b) {
    gcn_store(translator, &inst->dst[0], ir_make_2(translator->place, DXIL_IR_OP_IMul32, a, b));
}

/* --- Bits --- */

/* What is turned over: nothing, the second operand first, or the result */
enum { TURN_NONE = 0, TURN_SECOND, TURN_RESULT };

typedef struct bit_op {
    uint16_t op_32;
    uint16_t op_64;
} bit_op_t;

static const bit_op_t op_and = {DXIL_IR_OP_BitwiseAnd32, DXIL_IR_OP_BitwiseAnd64};
static const bit_op_t op_or = {DXIL_IR_OP_BitwiseOr32, DXIL_IR_OP_BitwiseOr64};
static const bit_op_t op_xor = {DXIL_IR_OP_BitwiseXor32, DXIL_IR_OP_BitwiseXor64};

static ir_value_t turn_over(ir_place_t place, ir_value_t value) {
    return ir_make_sized(place, DXIL_IR_OP_BitwiseNot32, DXIL_IR_OP_BitwiseNot64, 0, &value, 1);
}

static ir_value_t combine(ir_place_t place, bit_op_t op, int turned, ir_value_t a, ir_value_t b) {
    ir_value_t operands[2];
    ir_value_t result;

    operands[0] = a;
    operands[1] = turned == TURN_SECOND ? turn_over(place, b) : b;
    result = ir_make_sized(place, op.op_32, op.op_64, 0, operands, 2);
    return turned == TURN_RESULT ? turn_over(place, result) : result;
}

/* Stores a mask of lanes, and in SCC whether there are any */
static void store_mask(const gcn_translator_t* translator, const gcn_inst_t* inst,
                       ir_value_t result) {
    set_scc(translator, ir_make_1(translator->place, DXIL_IR_OP_InverseBallot, result));
    gcn_store(translator, &inst->dst[0], result);
}

static void bitwise(const gcn_translator_t* translator, const gcn_inst_t* inst, bit_op_t op,
                    int turned, int is_wide) {
    const uint32_t type = is_wide ? IR_VALUE_U64 : IR_VALUE_U32;
    const ir_value_t a = gcn_source(translator, &inst->src[0], type);
    const ir_value_t b = gcn_source(translator, &inst->src[1], type);
    const ir_value_t result = combine(translator->place, op, turned, a, b);

    if (is_wide) {
        store_mask(translator, inst, result);
    } else {
        store_counting(translator, inst, result);
    }
}

/* EXEC to a register, and EXEC with the operand in its place. EXEC is the second of the two. */
static void save_exec(const gcn_translator_t* translator, const gcn_inst_t* inst, bit_op_t op,
                      int turned) {
    const ir_place_t place = translator->place;
    ir_value_t exec = ir_make_1(place, DXIL_IR_OP_Ballot, ir_make_0(place, DXIL_IR_OP_GetExec));
    const ir_value_t mask = gcn_source(translator, &inst->src[0], IR_VALUE_U64);
    ir_value_t is_on;

    gcn_store(translator, &inst->dst[0], exec);
    if (turned == TURN_SECOND) {
        exec = turn_over(place, exec);
        turned = TURN_NONE;
    }
    is_on = ir_make_1(place, DXIL_IR_OP_InverseBallot, combine(place, op, turned, exec, mask));
    ir_make_1(place, DXIL_IR_OP_SetExec, is_on);
    set_scc(translator, is_on);
}

/* The low bits of a word: how far to shift, or where a bit is */
static ir_value_t low_bits(ir_place_t place, ir_value_t value, uint32_t mask) {
    return value.value_type == IR_VALUE_U32
               ? ir_value_u32((uint32_t)value.value_bits & mask)
               : ir_make_2(place, DXIL_IR_OP_BitwiseAnd32, value, ir_value_u32(mask));
}

static void shift(const gcn_translator_t* translator, const gcn_inst_t* inst, uint32_t op,
                  uint32_t wide_op, int is_wide) {
    const ir_place_t place = translator->place;
    const ir_value_t value =
        gcn_source(translator, &inst->src[0], is_wide ? IR_VALUE_U64 : IR_VALUE_U32);
    const ir_value_t count =
        low_bits(place, source_word(translator, &inst->src[1]), is_wide ? 63 : 31);

    store_counting(translator, inst, ir_make_shift(place, op, wide_op, value, count));
}

/* As many ones as the first operand says, from the bit the second does on */
static void make_mask(const gcn_translator_t* translator, const gcn_inst_t* inst, int is_wide) {
    const ir_place_t place = translator->place;
    const uint32_t limit = is_wide ? 63 : 31;
    const ir_value_t one = is_wide ? ir_value_u64(1) : ir_value_u32(1);
    const ir_value_t count = low_bits(place, source_word(translator, &inst->src[0]), limit);
    const ir_value_t first = low_bits(place, source_word(translator, &inst->src[1]), limit);
    ir_value_t mask = ir_make_shift(place, DXIL_IR_OP_ShiftLeftLogical32,
                                    DXIL_IR_OP_ShiftLeftLogical64, one, count);

    mask = ir_make_2(place, is_wide ? DXIL_IR_OP_ISub64 : DXIL_IR_OP_ISub32, mask, one);
    gcn_store(translator, &inst->dst[0],
              ir_make_shift(place, DXIL_IR_OP_ShiftLeftLogical32, DXIL_IR_OP_ShiftLeftLogical64,
                            mask, first));
}

/* The bits from where the second operand's low bits say, as many as its bits 16 to 22 do. What
 * lies past the end of the register is left out, where a GPU may give anything for it. */
static void extract_bits(const gcn_translator_t* translator, const gcn_inst_t* inst, int is_signed,
                         int is_wide) {
    const ir_place_t place = translator->place;
    const uint32_t size = is_wide ? 64 : 32;
    const ir_value_t value =
        gcn_source(translator, &inst->src[0], is_wide ? IR_VALUE_U64 : IR_VALUE_U32);
    const ir_value_t field = source_word(translator, &inst->src[1]);
    const ir_value_t first = low_bits(place, field, size - 1);
    const ir_value_t wanted =
        ir_make_3(place, DXIL_IR_OP_BitFieldUExtract, field, ir_value_u32(16), ir_value_u32(7));
    const ir_value_t count =
        ir_make_2(place, DXIL_IR_OP_UMin32, wanted,
                  ir_make_2(place, DXIL_IR_OP_ISub32, ir_value_u32(size), first));
    ir_value_t result;

    if (!is_wide) {
        result =
            ir_make_3(place, is_signed ? DXIL_IR_OP_BitFieldSExtract : DXIL_IR_OP_BitFieldUExtract,
                      value, first, count);
    } else {
        /* Up to the top and down again. For no bits that would be by 64, which no host has. */
        const ir_value_t down = ir_make_2(place, DXIL_IR_OP_ISub32, ir_value_u32(64), count);

        result = ir_make_2(place, DXIL_IR_OP_ShiftLeftLogical64, value,
                           low_bits(place, ir_make_2(place, DXIL_IR_OP_ISub32, down, first), 63));
        result = ir_make_2(
            place, is_signed ? DXIL_IR_OP_ShiftRightArithmetic64 : DXIL_IR_OP_ShiftRightLogical64,
            result, low_bits(place, down, 63));
        result =
            ir_make_select(place, ir_make_2(place, DXIL_IR_OP_IEqual32, count, ir_value_u32(0)),
                           ir_value_u64(0), result);
    }
    store_counting(translator, inst, result);
}

/* Sets one bit of the register to @bit */
static void set_bit(const gcn_translator_t* translator, const gcn_inst_t* inst, uint32_t bit,
                    int is_wide) {
    const ir_place_t place = translator->place;
    ir_value_t operands[4];

    operands[0] = gcn_source(translator, &inst->dst[0], is_wide ? IR_VALUE_U64 : IR_VALUE_U32);
    operands[1] = is_wide ? ir_value_u64(bit) : ir_value_u32(bit);
    operands[2] = low_bits(place, source_word(translator, &inst->src[0]), is_wide ? 63 : 31);
    operands[3] = ir_value_u32(1);
    gcn_store(translator, &inst->dst[0],
              ir_make(place, is_wide ? DXIL_IR_OP_BitFieldInsert64 : DXIL_IR_OP_BitFieldInsert32, 0,
                      operands, 4));
}

/* Whether one bit of the register is @bit */
static void test_bit(const gcn_translator_t* translator, const gcn_inst_t* inst, uint32_t bit,
                     int is_wide) {
    const ir_place_t place = translator->place;
    const ir_value_t at =
        low_bits(place, source_word(translator, &inst->src[1]), is_wide ? 63 : 31);
    ir_value_t value = gcn_source(translator, &inst->src[0], is_wide ? IR_VALUE_U64 : IR_VALUE_U32);

    value = ir_make_shift(place, DXIL_IR_OP_ShiftRightLogical32, DXIL_IR_OP_ShiftRightLogical64,
                          value, at);
    if (is_wide) {
        value = ir_make_extract(place, ir_make_1(place, DXIL_IR_OP_UnpackUint2x32, value), 0);
    }
    value = ir_make_2(place, DXIL_IR_OP_BitwiseAnd32, value, ir_value_u32(1));
    set_scc(translator, ir_make_2(place, DXIL_IR_OP_IEqual32, value, ir_value_u32(bit)));
}

/* Of the operand, or of it turned over, an instruction that gives a word */
static ir_value_t count_bits(const gcn_translator_t* translator, const gcn_inst_t* inst,
                             uint32_t op, uint32_t type, int is_turned) {
    ir_value_t value = gcn_source(translator, &inst->src[0], type);

    if (is_turned) {
        value = turn_over(translator->place, value);
    }
    return ir_make_1(translator->place, op, value);
}

/* How many bits come before the uppermost one, or before the uppermost that is not as the sign:
 * the console counts from the top down, the host from the lowest. -1 if there is none. */
static void leading_bits(const gcn_translator_t* translator, const gcn_inst_t* inst,
                         ir_value_t value) {
    const ir_place_t place = translator->place;
    const int is_wide = ir_value_type_of(value) == IR_VALUE_U64;
    const ir_value_t none = ir_value_u32(0xFFFFFFFFu);
    const ir_value_t highest =
        ir_make_sized(place, DXIL_IR_OP_FindUMsb32, DXIL_IR_OP_FindUMsb64, 0, &value, 1);
    const ir_value_t count =
        ir_make_2(place, DXIL_IR_OP_ISub32, ir_value_u32(is_wide ? 63 : 31), highest);

    gcn_store(translator, &inst->dst[0],
              ir_make_select(place, ir_make_2(place, DXIL_IR_OP_INotEqual32, highest, none), count,
                             none));
}

/* A signed number with the bits that are as its sign made zeroes */
static ir_value_t without_sign(ir_place_t place, ir_value_t value) {
    const int is_wide = ir_value_type_of(value) == IR_VALUE_U64;
    ir_value_t operands[2];

    operands[0] = value;
    operands[1] =
        ir_make_shift(place, DXIL_IR_OP_ShiftRightArithmetic32, DXIL_IR_OP_ShiftRightArithmetic64,
                      value, ir_value_u32(is_wide ? 63 : 31));
    return ir_make_sized(place, DXIL_IR_OP_BitwiseXor32, DXIL_IR_OP_BitwiseXor64, 0, operands, 2);
}

static void reverse_bits(const gcn_translator_t* translator, const gcn_inst_t* inst, int is_wide) {
    const ir_place_t place = translator->place;
    ir_value_t halves[2];
    ir_value_t value;

    if (!is_wide) {
        gcn_store(translator, &inst->dst[0],
                  count_bits(translator, inst, DXIL_IR_OP_BitReverse32, IR_VALUE_U32, 0));
        return;
    }
    value = count_bits(translator, inst, DXIL_IR_OP_UnpackUint2x32, IR_VALUE_U64, 0);
    halves[1] = ir_make_1(place, DXIL_IR_OP_BitReverse32, ir_make_extract(place, value, 0));
    halves[0] = ir_make_1(place, DXIL_IR_OP_BitReverse32, ir_make_extract(place, value, 1));
    gcn_store(translator, &inst->dst[0],
              ir_make_1(place, DXIL_IR_OP_PackUint2x32, ir_make_vector(place, halves, 2)));
}

/* --- Moves --- */

/* @yes if SCC is set, otherwise @no */
static void store_if_scc(const gcn_translator_t* translator, const gcn_inst_t* inst, ir_value_t yes,
                         ir_value_t no) {
    const ir_place_t place = translator->place;

    gcn_store(translator, &inst->dst[0],
              ir_make_select(place, ir_make_0(place, DXIL_IR_OP_GetScc), yes, no));
}

static void select_operand(const gcn_translator_t* translator, const gcn_inst_t* inst,
                           const gcn_operand_t* no, uint32_t type) {
    const ir_value_t yes = gcn_source(translator, &inst->src[0], type);

    store_if_scc(translator, inst, yes, gcn_source(translator, no, type));
}

/* --- Comparisons --- */

/* Sets SCC by comparison @which of six: ==, !=, >, >=, < and <= */
static void compare(const gcn_translator_t* translator, uint32_t which, int is_signed, ir_value_t a,
                    ir_value_t b) {
    static const uint16_t ops[6][2] = {
        {DXIL_IR_OP_IEqual32, DXIL_IR_OP_IEqual32},
        {DXIL_IR_OP_INotEqual32, DXIL_IR_OP_INotEqual32},
        {DXIL_IR_OP_UGreaterThan32, DXIL_IR_OP_SGreaterThan32},
        {DXIL_IR_OP_UGreaterThanEqual32, DXIL_IR_OP_SGreaterThanEqual32},
        {DXIL_IR_OP_ULessThan32, DXIL_IR_OP_SLessThan32},
        {DXIL_IR_OP_ULessThanEqual32, DXIL_IR_OP_SLessThanEqual32}};

    set_scc(translator, ir_make_2(translator->place, ops[which][is_signed], a, b));
}

static int translate_sopc(const gcn_translator_t* translator, const gcn_inst_t* inst) {
    ir_value_t a;

    switch (inst->opcode) {
    case GCN_S_BITCMP0_B32:
    case GCN_S_BITCMP1_B32:
        test_bit(translator, inst, inst->opcode == GCN_S_BITCMP1_B32, 0);
        return 1;
    case GCN_S_BITCMP0_B64:
    case GCN_S_BITCMP1_B64:
        test_bit(translator, inst, inst->opcode == GCN_S_BITCMP1_B64, 1);
        return 1;
    default:
        break;
    }
    if (inst->opcode < GCN_S_CMP_EQ_I32 || inst->opcode > GCN_S_CMP_LE_U32) {
        return 0;
    }
    a = source_word(translator, &inst->src[0]);
    compare(translator, (inst->opcode - GCN_S_CMP_EQ_I32) % 6u, inst->opcode < GCN_S_CMP_EQ_U32, a,
            source_word(translator, &inst->src[1]));
    return 1;
}

static int translate_sopk(const gcn_translator_t* translator, const gcn_inst_t* inst) {
    const uint32_t bits = (uint32_t)inst->control & 0xFFFFu;
    const ir_value_t number = ir_value_u32((bits ^ 0x8000u) - 0x8000u);
    const int is_signed = inst->opcode < GCN_S_CMPK_EQ_U32;

    switch (inst->opcode) {
    case GCN_S_MOVK_I32:
        gcn_store(translator, &inst->dst[0], number);
        return 1;
    case GCN_S_CMOVK_I32:
        store_if_scc(translator, inst, number, source_word(translator, &inst->dst[0]));
        return 1;
    case GCN_S_ADDK_I32:
        add_signed(translator, inst, source_word(translator, &inst->dst[0]), number, 0);
        return 1;
    case GCN_S_MULK_I32:
        multiply(translator, inst, source_word(translator, &inst->dst[0]), number);
        return 1;
    default:
        break;
    }
    if (inst->opcode < GCN_S_CMPK_EQ_I32 || inst->opcode > GCN_S_CMPK_LE_U32) {
        return 0;
    }
    /* The number is unsigned where the comparison is */
    compare(translator, (inst->opcode - GCN_S_CMPK_EQ_I32) % 6u, is_signed,
            source_word(translator, &inst->dst[0]), is_signed ? number : ir_value_u32(bits));
    return 1;
}

static int translate_sop2(const gcn_translator_t* translator, const gcn_inst_t* inst) {
    const ir_place_t place = translator->place;
    ir_value_t a;
    ir_value_t b;

    switch (inst->opcode) {
    case GCN_S_ADD_U32:
    case GCN_S_SUB_U32:
        add_unsigned(translator, inst, inst->opcode == GCN_S_SUB_U32, 0);
        return 1;
    case GCN_S_ADDC_U32:
    case GCN_S_SUBB_U32:
        add_unsigned(translator, inst, inst->opcode == GCN_S_SUBB_U32, 1);
        return 1;
    case GCN_S_ADD_I32:
    case GCN_S_SUB_I32:
    case GCN_S_MUL_I32:
    case GCN_S_ABSDIFF_I32:
        a = source_word(translator, &inst->src[0]);
        b = source_word(translator, &inst->src[1]);
        if (inst->opcode == GCN_S_MUL_I32) {
            multiply(translator, inst, a, b);
        } else if (inst->opcode == GCN_S_ABSDIFF_I32) {
            a = ir_make_2(place, DXIL_IR_OP_ISub32, a, b);
            store_counting(translator, inst, ir_make_1(place, DXIL_IR_OP_IAbs32, a));
        } else {
            add_signed(translator, inst, a, b, inst->opcode == GCN_S_SUB_I32);
        }
        return 1;
    case GCN_S_MIN_I32:
        pick(translator, inst, DXIL_IR_OP_SMin32);
        return 1;
    case GCN_S_MIN_U32:
        pick(translator, inst, DXIL_IR_OP_UMin32);
        return 1;
    case GCN_S_MAX_I32:
        pick(translator, inst, DXIL_IR_OP_SMax32);
        return 1;
    case GCN_S_MAX_U32:
        pick(translator, inst, DXIL_IR_OP_UMax32);
        return 1;
    case GCN_S_CSELECT_B32:
    case GCN_S_CSELECT_B64:
        select_operand(translator, inst, &inst->src[1],
                       inst->opcode == GCN_S_CSELECT_B64 ? IR_VALUE_U64 : IR_VALUE_U32);
        return 1;
    case GCN_S_AND_B32:
    case GCN_S_AND_B64:
        bitwise(translator, inst, op_and, TURN_NONE, inst->opcode == GCN_S_AND_B64);
        return 1;
    case GCN_S_OR_B32:
    case GCN_S_OR_B64:
        bitwise(translator, inst, op_or, TURN_NONE, inst->opcode == GCN_S_OR_B64);
        return 1;
    case GCN_S_XOR_B32:
    case GCN_S_XOR_B64:
        bitwise(translator, inst, op_xor, TURN_NONE, inst->opcode == GCN_S_XOR_B64);
        return 1;
    case GCN_S_ANDN2_B32:
    case GCN_S_ANDN2_B64:
        bitwise(translator, inst, op_and, TURN_SECOND, inst->opcode == GCN_S_ANDN2_B64);
        return 1;
    case GCN_S_ORN2_B32:
    case GCN_S_ORN2_B64:
        bitwise(translator, inst, op_or, TURN_SECOND, inst->opcode == GCN_S_ORN2_B64);
        return 1;
    case GCN_S_NAND_B32:
    case GCN_S_NAND_B64:
        bitwise(translator, inst, op_and, TURN_RESULT, inst->opcode == GCN_S_NAND_B64);
        return 1;
    case GCN_S_NOR_B32:
    case GCN_S_NOR_B64:
        bitwise(translator, inst, op_or, TURN_RESULT, inst->opcode == GCN_S_NOR_B64);
        return 1;
    case GCN_S_XNOR_B32:
    case GCN_S_XNOR_B64:
        bitwise(translator, inst, op_xor, TURN_RESULT, inst->opcode == GCN_S_XNOR_B64);
        return 1;
    case GCN_S_LSHL_B32:
    case GCN_S_LSHL_B64:
        shift(translator, inst, DXIL_IR_OP_ShiftLeftLogical32, DXIL_IR_OP_ShiftLeftLogical64,
              inst->opcode == GCN_S_LSHL_B64);
        return 1;
    case GCN_S_LSHR_B32:
    case GCN_S_LSHR_B64:
        shift(translator, inst, DXIL_IR_OP_ShiftRightLogical32, DXIL_IR_OP_ShiftRightLogical64,
              inst->opcode == GCN_S_LSHR_B64);
        return 1;
    case GCN_S_ASHR_I32:
    case GCN_S_ASHR_I64:
        shift(translator, inst, DXIL_IR_OP_ShiftRightArithmetic32,
              DXIL_IR_OP_ShiftRightArithmetic64, inst->opcode == GCN_S_ASHR_I64);
        return 1;
    case GCN_S_BFM_B32:
    case GCN_S_BFM_B64:
        make_mask(translator, inst, inst->opcode == GCN_S_BFM_B64);
        return 1;
    case GCN_S_BFE_U32:
    case GCN_S_BFE_I32:
        extract_bits(translator, inst, inst->opcode == GCN_S_BFE_I32, 0);
        return 1;
    case GCN_S_BFE_U64:
    case GCN_S_BFE_I64:
        extract_bits(translator, inst, inst->opcode == GCN_S_BFE_I64, 1);
        return 1;
    default:
        return 0;
    }
}

static int translate_sop1(const gcn_translator_t* translator, const gcn_inst_t* inst) {
    const ir_place_t place = translator->place;
    const gcn_operand_t* const to = &inst->dst[0];
    ir_value_t value;

    switch (inst->opcode) {
    case GCN_S_MOV_B32:
        gcn_store(translator, to, source_word(translator, &inst->src[0]));
        return 1;
    case GCN_S_MOV_B64:
        gcn_store(translator, to, gcn_source(translator, &inst->src[0], IR_VALUE_U64));
        return 1;
    case GCN_S_CMOV_B32:
    case GCN_S_CMOV_B64:
        select_operand(translator, inst, to,
                       inst->opcode == GCN_S_CMOV_B64 ? IR_VALUE_U64 : IR_VALUE_U32);
        return 1;
    case GCN_S_NOT_B32:
        store_counting(translator, inst, turn_over(place, source_word(translator, &inst->src[0])));
        return 1;
    case GCN_S_NOT_B64:
        store_mask(translator, inst,
                   turn_over(place, gcn_source(translator, &inst->src[0], IR_VALUE_U64)));
        return 1;
    case GCN_S_WQM_B64:
        /* The host runs what a quad needs of the lanes that are off by itself */
        return 1;
    case GCN_S_BREV_B32:
    case GCN_S_BREV_B64:
        reverse_bits(translator, inst, inst->opcode == GCN_S_BREV_B64);
        return 1;
    case GCN_S_BCNT0_I32_B32:
    case GCN_S_BCNT1_I32_B32:
        store_counting(translator, inst,
                       count_bits(translator, inst, DXIL_IR_OP_BitCount32, IR_VALUE_U32,
                                  inst->opcode == GCN_S_BCNT0_I32_B32));
        return 1;
    case GCN_S_BCNT0_I32_B64:
    case GCN_S_BCNT1_I32_B64:
        store_counting(translator, inst,
                       count_bits(translator, inst, DXIL_IR_OP_BitCount64, IR_VALUE_U64,
                                  inst->opcode == GCN_S_BCNT0_I32_B64));
        return 1;
    case GCN_S_FF0_I32_B32:
    case GCN_S_FF1_I32_B32:
        gcn_store(translator, to,
                  count_bits(translator, inst, DXIL_IR_OP_FindILsb32, IR_VALUE_U32,
                             inst->opcode == GCN_S_FF0_I32_B32));
        return 1;
    case GCN_S_FF0_I32_B64:
    case GCN_S_FF1_I32_B64:
        gcn_store(translator, to,
                  count_bits(translator, inst, DXIL_IR_OP_BallotFindLsb, IR_VALUE_U64,
                             inst->opcode == GCN_S_FF0_I32_B64));
        return 1;
    case GCN_S_FLBIT_I32_B32:
    case GCN_S_FLBIT_I32:
        value = source_word(translator, &inst->src[0]);
        leading_bits(translator, inst,
                     inst->opcode == GCN_S_FLBIT_I32 ? without_sign(place, value) : value);
        return 1;
    case GCN_S_FLBIT_I32_B64:
    case GCN_S_FLBIT_I32_I64:
        value = gcn_source(translator, &inst->src[0], IR_VALUE_U64);
        leading_bits(translator, inst,
                     inst->opcode == GCN_S_FLBIT_I32_I64 ? without_sign(place, value) : value);
        return 1;
    case GCN_S_SEXT_I32_I8:
    case GCN_S_SEXT_I32_I16:
        value = source_word(translator, &inst->src[0]);
        gcn_store(translator, to,
                  ir_make_3(place, DXIL_IR_OP_BitFieldSExtract, value, ir_value_u32(0),
                            ir_value_u32(inst->opcode == GCN_S_SEXT_I32_I8 ? 8 : 16)));
        return 1;
    case GCN_S_BITSET0_B32:
    case GCN_S_BITSET1_B32:
        set_bit(translator, inst, inst->opcode == GCN_S_BITSET1_B32, 0);
        return 1;
    case GCN_S_BITSET0_B64:
    case GCN_S_BITSET1_B64:
        set_bit(translator, inst, inst->opcode == GCN_S_BITSET1_B64, 1);
        return 1;
    case GCN_S_AND_SAVEEXEC_B64:
        save_exec(translator, inst, op_and, TURN_NONE);
        return 1;
    case GCN_S_OR_SAVEEXEC_B64:
        save_exec(translator, inst, op_or, TURN_NONE);
        return 1;
    case GCN_S_XOR_SAVEEXEC_B64:
        save_exec(translator, inst, op_xor, TURN_NONE);
        return 1;
    case GCN_S_ANDN2_SAVEEXEC_B64:
        save_exec(translator, inst, op_and, TURN_SECOND);
        return 1;
    case GCN_S_ORN2_SAVEEXEC_B64:
        save_exec(translator, inst, op_or, TURN_SECOND);
        return 1;
    case GCN_S_NAND_SAVEEXEC_B64:
        save_exec(translator, inst, op_and, TURN_RESULT);
        return 1;
    case GCN_S_NOR_SAVEEXEC_B64:
        save_exec(translator, inst, op_or, TURN_RESULT);
        return 1;
    case GCN_S_XNOR_SAVEEXEC_B64:
        save_exec(translator, inst, op_xor, TURN_RESULT);
        return 1;
    case GCN_S_ABS_I32:
        store_counting(translator, inst,
                       count_bits(translator, inst, DXIL_IR_OP_IAbs32, IR_VALUE_U32, 0));
        return 1;
    default:
        return 0;
    }
}

/* --- Loads --- */

static int translate_smrd(const gcn_translator_t* translator, const gcn_inst_t* inst) {
    const ir_place_t place = translator->place;
    const uint32_t field = (uint32_t)inst->control & 0xFFu;
    const int is_buffer = inst->opcode >= GCN_S_BUFFER_LOAD_DWORD;
    const uint32_t from = inst->src[0].code * 2;
    ir_value_t words[4];
    ir_value_t offset;
    ir_value_t base;
    uint32_t i;

    if (inst->opcode == GCN_S_MEMTIME) {
        gcn_store(translator, &inst->dst[0], ir_make_0(place, DXIL_IR_OP_Memtime));
        return 1;
    }
    if (inst->opcode < GCN_S_LOAD_DWORD || inst->opcode > GCN_S_BUFFER_LOAD_DWORDX16 ||
        (!is_buffer && inst->opcode > GCN_S_LOAD_DWORDX16)) {
        return 0;
    }
    /* In words, but for a register's */
    if (inst->control >> 8 & 1u) {
        offset = ir_value_u32(field);
    } else if (field == SMRD_LITERAL) {
        offset = ir_value_u32(inst->src[1].code);
    } else {
        offset = ir_make_2(place, DXIL_IR_OP_ShiftRightLogical32,
                           gcn_scalar_register(translator, field), ir_value_u32(2));
    }
    for (i = 0; i < (is_buffer ? 4u : 2u); i++) {
        words[i] = gcn_scalar_register(translator, from + i);
    }
    base = ir_make_vector(place, words, i);
    for (i = 0; i < 1u << (inst->opcode - (is_buffer ? GCN_S_BUFFER_LOAD_DWORD : GCN_S_LOAD_DWORD));
         i++) {
        const ir_value_t at = offset.value_type == IR_VALUE_U32
                                  ? ir_value_u32((uint32_t)offset.value_bits + i)
                                  : ir_make_2(place, DXIL_IR_OP_IAdd32, offset, ir_value_u32(i));

        gcn_set_scalar_register(
            translator, inst->dst[0].code + i,
            ir_make_2(place, is_buffer ? DXIL_IR_OP_ReadConstBuffer : DXIL_IR_OP_ReadConst, base,
                      at));
    }
    return 1;
}

/* --- What steers the program --- */

static void read_hardware(const gcn_translator_t* translator, const gcn_inst_t* inst) {
    const uint32_t id = (uint32_t)inst->control & 63u;
    const uint32_t first = (uint32_t)(inst->control >> 6) & 31u;
    const uint32_t count = ((uint32_t)(inst->control >> 11) & 31u) + 1;

    if (id != 4 || first < 13 || first + count > 15) {
        char message[80];

        sprintf(message, "Unsupported S_GETREG_B32 register=%u offset=%u width=%u", (unsigned)id,
                (unsigned)first, (unsigned)count);
        c_unreachable(__FILE__, __LINE__, "read_hardware", message);
    }
    /* Which shader engine this is: a host does not say. There is one here. */
    gcn_store(translator, &inst->dst[0], ir_value_u32(0));
}

/* Messages of a geometry shader: a vertex, the end of a primitive, both, or its own end */
static void send_message(const gcn_translator_t* translator, const gcn_inst_t* inst) {
    const uint32_t message = (uint32_t)inst->control & 15u;
    const uint32_t what = (uint32_t)(inst->control >> 4) & 3u;

    if (message == 3) {
        return;
    }
    if (message != 2) {
        c_unreachable(__FILE__, __LINE__, "send_message", "a message of another kind");
    }
    if (what & 2) {
        ir_make_0(translator->place, DXIL_IR_OP_EmitVertex);
    }
    if (what & 1) {
        ir_make_0(translator->place, DXIL_IR_OP_EmitPrimitive);
    }
}

static int translate_flow(const gcn_translator_t* translator, const gcn_inst_t* inst) {
    const char* left_out;

    switch (inst->opcode) {
    case GCN_S_BARRIER:
        ir_make_0(translator->place, DXIL_IR_OP_Barrier);
        return 1;
    case GCN_S_GETREG_B32:
        read_hardware(translator, inst);
        return 1;
    case GCN_S_GETPC_B64:
        gcn_set_scalar_register(translator, inst->dst[0].code,
                                ir_make_1(translator->place, DXIL_IR_OP_GetPcLo,
                                          ir_value_u32(translator->next_address)));
        gcn_set_scalar_register(translator, inst->dst[0].code + 1, ir_value_u32(0));
        return 1;
    case GCN_S_SENDMSG:
        send_message(translator, inst);
        return 1;
    case GCN_S_SETPC_B64:
    case GCN_S_WAITCNT:
    case GCN_S_NOP:
    case GCN_S_ENDPGM:
    case GCN_S_CBRANCH_EXECZ:
    case GCN_S_CBRANCH_SCC0:
    case GCN_S_CBRANCH_SCC1:
    case GCN_S_CBRANCH_VCCNZ:
    case GCN_S_CBRANCH_VCCZ:
    case GCN_S_CBRANCH_EXECNZ:
    case GCN_S_BRANCH:
        return 1;
    case GCN_S_SETPRIO:
        left_out = "S_SETPRIO";
        break;
    case GCN_S_TRAP:
        left_out = "S_TRAP";
        break;
    case GCN_S_SLEEP:
        left_out = "S_SLEEP";
        break;
    default:
        return 0;
    }
    c_log(C_LOG_RENDER_RECOMPILER, C_LOG_LEVEL_WARNING, "translate_flow", "%s does nothing here",
          left_out);
    return 1;
}

int gcn_translate_scalar(const gcn_translator_t* translator, const gcn_inst_t* inst) {
    switch (inst->category) {
    case GCN_CATEGORY_SCALAR_MEMORY:
        return translate_smrd(translator, inst);
    case GCN_CATEGORY_FLOW_CONTROL:
        return translate_flow(translator, inst);
    default:
        break;
    }
    switch (inst->encoding) {
    case GCN_ENC_SOPC:
        return translate_sopc(translator, inst);
    case GCN_ENC_SOPK:
        return translate_sopk(translator, inst);
    case GCN_ENC_SOP1:
        return translate_sop1(translator, inst);
    default:
        return translate_sop2(translator, inst);
    }
}
