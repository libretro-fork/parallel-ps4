/* SPDX-FileCopyrightText: Copyright 2023 yuzu Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* ir_lower_intrinsics and ir_lower_doubles */

#include "shader_recompiler/backend/dxil/dxil_ir.h"
#include "shader_recompiler/backend/dxil/dxil_ir_opcodes.h"
#include "shader_recompiler/ir/passes/lower.h"

/* --- Classes of floats --- */

/* The bits of V_CMP_CLASS_F32's mask */
#define CLASS_NAN 0x003u
#define CLASS_INFINITY 0x204u
#define CLASS_FINITE 0x1F8u

/* All floats in the order of their bits, as whole numbers: where each class begins, and its bit
 * in the mask. Not a number is so with either sign. */
#define CLASS_RANGES 12u
static const uint32_t class_starts[CLASS_RANGES] = {
    0x00000000u, 0x00000001u, 0x00800000u, 0x7F800000u, 0x7F800001u, 0x7FC00000u,
    0x80000000u, 0x80000001u, 0x80800000u, 0xFF800000u, 0xFF800001u, 0xFFC00000u};
static const uint8_t class_bits[CLASS_RANGES] = {6, 7, 8, 9, 0, 1, 5, 4, 3, 2, 0, 1};

/* Whether @bits is one of the @length numbers from @start on, which may go past the last and on
 * at 0 */
static ir_value_t is_in_range(ir_place_t place, ir_value_t bits, uint32_t start, uint32_t length) {
    if (length == 1) {
        return ir_make_2(place, DXIL_IR_OP_IEqual32, bits, ir_value_u32(start));
    }
    if (start != 0) {
        bits = ir_make_2(place, DXIL_IR_OP_ISub32, bits, ir_value_u32(start));
    }
    return ir_make_2(place, DXIL_IR_OP_ULessThan32, bits, ir_value_u32(length));
}

static ir_value_t either(ir_place_t place, ir_value_t a, ir_value_t b) {
    return a.value_type == IR_VALUE_NONE ? b : ir_make_2(place, DXIL_IR_OP_LogicalOr, a, b);
}

/* Whether the float is of one of the classes of a mask that is known. Classes next to each other
 * are one range. */
static ir_value_t is_of_classes(ir_place_t place, ir_value_t number, uint32_t mask) {
    ir_value_t result = ir_value(IR_VALUE_NONE, 0);
    ir_value_t bits;
    uint32_t first;
    uint32_t i;

    mask &= CLASS_NAN | CLASS_INFINITY | CLASS_FINITE;
    if (mask == CLASS_NAN) {
        return ir_make_1(place, DXIL_IR_OP_FPIsNan32, number);
    }
    if (mask == CLASS_INFINITY) {
        return ir_make_1(place, DXIL_IR_OP_FPIsInf32, number);
    }
    if (mask == CLASS_FINITE) {
        const ir_value_t is_nan = ir_make_1(place, DXIL_IR_OP_FPIsNan32, number);
        const ir_value_t is_infinite = ir_make_1(place, DXIL_IR_OP_FPIsInf32, number);

        return ir_make_1(place, DXIL_IR_OP_LogicalNot,
                         ir_make_2(place, DXIL_IR_OP_LogicalOr, is_nan, is_infinite));
    }
    if (mask == 0 || mask == (CLASS_NAN | CLASS_INFINITY | CLASS_FINITE)) {
        return ir_value(IR_VALUE_U1, mask != 0);
    }
    bits = ir_make_1(place, DXIL_IR_OP_BitCastU32F32, number);
    /* From one that is not asked for on, all the way round */
    for (first = 0; mask >> class_bits[first] & 1; first++) {
    }
    for (i = 0; i < CLASS_RANGES;) {
        const uint32_t begin = (first + i) % CLASS_RANGES;
        uint32_t end = begin;

        for (; i < CLASS_RANGES && mask >> class_bits[end] & 1; i++) {
            end = (end + 1) % CLASS_RANGES;
        }
        if (end == begin) {
            i++;
            continue;
        }
        result = either(
            place, result,
            is_in_range(place, bits, class_starts[begin], class_starts[end] - class_starts[begin]));
    }
    return result;
}

/* The same of a mask only the shader knows */
static ir_value_t is_of_unknown_classes(ir_place_t place, ir_value_t number, ir_value_t mask) {
    const ir_value_t bits = ir_make_1(place, DXIL_IR_OP_BitCastU32F32, number);
    ir_value_t result = ir_value(IR_VALUE_NONE, 0);
    uint32_t i;

    for (i = 0; i < CLASS_RANGES; i++) {
        const uint32_t end = class_starts[(i + 1) % CLASS_RANGES];
        const ir_value_t is_there =
            is_in_range(place, bits, class_starts[i], end - class_starts[i]);
        const ir_value_t bit = ir_make_2(place, DXIL_IR_OP_BitwiseAnd32, mask,
                                         ir_value_u32((uint32_t)1 << class_bits[i]));
        const ir_value_t is_asked = ir_make_2(place, DXIL_IR_OP_INotEqual32, bit, ir_value_u32(0));

        result = either(place, result, ir_make_2(place, DXIL_IR_OP_LogicalAnd, is_there, is_asked));
    }
    return result;
}

static void lower_class(ir_inst_t* inst) {
    const ir_place_t place = ir_place_before(inst);
    const ir_value_t number = ir_arg_value(inst, 0);
    const ir_value_t mask = ir_arg_value(inst, 1);

    ir_inst_replace_with_value(inst, mask.value_type == IR_VALUE_INST
                                         ? is_of_unknown_classes(place, number, mask)
                                         : is_of_classes(place, number, (uint32_t)mask.value_bits));
}

/* --- The rest --- */

/* The register that has the sample's number in bits 8 to 11 and the layer's in 16 to 26. What
 * else is read of it is 0. */
static void lower_ancillary(ir_inst_t* inst) {
    ir_arg_t* use = inst->uses;

    while (use) {
        ir_inst_t* const user = ir_arg_user(use);
        const uint32_t operand = use->operand;
        uint32_t offset;
        uint32_t bits;
        uint32_t attribute = 0;
        uint32_t start = 0;
        uint32_t width = 0;
        ir_place_t place;
        ir_value_t value;

        use = use->next_use;
        if (user->op != DXIL_IR_OP_BitFieldUExtract || operand != 0 ||
            ir_arg_inst(&user->args[1]) || ir_arg_inst(&user->args[2])) {
            continue;
        }
        offset = (uint32_t)user->args[1].value_bits;
        bits = (uint32_t)user->args[2].value_bits;
        if (offset >= 8 && offset + bits <= 12) {
            attribute = DXIL_IR_ATTRIBUTE_SAMPLE_INDEX;
            start = 8;
            width = 4;
        } else if (offset >= 16 && offset + bits <= 27) {
            attribute = DXIL_IR_ATTRIBUTE_RENDER_TARGET_INDEX;
            start = 16;
            width = 11;
        } else {
            continue;
        }
        place = ir_place_before(user);
        value = ir_make_attribute_u32(place, attribute, 0);
        if (offset != start || bits != width) {
            value = ir_make_3(place, DXIL_IR_OP_BitFieldUExtract, value,
                              ir_value_u32(offset - start), ir_value_u32(bits));
        }
        ir_inst_replace_with_value(user, value);
    }
    ir_inst_replace_with(inst, IR_VALUE_U32, 0);
}

static void lower_masked_bit_count(ir_inst_t* inst) {
    const ir_place_t place = ir_place_before(inst);
    const ir_value_t lanes_below = ir_make_attribute_u32(place, DXIL_IR_ATTRIBUTE_SUBGROUP_LT_MASK,
                                                         inst->args[2].value_bits ? 1u : 0u);
    const ir_value_t masked =
        ir_make_2(place, DXIL_IR_OP_BitwiseAnd32, ir_arg_value(inst, 0), lanes_below);

    ir_inst_replace_with_value(inst, ir_make_2(place, DXIL_IR_OP_IAdd32,
                                               ir_make_1(place, DXIL_IR_OP_BitCount32, masked),
                                               ir_arg_value(inst, 1)));
}

void ir_lower_intrinsics(ir_block_t* const* blocks, uint32_t count) {
    list_hook_t* hook;
    uint32_t i;

    for (i = 0; i < count; i++) {
        list_for_each(hook, &blocks[i]->inst_list) {
            ir_inst_t* const inst = ir_inst_of(hook);

            if (inst->op == DXIL_IR_OP_FPCmpClass32) {
                lower_class(inst);
            } else if (inst->op == DXIL_IR_OP_MaskedBitCount32) {
                lower_masked_bit_count(inst);
            } else if (inst->op == DXIL_IR_OP_GetAttributeU32 &&
                       inst->args[0].value_bits == DXIL_IR_ATTRIBUTE_PACKED_ANCILLARY) {
                lower_ancillary(inst);
            }
        }
    }
}

/* --- Doubles --- */

static ir_value_t field(ir_place_t place, ir_value_t base, uint32_t offset, uint32_t bits) {
    return ir_make_3(place, DXIL_IR_OP_BitFieldUExtract, base, ir_value_u32(offset),
                     ir_value_u32(bits));
}

static ir_value_t shift_left(ir_place_t place, ir_value_t base, uint32_t bits) {
    return ir_make_2(place, DXIL_IR_OP_ShiftLeftLogical32, base, ir_value_u32(bits));
}

/* An exponent moved from one bias to another: 0 stays 0, and all ones, @ones, are @new_ones */
static ir_value_t move_exponent(ir_place_t place, ir_value_t exponent, uint32_t distance,
                                uint32_t ones, uint32_t new_ones) {
    ir_value_t is_it = ir_make_2(place, DXIL_IR_OP_IEqual32, exponent, ir_value_u32(0));
    ir_value_t result = ir_make_2(place, DXIL_IR_OP_IAdd32, exponent, ir_value_u32(distance));

    result = ir_make_3(place, DXIL_IR_OP_SelectU32, is_it, ir_value_u32(0), result);
    is_it = ir_make_2(place, DXIL_IR_OP_IEqual32, exponent, ir_value_u32(ones));
    return ir_make_3(place, DXIL_IR_OP_SelectU32, is_it, ir_value_u32(new_ones), result);
}

/* Sign, exponent and mantissa put together, the exponent from bit @exponent_at on */
static ir_value_t put_together(ir_place_t place, ir_value_t sign, ir_value_t exponent,
                               uint32_t exponent_at, ir_value_t mantissa) {
    const ir_value_t high = shift_left(place, sign, 31);
    const ir_value_t low = ir_make_2(place, DXIL_IR_OP_BitwiseOr32,
                                     shift_left(place, exponent, exponent_at), mantissa);

    return ir_make_2(place, DXIL_IR_OP_BitwiseOr32, high, low);
}

/* The float a double's two words are nearly */
static ir_value_t float_of_words(ir_place_t place, ir_value_t words) {
    const ir_value_t low =
        ir_make_2(place, DXIL_IR_OP_CompositeExtractU32x2, words, ir_value_u32(0));
    const ir_value_t high =
        ir_make_2(place, DXIL_IR_OP_CompositeExtractU32x2, words, ir_value_u32(1));
    const ir_value_t sign = field(place, high, 31, 1);
    const ir_value_t exponent = field(place, high, 20, 11);
    const ir_value_t mantissa_high = field(place, high, 0, 20);
    const ir_value_t mantissa_low = field(place, low, 29, 3);
    const ir_value_t mantissa =
        ir_make_2(place, DXIL_IR_OP_BitwiseOr32, shift_left(place, mantissa_high, 3), mantissa_low);

    return ir_make_1(place, DXIL_IR_OP_BitCastF32U32,
                     put_together(place, sign,
                                  move_exponent(place, exponent, 127u - 1023u, 0x7FFu, 0xFFu), 23,
                                  mantissa));
}

/* The two words of the double a float is */
static ir_value_t words_of_float(ir_place_t place, ir_value_t number) {
    const ir_value_t bits = ir_make_1(place, DXIL_IR_OP_BitCastU32F32, number);
    const ir_value_t sign = field(place, bits, 31, 1);
    const ir_value_t exponent = field(place, bits, 23, 8);
    const ir_value_t mantissa_high = field(place, bits, 3, 20);
    const ir_value_t mantissa_low = field(place, bits, 0, 3);
    const ir_value_t low = shift_left(place, mantissa_low, 29);
    const ir_value_t high =
        put_together(place, sign, move_exponent(place, exponent, 1023u - 127u, 0xFFu, 0x7FFu), 20,
                     mantissa_high);

    return ir_make_2(place, DXIL_IR_OP_CompositeConstructU32x2, low, high);
}

/* The operation on floats that is @op on doubles; @op for one that has nothing to do with them */
static uint32_t op_of_floats(uint32_t op) {
#define OF_FLOATS(name)                                                                            \
    case DXIL_IR_OP_##name##64:                                                                    \
        return DXIL_IR_OP_##name##32
    switch (op) {
        OF_FLOATS(FPAbs);
        OF_FLOATS(FPAdd);
        OF_FLOATS(FPFma);
        OF_FLOATS(FPMax);
        OF_FLOATS(FPMin);
        OF_FLOATS(FPMul);
        OF_FLOATS(FPDiv);
        OF_FLOATS(FPNeg);
        OF_FLOATS(FPRecip);
        OF_FLOATS(FPRecipSqrt);
        OF_FLOATS(FPSaturate);
        OF_FLOATS(FPClamp);
        OF_FLOATS(FPRoundEven);
        OF_FLOATS(FPFloor);
        OF_FLOATS(FPCeil);
        OF_FLOATS(FPTrunc);
        OF_FLOATS(FPFract);
        OF_FLOATS(FPFrexpSig);
        OF_FLOATS(FPFrexpExp);
        OF_FLOATS(FPOrdEqual);
        OF_FLOATS(FPUnordEqual);
        OF_FLOATS(FPOrdNotEqual);
        OF_FLOATS(FPUnordNotEqual);
        OF_FLOATS(FPOrdLessThan);
        OF_FLOATS(FPUnordLessThan);
        OF_FLOATS(FPOrdGreaterThan);
        OF_FLOATS(FPUnordGreaterThan);
        OF_FLOATS(FPOrdLessThanEqual);
        OF_FLOATS(FPUnordLessThanEqual);
        OF_FLOATS(FPOrdGreaterThanEqual);
        OF_FLOATS(FPUnordGreaterThanEqual);
        OF_FLOATS(FPIsNan);
        OF_FLOATS(FPIsInf);
    case DXIL_IR_OP_ConvertS32F64:
        return DXIL_IR_OP_ConvertS32F32;
    case DXIL_IR_OP_ConvertF64S32:
        return DXIL_IR_OP_ConvertF32S32;
    case DXIL_IR_OP_ConvertF64U32:
        return DXIL_IR_OP_ConvertF32U32;
    default:
        return op;
    }
#undef OF_FLOATS
}

void ir_lower_doubles(ir_block_t* const* blocks, uint32_t count) {
    list_hook_t* hook;
    uint32_t i;
    uint32_t k;

    for (i = 0; i < count; i++) {
        list_for_each(hook, &blocks[i]->inst_list) {
            ir_inst_t* const inst = ir_inst_of(hook);

            for (k = 0; k < inst->num_args; k++) {
                /* A constant that is a double */
                if (inst->args[k].value_type == IR_VALUE_F64) {
                    union {
                        uint64_t bits;
                        double number;
                    } wide;
                    union {
                        uint32_t bits;
                        float number;
                    } narrow;

                    wide.bits = inst->args[k].value_bits;
                    narrow.number = (float)wide.number;
                    ir_inst_set_arg(inst, k, IR_VALUE_F32, narrow.bits);
                }
            }
            switch (inst->op) {
            case DXIL_IR_OP_PackDouble2x32:
                ir_inst_replace_with_value(
                    inst, float_of_words(ir_place_before(inst), ir_arg_value(inst, 0)));
                break;
            case DXIL_IR_OP_UnpackDouble2x32:
                ir_inst_replace_with_value(
                    inst, words_of_float(ir_place_before(inst), ir_arg_value(inst, 0)));
                break;
            case DXIL_IR_OP_ConvertF64F32:
            case DXIL_IR_OP_ConvertF32F64:
                ir_inst_replace_with_value(inst, ir_arg_value(inst, 0));
                break;
            default:
                inst->op = op_of_floats(inst->op);
                break;
            }
        }
    }
}
