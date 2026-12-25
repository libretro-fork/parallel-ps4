/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "shader_recompiler/backend/spirv/spirv_writer.h"

#include "common/c_bridge.h"

typedef struct scalar {
    uint8_t place;
    uint8_t width; /* 0: a condition */
    uint8_t kind;  /* a whole number, one with a sign, a float */
    const char* debug_name;
} scalar_t;

typedef struct vector {
    uint8_t element;
    uint8_t places; /* of two, and then of three and four */
    const char* debug_names[3];
} vector_t;

static const scalar_t scalars[] = {
    {SPIRV_TYPE_U1, 0, 0, "bool_id"},  {SPIRV_TYPE_U8, 8, 0, "u8_id"},
    {SPIRV_TYPE_U16, 16, 0, "u16_id"}, {SPIRV_TYPE_F16, 16, 2, "f16_id"},
    {SPIRV_TYPE_F64, 64, 2, "f64_id"}, {SPIRV_TYPE_F32, 32, 2, "f32_id"},
    {SPIRV_TYPE_S32, 32, 1, "i32_id"}, {SPIRV_TYPE_U32, 32, 0, "u32_id"},
    {SPIRV_TYPE_U64, 64, 0, "u64_id"},
};

static const vector_t vectors[] = {
    {SPIRV_TYPE_F32, SPIRV_TYPE_F32X2, {"f32vec2_id", "f32vec3_id", "f32vec4_id"}},
    {SPIRV_TYPE_S32, SPIRV_TYPE_S32X2, {"i32vec2_id", "i32vec3_id", "i32vec4_id"}},
    {SPIRV_TYPE_U32, SPIRV_TYPE_U32X2, {"u32vec2_id", "u32vec3_id", "u32vec4_id"}},
};

#define COUNT_OF(array) ((uint32_t)(sizeof(array) / sizeof((array)[0])))

static uint32_t pair_type(spirv_writer_t* writer, uint32_t first, uint32_t second,
                          const char* debug_name) {
    uint32_t members[2];

    members[0] = writer->type_ids[first];
    members[1] = writer->type_ids[second];
    return spv_Name(writer->spv, spv_TypeStruct(writer->spv, members, 2), debug_name);
}

void spirv_define_types(spirv_writer_t* writer, int has_f16, int has_f64) {
    spv_module_t* const spv = writer->spv;
    uint32_t* const ids = writer->type_ids;
    uint32_t count;
    uint32_t i;

    memset(ids, 0, sizeof(writer->type_ids));
    ids[SPIRV_TYPE_VOID] = spv_Name(spv, spv_TypeVoid(spv), "void_id");
    for (i = 0; i < COUNT_OF(scalars); i++) {
        const scalar_t* const type = &scalars[i];

        if ((type->place == SPIRV_TYPE_F16 && !has_f16) ||
            (type->place == SPIRV_TYPE_F64 && !has_f64)) {
            continue;
        }
        ids[type->place] = spv_Name(spv,
                                    !type->width      ? spv_TypeBool(spv)
                                    : type->kind == 2 ? spv_TypeFloat(spv, type->width)
                                                      : spv_TypeInt(spv, type->width, type->kind),
                                    type->debug_name);
    }
    for (count = 2; count <= 4; count++) {
        for (i = 0; i < COUNT_OF(vectors); i++) {
            const vector_t* const type = &vectors[i];

            ids[type->places + count - 2] = spv_Name(
                spv, spv_TypeVector(spv, ids[type->element], count), type->debug_names[count - 2]);
        }
    }
    writer->true_id = spv_ConstantTrue(spv, ids[SPIRV_TYPE_U1]);
    writer->false_id = spv_ConstantFalse(spv, ids[SPIRV_TYPE_U1]);
    writer->zero_u32_id = spirv_constant_u32(writer, 0);
    writer->zero_f32_id = spirv_constant_f32(writer, 0.0f);
    writer->one_f32_id = spirv_constant_f32(writer, 1.0f);
    writer->two_pi_id = spirv_constant_f32(writer, 2.0f * 3.14159265358979323846f);

    writer->signed_product_type =
        pair_type(writer, SPIRV_TYPE_S32, SPIRV_TYPE_S32, "full_result_i32x2");
    writer->unsigned_product_type =
        pair_type(writer, SPIRV_TYPE_U32, SPIRV_TYPE_U32, "full_result_u32x2");
    writer->fraction_f32_type =
        pair_type(writer, SPIRV_TYPE_F32, SPIRV_TYPE_S32, "frexp_result_f32");
    writer->fraction_f64_type =
        has_f64 ? pair_type(writer, SPIRV_TYPE_F64, SPIRV_TYPE_S32, "frexp_result_f64") : 0;
}

uint32_t spirv_constant_u32(spirv_writer_t* writer, uint32_t number) {
    return spv_Constant32(writer->spv, writer->type_ids[SPIRV_TYPE_U32], number);
}

uint32_t spirv_constant_f32(spirv_writer_t* writer, float number) {
    return spv_ConstantF32(writer->spv, writer->type_ids[SPIRV_TYPE_F32], number);
}

uint32_t spirv_value(spirv_writer_t* writer, uint32_t value_type, uint64_t value_bits) {
    const uint32_t word = (uint32_t)value_bits;
    uint32_t place;

    switch (value_type) {
    case IR_VALUE_NONE:
        return 0;
    case IR_VALUE_INST:
        return ((const ir_inst_t*)(uintptr_t)value_bits)->definition;
    case IR_VALUE_STRING:
        return spv_String(writer->spv, (const char*)(uintptr_t)value_bits);
    case IR_VALUE_U1:
        return value_bits ? writer->true_id : writer->false_id;
    case IR_VALUE_U8:
        place = SPIRV_TYPE_U8;
        break;
    case IR_VALUE_U16:
        place = SPIRV_TYPE_U16;
        break;
    case IR_VALUE_U32:
        place = SPIRV_TYPE_U32;
        break;
    case IR_VALUE_F16:
        place = SPIRV_TYPE_F16;
        break;
    case IR_VALUE_F32:
        place = SPIRV_TYPE_F32;
        break;
    case IR_VALUE_U64:
        return spv_Constant64(writer->spv, writer->type_ids[SPIRV_TYPE_U64], value_bits);
    case IR_VALUE_F64:
        return spv_Constant64(writer->spv, writer->type_ids[SPIRV_TYPE_F64], value_bits);
    default:
        c_unreachable(__FILE__, __LINE__, "spirv_value", "no constant of this type");
        return 0;
    }
    return spv_Constant32(writer->spv, writer->type_ids[place], word);
}
