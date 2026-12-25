/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* A shader's buffers, images, samplers and the memory its workgroup shares, as variables. */

#include "common/c_bridge.h"
#include "shader_recompiler/backend/spirv/spirv_writer.h"
#include "shader_recompiler/ir/passes/resources.h"

#define TYPE(name) (writer->type_ids[SPIRV_TYPE_##name])

/* --- Buffers --- */

typedef struct word_kind {
    uint32_t used_type; /* IR_VALUE_* */
    uint8_t kind;       /* SPIRV_WORD_* */
    uint8_t place;      /* SPIRV_TYPE_* */
    uint8_t shift;      /* a word has 1 << shift bytes */
} word_kind_t;

static const word_kind_t word_kinds[SPIRV_WORD_KINDS] = {
    {IR_VALUE_U64, SPIRV_WORD_U64, SPIRV_TYPE_U64, 3},
    {IR_VALUE_U32, SPIRV_WORD_U32, SPIRV_TYPE_U32, 2},
    {IR_VALUE_F32, SPIRV_WORD_F32, SPIRV_TYPE_F32, 2},
    {IR_VALUE_U16, SPIRV_WORD_U16, SPIRV_TYPE_U16, 1},
    {IR_VALUE_U8, SPIRV_WORD_U8, SPIRV_TYPE_U8, 0},
};

static void name_buffer(spirv_writer_t* writer, uint32_t variable, uint32_t buffer_kind,
                        uint32_t binding) {
    static const char* const names[] = {NULL,           "srt_flatbuf", "bda_pagetable",
                                        "fault_buffer", "gds_buffer",  "ssbo_shmem",
                                        "clip_planes"};

    if (buffer_kind && buffer_kind < sizeof(names) / sizeof(names[0])) {
        spv_Name(writer->spv, variable, names[buffer_kind]);
    } else {
        spirv_name_number(writer, variable, "ssbo_", binding);
    }
}

void spirv_define_buffers(spirv_writer_t* writer, spirv_buffer_t* buffers) {
    const spirv_shader_t* const shader = writer->shader;
    spv_module_t* const spv = writer->spv;
    uint8_t is_decorated[SPIRV_WORD_KINDS] = {0};
    uint32_t i;
    uint32_t k;

    for (i = 0; i < shader->buffer_count; i++) {
        const spirv_buffer_use_t* const use = &shader->buffers[i];
        spirv_buffer_t* const buffer = &buffers[i];

        if (use->buffer_kind == GCN_BUFFER_USER_DATA) {
            writer->user_data_buffer = i;
        } else if (use->buffer_kind == GCN_BUFFER_PAGE_TABLE) {
            writer->page_table = i;
        } else if (use->buffer_kind == GCN_BUFFER_FAULTS) {
            writer->faults = i;
        }
        memset(buffer, 0, sizeof(*buffer));
        buffer->binding = shader->first_buffer + i;
        buffer->buffer_kind = use->buffer_kind;
        /* One variable for each kind of words it is used as, at the same binding */
        for (k = 0; k < SPIRV_WORD_KINDS; k++) {
            const word_kind_t* const words = &word_kinds[k];
            const uint32_t type = writer->type_ids[words->place];
            uint32_t block;
            uint32_t array;
            uint32_t variable;

            if (!(use->used_types & words->used_type)) {
                continue;
            }
            array = spv_TypeRuntimeArray(spv, type);
            block = spv_TypeStruct1(spv, array);
            if (!is_decorated[k]) {
                spv_Decorate1(spv, array, SpvDecorationArrayStride, 1u << words->shift);
                spv_Decorate0(spv, block, SpvDecorationBlock);
                spv_MemberName(spv, block, 0, "data");
                spv_MemberDecorate1(spv, block, 0, SpvDecorationOffset, 0);
                is_decorated[k] = 1;
            }
            variable = spirv_define_variable(writer, block, SpvStorageClassStorageBuffer, 0);
            spv_Decorate1(spv, variable, SpvDecorationBinding, shader->first_binding + i);
            spv_Decorate1(spv, variable, SpvDecorationDescriptorSet, 0);
            if (!use->is_written) {
                spv_Decorate0(spv, variable, SpvDecorationNonWritable);
            } else if (use->is_coherent) {
                /* What it reads is not to stay in registers over a barrier */
                spv_Decorate0(spv, variable, SpvDecorationCoherent);
            }
            name_buffer(writer, variable, use->buffer_kind, buffer->binding);
            buffer->variables[words->kind] = variable;
            buffer->pointer_types[words->kind] =
                spv_TypePointer(spv, SpvStorageClassStorageBuffer, type);
        }
    }
    writer->buffers = buffers;
}

/* The host may bind a buffer only at some addresses, so one is bound up to 255 bytes before
 * where it starts, and the push constants have how many, a byte for each */
void spirv_write_buffer_offsets(spirv_writer_t* writer) {
    static const uint8_t shifts[SPIRV_WORD_KINDS] = {0, 1, 2, 2, 3};
    const spirv_shader_t* const shader = writer->shader;
    spv_module_t* const spv = writer->spv;
    const uint32_t type = TYPE(U32);
    uint32_t i;
    uint32_t kind;

    if (!writer->host->needs_buffer_offsets) {
        return;
    }
    for (i = 0; i < shader->buffer_count; i++) {
        spirv_buffer_t* const buffer = &writer->buffers[i];
        const uint32_t binding = buffer->binding;
        const uint32_t used_types = shader->buffers[i].used_types;
        uint32_t x[3];
        uint32_t bytes;

        if (buffer->buffer_kind != GCN_BUFFER_GUEST) {
            continue;
        }
        x[0] = spv_TypePointer(spv, SpvStorageClassPushConstant, type);
        x[1] = spirv_constant_u32(writer, 4 + (binding >> 4)); /* PushData::BufOffsetIndex */
        x[2] = spirv_constant_u32(writer, (binding & 15) >> 2);
        x[0] = spv_OpLoad(spv, type, spv_OpAccessChain2(spv, x[0], writer->push_data, x[1], x[2]));
        x[1] = spirv_constant_u32(writer, (binding & 3) << 3);
        x[2] = spirv_constant_u32(writer, 8);
        bytes = spv_OpBitFieldUExtract(spv, type, x[0], x[1], x[2]);
        buffer->offsets[SPIRV_WORD_U8] = spirv_name_number(writer, bytes, "buf_off", binding);
        for (kind = SPIRV_WORD_U16; kind < SPIRV_WORD_KINDS; kind++) {
            const uint32_t used = kind == SPIRV_WORD_U16   ? IR_VALUE_U16
                                  : kind == SPIRV_WORD_U64 ? IR_VALUE_U64
                                                           : IR_VALUE_U32 | IR_VALUE_F32;

            if (kind == SPIRV_WORD_F32) {
                buffer->offsets[kind] = buffer->offsets[SPIRV_WORD_U32];
            } else if (used_types & used) {
                buffer->offsets[kind] = spv_OpShiftRightLogical(
                    spv, type, bytes, spirv_constant_u32(writer, shifts[kind]));
            }
        }
    }
}

/* --- Images --- */

/* What an image atomics go to is made of has to be said, unlike for reads and writes */
static uint32_t format_for_atomics(const spirv_image_use_t* image) {
    static const uint8_t formats[][3] = {
        {IR_FORMAT_32, IR_NUMBER_FLOAT, SpvImageFormatR32f},
        {IR_FORMAT_32, IR_NUMBER_UINT, SpvImageFormatR32ui},
        {IR_FORMAT_32, IR_NUMBER_SINT, SpvImageFormatR32i},
        {IR_FORMAT_32_32, IR_NUMBER_FLOAT, SpvImageFormatRg32f},
        {IR_FORMAT_32_32, IR_NUMBER_UINT, SpvImageFormatRg32ui},
        {IR_FORMAT_32_32_32_32, IR_NUMBER_UINT, SpvImageFormatRgba32ui},
        {IR_FORMAT_32_32_32_32, IR_NUMBER_FLOAT, SpvImageFormatRgba32f},
        {IR_FORMAT_16, IR_NUMBER_FLOAT, SpvImageFormatR16f},
        {IR_FORMAT_16, IR_NUMBER_UINT, SpvImageFormatR16ui},
        {IR_FORMAT_16_16, IR_NUMBER_FLOAT, SpvImageFormatRg16f},
        {IR_FORMAT_16_16, IR_NUMBER_SNORM, SpvImageFormatRg16Snorm},
        {IR_FORMAT_16_16_16_16, IR_NUMBER_FLOAT, SpvImageFormatRgba16f},
        {IR_FORMAT_16_16_16_16, IR_NUMBER_UNORM, SpvImageFormatRgba16},
        {IR_FORMAT_8, IR_NUMBER_UNORM, SpvImageFormatR8},
        {IR_FORMAT_8_8, IR_NUMBER_UNORM, SpvImageFormatRg8},
        {IR_FORMAT_8_8_8_8, IR_NUMBER_UNORM, SpvImageFormatRgba8},
        {IR_FORMAT_8_8_8_8, IR_NUMBER_UINT, SpvImageFormatRgba8ui},
        {IR_FORMAT_10_11_11, IR_NUMBER_FLOAT, SpvImageFormatR11fG11fB10f},
    };
    uint32_t i;

    if (!image->is_atomic) {
        return SpvImageFormatUnknown;
    }
    if (image->is_raw) {
        return SpvImageFormatR32ui;
    }
    for (i = 0; i < sizeof(formats) / sizeof(formats[0]); i++) {
        if (formats[i][0] == image->data_format && formats[i][1] == image->number_format) {
            return formats[i][2];
        }
    }
    c_log(C_LOG_RENDER_RECOMPILER, C_LOG_LEVEL_ERROR, "format_for_atomics",
          "Atomics on an image of data format %u, number format %u", (unsigned)image->data_format,
          (unsigned)image->number_format);
    return SpvImageFormatUnknown;
}

static uint32_t image_type_of(spirv_writer_t* writer, const spirv_image_use_t* image,
                              uint32_t texel_type) {
    const uint32_t view = image->view_type;
    const uint32_t is_array =
        view == IR_IMAGE_1D_ARRAY || view == IR_IMAGE_2D_ARRAY || view == IR_IMAGE_CUBE;

    C_ASSERT_MSG(view >= IR_IMAGE_1D && view <= IR_IMAGE_2D_MSAA, "image_type_of",
                 "An image of a type the host has none of");
    return spv_TypeImage(writer->spv, texel_type, view == IR_IMAGE_3D ? SpvDim3D : SpvDim2D, 0,
                         is_array, view == IR_IMAGE_2D_MSAA, image->is_storage ? 2 : 1,
                         format_for_atomics(image), ~0u);
}

static const char* const stage_names[7][2] = {
    {"fs_img", "fs_samp"}, {"vs_img", "vs_samp"}, {"gs_img", "gs_samp"}, {"es_img", "es_samp"},
    {"hs_img", "hs_samp"}, {"ls_img", "ls_samp"}, {"cs_img", "cs_samp"}};

static void bind(spirv_writer_t* writer, uint32_t variable, uint32_t binding) {
    spv_Decorate1(writer->spv, variable, SpvDecorationBinding, binding);
    spv_Decorate1(writer->spv, variable, SpvDecorationDescriptorSet, 0);
}

void spirv_define_images(spirv_writer_t* writer, spirv_image_t* images, uint32_t* samplers) {
    const spirv_shader_t* const shader = writer->shader;
    spv_module_t* const spv = writer->spv;
    uint32_t binding = shader->first_binding + shader->buffer_count;
    int has_atomics = 0;
    uint32_t i;

    for (i = 0; i < shader->image_count; i++) {
        const spirv_image_use_t* const use = &shader->images[i];
        spirv_image_t* const image = &images[i];
        const uint32_t texels =
            use->is_raw ? SPIRV_TYPE_U32 : spirv_number_place(use->number_format);
        const uint32_t texel_type = writer->type_ids[texels];
        uint32_t type;

        image->image_type = type = image_type_of(writer, use, texel_type);
        if (use->has_level_views) {
            type = spv_TypeArray(spv, type, spirv_constant_u32(writer, use->binding_count));
        }
        image->variable = spirv_name_number(
            writer, spirv_define_variable(writer, type, SpvStorageClassUniformConstant, 0),
            stage_names[shader->hardware_stage][0], i);
        bind(writer, image->variable, binding);
        image->binding = binding;
        binding += use->binding_count;
        image->sampled_type =
            use->is_storage ? texel_type : spv_TypeSampledImage(spv, image->image_type);
        image->view_type = use->view_type;
        image->texel_place = texels;
        image->is_storage = use->is_storage;
        image->is_raw = use->is_raw && spirv_number_place(use->number_format) == SPIRV_TYPE_F32;
        image->has_level_views = use->has_level_views;
        has_atomics |= use->is_atomic;
    }
    writer->images = images;
    if (has_atomics) {
        writer->texel_u32_pointer = spv_TypePointer(spv, SpvStorageClassImage, TYPE(U32));
        writer->texel_f32_pointer = spv_TypePointer(spv, SpvStorageClassImage, TYPE(F32));
    }
    if (!shader->sampler_count) {
        return;
    }
    writer->sampler_type = spv_TypeSampler(spv);
    for (i = 0; i < shader->sampler_count; i++) {
        samplers[i] = spirv_name_number(
            writer,
            spirv_define_variable(writer, writer->sampler_type, SpvStorageClassUniformConstant, 0),
            stage_names[shader->hardware_stage][1], i);
        bind(writer, samplers[i], binding++);
    }
    writer->samplers = samplers;
}

/* --- Shared memory --- */

void spirv_define_shared_memory(spirv_writer_t* writer) {
    static const uint32_t used[SPIRV_SHARED_WIDTHS] = {IR_VALUE_U16, IR_VALUE_U32, IR_VALUE_U64};
    static const uint8_t places[SPIRV_SHARED_WIDTHS] = {SPIRV_TYPE_U16, SPIRV_TYPE_U32,
                                                        SPIRV_TYPE_U64};
    static const char* const names[SPIRV_SHARED_WIDTHS] = {"shared_mem_u16", "shared_mem_u32",
                                                           "shared_mem_u64"};
    const spirv_shader_t* const shader = writer->shader;
    const uint32_t types = shader->shared_types;
    spv_module_t* const spv = writer->spv;
    uint32_t i;

    writer->is_shared_aliased = (types & (types - 1)) != 0;
    for (i = 0; i < SPIRV_SHARED_WIDTHS; i++) {
        const uint32_t word_bytes = 2u << i;
        const uint32_t word = writer->type_ids[places[i]];
        uint32_t type;

        if (!(types & used[i])) {
            continue;
        }
        type = spv_TypeArray(
            spv, word,
            spirv_constant_u32(writer, (shader->shared_bytes + word_bytes - 1) / word_bytes));
        if (writer->is_shared_aliased) {
            spv_Decorate1(spv, type, SpvDecorationArrayStride, word_bytes);
            type = spv_TypeStruct1(spv, type);
            spv_Decorate0(spv, type, SpvDecorationBlock);
            spv_MemberDecorate1(spv, type, 0, SpvDecorationOffset, 0);
        }
        writer->shared_variables[i] = spv_Name(
            spv, spirv_define_variable(writer, type, SpvStorageClassWorkgroup, 0), names[i]);
        if (writer->is_shared_aliased) {
            spv_Decorate0(spv, writer->shared_variables[i], SpvDecorationAliased);
        }
        writer->shared_pointers[i] = spv_TypePointer(spv, SpvStorageClassWorkgroup, word);
    }
}
