/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "shader_recompiler/backend/spirv/spirv_scale.h"

#include "shader_recompiler/backend/spirv/spirv_writer.h"

#define TYPE(name) (writer->type_ids[SPIRV_TYPE_##name])

/* spirv_scale_push_t's members */
enum scale_member { IMAGE_SCALE, IMAGE_UNSCALE, PIXEL_UNSCALE, SCALED_IMAGES };

/* No image is this large. What is beyond it stays outside every image, however small. */
#define FAR_AWAY 0xFFFFu

static uint32_t load_member(spirv_writer_t* writer, uint32_t type, uint32_t member) {
    spv_module_t* const spv = writer->spv;
    const uint32_t pointer = spv_TypePointer(spv, SpvStorageClassPushConstant, type);
    const uint32_t index = spirv_constant_u32(writer, writer->scale_member + member);

    return spv_OpLoad(spv, type, spv_OpAccessChain1(spv, pointer, writer->push_data, index));
}

/* The factor at @member if the image is one of the scaled, else 1 */
static uint32_t factor_of(spirv_writer_t* writer, const spirv_image_t* image, uint32_t member) {
    spv_module_t* const spv = writer->spv;
    const uint32_t bit = spirv_constant_u32(writer, (uint32_t)1 << (image->binding & 31u));
    uint32_t is_scaled = load_member(writer, TYPE(U32), SCALED_IMAGES + (image->binding >> 5));

    is_scaled = spv_OpBitwiseAnd(spv, TYPE(U32), is_scaled, bit);
    is_scaled = spv_OpINotEqual(spv, TYPE(U1), is_scaled, writer->zero_u32_id);
    return spv_OpSelect(spv, TYPE(F32), is_scaled, load_member(writer, TYPE(F32), member),
                        writer->one_f32_id);
}

static int may_be_scaled(const spirv_writer_t* writer, const spirv_image_t* image) {
    return writer->scale_member != 0 && image->binding < SPIRV_SCALE_IMAGE_WORDS * 32u &&
           (image->view_type == IR_IMAGE_2D || image->view_type == IR_IMAGE_2D_ARRAY ||
            image->view_type == IR_IMAGE_2D_MSAA);
}

/* The pixel that has the middle of pixel @number, in pixels @factor as large */
static uint32_t pixel_with(spirv_writer_t* writer, uint32_t number, uint32_t factor) {
    spv_module_t* const spv = writer->spv;

    number = spv_OpConvertUToF(spv, TYPE(F32), number);
    number = spv_OpFAdd(spv, TYPE(F32), number, spirv_constant_f32(writer, 0.5f));
    number = spv_OpFMul(spv, TYPE(F32), number, factor);
    return spv_OpConvertFToU(spv, TYPE(U32), number);
}

uint32_t spirv_scaled_texel(spirv_writer_t* writer, const spirv_image_t* image, uint32_t coords,
                            int is_written) {
    spv_module_t* const spv = writer->spv;
    const uint32_t count = image->view_type == IR_IMAGE_2D_ARRAY ? 3 : 2;
    const uint32_t type = spirv_vector_type(writer, SPIRV_TYPE_U32, count);
    uint32_t place[3];
    uint32_t is_drawn = 0;
    uint32_t unscale = 0;
    uint32_t scale;
    uint32_t i;

    if (!may_be_scaled(writer, image)) {
        return coords;
    }
    scale = factor_of(writer, image, IMAGE_SCALE);
    if (is_written) {
        unscale = factor_of(writer, image, IMAGE_UNSCALE);
    }
    for (i = 0; i < 2; i++) {
        const uint32_t asked =
            spv_OpUMin(spv, TYPE(U32), spv_OpCompositeExtract1(spv, TYPE(U32), coords, i),
                       spirv_constant_u32(writer, FAR_AWAY));

        place[i] = pixel_with(writer, asked, scale);
        if (is_written) {
            const uint32_t is_this =
                spv_OpIEqual(spv, TYPE(U1), pixel_with(writer, place[i], unscale), asked);

            is_drawn = i == 0 ? is_this : spv_OpLogicalAnd(spv, TYPE(U1), is_drawn, is_this);
        }
    }
    if (is_written) {
        /* A write outside the image is none */
        place[0] =
            spv_OpSelect(spv, TYPE(U32), is_drawn, place[0], spirv_constant_u32(writer, FAR_AWAY));
    }
    if (count == 3) {
        place[2] = spv_OpCompositeExtract1(spv, TYPE(U32), coords, 2);
    }
    return spv_OpCompositeConstruct(spv, type, place, count);
}

uint32_t spirv_unscaled_size(spirv_writer_t* writer, const spirv_image_t* image, uint32_t size) {
    spv_module_t* const spv = writer->spv;
    const uint32_t count = image->view_type == IR_IMAGE_2D_ARRAY ? 3 : 2;
    const uint32_t type = spirv_vector_type(writer, SPIRV_TYPE_U32, count);
    uint32_t parts[3];
    uint32_t unscale;
    uint32_t i;

    if (!may_be_scaled(writer, image)) {
        return size;
    }
    unscale = factor_of(writer, image, IMAGE_UNSCALE);
    for (i = 0; i < count; i++) {
        parts[i] = spv_OpCompositeExtract1(spv, TYPE(U32), size, i);
        if (i < 2) {
            uint32_t number = spv_OpConvertUToF(spv, TYPE(F32), parts[i]);

            number = spv_OpFMul(spv, TYPE(F32), number, unscale);
            number = spv_OpFAdd(spv, TYPE(F32), number, spirv_constant_f32(writer, 0.5f));
            parts[i] = spv_OpConvertFToU(spv, TYPE(U32), number);
        }
    }
    return spv_OpCompositeConstruct(spv, type, parts, count);
}

uint32_t spirv_unscaled_pixel(spirv_writer_t* writer, uint32_t number, uint32_t component) {
    spv_module_t* const spv = writer->spv;

    if (!writer->scale_member || component > 1) {
        return number;
    }
    return spv_OpFMul(spv, TYPE(F32), number, load_member(writer, TYPE(F32), PIXEL_UNSCALE));
}
