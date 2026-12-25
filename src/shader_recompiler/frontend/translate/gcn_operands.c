/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "shader_recompiler/frontend/translate/gcn_translate.h"

#include <stdio.h>
#include <string.h>

#include "common/c_bridge.h"

#define SIGN_BIT 0x80000000u
#define FORMAT_FLOAT 7u /* AmdGpu::NumberFormat::Float */

static void no_operand(int line, const gcn_operand_t* operand) {
    char message[48];

    sprintf(message, "Unexpected operand: %u", (unsigned)operand->field);
    c_unreachable(__FILE__, line, "gcn_operands", message);
}

static ir_value_t float_value(float number) {
    uint32_t bits;

    memcpy(&bits, &number, sizeof(bits));
    return ir_value(IR_VALUE_F32, bits);
}

static ir_value_t double_value(double number) {
    uint64_t bits;

    memcpy(&bits, &number, sizeof(bits));
    return ir_value(IR_VALUE_F64, bits);
}

/* The floats an operand can name, from GCN_FIELD_FLOAT on */
static const uint32_t float_constants[GCN_FIELD_FLOAT_LAST - GCN_FIELD_FLOAT + 1] = {
    0x3F000000u, 0xBF000000u, 0x3F800000u, 0xBF800000u, 0x40000000u,
    0xC0000000u, 0x40800000u, 0xC0800000u, 0x3E22F983u};
/* As doubles, their upper halves: the lower are 0, and there is no 1 / (2 pi) */
static const uint32_t double_constants[GCN_FIELD_FLOAT_LAST - GCN_FIELD_FLOAT] = {
    0x3FE00000u, 0xBFE00000u, 0x3FF00000u, 0xBFF00000u,
    0x40000000u, 0xC0000000u, 0x40100000u, 0xC0100000u};

/* The whole number an operand names: 0 to 64 or -1 to -16. 0 if it is none. */
static int whole_constant(const gcn_operand_t* operand, int32_t* number) {
    if (operand->field == GCN_FIELD_ZERO) {
        *number = 0;
    } else if (operand->field == GCN_FIELD_INT_POS) {
        *number = (int32_t)operand->code - GCN_FIELD_INT_POS + 1;
    } else if (operand->field == GCN_FIELD_INT_NEG) {
        *number = GCN_FIELD_INT_NEG - 1 - (int32_t)operand->code;
    } else {
        return 0;
    }
    return 1;
}

/* The 32 bits of a constant operand. 0 if it is none. */
static int constant_bits(const gcn_operand_t* operand, uint32_t* bits) {
    int32_t number;

    if (whole_constant(operand, &number)) {
        *bits = (uint32_t)number;
    } else if (operand->field == GCN_FIELD_LITERAL) {
        *bits = operand->code;
    } else if (operand->field >= GCN_FIELD_FLOAT && operand->field <= GCN_FIELD_FLOAT_LAST) {
        *bits = float_constants[operand->field - GCN_FIELD_FLOAT];
    } else {
        return 0;
    }
    return 1;
}

/* A register's 32 bits: scalar, vector or VCC's lower half. 0 if the operand is none of them. */
static int register_word(const gcn_translator_t* translator, const gcn_operand_t* operand,
                         ir_value_t* word) {
    switch (operand->field) {
    case GCN_FIELD_SGPR:
        *word = gcn_scalar_register(translator, operand->code);
        return 1;
    case GCN_FIELD_VGPR:
        *word = gcn_vector_register(translator, operand->code);
        return 1;
    case GCN_FIELD_VCC_LO:
        *word = ir_make_0(translator->place, DXIL_IR_OP_GetVccLo);
        return 1;
    default:
        return 0;
    }
}

static ir_value_t exec_mask(ir_place_t place) {
    return ir_make_1(place, DXIL_IR_OP_Ballot, ir_make_0(place, DXIL_IR_OP_GetExec));
}

static ir_value_t special_word(const gcn_translator_t* translator, const gcn_operand_t* operand) {
    const ir_place_t place = translator->place;
    ir_value_t word;

    switch (operand->field) {
    case GCN_FIELD_VCC_HI:
        return ir_make_0(place, DXIL_IR_OP_GetVccHi);
    case GCN_FIELD_M0:
        return ir_make_0(place, DXIL_IR_OP_GetM0);
    case GCN_FIELD_SCC:
        return ir_make_select(place, ir_make_0(place, DXIL_IR_OP_GetScc), ir_value_u32(1),
                              ir_value_u32(0));
    case GCN_FIELD_EXEC_LO:
    case GCN_FIELD_EXEC_HI:
        word = ir_make_1(place, DXIL_IR_OP_UnpackUint2x32, exec_mask(place));
        return ir_make_extract(place, word, operand->field == GCN_FIELD_EXEC_HI);
    default:
        no_operand(__LINE__, operand);
        return ir_value_u32(0);
    }
}

/* The operand's own changes to a float: first what is left of its sign, then the other */
static ir_value_t change_float(ir_place_t place, ir_value_t value, int takes_sign, int negates) {
    if (takes_sign) {
        value = ir_make_sized(place, DXIL_IR_OP_FPAbs32, DXIL_IR_OP_FPAbs64, 0, &value, 1);
    }
    if (negates) {
        value = ir_make_sized(place, DXIL_IR_OP_FPNeg32, DXIL_IR_OP_FPNeg64, 0, &value, 1);
    }
    return value;
}

/* And to a whole number, whose uppermost bit they change the same way */
static ir_value_t change_word(ir_place_t place, ir_value_t word, uint32_t flags) {
    if (flags & GCN_OPERAND_ABS) {
        word = ir_make_2(place, DXIL_IR_OP_BitwiseAnd32, word, ir_value_u32(~SIGN_BIT));
    }
    if (flags & GCN_OPERAND_NEG) {
        word = ir_make_2(place, DXIL_IR_OP_BitwiseXor32, word, ir_value_u32(SIGN_BIT));
    }
    return word;
}

static ir_value_t source_32(const gcn_translator_t* translator, const gcn_operand_t* operand,
                            int is_float) {
    const ir_place_t place = translator->place;
    ir_value_t value;
    uint32_t bits;

    if (constant_bits(operand, &bits)) {
        value = ir_value(is_float ? IR_VALUE_F32 : IR_VALUE_U32, bits);
    } else {
        if (!register_word(translator, operand, &value)) {
            value = special_word(translator, operand);
        }
        if (is_float) {
            value = ir_make_1(place, DXIL_IR_OP_BitCastF32U32, value);
        }
    }
    return is_float ? change_float(place, value, operand->flags & GCN_OPERAND_ABS,
                                   operand->flags & GCN_OPERAND_NEG)
                    : change_word(place, value, operand->flags);
}

static ir_value_t join_words(ir_place_t place, ir_value_t low, ir_value_t high, int is_float) {
    ir_value_t words[2];

    words[0] = low;
    words[1] = high;
    return ir_make_1(place, is_float ? DXIL_IR_OP_PackDouble2x32 : DXIL_IR_OP_PackUint2x32,
                     ir_make_vector(place, words, 2));
}

static ir_value_t source_64(const gcn_translator_t* translator, const gcn_operand_t* operand,
                            int is_float) {
    const ir_place_t place = translator->place;
    ir_value_t words[2];
    ir_value_t value;
    int32_t number;

    if (whole_constant(operand, &number)) {
        value = ir_value(is_float ? IR_VALUE_F64 : IR_VALUE_U64, (uint64_t)(int64_t)number);
    } else if (operand->field >= GCN_FIELD_FLOAT && operand->field < GCN_FIELD_FLOAT_LAST) {
        value = ir_value(is_float ? IR_VALUE_F64 : IR_VALUE_U64,
                         (uint64_t)double_constants[operand->field - GCN_FIELD_FLOAT] << 32);
    } else {
        switch (operand->field) {
        case GCN_FIELD_LITERAL:
            /* A double's upper half */
            value = is_float ? ir_value(IR_VALUE_F64, (uint64_t)operand->code << 32)
                             : ir_value_u64(operand->code);
            break;
        case GCN_FIELD_SGPR:
            words[0] = gcn_scalar_register(translator, operand->code);
            words[1] = gcn_scalar_register(translator, operand->code + 1);
            value = join_words(place, words[0], words[1], is_float);
            break;
        case GCN_FIELD_VGPR:
            words[0] = gcn_vector_register(translator, operand->code);
            words[1] = gcn_vector_register(translator, operand->code + 1);
            value = join_words(place, words[0], words[1], is_float);
            break;
        case GCN_FIELD_VCC_LO:
            words[0] = ir_make_0(place, DXIL_IR_OP_GetVccLo);
            words[1] = ir_make_0(place, DXIL_IR_OP_GetVccHi);
            value = join_words(place, words[0], words[1], is_float);
            break;
        case GCN_FIELD_EXEC_LO:
            if (!is_float) {
                value = exec_mask(place);
                break;
            }
            /* fallthrough */
        default:
            no_operand(__LINE__, operand);
            return ir_value_u64(0);
        }
    }
    if (is_float) {
        return change_float(place, value, operand->flags & GCN_OPERAND_ABS,
                            operand->flags & GCN_OPERAND_NEG);
    }
    if (operand->flags & (GCN_OPERAND_ABS | GCN_OPERAND_NEG)) {
        value = ir_make_1(place, DXIL_IR_OP_UnpackUint2x32, value);
        words[0] = ir_make_extract(place, value, 0);
        words[1] = change_word(place, ir_make_extract(place, value, 1), operand->flags);
        value = join_words(place, words[0], words[1], 0);
    }
    return value;
}

ir_value_t gcn_source(const gcn_translator_t* translator, const gcn_operand_t* operand,
                      uint32_t type) {
    return type == IR_VALUE_U64 || type == IR_VALUE_F64
               ? source_64(translator, operand, type == IR_VALUE_F64)
               : source_32(translator, operand, type == IR_VALUE_F32);
}

/* --- 16 bits --- */

/* What an operand of 16 bits is taken from: a register's word, or a constant (gives 0) */
static int source_word_16(const gcn_translator_t* translator, const gcn_operand_t* operand,
                          ir_value_t* word) {
    uint32_t bits;

    if (register_word(translator, operand, word)) {
        return 1;
    }
    if (operand->field == GCN_FIELD_SDWA || operand->field == GCN_FIELD_DPP) {
        c_log(C_LOG_RENDER_RECOMPILER, C_LOG_LEVEL_ERROR, "gcn_operands", "unhandled %s",
              operand->field == GCN_FIELD_SDWA ? "SDWA" : "DPP");
        bits = 0;
    } else if (!constant_bits(operand, &bits)) {
        no_operand(__LINE__, operand);
        return 0;
    }
    *word = ir_value_u32(bits);
    return 0;
}

static ir_value_t int_of_half(ir_place_t place, ir_value_t word, int is_upper, int is_signed) {
    return ir_make_3(place, is_signed ? DXIL_IR_OP_BitFieldSExtract : DXIL_IR_OP_BitFieldUExtract,
                     word, ir_value_u32(is_upper ? 16 : 0), ir_value_u32(16));
}

ir_value_t gcn_source_int16(const gcn_translator_t* translator, const gcn_operand_t* operand,
                            int is_signed) {
    ir_value_t word;

    if (source_word_16(translator, operand, &word)) {
        word = int_of_half(translator->place, word, operand->flags & GCN_OPERAND_OP_SEL, is_signed);
    }
    return change_word(translator->place, word, operand->flags);
}

ir_value_t gcn_source_half(const gcn_translator_t* translator, const gcn_operand_t* operand) {
    const ir_place_t place = translator->place;
    ir_value_t word;

    if (source_word_16(translator, operand, &word)) {
        word = ir_make_extract(place, ir_make_unpack_16_16(place, FORMAT_FLOAT, word),
                               (operand->flags & GCN_OPERAND_OP_SEL) != 0);
    } else {
        word.value_type = IR_VALUE_F32;
    }
    return change_float(place, word, operand->flags & GCN_OPERAND_ABS,
                        operand->flags & GCN_OPERAND_NEG);
}

/* Which half each of a pair is, and whether it is negated */
static const uint8_t pair_upper[2] = {GCN_OPERAND_OP_SEL, GCN_OPERAND_OP_SEL_HI};
static const uint8_t pair_negated[2] = {GCN_OPERAND_NEG, GCN_OPERAND_NEG_HI};

void gcn_source_int16_pair(const gcn_translator_t* translator, const gcn_operand_t* operand,
                           int is_signed, ir_value_t* numbers) {
    const ir_place_t place = translator->place;
    ir_value_t word;
    const int is_register = source_word_16(translator, operand, &word);
    int i;

    for (i = 0; i < 2; i++) {
        const int is_upper = (operand->flags & pair_upper[i]) != 0;

        /* A constant's upper half is 0 */
        numbers[i] = is_register ? int_of_half(place, word, is_upper, is_signed)
                     : is_upper  ? ir_value_u32(0)
                                 : word;
        if (operand->flags & pair_negated[i]) {
            numbers[i] = ir_make_1(place, DXIL_IR_OP_INeg32, numbers[i]);
        }
    }
}

void gcn_source_half_pair(const gcn_translator_t* translator, const gcn_operand_t* operand,
                          ir_value_t* numbers) {
    const ir_place_t place = translator->place;
    ir_value_t word;
    const int is_register = source_word_16(translator, operand, &word);
    int i;

    if (is_register) {
        word = ir_make_unpack_16_16(place, FORMAT_FLOAT, word);
    }
    for (i = 0; i < 2; i++) {
        const int is_upper = (operand->flags & pair_upper[i]) != 0;

        numbers[i] = is_register ? ir_make_extract(place, word, (uint32_t)is_upper)
                                 : ir_value(IR_VALUE_F32, is_upper ? 0 : word.value_bits);
        numbers[i] = change_float(place, numbers[i], 0, operand->flags & pair_negated[i]);
    }
}

ir_value_t gcn_source_mixed(const gcn_translator_t* translator, const gcn_operand_t* operand) {
    const ir_place_t place = translator->place;
    ir_value_t value;
    uint32_t bits;

    if (constant_bits(operand, &bits)) {
        value = ir_value(IR_VALUE_F32, bits);
    } else if (!register_word(translator, operand, &value)) {
        no_operand(__LINE__, operand);
        return ir_value_u32(0);
    } else if (operand->flags & GCN_OPERAND_OP_SEL_HI) {
        value = ir_make_extract(place, ir_make_unpack_16_16(place, FORMAT_FLOAT, value),
                                (operand->flags & GCN_OPERAND_OP_SEL) != 0);
    } else {
        value = ir_make_1(place, DXIL_IR_OP_BitCastF32U32, value);
    }
    return change_float(place, value, operand->flags & GCN_OPERAND_NEG_HI,
                        operand->flags & GCN_OPERAND_NEG);
}

/* --- Results --- */

/* A float brought to between 0 and 1, if the operand has it clamped */
static ir_value_t clamp_float(const gcn_translator_t* translator, const gcn_operand_t* operand,
                              ir_value_t value) {
    const ir_place_t place = translator->place;
    const int is_wide = ir_value_type_of(value) == IR_VALUE_F64;

    if (!(operand->flags & GCN_OPERAND_CLAMP)) {
        return value;
    }
    if (translator->clamps_nan) {
        return ir_make_sized(place, DXIL_IR_OP_FPSaturate32, DXIL_IR_OP_FPSaturate64, 0, &value, 1);
    }
    return is_wide
               ? ir_make_3(place, DXIL_IR_OP_FPClamp64, value, double_value(0.0), double_value(1.0))
               : ir_make_3(place, DXIL_IR_OP_FPClamp32, value, float_value(0.0f),
                           float_value(1.0f));
}

/* And multiplied before, as all but the packed ones can be */
static ir_value_t change_result(const gcn_translator_t* translator, const gcn_operand_t* operand,
                                ir_value_t value) {
    if (operand->omod) {
        const float scale = gcn_omod_scale[operand->omod];
        const int is_wide = ir_value_type_of(value) == IR_VALUE_F64;

        value = ir_make_2(translator->place, is_wide ? DXIL_IR_OP_FPMul64 : DXIL_IR_OP_FPMul32,
                          value, is_wide ? double_value(scale) : float_value(scale));
    }
    return clamp_float(translator, operand, value);
}

static void store_64(const gcn_translator_t* translator, const gcn_operand_t* operand,
                     ir_value_t value) {
    const ir_place_t place = translator->place;
    const int is_float = ir_value_type_of(value) == IR_VALUE_F64;
    ir_value_t low;
    ir_value_t high;

    if (operand->field == GCN_FIELD_EXEC_LO && !is_float) {
        ir_make_1(place, DXIL_IR_OP_SetExec, ir_make_1(place, DXIL_IR_OP_InverseBallot, value));
        return;
    }
    value =
        ir_make_1(place, is_float ? DXIL_IR_OP_UnpackDouble2x32 : DXIL_IR_OP_UnpackUint2x32, value);
    low = ir_make_extract(place, value, 0);
    high = ir_make_extract(place, value, 1);
    switch (operand->field) {
    case GCN_FIELD_SGPR:
        gcn_set_scalar_register(translator, operand->code + 1, high);
        gcn_set_scalar_register(translator, operand->code, low);
        break;
    case GCN_FIELD_VGPR:
        gcn_set_vector_register(translator, operand->code + 1, high);
        gcn_set_vector_register(translator, operand->code, low);
        break;
    case GCN_FIELD_VCC_LO:
        ir_make_1(place, DXIL_IR_OP_SetVccLo, low);
        ir_make_1(place, DXIL_IR_OP_SetVccHi, high);
        break;
    default:
        no_operand(__LINE__, operand);
        break;
    }
}

void gcn_store(const gcn_translator_t* translator, const gcn_operand_t* operand, ir_value_t value) {
    const ir_place_t place = translator->place;
    const uint32_t type = ir_value_type_of(value);

    if (type == IR_VALUE_F32 || type == IR_VALUE_F64) {
        value = change_result(translator, operand, value);
    }
    if (type == IR_VALUE_U64 || type == IR_VALUE_F64) {
        store_64(translator, operand, value);
        return;
    }
    switch (operand->field) {
    case GCN_FIELD_SGPR:
        gcn_set_scalar_register(translator, operand->code, value);
        break;
    case GCN_FIELD_VGPR:
        gcn_set_vector_register(translator, operand->code, value);
        break;
    case GCN_FIELD_VCC_LO:
        ir_make_1(place, DXIL_IR_OP_SetVccLo, ir_make_bits(place, value));
        break;
    case GCN_FIELD_VCC_HI:
        ir_make_1(place, DXIL_IR_OP_SetVccHi, ir_make_bits(place, value));
        break;
    case GCN_FIELD_M0:
        ir_make_1(place, DXIL_IR_OP_SetM0, ir_make_bits(place, value));
        break;
    default:
        no_operand(__LINE__, operand);
        break;
    }
}

/* A whole number no further from 0 than 16 bits go */
static ir_value_t clamp_int16(ir_place_t place, ir_value_t value, int is_signed) {
    return is_signed ? ir_make_3(place, DXIL_IR_OP_SClamp32, value, ir_value_u32((uint32_t)-32768),
                                 ir_value_u32(32767))
                     : ir_make_2(place, DXIL_IR_OP_UMin32, value, ir_value_u32(0xFFFFu));
}

void gcn_store_16(const gcn_translator_t* translator, const gcn_operand_t* operand,
                  ir_value_t value, int is_signed) {
    const ir_place_t place = translator->place;
    const int is_vector = operand->field == GCN_FIELD_VGPR;
    ir_value_t operands[4];

    if (!is_vector && operand->field != GCN_FIELD_SGPR) {
        no_operand(__LINE__, operand);
        return;
    }
    if (ir_value_type_of(value) == IR_VALUE_F32) {
        value = change_result(translator, operand, value);
        value = ir_make_1(place, DXIL_IR_OP_BitCastU16F16, ir_make_float_resized(place, 16, value));
        value = ir_make_int_resized(place, 32, 0, value);
    } else if (operand->flags & GCN_OPERAND_CLAMP) {
        value = clamp_int16(place, value, is_signed);
    }
    operands[0] = is_vector ? gcn_vector_register(translator, operand->code)
                            : gcn_scalar_register(translator, operand->code);
    operands[1] = value;
    operands[2] = ir_value_u32(operand->flags & GCN_OPERAND_OP_SEL ? 16 : 0);
    operands[3] = ir_value_u32(16);
    value = ir_make(place, DXIL_IR_OP_BitFieldInsert32, 0, operands, 4);
    if (is_vector) {
        gcn_set_vector_register(translator, operand->code, value);
    } else {
        gcn_set_scalar_register(translator, operand->code, value);
    }
}

void gcn_store_16_pair(const gcn_translator_t* translator, const gcn_operand_t* operand,
                       const ir_value_t* numbers, int is_signed) {
    const ir_place_t place = translator->place;
    ir_value_t operands[4];
    ir_value_t word;
    int i;

    operands[0] = numbers[0];
    operands[1] = numbers[1];
    if (ir_value_type_of(numbers[0]) == IR_VALUE_F32) {
        for (i = 0; i < 2; i++) {
            operands[i] = clamp_float(translator, operand, operands[i]);
        }
        word = ir_make_pack_16_16(place, FORMAT_FLOAT, ir_make_vector(place, operands, 2));
    } else {
        for (i = 0; i < 2 && operand->flags & GCN_OPERAND_CLAMP; i++) {
            operands[i] = clamp_int16(place, operands[i], is_signed);
        }
        operands[2] = operands[3] = ir_value_u32(16);
        word = ir_make(place, DXIL_IR_OP_BitFieldInsert32, 0, operands, 4);
    }
    gcn_store(translator, operand, word);
}
