/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "shader_recompiler/backend/spirv/spirv_writer.h"

#include "common/c_bridge.h"
#include "shader_recompiler/ir/passes/resources.h"

#define TYPE(name) (writer->type_ids[SPIRV_TYPE_##name])
#define IN(op, first, last) ((op) >= DXIL_IR_OP_##first && (op) <= DXIL_IR_OP_##last)

/* The first operand has the image, and in its upper half the sampler */
static const spirv_image_t* image_of(const spirv_writer_t* writer, const ir_inst_t* inst) {
    return &writer->images[inst->args[0].value_bits & 0xFFFF];
}

/* --- Coordinates --- */

static int is_1d(const spirv_image_t* image) {
    return image->view_type == IR_IMAGE_1D || image->view_type == IR_IMAGE_1D_ARRAY;
}

/* A 1D image is one of two dimensions and a height of 1 to the host, and a cube an array of its
 * faces. @place: SPIRV_TYPE_F32 or U32, what the coordinates are */
static uint32_t host_coords(spirv_writer_t* writer, const spirv_image_t* image, uint32_t place,
                            uint32_t coords) {
    spv_module_t* const spv = writer->spv;
    const uint32_t type = writer->type_ids[place];
    const uint32_t zero = place == SPIRV_TYPE_F32 ? writer->zero_f32_id : writer->zero_u32_id;
    uint32_t x;
    uint32_t y;
    uint32_t face;
    uint32_t slice;

    switch (image->view_type) {
    case IR_IMAGE_1D:
        return spv_OpCompositeConstruct2(spv, spirv_vector_type(writer, place, 2), coords, zero);
    case IR_IMAGE_1D_ARRAY:
        x = spv_OpCompositeExtract1(spv, type, coords, 0);
        slice = spv_OpCompositeExtract1(spv, type, coords, 1);
        return spv_OpCompositeConstruct3(spv, spirv_vector_type(writer, place, 3), x, zero, slice);
    case IR_IMAGE_CUBE:
        if (place != SPIRV_TYPE_F32) {
            return coords;
        }
        x = spv_OpCompositeExtract1(spv, type, coords, 0);
        y = spv_OpCompositeExtract1(spv, type, coords, 1);
        face = spv_OpCompositeExtract1(spv, type, coords, 2);
        /* The console's cube instructions give 1 to 2 where the host has 0 to 1, and its arrays
         * of cubes have 8 faces to each */
        x = spv_OpFSub(spv, type, x, writer->one_f32_id);
        y = spv_OpFSub(spv, type, y, writer->one_f32_id);
        slice = spv_OpFDiv(spv, type, face, spirv_constant_f32(writer, 8));
        slice = spv_OpFloor(spv, type, slice);
        face = spv_OpFma(spv, type, slice, spirv_constant_f32(writer, -2), face);
        return spv_OpCompositeConstruct3(spv, spirv_vector_type(writer, place, 3), x, y, face);
    default:
        return coords;
    }
}

/* One number of a 1D image, as two */
static uint32_t padded(spirv_writer_t* writer, const spirv_image_t* image, uint32_t place,
                       uint32_t value) {
    return !is_1d(image) ? value
                         : spv_OpCompositeConstruct2(
                               writer->spv, spirv_vector_type(writer, place, 2), value,
                               place == SPIRV_TYPE_F32 ? writer->zero_f32_id : writer->zero_u32_id);
}

/* --- What an access has besides --- */

/* In the order of the bits, as SPIR-V has them */
typedef struct extras {
    uint32_t mask;
    uint32_t count;
    uint32_t ids[5];
} extras_t;

/* @id 0: there is none */
static void add_extra(extras_t* extras, uint32_t bit, uint32_t id) {
    if (id) {
        extras->mask |= bit;
        extras->ids[extras->count++] = id;
    }
}

/* The offset's numbers if all are constants: how many, or 0 */
static uint32_t constant_offset(const ir_arg_t* offset, uint32_t* numbers) {
    const ir_inst_t* const inst = ir_arg_inst(offset);
    uint32_t i;

    if (!inst) {
        /* One number is of a 1D image. With the height's here, both are constants, as an offset
         * has to be. */
        numbers[0] = (uint32_t)offset->value_bits;
        numbers[1] = 0;
        return 2;
    }
    if (inst->op != DXIL_IR_OP_CompositeConstructU32x2 &&
        inst->op != DXIL_IR_OP_CompositeConstructU32x3) {
        return 0;
    }
    for (i = 0; i < inst->num_args; i++) {
        if (inst->args[i].value_type == IR_VALUE_INST) {
            return 0;
        }
        numbers[i] = (uint32_t)inst->args[i].value_bits;
    }
    return i;
}

static void add_offset(spirv_writer_t* writer, extras_t* extras, const spirv_image_t* image,
                       const ir_arg_t* offset, int is_gather) {
    uint32_t numbers[3];
    uint32_t count;
    uint32_t i;

    if (offset->value_type == IR_VALUE_NONE) {
        return;
    }
    count = constant_offset(offset, numbers);
    if (count) {
        for (i = 0; i < count; i++) {
            numbers[i] = spv_Constant32(writer->spv, TYPE(S32), numbers[i]);
        }
        add_extra(extras, SpvImageOperandsConstOffsetMask,
                  spv_ConstantComposite(writer->spv,
                                        spirv_vector_type(writer, SPIRV_TYPE_S32, count), numbers,
                                        count));
        return;
    }
    if (!is_gather) {
        c_log(C_LOG_RENDER_VULKAN, C_LOG_LEVEL_WARNING, "add_offset",
              "An image is sampled with an offset only the shader knows: it is left out");
        return;
    }
    add_extra(extras, SpvImageOperandsOffsetMask,
              padded(writer, image, SPIRV_TYPE_U32,
                     spirv_value(writer, offset->value_type, offset->value_bits)));
}

/* --- Samples --- */

/* Four floats of what was read, whatever the texels are to the shader */
static uint32_t as_floats(spirv_writer_t* writer, const spirv_image_t* image, uint32_t count,
                          uint32_t texel) {
    if (image->texel_place == SPIRV_TYPE_F32) {
        return texel;
    }
    texel = spv_OpBitcast(writer->spv, spirv_vector_type(writer, SPIRV_TYPE_F32, count), texel);
    if (image->is_raw && count == 4) {
        /* An alpha there is not is a 1 of the texels' type */
        texel = spv_OpCompositeInsert1(writer->spv, spirv_vector_type(writer, SPIRV_TYPE_F32, 4),
                                       writer->one_f32_id, texel, 3);
    }
    return texel;
}

/* Only a pixel knows how far its neighbours' coordinates are, to pick a level by. In the other
 * stages an automatic level is the first, and a bias the level itself: 0 if @bias is. */
static uint32_t own_level(spirv_writer_t* writer, uint32_t bias) {
    return bias ? bias : writer->zero_f32_id;
}

static uint32_t with_sampler(spirv_writer_t* writer, const ir_inst_t* inst) {
    const spirv_image_t* const image = image_of(writer, inst);
    const uint32_t which = (uint32_t)inst->args[0].value_bits >> 16;
    const uint32_t loaded = spv_OpLoad(writer->spv, image->image_type, image->variable);

    return spv_OpSampledImage(
        writer->spv, image->sampled_type, loaded,
        spv_OpLoad(writer->spv, writer->sampler_type, writer->samplers[which]));
}

/* The operands behind the image's are @x */
static uint32_t sample(spirv_writer_t* writer, const ir_inst_t* inst, const uint32_t* x) {
    spv_module_t* const spv = writer->spv;
    const spirv_image_t* const image = image_of(writer, inst);
    const uint32_t texels = spirv_vector_type(writer, image->texel_place, 4);
    const uint32_t sampled = with_sampler(writer, inst);
    const uint32_t coords = host_coords(writer, image, SPIRV_TYPE_F32, x[0]);
    const ir_arg_t* const args = inst->args;
    extras_t extras = {0, 0, {0, 0, 0, 0, 0}};
    uint32_t found;

    switch (inst->op) {
    case DXIL_IR_OP_ImageSampleImplicitLod: /* bias, offset */
    case DXIL_IR_OP_ImageSampleExplicitLod: /* level, offset */
        if (inst->op == DXIL_IR_OP_ImageSampleImplicitLod && writer->is_pixel) {
            add_extra(&extras, SpvImageOperandsBiasMask, x[1]);
            add_offset(writer, &extras, image, &args[3], 0);
            found = spv_OpImageSampleImplicitLod(spv, texels, sampled, coords, extras.mask,
                                                 extras.ids, extras.count);
            break;
        }
        add_extra(&extras, SpvImageOperandsLodMask, own_level(writer, x[1]));
        add_offset(writer, &extras, image, &args[3], 0);
        found = spv_OpImageSampleExplicitLod(spv, texels, sampled, coords, extras.mask, extras.ids,
                                             extras.count);
        break;
    case DXIL_IR_OP_ImageGradient: /* by x, by y, offset */
        if (x[1] && x[2]) {
            const uint32_t by_x = padded(writer, image, SPIRV_TYPE_F32, x[1]);

            add_extra(&extras, SpvImageOperandsGradMask, by_x);
            add_extra(&extras, SpvImageOperandsGradMask,
                      padded(writer, image, SPIRV_TYPE_F32, x[2]));
        }
        add_offset(writer, &extras, image, &args[4], 0);
        found = spv_OpImageSampleExplicitLod(spv, texels, sampled, coords, extras.mask, extras.ids,
                                             extras.count);
        break;
    case DXIL_IR_OP_ImageGather: { /* offset */
        uint32_t component = (uint32_t)inst->flags >> IR_TEXTURE_GATHER_COMPONENT & 3;

        add_offset(writer, &extras, image, &args[2], 1);
        component = spirv_constant_u32(writer, component);
        found = spv_OpImageGather(spv, texels, sampled, coords, component, extras.mask, extras.ids,
                                  extras.count);
        break;
    }
    case DXIL_IR_OP_ImageGatherDref: /* offset, what is compared with */
        add_offset(writer, &extras, image, &args[2], 1);
        found = spv_OpImageDrefGather(spv, texels, sampled, coords, x[2], extras.mask, extras.ids,
                                      extras.count);
        break;
    case DXIL_IR_OP_ImageQueryLod:
        return spv_OpImageQueryLod(spv, TYPE(F32X2), sampled, coords);
    default: { /* what is compared with, bias or level, offset: one number comes of it */
        const uint32_t one = writer->type_ids[image->texel_place];

        if (inst->op == DXIL_IR_OP_ImageSampleDrefImplicitLod && writer->is_pixel) {
            add_extra(&extras, SpvImageOperandsBiasMask, x[2]);
            add_offset(writer, &extras, image, &args[4], 0);
            found = spv_OpImageSampleDrefImplicitLod(spv, one, sampled, coords, x[1], extras.mask,
                                                     extras.ids, extras.count);
        } else {
            add_extra(&extras, SpvImageOperandsLodMask, own_level(writer, x[2]));
            add_offset(writer, &extras, image, &args[4], 0);
            found = spv_OpImageSampleDrefExplicitLod(spv, one, sampled, coords, x[1], extras.mask,
                                                     extras.ids, extras.count);
        }
        return spv_OpCompositeConstruct4(spv, spirv_vector_type(writer, SPIRV_TYPE_F32, 4),
                                         as_floats(writer, image, 1, found), writer->zero_f32_id,
                                         writer->zero_f32_id, writer->zero_f32_id);
    }
    }
    return as_floats(writer, image, 4, found);
}

/* --- Texels --- */

/* The storage image, or the one of its level @lod where the host has a view of each. A level is
 * noted in @extras where the host takes one. */
static uint32_t storage_image(spirv_writer_t* writer, const spirv_image_t* image, uint32_t lod,
                              extras_t* extras) {
    uint32_t variable = image->variable;

    if (writer->has_storage_levels) {
        add_extra(extras, SpvImageOperandsLodMask, lod);
    } else if (lod) {
        if (!image->has_level_views) {
            c_unreachable(__FILE__, __LINE__, "storage_image",
                          "a level of an image that has no views of them");
            return 0;
        }
        variable = spv_OpAccessChain1(
            writer->spv,
            spv_TypePointer(writer->spv, SpvStorageClassUniformConstant, image->image_type),
            variable, lod);
    }
    return spv_OpLoad(writer->spv, image->image_type, variable);
}

/* @x: where, the level, the sample */
static uint32_t read_texel(spirv_writer_t* writer, const ir_inst_t* inst, const uint32_t* x) {
    spv_module_t* const spv = writer->spv;
    const spirv_image_t* const image = image_of(writer, inst);
    const uint32_t texels = spirv_vector_type(writer, image->texel_place, 4);
    const uint32_t coords =
        spirv_scaled_texel(writer, image, host_coords(writer, image, SPIRV_TYPE_U32, x[0]), 0);
    const int has_samples = image->view_type == IR_IMAGE_2D_MSAA;
    extras_t extras = {0, 0, {0, 0, 0, 0, 0}};
    uint32_t loaded;

    if (image->is_storage) {
        loaded = storage_image(writer, image, x[1], &extras);
        add_extra(&extras, SpvImageOperandsSampleMask, has_samples ? x[2] : 0);
        return as_floats(
            writer, image, 4,
            spv_OpImageRead(spv, texels, loaded, coords, extras.mask, extras.ids, extras.count));
    }
    loaded = spv_OpLoad(spv, image->image_type, image->variable);
    if (!has_samples) {
        add_extra(&extras, SpvImageOperandsLodMask, x[1]);
    } else if (x[2]) {
        /* The console goes round where there are not as many samples */
        const uint32_t count = spv_OpImageQuerySamples(spv, TYPE(U32), loaded);

        add_extra(&extras, SpvImageOperandsSampleMask, spv_OpUMod(spv, TYPE(U32), x[2], count));
    }
    return as_floats(
        writer, image, 4,
        spv_OpImageFetch(spv, texels, loaded, coords, extras.mask, extras.ids, extras.count));
}

/* @x: where, the level, the sample, what */
static void write_texel(spirv_writer_t* writer, const ir_inst_t* inst, const uint32_t* x) {
    const spirv_image_t* const image = image_of(writer, inst);
    const uint32_t coords =
        spirv_scaled_texel(writer, image, host_coords(writer, image, SPIRV_TYPE_U32, x[0]), 1);
    extras_t extras = {0, 0, {0, 0, 0, 0, 0}};
    const uint32_t loaded = storage_image(writer, image, x[1], &extras);
    uint32_t texel = x[3];

    add_extra(&extras, SpvImageOperandsSampleMask, image->view_type == IR_IMAGE_2D_MSAA ? x[2] : 0);
    if (image->texel_place != SPIRV_TYPE_F32) {
        texel = spv_OpBitcast(writer->spv, spirv_vector_type(writer, image->texel_place, 4), texel);
    }
    spv_OpImageWrite(writer->spv, loaded, coords, texel, extras.mask, extras.ids, extras.count);
}

int spirv_is_float_image(const spirv_writer_t* writer, const ir_inst_t* inst) {
    return writer->has_image_float_extremes &&
           image_of(writer, inst)->texel_place == SPIRV_TYPE_F32;
}

uint32_t spirv_texel_pointer(spirv_writer_t* writer, const ir_inst_t* inst, int is_float,
                             uint32_t coords) {
    const spirv_image_t* const image = image_of(writer, inst);

    coords = host_coords(writer, image, SPIRV_TYPE_U32, coords);
    coords = spirv_scaled_texel(writer, image, coords, 0);
    return spv_OpImageTexelPointer(writer->spv,
                                   is_float ? writer->texel_f32_pointer : writer->texel_u32_pointer,
                                   image->variable, coords, writer->zero_u32_id);
}

/* --- Queries --- */

/* Width, height, depth or layers, and how many levels there are if that is asked for */
static uint32_t dimensions(spirv_writer_t* writer, const ir_inst_t* inst) {
    spv_module_t* const spv = writer->spv;
    const spirv_image_t* const image = image_of(writer, inst);
    const uint32_t lod = spirv_operand(writer, inst, 1);
    const uint32_t zero = writer->zero_u32_id;
    const uint32_t loaded = spv_OpLoad(spv, image->image_type, image->variable);
    const int is_plane = image->view_type == IR_IMAGE_1D || image->view_type == IR_IMAGE_2D ||
                         image->view_type == IR_IMAGE_2D_MSAA;
    const uint32_t size_type = spirv_vector_type(writer, SPIRV_TYPE_U32, is_plane ? 2 : 3);
    const uint32_t size =
        spirv_unscaled_size(writer, image,
                            image->view_type == IR_IMAGE_2D_MSAA || image->is_storage
                                ? spv_OpImageQuerySize(spv, size_type, loaded)
                                : spv_OpImageQuerySizeLod(spv, size_type, loaded, lod));
    uint32_t parts[4];
    uint32_t count = 0;

    if (is_1d(image)) {
        parts[0] = spv_OpCompositeExtract1(spv, TYPE(U32), size, 0);
        parts[1] = is_plane ? zero : spv_OpCompositeExtract1(spv, TYPE(U32), size, 2);
        parts[2] = zero;
        count = 3;
    } else {
        parts[count++] = size;
        if (is_plane) {
            parts[count++] = zero;
        }
    }
    parts[count++] =
        inst->args[2].value_bits ? spv_OpImageQueryLevels(spv, TYPE(U32), loaded) : zero;
    return spv_OpCompositeConstruct(spv, spirv_vector_type(writer, SPIRV_TYPE_U32, 4), parts,
                                    count);
}

/* --- Cubes --- */

/* Which of the three is right for the axis @x (a direction) goes along furthest */
static uint32_t by_axis(spirv_writer_t* writer, const uint32_t* x, uint32_t for_x, uint32_t for_y,
                        uint32_t for_z) {
    spv_module_t* const spv = writer->spv;
    const uint32_t truth = TYPE(U1);
    const uint32_t type = TYPE(F32);
    uint32_t lengths[3];
    uint32_t is_z;
    uint32_t is_y;
    uint32_t i;

    for (i = 0; i < 3; i++) {
        lengths[i] = spv_OpFAbs(spv, type, x[i]);
    }
    is_z = spv_OpFOrdGreaterThanEqual(spv, truth, lengths[2], lengths[0]);
    is_y = spv_OpFOrdGreaterThanEqual(spv, truth, lengths[2], lengths[1]);
    is_z = spv_OpLogicalAnd(spv, truth, is_z, is_y);
    is_y = spv_OpFOrdGreaterThanEqual(spv, truth, lengths[1], lengths[0]);
    for_y = spv_OpSelect(spv, type, is_y, for_y, for_x);
    return spv_OpSelect(spv, type, is_z, for_z, for_y);
}

static uint32_t cube(spirv_writer_t* writer, uint32_t op, const uint32_t* x) {
    spv_module_t* const spv = writer->spv;
    const uint32_t type = TYPE(F32);
    uint32_t is_negative[3];
    uint32_t for_axis[3];
    uint32_t i;

    if (op == DXIL_IR_OP_CubeFaceIndex && writer->has_cube_faces) {
        spv_module_extension(spv, "SPV_AMD_gcn_shader");
        return spv_OpCubeFaceIndexAMD(
            spv, type,
            spv_OpCompositeConstruct3(spv, spirv_vector_type(writer, SPIRV_TYPE_F32, 3), x[0], x[1],
                                      x[2]));
    }
    if (op == DXIL_IR_OP_CubeFaceMajorAxis) {
        const uint32_t two = spirv_constant_f32(writer, 2);

        for (i = 0; i < 3; i++) {
            for_axis[i] = spv_OpFMul(spv, type, x[i], two);
        }
        return by_axis(writer, x, for_axis[0], for_axis[1], for_axis[2]);
    }
    for (i = 0; i < 3; i++) {
        /* Of S, y's sign is not asked for, and of T, only y's is */
        if (op == DXIL_IR_OP_CubeFaceIndex || (op == DXIL_IR_OP_CubeFaceCoordT) == (i == 1)) {
            is_negative[i] = spv_OpFOrdLessThan(spv, TYPE(U1), x[i], writer->zero_f32_id);
        }
    }
    switch (op) {
    case DXIL_IR_OP_CubeFaceIndex:
        for (i = 0; i < 3; i++) {
            const uint32_t behind = spirv_constant_f32(writer, (float)(i * 2 + 1));

            for_axis[i] = spv_OpSelect(spv, type, is_negative[i], behind,
                                       spirv_constant_f32(writer, (float)(i * 2)));
        }
        return by_axis(writer, x, for_axis[0], for_axis[1], for_axis[2]);
    case DXIL_IR_OP_CubeFaceCoordS:
        for_axis[0] = spv_OpSelect(spv, type, is_negative[0], x[2], spv_OpFNegate(spv, type, x[2]));
        for_axis[2] = spv_OpSelect(spv, type, is_negative[2], spv_OpFNegate(spv, type, x[0]), x[0]);
        return by_axis(writer, x, for_axis[0], x[0], for_axis[2]);
    default:
        for_axis[0] = spv_OpFNegate(spv, type, x[1]);
        for_axis[1] = spv_OpSelect(spv, type, is_negative[1], spv_OpFNegate(spv, type, x[2]), x[2]);
        return by_axis(writer, x, for_axis[0], for_axis[1], for_axis[0]);
    }
}

/* --- All of them --- */

int spirv_write_image(spirv_writer_t* writer, ir_inst_t* inst) {
    const uint32_t op = inst->op;
    /* A cube's have no image. An offset is no value like the others: add_offset looks at it. */
    const uint32_t first = !IN(op, CubeFaceIndex, CubeFaceMajorAxis);
    uint32_t offset_at = 6;
    uint32_t x[4] = {0, 0, 0, 0};
    uint32_t i;

    switch (op) {
    case DXIL_IR_OP_ImageHandle:
    case DXIL_IR_OP_ImageSampleRaw:
        return 0; /* none is left (resource_args.c) */
    case DXIL_IR_OP_ImageQueryDimensions:
        inst->definition = dimensions(writer, inst);
        return 1;
    case DXIL_IR_OP_ImageGather:
    case DXIL_IR_OP_ImageGatherDref:
        offset_at = 2;
        break;
    case DXIL_IR_OP_ImageSampleImplicitLod:
    case DXIL_IR_OP_ImageSampleExplicitLod:
        offset_at = 3;
        break;
    case DXIL_IR_OP_ImageGradient:
    case DXIL_IR_OP_ImageSampleDrefImplicitLod:
    case DXIL_IR_OP_ImageSampleDrefExplicitLod:
        offset_at = 4;
        break;
    default:
        break;
    }
    for (i = first; i < inst->num_args && i < 5; i++) {
        if (i != offset_at) {
            x[i - first] = spirv_operand(writer, inst, i);
        }
    }
    if (op == DXIL_IR_OP_ImageQueryLod && !writer->is_pixel) {
        /* The level a sample would take (own_level) */
        x[0] = writer->zero_f32_id;
        x[1] = writer->zero_f32_id;
        inst->definition = spv_ConstantComposite(writer->spv, TYPE(F32X2), x, 2);
        return 1;
    }
    if (!first) {
        inst->definition = cube(writer, op, x);
    } else if (op == DXIL_IR_OP_ImageRead) {
        inst->definition = read_texel(writer, inst, x);
    } else if (op == DXIL_IR_OP_ImageWrite) {
        write_texel(writer, inst, x);
    } else {
        inst->definition = sample(writer, inst, x);
    }
    return 1;
}
