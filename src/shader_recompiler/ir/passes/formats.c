/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Numbers as a format has them, made what the shader reads, and back */

#include <string.h>

#include "shader_recompiler/backend/dxil/dxil_ir.h"
#include "shader_recompiler/backend/dxil/dxil_ir_opcodes.h"
#include "shader_recompiler/ir/passes/resources.h"

static ir_value_t number_f32(float number) {
    uint32_t bits;

    memcpy(&bits, &number, sizeof(bits));
    return ir_value(IR_VALUE_F32, bits);
}

static ir_value_t vector_of(ir_place_t place, const ir_value_t* components) {
    return ir_make_4(place, DXIL_IR_OP_CompositeConstructF32x4, components[0], components[1],
                     components[2], components[3]);
}

ir_value_t ir_vector_component(ir_place_t place, ir_value_t vector, uint32_t index) {
    const ir_inst_t* const inst = ir_value_inst(vector);

    if (inst->op == DXIL_IR_OP_CompositeConstructF32x4 ||
        inst->op == DXIL_IR_OP_CompositeConstructU32x4) {
        return ir_arg_value(inst, index);
    }
    return ir_make_2(place,
                     ir_inst_result_type(inst) == IR_VALUE_U32X4 ? DXIL_IR_OP_CompositeExtractU32x4
                                                                 : DXIL_IR_OP_CompositeExtractF32x4,
                     vector, ir_value_u32(index));
}

ir_value_t ir_select_component(const ir_value_t* components, uint32_t selector) {
    if (selector >= IR_SELECT_COMPONENT) {
        return components[selector - IR_SELECT_COMPONENT];
    }
    return number_f32(selector == IR_SELECT_ONE ? 1.0f : 0.0f);
}

uint32_t ir_inverse_selector(const uint8_t* selectors, uint32_t component) {
    uint32_t i;

    for (i = 0; i < 4; i++) {
        if (selectors[i] == IR_SELECT_COMPONENT + component) {
            return IR_SELECT_COMPONENT + i;
        }
    }
    return 0;
}

/* --- Conversions --- */

static ir_value_t to_linear(ir_place_t place, ir_value_t number) {
    const ir_value_t base = ir_make_2(
        place, DXIL_IR_OP_FPMul32, ir_make_2(place, DXIL_IR_OP_FPAdd32, number, number_f32(0.055f)),
        number_f32(1.0f / 1.055f));
    const ir_value_t curve = ir_make_2(place, DXIL_IR_OP_FPPow, base, number_f32(2.4f));
    const ir_value_t line = ir_make_2(place, DXIL_IR_OP_FPMul32, number, number_f32(1.0f / 12.92f));
    const ir_value_t is_curve =
        ir_make_2(place, DXIL_IR_OP_FPOrdGreaterThan32, number, number_f32(0.04045f));

    return ir_make_3(place, DXIL_IR_OP_SelectF32, is_curve, curve, line);
}

ir_value_t ir_convert_read(ir_place_t place, ir_value_t number, uint32_t conversion) {
    ir_value_t bits;

    switch (conversion) {
    case IR_CONVERT_UNORM_TO_UBNORM: /* 0 to 1 is -1 to 1 */
        return ir_make_2(place, DXIL_IR_OP_FPSub32,
                         ir_make_2(place, DXIL_IR_OP_FPMul32, number, number_f32(2.0f)),
                         number_f32(1.0f));
    case IR_CONVERT_SRGB_TO_NORM:
        return to_linear(place, number);
    case IR_CONVERT_NONE:
        return number;
    default:
        break;
    }
    bits = ir_make_1(place, DXIL_IR_OP_BitCastU32F32, number);
    switch (conversion) {
    case IR_CONVERT_UINT_TO_USCALED:
        return ir_make_1(place, DXIL_IR_OP_ConvertF32U32, bits);
    case IR_CONVERT_SINT_TO_SSCALED:
        return ir_make_1(place, DXIL_IR_OP_ConvertF32S32, bits);
    case IR_CONVERT_UINT32_TO_UNORM:
        return ir_make_2(place, DXIL_IR_OP_FPDiv32,
                         ir_make_1(place, DXIL_IR_OP_ConvertF32U32, bits),
                         number_f32(4294967296.0f));
    default: /* 2n + 1 of the most it can be, so that there is no 0 */
        bits =
            ir_make_2(place, DXIL_IR_OP_IAdd32,
                      ir_make_2(place, DXIL_IR_OP_IMul32, bits, ir_value_u32(2)), ir_value_u32(1));
        return ir_make_2(
            place, DXIL_IR_OP_FPDiv32, ir_make_1(place, DXIL_IR_OP_ConvertF32S32, bits),
            number_f32(conversion == IR_CONVERT_SINT8_TO_SNORM_NZ ? 255.0f : 65535.0f));
    }
}

ir_value_t ir_convert_write(ir_place_t place, ir_value_t number, uint32_t conversion) {
    ir_value_t bits;

    switch (conversion) {
    case IR_CONVERT_NONE:
        return number;
    case IR_CONVERT_UNORM_TO_UBNORM:
        return ir_make_2(place, DXIL_IR_OP_FPDiv32,
                         ir_make_2(place, DXIL_IR_OP_FPAdd32, number, number_f32(1.0f)),
                         number_f32(2.0f));
    case IR_CONVERT_UINT_TO_USCALED:
        bits = ir_make_1(place, DXIL_IR_OP_ConvertU32F32, number);
        break;
    case IR_CONVERT_SINT_TO_SSCALED:
        bits = ir_make_1(place, DXIL_IR_OP_ConvertS32F32, number);
        break;
    case IR_CONVERT_UINT32_TO_UNORM:
        number = ir_make_3(place, DXIL_IR_OP_FPClamp32, number, number_f32(0.0f), number_f32(1.0f));
        bits = ir_make_1(place, DXIL_IR_OP_ConvertU32F32,
                         ir_make_2(place, DXIL_IR_OP_FPMul32, number, number_f32(4294967296.0f)));
        break;
    case IR_CONVERT_SINT8_TO_SNORM_NZ:
    case IR_CONVERT_SINT16_TO_SNORM_NZ:
        number =
            ir_make_3(place, DXIL_IR_OP_FPClamp32, number, number_f32(-1.0f), number_f32(1.0f));
        number =
            ir_make_2(place, DXIL_IR_OP_FPMul32, number,
                      number_f32(conversion == IR_CONVERT_SINT8_TO_SNORM_NZ ? 255.0f : 65535.0f));
        number = ir_make_2(place, DXIL_IR_OP_FPSub32, number, number_f32(1.0f));
        bits = ir_make_1(place, DXIL_IR_OP_ConvertS32F32,
                         ir_make_2(place, DXIL_IR_OP_FPDiv32, number, number_f32(2.0f)));
        break;
    default:
        return ir_value(IR_VALUE_NONE, 0);
    }
    /* The program has floats of them all */
    return ir_make_1(place, DXIL_IR_OP_BitCastF32U32, bits);
}

static int is_in_place(const uint8_t* selectors) {
    return selectors[0] == IR_SELECT_COMPONENT && selectors[1] == IR_SELECT_COMPONENT + 1 &&
           selectors[2] == IR_SELECT_COMPONENT + 2 && selectors[3] == IR_SELECT_COMPONENT + 3;
}

ir_value_t ir_format_read(ir_place_t place, ir_value_t vector, const ir_format_t* format,
                          int is_swizzled) {
    ir_value_t components[4];
    uint32_t i;

    is_swizzled = is_swizzled && !is_in_place(format->selectors);
    if (!is_swizzled && format->conversion == IR_CONVERT_NONE) {
        return vector;
    }
    for (i = 0; i < 4; i++) {
        const uint32_t selector = is_swizzled ? format->selectors[i] : IR_SELECT_COMPONENT + i;

        /* A 0 or 1 the swizzle puts there is what the shader reads: it is not converted */
        components[i] =
            selector >= IR_SELECT_COMPONENT
                ? ir_convert_read(
                      place, ir_vector_component(place, vector, selector - IR_SELECT_COMPONENT),
                      format->conversion)
                : ir_select_component(NULL, selector);
    }
    return vector_of(place, components);
}

ir_value_t ir_format_write(ir_place_t place, ir_value_t vector, const ir_format_t* format,
                           int is_swizzled) {
    ir_value_t components[4];
    uint32_t i;

    is_swizzled = is_swizzled && !is_in_place(format->selectors);
    if (!is_swizzled && format->conversion == IR_CONVERT_NONE) {
        return vector;
    }
    for (i = 0; i < 4; i++) {
        const uint32_t selector =
            is_swizzled ? ir_inverse_selector(format->selectors, i) : IR_SELECT_COMPONENT + i;

        components[i] = selector >= IR_SELECT_COMPONENT
                            ? ir_vector_component(place, vector, selector - IR_SELECT_COMPONENT)
                            : ir_select_component(NULL, selector);
        components[i] = ir_convert_write(place, components[i], format->conversion);
        if (components[i].value_type == IR_VALUE_NONE) {
            return components[i];
        }
    }
    return vector_of(place, components);
}

ir_value_t ir_force_degamma(ir_place_t place, ir_value_t vector) {
    ir_value_t components[4];
    uint32_t i;

    for (i = 0; i < 4; i++) {
        components[i] = ir_vector_component(place, vector, i);
    }
    for (i = 0; i < 3; i++) {
        components[i] = to_linear(place, components[i]);
    }
    return vector_of(place, components);
}

/* --- Buffers read and written by a format --- */

/* How a buffer has the numbers of a format */
enum format_layout {
    LAYOUT_NONE,
    LAYOUT_4X8,
    LAYOUT_2X16,
    LAYOUT_10_11_11,
    LAYOUT_2_10_10_10,
    LAYOUT_WORDS /* a word each, as they are */
};

typedef struct format_shape {
    uint8_t layout;
    uint8_t component_count;
    uint8_t byte_count;
} format_shape_t;

static const format_shape_t format_shapes[IR_FORMAT_32_32_32_32 + 1] = {
    {LAYOUT_NONE, 0, 0},       {LAYOUT_4X8, 1, 1}, /* 8 */
    {LAYOUT_2X16, 1, 2},                           /* 16 */
    {LAYOUT_4X8, 2, 2},                            /* 8_8 */
    {LAYOUT_WORDS, 1, 4},                          /* 32 */
    {LAYOUT_2X16, 2, 4},                           /* 16_16 */
    {LAYOUT_10_11_11, 3, 4},                       /* 10_11_11 */
    {LAYOUT_NONE, 0, 0},                           /* 11_11_10 */
    {LAYOUT_NONE, 0, 0},                           /* 10_10_10_2 */
    {LAYOUT_2_10_10_10, 4, 4},                     /* 2_10_10_10 */
    {LAYOUT_4X8, 4, 4},                            /* 8_8_8_8 */
    {LAYOUT_WORDS, 2, 8},                          /* 32_32 */
    {LAYOUT_2X16, 4, 8},                           /* 16_16_16_16 */
    {LAYOUT_WORDS, 3, 12},                         /* 32_32_32 */
    {LAYOUT_WORDS, 4, 16}                          /* 32_32_32_32 */
};

#define NUMBER_CASE(number, name)                                                                  \
    case IR_NUMBER_##number:                                                                       \
        return is_pack ? DXIL_IR_OP_Pack##name : DXIL_IR_OP_Unpack##name

/* The operation that packs numbers of this kind, or unpacks them; 0: there is none */
static uint32_t pack_op(uint32_t layout, uint32_t number_format, int is_pack) {
    if (layout == LAYOUT_4X8) {
        switch (number_format) {
            NUMBER_CASE(UNORM, Unorm4x8);
            NUMBER_CASE(SNORM, Snorm4x8);
            NUMBER_CASE(UINT, Uint4x8);
            NUMBER_CASE(SINT, Sint4x8);
        default:
            return 0;
        }
    }
    if (layout == LAYOUT_2X16) {
        switch (number_format) {
            NUMBER_CASE(UNORM, Unorm2x16);
            NUMBER_CASE(SNORM, Snorm2x16);
            NUMBER_CASE(UINT, Uint2x16);
            NUMBER_CASE(SINT, Sint2x16);
            NUMBER_CASE(FLOAT, Half2x16);
        default:
            return 0;
        }
    }
    if (layout == LAYOUT_2_10_10_10) {
        switch (number_format) {
            NUMBER_CASE(UNORM, Unorm2_10_10_10);
            NUMBER_CASE(SNORM, Snorm2_10_10_10);
            NUMBER_CASE(UINT, Uint2_10_10_10);
            NUMBER_CASE(SINT, Sint2_10_10_10);
        default:
            return 0;
        }
    }
    if (number_format != IR_NUMBER_FLOAT) {
        return 0;
    }
    return is_pack ? DXIL_IR_OP_PackUfloat10_11_11 : DXIL_IR_OP_UnpackUfloat10_11_11;
}

static ir_value_t with_flags(ir_value_t made, uint64_t flags) {
    ir_value_inst(made)->flags = flags;
    return made;
}

static ir_value_t load(ir_inst_t* inst, uint32_t op) {
    return with_flags(
        ir_make_2(ir_place_before(inst), op, ir_arg_value(inst, 0), ir_arg_value(inst, 1)),
        inst->flags);
}

static void store(ir_inst_t* inst, uint32_t op, ir_value_t data) {
    with_flags(
        ir_make_3(ir_place_before(inst), op, ir_arg_value(inst, 0), ir_arg_value(inst, 1), data),
        inst->flags);
}

/* A load, whose instruction becomes the vector of what it read */
static void load_format(ir_inst_t* inst, const ir_format_t* format, const format_shape_t* shape,
                        uint32_t unpack) {
    static const uint32_t word_loads[4] = {DXIL_IR_OP_LoadBufferF32, DXIL_IR_OP_LoadBufferF32x2,
                                           DXIL_IR_OP_LoadBufferF32x3, DXIL_IR_OP_LoadBufferF32x4};
    static const uint32_t extracts[5] = {0, 0, DXIL_IR_OP_CompositeExtractF32x2,
                                         DXIL_IR_OP_CompositeExtractF32x3,
                                         DXIL_IR_OP_CompositeExtractF32x4};
    const ir_place_t place = ir_place_before(inst);
    ir_value_t components[4];
    ir_value_t words[2];
    ir_value_t results[4];
    uint32_t width = 4; /* of what a word is unpacked to */
    uint32_t picked = 0;
    uint32_t i;

    for (i = 0; i < 4; i++) {
        if (format->selectors[i] >= IR_SELECT_COMPONENT) {
            picked |= 1u << (format->selectors[i] - IR_SELECT_COMPONENT);
        }
    }
    words[1] = ir_value(IR_VALUE_NONE, 0);
    if (shape->layout == LAYOUT_WORDS) {
        words[0] = load(inst, word_loads[shape->component_count - 1]);
        width = shape->component_count;
    } else {
        if (shape->byte_count == 1) {
            words[0] =
                ir_make_1(place, DXIL_IR_OP_ConvertU32U8, load(inst, DXIL_IR_OP_LoadBufferU8));
        } else if (shape->byte_count == 2) {
            words[0] =
                ir_make_1(place, DXIL_IR_OP_ConvertU32U16, load(inst, DXIL_IR_OP_LoadBufferU16));
        } else if (shape->byte_count == 4) {
            words[0] = load(inst, DXIL_IR_OP_LoadBufferU32);
        } else {
            const ir_value_t both = load(inst, DXIL_IR_OP_LoadBufferU32x2);

            for (i = 0; i < 2; i++) {
                words[i] =
                    ir_make_2(place, DXIL_IR_OP_CompositeExtractU32x2, both, ir_value_u32(i));
            }
            words[1] = ir_make_1(place, unpack, words[1]);
        }
        words[0] = ir_make_1(place, unpack, words[0]);
        if (shape->layout == LAYOUT_2X16) {
            width = 2;
        } else if (shape->layout == LAYOUT_10_11_11) {
            width = 3;
        }
    }
    for (i = 0; i < 4; i++) {
        components[i] = number_f32(0.0f);
        if (i < shape->component_count && picked >> i & 1) {
            components[i] = width == 1 ? words[0]
                                       : ir_make_2(place, extracts[width], words[i / width],
                                                   ir_value_u32(i % width));
            components[i] = ir_convert_read(place, components[i], format->conversion);
        }
    }
    for (i = 0; i < 4; i++) {
        results[i] = ir_select_component(components, format->selectors[i]);
    }
    ir_inst_replace_with_value(inst, vector_of(place, results));
}

static ir_value_t pack_pair(ir_place_t place, uint32_t pack, const ir_value_t* components) {
    return ir_make_1(
        place, pack,
        ir_make_2(place, DXIL_IR_OP_CompositeConstructF32x2, components[0], components[1]));
}

static int store_format(ir_inst_t* inst, const ir_format_t* format, const format_shape_t* shape,
                        uint32_t pack) {
    static const uint32_t word_stores[4] = {DXIL_IR_OP_StoreBufferF32, DXIL_IR_OP_StoreBufferF32x2,
                                            DXIL_IR_OP_StoreBufferF32x3,
                                            DXIL_IR_OP_StoreBufferF32x4};
    const ir_place_t place = ir_place_before(inst);
    const ir_value_t vector = ir_arg_value(inst, 2);
    ir_value_t components[4];
    ir_value_t packed;
    uint32_t i;

    for (i = 0; i < 4; i++) {
        components[i] = number_f32(0.0f);
        if (i < shape->component_count) {
            const uint32_t selector = ir_inverse_selector(format->selectors, i);

            if (selector) {
                components[i] = ir_vector_component(place, vector, selector - IR_SELECT_COMPONENT);
            }
            components[i] = ir_convert_write(place, components[i], format->conversion);
            if (components[i].value_type == IR_VALUE_NONE) {
                return 0;
            }
        }
    }
    if (shape->layout == LAYOUT_2X16) {
        packed = pack_pair(place, pack, components);
    } else if (shape->component_count == 1 && shape->layout == LAYOUT_WORDS) {
        packed = components[0];
    } else if (shape->component_count == 2 && shape->layout == LAYOUT_WORDS) {
        packed = ir_make_2(place, DXIL_IR_OP_CompositeConstructF32x2, components[0], components[1]);
    } else if (shape->component_count == 3) {
        packed = ir_make_3(place, DXIL_IR_OP_CompositeConstructF32x3, components[0], components[1],
                           components[2]);
    } else {
        packed = vector_of(place, components);
    }
    if (shape->layout == LAYOUT_WORDS) {
        store(inst, word_stores[shape->component_count - 1], packed);
    } else {
        if (shape->layout != LAYOUT_2X16) {
            packed = ir_make_1(place, pack, packed);
        }
        if (shape->byte_count == 1) {
            store(inst, DXIL_IR_OP_StoreBufferU8,
                  ir_make_1(place, DXIL_IR_OP_ConvertU8U32, packed));
        } else if (shape->byte_count == 2) {
            store(inst, DXIL_IR_OP_StoreBufferU16,
                  ir_make_1(place, DXIL_IR_OP_ConvertU16U32, packed));
        } else if (shape->byte_count == 4) {
            store(inst, DXIL_IR_OP_StoreBufferU32, packed);
        } else {
            store(inst, DXIL_IR_OP_StoreBufferU32x2,
                  ir_make_2(place, DXIL_IR_OP_CompositeConstructU32x2, packed,
                            pack_pair(place, pack, components + 2)));
        }
    }
    ir_inst_replace_op(inst, DXIL_IR_OP_Void, 0);
    return 1;
}

int ir_lower_buffer_format(ir_inst_t* inst, const ir_format_t* format) {
    const int is_store = inst->op == DXIL_IR_OP_StoreBufferFormatF32;
    const format_shape_t* shape;
    uint32_t op = 0;

    if (format->data_format == IR_FORMAT_INVALID) { /* no buffer: zeroes, and nothing written */
        if (is_store) {
            ir_inst_replace_op(inst, DXIL_IR_OP_Void, 0);
        } else {
            const ir_value_t zero = number_f32(0.0f);

            ir_inst_replace_with_value(inst, ir_make_4(ir_place_before(inst),
                                                       DXIL_IR_OP_CompositeConstructF32x4, zero,
                                                       zero, zero, zero));
        }
        return 1;
    }
    if (format->data_format > IR_FORMAT_32_32_32_32) {
        return 0;
    }
    shape = &format_shapes[format->data_format];
    if (shape->layout == LAYOUT_NONE) {
        return 0;
    }
    if (shape->layout != LAYOUT_WORDS) {
        op = pack_op(shape->layout, format->number_format, is_store);
        if (!op) {
            return 0;
        }
    } else if (format->number_format != IR_NUMBER_UINT && format->number_format != IR_NUMBER_SINT &&
               format->number_format != IR_NUMBER_FLOAT) {
        return 0;
    }
    if (is_store) {
        return store_format(inst, format, shape, op);
    }
    load_format(inst, format, shape, op);
    return 1;
}
