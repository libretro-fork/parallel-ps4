/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "shader_recompiler/stage_key.h"

#include <stddef.h>

/* The lowest bit of a buffer's or an image's word: there is one */
#define IS_THERE 1u

/* The type its numbers have in the shader: 0 for floats */
static uint64_t type_of(uint32_t number_format) {
    return number_format == IR_NUMBER_UINT ? 1 : number_format == IR_NUMBER_SINT ? 2 : 0;
}

void gcn_key_begin(gcn_stage_key_t* key, uint32_t start_unified, uint32_t start_buffer) {
    key->start_unified = start_unified;
    key->start_buffer = start_buffer;
    key->exact_count = 2; /* the counts, and the samplers */
    key->word_count = 2;
    key->words[0] = 0;
    key->words[1] = 0;
}

void gcn_key_add_attribute(gcn_stage_key_t* key, const uint32_t* sharp, uint32_t divisor) {
    const uint32_t data_format = GCN_BUFFER_DATA_FORMAT(sharp);
    const uint32_t numbers = GCN_BUFFER_NUMBER_FORMAT(sharp);

    /* Of one without records too: the host's vertex input has its format all the same, and the
     * shader's has to be of that type */
    key->words[key->exact_count++] =
        divisor | (uint64_t)gcn_map_selectors(data_format, GCN_BUFFER_SELECTORS(sharp)) << 32 |
        (uint64_t)gcn_map_conversion(numbers, data_format) << 44 |
        type_of(gcn_map_number_format(numbers, data_format)) << 48;
    key->word_count = key->exact_count;
}

static uint64_t buffer_word(const gcn_buffer_resource_t* buffer, const uint32_t* flat,
                            uint64_t program_base) {
    uint32_t sharp[4];
    uint64_t word;

    if (buffer->buffer_kind != GCN_BUFFER_GUEST) {
        return 0;
    }
    gcn_buffer_sharp(buffer, flat, program_base, sharp);
    if (!GCN_BUFFER_RECORDS(sharp)) {
        return 0;
    }
    word = IS_THERE;
    if (buffer->is_written && GCN_BUFFER_MEMORY_TYPE(sharp) == GCN_MEMORY_SHARED) {
        word |= 1u << 16;
    }
    if (buffer->depends_on & GCN_DEPENDS_ON_LAYOUT) {
        const uint32_t adds_thread = GCN_BUFFER_ADDS_THREAD(sharp);
        const uint32_t is_swizzled = GCN_BUFFER_IS_SWIZZLED(sharp);

        word |= adds_thread << 15 | is_swizzled << 17;
        if (is_swizzled) {
            word |= GCN_BUFFER_INDEX_STRIDE(sharp) << 18 | GCN_BUFFER_ELEMENT_SIZE(sharp) << 20;
        }
        /* Without an index there are no strides */
        if (adds_thread || buffer->depends_on & GCN_DEPENDS_ON_STRIDE) {
            word |= GCN_BUFFER_STRIDE(sharp) << 1;
        }
    }
    if (buffer->depends_on & GCN_DEPENDS_ON_FORMAT) {
        const uint32_t data_format = GCN_BUFFER_DATA_FORMAT(sharp);
        const uint32_t numbers = GCN_BUFFER_NUMBER_FORMAT(sharp);

        word |= gcn_map_data_format(data_format) << 22 |
                gcn_map_number_format(numbers, data_format) << 28 |
                (uint64_t)gcn_map_conversion(numbers, data_format) << 32 |
                (uint64_t)gcn_map_selectors(data_format, GCN_BUFFER_SELECTORS(sharp)) << 36;
    }
    return word;
}

static uint64_t image_word(const gcn_image_resource_t* image, const uint32_t* flat,
                           int may_degamma) {
    uint32_t sharp[8];
    uint32_t data_format;
    uint32_t numbers;
    uint32_t mapped;
    uint64_t word;

    gcn_image_sharp(image, flat, sharp);
    if (!GCN_IMAGE_IS_THERE(sharp)) {
        return 0;
    }
    data_format = GCN_IMAGE_DATA_FORMAT(sharp);
    numbers = GCN_IMAGE_NUMBER_FORMAT(sharp);
    mapped = gcn_map_number_format(numbers, data_format);
    word = IS_THERE | gcn_image_view(sharp, image->is_array) << 1 |
           gcn_map_conversion(numbers, data_format) << 5 |
           (gcn_image_bindings(image, sharp) & 31u) << 8 | (uint32_t)type_of(mapped) << 13;
    if (gcn_is_fmask(data_format)) {
        /* A table of samples now, which is no image to the host */
        word |= 1u << 27;
    }
    if (gcn_image_is_raw(image, sharp)) {
        word |= 1u << 15;
    } else if (image->is_atomic) {
        /* The host's atomics are told the format */
        word |= gcn_map_data_format(data_format) << 17 | mapped << 23;
    }
    if (image->is_written) {
        /* The host has no swizzle for these: the shader has it */
        word |= (uint64_t)gcn_map_selectors(data_format, GCN_IMAGE_SELECTORS(sharp)) << 32;
    } else if (may_degamma && mapped == GCN_NUMBER_SRGB) {
        /* What is sRGB already is not taken for it a second time */
        word |= 1u << 16;
    }
    return word;
}

static uint64_t fmask_word(const gcn_fmask_resource_t* fmask, const uint32_t* flat) {
    const uint32_t* const sharp = flat + fmask->sharp_at;

    if (fmask->sharp_at == IR_FETCH_UNKNOWN || !GCN_IMAGE_IS_THERE(sharp)) {
        return 0;
    }
    return IS_THERE | (uint32_t)gcn_is_fmask(GCN_IMAGE_DATA_FORMAT(sharp)) << 1 |
           (fmask->is_measured
                ? (uint64_t)GCN_IMAGE_WIDTH(sharp) << 16 | (uint64_t)GCN_IMAGE_HEIGHT(sharp) << 32
                : 0);
}

void gcn_key_add_resources(gcn_stage_key_t* key, const gcn_resources_t* resources,
                           const uint32_t* flat, uint64_t program_base) {
    const uint32_t attribute_count = key->exact_count - 2;
    uint32_t at = key->exact_count;
    uint64_t samplers = 0;
    uint32_t degammas = 0;
    uint32_t i;

    for (i = 0; i < resources->fmask_count; i++) {
        key->words[at++] = fmask_word(&resources->fmasks[i], flat);
    }
    key->exact_count = at;
    for (i = 0; i < resources->sampler_count; i++) {
        uint32_t sharp[4];

        gcn_sampler_sharp(&resources->samplers[i], flat, sharp);
        degammas |= GCN_SAMPLER_IS_DEGAMMA(sharp);
        samplers |=
            (uint64_t)(GCN_SAMPLER_IS_UNNORMALIZED(sharp) | GCN_SAMPLER_IS_DEGAMMA(sharp) << 1)
            << i * 2;
    }
    for (i = 0; i < resources->buffer_count; i++) {
        key->words[at++] = buffer_word(&resources->buffers[i], flat, program_base);
    }
    for (i = 0; i < resources->image_count; i++) {
        key->words[at++] = image_word(&resources->images[i], flat, degammas != 0);
    }
    key->word_count = at;
    key->words[0] = attribute_count | resources->fmask_count << 8 | resources->sampler_count << 16 |
                    (uint64_t)resources->buffer_count << 32 |
                    (uint64_t)resources->image_count << 48;
    key->words[1] = samplers;
}

int gcn_key_does_for(const gcn_stage_key_t* kept, const gcn_stage_key_t* now) {
    const uint32_t exact_count = now->exact_count;
    const uint32_t word_count = now->word_count;
    uint64_t difference = 0;
    uint32_t i;

    if (kept->exact_count != exact_count || kept->word_count != word_count) {
        return 0;
    }
    for (i = 0; i < exact_count; i++) {
        difference |= kept->words[i] ^ now->words[i];
    }
    for (; i < word_count; i++) {
        difference |= now->words[i] ? kept->words[i] ^ now->words[i] : 0;
    }
    if (difference) {
        return 0;
    }
    /* Where the stage's bindings start is nothing to one without any. A vertex shader that makes
     * its vertices up is such a one, whatever pixel shaders it is drawn with. */
    return !(now->words[0] >> 16) ||
           (kept->start_unified == now->start_unified && kept->start_buffer == now->start_buffer);
}

size_t gcn_key_size(const gcn_stage_key_t* key) {
    return offsetof(gcn_stage_key_t, words) + key->word_count * sizeof(key->words[0]);
}

int gcn_key_is_whole(const gcn_stage_key_t* key, size_t size) {
    return size >= offsetof(gcn_stage_key_t, words) && size <= sizeof(*key) &&
           key->exact_count >= 2 && key->exact_count <= key->word_count &&
           key->word_count <= GCN_KEY_WORDS_MAX && size == gcn_key_size(key);
}
