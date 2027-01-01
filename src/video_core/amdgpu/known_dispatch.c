/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "video_core/amdgpu/known_dispatch.h"

#include <math.h>
#include <string.h>

#include "video_core/amdgpu/data_format.h"

void amdgpu_known_init(amdgpu_known_dispatch_t* known, const uint32_t groups[3],
                       const uint32_t threads[3], int has_xor) {
    unsigned i;
    memset(known, 0, sizeof(*known));
    for (i = 0; i < 3u; i++) {
        known->groups[i] = groups[i];
        known->threads[i] = threads[i];
    }
    known->has_groups = 1;
    known->has_xor = has_xor != 0;
}

void amdgpu_known_add_buffer(amdgpu_known_dispatch_t* known, const gcn_buffer_resource_t* buffer,
                             const uint32_t words[4]) {
    amdgpu_known_buffer_t* added;
    uint32_t stride;
    uint32_t components;
    uint32_t i;
    if (buffer->buffer_kind != GCN_BUFFER_GUEST) {
        if (buffer->buffer_kind != GCN_BUFFER_USER_DATA) {
            known->has_others = 1;
        }
        known->writes_others |= buffer->is_written != 0;
        return;
    }
    if (known->buffer_count == AMDGPU_KNOWN_BUFFERS) {
        known->has_more = 1;
        return;
    }
    added = &known->buffers[known->buffer_count++];
    stride = words[1] >> 16 & 0x3fffu;
    added->address = words[0] | (uint64_t)(words[1] & 0xffu) << 32;
    added->size = stride ? (uint64_t)stride * words[2] : words[2];
    added->stride = (uint16_t)stride;
    added->is_written = buffer->is_written != 0;
    added->is_formatted = buffer->is_formatted != 0;
    added->number_format = (uint8_t)(words[3] >> 12 & 7u);
    added->data_format = (uint8_t)gcn_map_data_format(words[3] >> 15 & 15u);
    added->texel_bytes = (uint8_t)(amdgpu_data_formats[added->data_format].texel_bits / 8u);
    components = amdgpu_data_formats[added->data_format].components;
    /* (one of the host's order in place of the console's is not) */
    added->is_in_order = added->data_format == (words[3] >> 15 & 15u);
    for (i = 0; i < components && i < 4u; i++) {
        added->is_in_order &= (words[3] >> (3u * i) & 7u) == 4u + i;
    }
}

void amdgpu_known_add_image(amdgpu_known_dispatch_t* known, int is_written) {
    known->has_images = 1;
    known->writes_others |= is_written != 0;
}

uint32_t amdgpu_known_metas(const amdgpu_known_dispatch_t* known,
                            int (*is_meta)(void* ctx, uint64_t address), void* ctx,
                            uint32_t metas[AMDGPU_KNOWN_BUFFERS], int* is_all) {
    uint32_t count = 0;
    uint32_t i;
    *is_all = !known->writes_others;
    /* A tile's place in such a surface takes an xor to find: a shader that has one writes what
     * belongs in each */
    if (known->has_xor || known->has_more) {
        return 0;
    }
    for (i = 0; i < known->buffer_count; i++) {
        const amdgpu_known_buffer_t* const buffer = &known->buffers[i];
        const int is_one = buffer->address != 0 && is_meta(ctx, buffer->address);
        if (!buffer->is_written) {
            if (is_one) {
                return 0; /* it copies them */
            }
        } else if (is_one) {
            metas[count++] = i;
        } else if (buffer->size != 0) {
            *is_all = 0;
        }
    }
    return count;
}

int amdgpu_known_is_clear(uint32_t word) {
    return (word & 15u) == 0;
}

/* One line of groups of 64 threads, with two buffers of the game's and nothing else */
static int amdgpu_known_is_line(const amdgpu_known_dispatch_t* known) {
    return known->has_groups && !known->has_images && !known->has_others && !known->has_more &&
           known->buffer_count == 2u && known->threads[0] == 64u && known->threads[1] <= 1u &&
           known->threads[2] <= 1u && known->groups[1] <= 1u && known->groups[2] <= 1u;
}

int amdgpu_known_copy(const amdgpu_known_dispatch_t* known, uint32_t* from, uint32_t* to) {
    const amdgpu_known_buffer_t* const a = &known->buffers[0];
    const amdgpu_known_buffer_t* const b = &known->buffers[1];
    const uint64_t threads = (uint64_t)known->groups[0] * 64u;
    if (!amdgpu_known_is_line(known) || !a->is_formatted || !b->is_formatted ||
        a->is_written == b->is_written || a->address == b->address || a->size == 0 ||
        a->size != b->size) {
        return 0;
    }
    /* Read as one format and written as another it is changed on the way */
    if (a->data_format != b->data_format || a->number_format != b->number_format ||
        !a->is_in_order || !b->is_in_order) {
        return 0;
    }
    /* A texel for each thread, or four bytes of them */
    if (threads * 4u != a->size && threads * a->texel_bytes != a->size) {
        return 0;
    }
    *from = a->is_written ? 1u : 0u;
    *to = a->is_written ? 0u : 1u;
    return 1;
}

int amdgpu_known_clear(const amdgpu_known_dispatch_t* known, uint32_t* value, uint32_t* to) {
    const amdgpu_known_buffer_t* const read = &known->buffers[0];
    const amdgpu_known_buffer_t* const written = &known->buffers[1];
    if (!amdgpu_known_is_line(known) || read->is_formatted || read->is_written ||
        !written->is_formatted || !written->is_written || read->size != 16u || written->size == 0) {
        return 0;
    }
    /* Two texels for each thread */
    if ((uint64_t)known->groups[0] * 128u * written->texel_bytes != written->size) {
        return 0;
    }
    *value = 0;
    *to = 1;
    return 1;
}

static float amdgpu_known_linear(float value) {
    if (!(value > 0.0f)) {
        return 0.0f;
    }
    if (value >= 1.0f) {
        return 1.0f;
    }
    return value <= 0.04045f ? value / 12.92f : (float)pow(((double)value + 0.055) / 1.055, 2.4);
}

int amdgpu_known_colour(const amdgpu_known_buffer_t* buffer, int is_srgb, uint32_t colour[4]) {
    const amdgpu_data_format_t* const format = &amdgpu_data_formats[buffer->data_format];
    uint32_t bits;
    uint32_t i;
    if (!buffer->is_in_order || format->components == 0) {
        return 0;
    }
    bits = (uint32_t)format->texel_bits / format->components;
    switch (buffer->number_format) {
    case IR_NUMBER_UINT:
    case IR_NUMBER_SINT:
        if (is_srgb || (bits != 8u && bits != 16u && bits != 32u)) {
            return 0;
        }
        /* More than there is room for is cut to what there is, which the host need not do */
        for (i = 0; i < format->components && bits != 32u; i++) {
            const uint32_t half = buffer->number_format == IR_NUMBER_SINT ? 1u << (bits - 1u) : 0;
            if (colour[i] + half >= 1u << bits) {
                return 0;
            }
        }
        return 1;
    case IR_NUMBER_UNORM:
        if (bits == 32u) {
            return 0;
        }
        for (i = 0; i < 3u && is_srgb; i++) {
            float value;
            memcpy(&value, &colour[i], sizeof(value));
            value = amdgpu_known_linear(value);
            memcpy(&colour[i], &value, sizeof(value));
        }
        return 1;
    case IR_NUMBER_SNORM:
    case IR_NUMBER_FLOAT:
        return !is_srgb;
    default:
        return 0;
    }
}

int amdgpu_known_fill(const amdgpu_known_dispatch_t* known, uint32_t* value, uint32_t* to) {
    if (!known->has_groups || known->has_xor || known->has_images || known->has_more ||
        known->writes_others || known->buffer_count != 2u || known->buffers[0].is_written ||
        !known->buffers[1].is_written || known->buffers[0].size != 16u ||
        known->buffers[0].address == 0 || known->buffers[1].address == 0) {
        return 0;
    }
    *value = 0;
    *to = 1;
    return 1;
}

uint64_t amdgpu_known_threads(const amdgpu_known_dispatch_t* known) {
    uint64_t threads = 1;
    unsigned i;
    for (i = 0; i < 3u; i++) {
        threads *= known->groups[i] ? known->groups[i] : 1u;
        threads *= known->threads[i] ? known->threads[i] : 1u;
    }
    return threads;
}
