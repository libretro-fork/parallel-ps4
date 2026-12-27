/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "video_core/renderer_d3d12/d3d12_describe.h"

#include <math.h>
#include <string.h>

#include "video_core/amdgpu/data_format.h"
#include "video_core/amdgpu/depth_stencil.h"
#include "video_core/amdgpu/liverpool_values.h"
#include "video_core/amdgpu/registers.h"
#include "video_core/amdgpu/targets.h"
#include "video_core/amdgpu/tiling.h"
#include "video_core/amdgpu/viewports.h"
#include "video_core/renderer_d3d12/liverpool_to_d3d12.h"
#include "video_core/renderer_vulkan/liverpool_vk.h"
#include "video_core/texture_cache/image_shape.h"

#define BITS(word, shift, count) ((word) >> (shift) & (((uint32_t)1 << (count)) - 1u))
#define BIT(word, shift) ((word) >> (shift) & 1u)

static const uint32_t* describe_color_words(const uint32_t* regs, uint32_t index) {
    return &regs[AMDGPU_REG_COLOR_BUFFERS + index * AMDGPU_COLOUR_WORDS];
}

/* (it has an address and a format) */
static int describe_has_color(const uint32_t* regs, uint32_t index) {
    const uint32_t* const words = describe_color_words(regs, index);
    return words[0] != 0 && AMDGPU_COLOUR_FORMAT(words) != 0;
}

static uint32_t describe_target_mask(const uint32_t* regs, uint32_t index) {
    return regs[AMDGPU_REG_COLOR_TARGET_MASK] >> (index * 4u) & 15u;
}

static int describe_color_format(const uint32_t* words, uint32_t* number_format,
                                 liverpool_d3d12_format_t* format) {
    const uint32_t data = AMDGPU_COLOUR_FORMAT(words);
    *number_format = gcn_map_number_format(amdgpu_colour_number(words), data);
    return liverpool_d3d12_surface_format(gcn_map_data_format(data), *number_format, format);
}

static int describe_has_depth(const uint32_t* regs, int is_written) {
    const uint32_t* const words = &regs[AMDGPU_REG_DEPTH_BUFFER];
    return AMDGPU_DEPTH_ADDRESS(words, is_written) != 0 &&
           AMDGPU_DEPTH_FORMAT(words) != (uint32_t)LIVERPOOL_Z_INVALID;
}

static int describe_has_stencil(const uint32_t* regs, int is_written) {
    const uint32_t* const words = &regs[AMDGPU_REG_DEPTH_BUFFER];
    return AMDGPU_DEPTH_STENCIL(words, is_written) != 0 &&
           AMDGPU_DEPTH_STENCIL_FORMAT(words) == (uint32_t)LIVERPOOL_STENCIL_FORMAT_8;
}

/* DB_DEPTH_VIEW: the first slice, and how many there are up to the last */
static uint32_t describe_depth_first(const uint32_t* regs) {
    return regs[AMDGPU_REG_DEPTH_VIEW] & 0xFFu;
}

static uint32_t describe_depth_slices(const uint32_t* regs) {
    return BITS(regs[AMDGPU_REG_DEPTH_VIEW], 13, 11) + 1u;
}

static float describe_float(const uint32_t* regs, uint32_t at) {
    float value;
    memcpy(&value, &regs[at], sizeof(value));
    return value;
}

/* --- Targets --- */

/* Where colour target @index is and what it is, into the draw's target and its key. Returns 0 for a
 * format there is none of. */
static int describe_color(const d3d12_describe_from_t* from, uint32_t index, d3d12_draw_t* draw) {
    const uint32_t* const words = describe_color_words(from->regs, index);
    d3d12_draw_target_t* const target = &draw->targets[index];
    const uint32_t extent = from->color_extents[index];
    const uint32_t pitch = AMDGPU_COLOUR_PITCH(words);
    const uint32_t tiles = AMDGPU_COLOUR_TILES(words);
    const uint32_t end = AMDGPU_COLOUR_LAST_SLICE(words) + 1u;
    const int is_general = (int)AMDGPU_COLOUR_IS_LINEAR_GENERAL(words);
    const uint32_t first = is_general ? 0 : AMDGPU_COLOUR_FIRST_SLICE(words);
    amdgpu_clear_t clear;
    liverpool_d3d12_format_t format;
    uint32_t number_format;
    if (!describe_color_format(words, &number_format, &format)) {
        return 0;
    }
    draw->key.target_formats[index] = (uint16_t)format.format;
    draw->key.target_number_formats[index] = (uint8_t)number_format;
    /* Each slice of an array is a target of its own. As many as the view has, for a shader that
     * says which it draws into */
    target->layer_bytes = amdgpu_data_formats[AMDGPU_COLOUR_FORMAT(words)].block_bits / 8u * tiles *
                          64u * AMDGPU_COLOUR_SAMPLES(words);
    target->address = AMDGPU_COLOUR_BASE(words) + (uint64_t)first * target->layer_bytes;
    if (is_general) {
        target->address |= AMDGPU_COLOUR_FIRST_SLICE(words) & 0xFFu;
    }
    target->layers = !is_general && end > first ? end - first : 1u;
    target->is_of_several = !is_general && end > 1u;
    target->meta_address = AMDGPU_COLOUR_IS_FAST_CLEAR(words) ? AMDGPU_COLOUR_CMASK(words) : 0;
    target->width = extent ? extent & 0xFFFFu : pitch;
    target->height = extent ? extent >> 16 : tiles * 64u / pitch;
    target->memory_slot = index + 1u;
    amdgpu_clear_colour(words, &clear);
    memcpy(target->clear_colour, &clear, sizeof(target->clear_colour));
    return 1;
}

/* Where the depth target is that is read, or with @is_written the one that is written, where a game
 * has the two apart */
static void describe_depth(const d3d12_describe_from_t* from, int is_written,
                           d3d12_draw_target_t* target) {
    const uint32_t* const regs = from->regs;
    const uint32_t* const words = &regs[AMDGPU_REG_DEPTH_BUFFER];
    const uint32_t extent = from->depth_extent;
    const uint32_t first = describe_depth_first(regs);
    const uint32_t slices = describe_depth_slices(regs);
    const uint64_t stencil = AMDGPU_DEPTH_STENCIL(words, is_written);
    /* A slice of a depth array too: its own number in the address's low bits, which are nought */
    target->address =
        (describe_has_depth(regs, 0) ? AMDGPU_DEPTH_ADDRESS(words, is_written) : stencil) | first;
    target->layer_bytes = 1;
    target->is_of_several = slices > 1u;
    target->layers = slices <= first ? 1u : slices > 0x100u ? 0x100u - first : slices - first;
    target->memory_slot = is_written ? 0u : D3D12_DRAW_SLOT_DEPTH;
    target->stencil_address = describe_has_stencil(regs, 0) ? stencil : 0;
    target->meta_address =
        AMDGPU_DEPTH_HAS_HTILE(words) ? (uint64_t)regs[AMDGPU_REG_DEPTH_HTILE] << 8 : 0;
    target->width = extent ? extent & 0xFFFFu : AMDGPU_DEPTH_PITCH(words);
    target->height = extent ? extent >> 16 : AMDGPU_DEPTH_HEIGHT(words);
}

/* CB_COLOR_CONTROL's modes */
enum describe_mode {
    DESCRIBE_COLORS_OFF = 0,
    DESCRIBE_FAST_CLEAR_OUT = 2,
    DESCRIBE_RESOLVE = 3,
    DESCRIBE_FMASK_OUT = 5
};

static uint32_t describe_color_mode(const uint32_t* regs) {
    return BITS(regs[AMDGPU_REG_COLOR_CONTROL], 4, 3);
}

/* Samples of depth into a colour, whose red it is and whose green is stencil: the target's mask
 * says which of the two the game is after */
static int describe_depth_to_color(const d3d12_describe_from_t* from, d3d12_draw_t* draw) {
    const uint32_t* const regs = from->regs;
    const uint32_t control = regs[AMDGPU_REG_DEPTH_RENDER_CONTROL];
    const uint32_t mask = describe_target_mask(regs, 0);
    const uint32_t selectors = amdgpu_colour_selectors(describe_color_words(regs, 0));
    const int is_depth = BIT(control, 2) && (mask & 1u);
    const int is_stencil = BIT(control, 3) && (mask & 2u);
    gcn_target_info_t target;
    uint32_t i;
    if (!(is_depth ? describe_has_depth(regs, 0) : is_stencil && describe_has_stencil(regs, 0)) ||
        !describe_color(from, 0, draw)) {
        return D3D12_DRAW_NOTHING;
    }
    memset(&target, 0, sizeof(target));
    for (i = 0; i < 4u; i++) {
        target.selectors[i] = (uint8_t)(selectors >> (3u * i) & 7u);
    }
    describe_depth(from, 0, &draw->depth);
    draw->key.target_write_masks[0] = (uint8_t)amdgpu_target_writes(regs, 0, &target);
    draw->pass_sample = BITS(control, 8, 4);
    draw->pass_stencil = !is_depth;
    draw->pass = D3D12_DRAW_PASS_DEPTH_TO_COLOUR;
    return D3D12_DRAWN;
}

int d3d12_describe_pass(const d3d12_describe_from_t* from, d3d12_draw_t* draw) {
    const uint32_t* const regs = from->regs;
    const uint32_t* const depth = &regs[AMDGPU_REG_DEPTH_BUFFER];
    const uint32_t mode = describe_color_mode(regs);
    const uint32_t forced = regs[AMDGPU_REG_DEPTH_RENDER_OVERRIDE];
    draw->pass = D3D12_DRAW_PASS_NONE;
    if (mode == DESCRIBE_FAST_CLEAR_OUT || mode == DESCRIBE_FMASK_OUT) {
        if (!describe_has_color(regs, 0) || !describe_color(from, 0, draw)) {
            return D3D12_DRAW_NOTHING;
        }
        draw->pass = D3D12_DRAW_PASS_CLEAR;
        draw->key.sample_count = (uint8_t)AMDGPU_COLOUR_SAMPLES(describe_color_words(regs, 0));
        return D3D12_DRAWN;
    }
    if (mode == DESCRIBE_RESOLVE) {
        if (!describe_has_color(regs, 0) || !describe_has_color(regs, 1) ||
            !describe_color(from, 0, draw) || !describe_color(from, 1, draw)) {
            return D3D12_DRAW_NOTHING;
        }
        draw->pass = D3D12_DRAW_PASS_RESOLVE;
        return D3D12_DRAWN;
    }
    if (regs[AMDGPU_REG_PRIMITIVE_TYPE] == (uint32_t)LIVERPOOL_PRIMITIVE_NONE) {
        return D3D12_DRAW_SPECIAL;
    }
    if (BITS(regs[AMDGPU_REG_DEPTH_RENDER_CONTROL], 2, 2) != 0 && describe_has_color(regs, 0) &&
        AMDGPU_DEPTH_SAMPLES(depth) > 1u) {
        return describe_depth_to_color(from, draw);
    }
    /* Both are said to be as they are and to be written, to where they are not */
    if (mode == DESCRIBE_COLORS_OFF &&
        ((BIT(forced, 27) && BIT(forced, 29) && describe_has_depth(regs, 0) &&
          describe_has_depth(regs, 1) &&
          AMDGPU_DEPTH_ADDRESS(depth, 0) != AMDGPU_DEPTH_ADDRESS(depth, 1)) ||
         (BIT(forced, 28) && BIT(forced, 30) && describe_has_stencil(regs, 0) &&
          describe_has_stencil(regs, 1) &&
          AMDGPU_DEPTH_STENCIL(depth, 0) != AMDGPU_DEPTH_STENCIL(depth, 1)))) {
        describe_depth(from, 0, &draw->depth);
        describe_depth(from, 1, &draw->depth_to);
        draw->depth_clear_value = describe_float(regs, AMDGPU_REG_DEPTH_CLEAR);
        draw->pass = D3D12_DRAW_PASS_DEPTH_COPY;
    }
    return D3D12_DRAWN;
}

static void describe_stencil_test(const uint32_t* regs, int has_depth, d3d12_draw_t* draw) {
    d3d12_pipeline_key_t* const key = &draw->key;
    const uint32_t polygons = regs[AMDGPU_REG_POLYGON_CONTROL];
    amdgpu_stencil_face_t faces[2];
    const amdgpu_stencil_face_t* face;
    uint32_t i;
    amdgpu_stencil_faces(regs[AMDGPU_REG_DEPTH_CONTROL], regs[AMDGPU_REG_STENCIL_CONTROL],
                         regs[AMDGPU_REG_STENCIL_REF_FRONT], regs[AMDGPU_REG_STENCIL_REF_BACK],
                         (int)BIT(regs[AMDGPU_REG_DEPTH_RENDER_CONTROL], 1), has_depth, faces);
    /* One value and one pair of masks for both faces: those of the one that is drawn */
    face = &faces[BITS(polygons, 0, 2) == 1u &&
                  liverpool_vk_primitive_culled(regs[AMDGPU_REG_PRIMITIVE_TYPE])];
    for (i = 0; i < 2u; i++) {
        key->stencil_control |= ((uint32_t)faces[i].fail | (uint32_t)faces[i].pass << 4 |
                                 (uint32_t)faces[i].depth_fail << 8)
                                << (12u * i);
    }
    draw->stencil_ref = face->reference;
    /* What is in the pipeline is not in the reference, which is set beside it */
    key->stencil_ref_mask_front = (uint32_t)face->compare_mask << 8 | (uint32_t)face->write_mask
                                                                          << 16;
}

void d3d12_describe_targets(const d3d12_describe_from_t* from, const amdgpu_graphics_key_t* key,
                            d3d12_draw_t* draw) {
    const uint32_t* const regs = from->regs;
    const uint32_t* const depth = &regs[AMDGPU_REG_DEPTH_BUFFER];
    const uint32_t tests = regs[AMDGPU_REG_DEPTH_CONTROL];
    const uint32_t control = regs[AMDGPU_REG_DEPTH_RENDER_CONTROL];
    const int has_depth = describe_has_depth(regs, 0);
    const int has_stencil = describe_has_stencil(regs, 0);
    d3d12_pipeline_key_t* const to = &draw->key;
    uint32_t i;
    to->logic_op = (uint8_t)key->logic_op;
    to->sample_count = key->num_samples;
    to->alpha_to_coverage = key->alpha_to_coverage;
    for (i = 0; i < key->num_color_attachments && describe_color_mode(regs) != DESCRIBE_COLORS_OFF;
         i++) {
        if (!describe_has_color(regs, i) || describe_target_mask(regs, i) == 0 ||
            !BIT(key->mrt_mask, i) || !describe_color(from, i, draw)) {
            continue;
        }
        to->target_count = (uint8_t)(i + 1u);
        to->target_write_masks[i] = (uint8_t)key->write_masks[i];
        to->blend_controls[i] = key->blends[i];
    }
    /* (its bounds are tested by themselves too: a game may do that with the depth test off) */
    if (!((BIT(tests, 1) || BIT(tests, 3)) && has_depth) && !(BIT(tests, 0) && has_stencil)) {
        return;
    }
    describe_depth(from, 0, &draw->depth);
    to->depth_format = (uint16_t)liverpool_d3d12_depth_format(
        has_depth ? AMDGPU_DEPTH_FORMAT(depth) : 0,
        has_stencil ? AMDGPU_DEPTH_STENCIL_FORMAT(depth) : 0);
    to->depth_present = (uint8_t)has_depth;
    to->stencil_present = (uint8_t)has_stencil;
    draw->depth_bounds[0] = describe_float(regs, AMDGPU_REG_DEPTH_BOUNDS);
    draw->depth_bounds[1] = describe_float(regs, AMDGPU_REG_DEPTH_BOUNDS + 1);
    draw->depth_clear_value = describe_float(regs, AMDGPU_REG_DEPTH_CLEAR);
    draw->stencil_clear_value = regs[AMDGPU_REG_STENCIL_CLEAR];
    to->depth_control = tests;
    if (BIT(control, 0)) {
        if (BIT(tests, 1) && BIT(tests, 2)) {
            draw->depth_clears |= D3D12_DRAW_CLEAR_DEPTH;
        }
        to->depth_control &= ~4u; /* not written by the draw that clears it */
    }
    if (BIT(control, 1)) {
        draw->depth_clears |= D3D12_DRAW_CLEAR_STENCIL;
    }
    if (BIT(tests, 0) && has_stencil) {
        describe_stencil_test(regs, has_depth, draw);
    }
}

/* --- What the shaders read --- */

static uint64_t describe_buffer_address(const uint32_t words[4]) {
    return words[0] | (uint64_t)(words[1] & 0xFFu) << 32;
}

static uint32_t describe_buffer_bytes(const uint32_t words[4]) {
    const uint32_t stride = GCN_BUFFER_STRIDE(words);
    return stride ? stride * GCN_BUFFER_RECORDS(words) : GCN_BUFFER_RECORDS(words);
}

static void describe_buffer(const d3d12_describe_from_t* from, const gcn_info_t* info,
                            const gcn_buffer_resource_t* resource, const uint32_t* flat,
                            uint32_t flat_words, d3d12_draw_buffer_t* buffer) {
    uint32_t words[4];
    memset(buffer, 0, sizeof(*buffer));
    switch (resource->buffer_kind) {
    case GCN_BUFFER_GUEST:
        gcn_buffer_sharp(resource, flat, info->pgm_base, words);
        if (describe_buffer_address(words) != 0 && describe_buffer_bytes(words) != 0) {
            buffer->data = (const void*)(uintptr_t)describe_buffer_address(words);
            buffer->bytes = (uint32_t)from->memory->clamp(describe_buffer_address(words),
                                                          describe_buffer_bytes(words));
        }
        break;
    case GCN_BUFFER_USER_DATA:
        buffer->data = flat;
        buffer->bytes = flat_words * 4u;
        buffer->is_host = 1;
        break;
    case GCN_BUFFER_CLIP_PLANES:
        if (BITS(from->regs[AMDGPU_REG_CLIPPER_CONTROL], 0, 6) != 0) {
            buffer->data = &from->regs[AMDGPU_REG_CLIP_PLANES];
            buffer->bytes = 6u * 16u;
            buffer->is_host = 1;
        }
        break;
    case GCN_BUFFER_GLOBAL_SHARE:
        buffer->bytes = 0x10000u;
        buffer->is_gds = 1;
        break;
    case GCN_BUFFER_DRAW_START:
        buffer->bytes = 8;
        buffer->is_draw_start = 1;
        break;
    default:
        break;
    }
}

/* The part of an array or of a chain of levels that a T# lets the shader see */
static void describe_view(const uint32_t words[8], int is_array, d3d12_draw_image_t* image) {
    const uint32_t type = GCN_IMAGE_TYPE(words);
    const uint32_t view = gcn_image_view(words, is_array);
    const uint32_t depth = (words[4] & 0x1FFFu) + 1u;
    const int is_multisampled = type == IR_IMAGE_2D_MSAA || type == IR_IMAGE_2D_MSAA_ARRAY;
    const uint32_t first_level = GCN_IMAGE_FIRST_LEVEL(words);
    const uint32_t end_level = GCN_IMAGE_LAST_LEVEL(words) + 1u;
    const uint32_t first_layer = words[5] & 0x1FFFu;
    uint32_t end_layer = (words[5] >> 13 & 0x1FFFu) + 1u;
    uint32_t layers = type == IR_IMAGE_3D ? 1u : type == IR_IMAGE_CUBE ? depth * 6u : depth;
    if (BIT(words[3], 25)) {
        uint32_t padded = 1;
        while (padded < layers) {
            padded *= 2u;
        }
        layers = padded;
    }
    image->first_mip = (uint8_t)first_level;
    /* (what would be its levels are its samples) */
    image->mip_count =
        (uint8_t)(!is_multisampled && end_level > first_level ? end_level - first_level : 1u);
    image->first_layer = (uint16_t)first_layer;
    end_layer = end_layer < layers ? end_layer : layers;
    image->layer_count =
        (uint16_t)(view != IR_IMAGE_1D && view != IR_IMAGE_2D && view != IR_IMAGE_2D_MSAA &&
                           view != IR_IMAGE_3D && end_layer > first_layer
                       ? end_layer - first_layer
                       : 1u);
    image->is_plain = (is_multisampled || end_level == 1u) && layers == 1u && type != IR_IMAGE_3D;
}

static void describe_image(const gcn_image_resource_t* resource, const uint32_t* flat,
                           d3d12_draw_image_t* image) {
    liverpool_d3d12_format_t format;
    uint32_t words[8];
    uint32_t data;
    uint32_t number;
    uint32_t selectors;
    uint32_t i;
    memset(image, 0, sizeof(*image));
    gcn_image_sharp(resource, flat, words);
    data = GCN_IMAGE_DATA_FORMAT(words);
    number = gcn_map_number_format(GCN_IMAGE_NUMBER_FORMAT(words), data);
    if (!GCN_IMAGE_IS_THERE(words) ||
        !liverpool_d3d12_surface_format(gcn_map_data_format(data), number, &format)) {
        return;
    }
    memcpy(image->words, words, sizeof(image->words));
    describe_view(words, resource->is_array, image);
    image->address = (uint64_t)(words[1] & 0x3Fu) << 40 | (uint64_t)words[0] << 8;
    if (resource->is_written && resource->level_binding == GCN_LEVEL_CONSTANT) {
        image->first_mip = (uint8_t)(image->first_mip + resource->constant_level);
    }
    image->width = GCN_IMAGE_WIDTH(words) + 1u;
    image->height = GCN_IMAGE_HEIGHT(words) + 1u;
    image->format = (uint16_t)format.format;
    image->number_format = (uint8_t)number;
    selectors = gcn_map_selectors(data, GCN_IMAGE_SELECTORS(words));
    for (i = 0; i < 4u; i++) {
        image->swizzle[i] = (uint8_t)(selectors >> (3u * i) & 7u);
    }
}

static void describe_sampler(const d3d12_describe_from_t* from,
                             const gcn_sampler_resource_t* resource, const uint32_t* flat,
                             d3d12_draw_sampler_t* sampler) {
    const uint32_t* const table = &from->regs[AMDGPU_REG_BORDER_COLORS];
    const uint64_t colors = ((uint64_t)(table[1] & 0xFFu) << 32 | table[0]) << 8;
    uint32_t words[4];
    memset(sampler, 0, sizeof(*sampler));
    sampler->more_bias = resource->level_kind == GCN_LEVEL_AUTOMATIC ? from->more_bias : 0.0f;
    gcn_sampler_sharp(resource, flat, words);
    memcpy(sampler->words, words, sizeof(sampler->words));
    if (words[3] >> 30 == 3u && colors != 0) { /* a border of a color of the game's own */
        from->memory->read(sampler->border,
                           colors + (uint64_t)(words[3] & 0xFFFu) * sizeof(sampler->border),
                           sizeof(sampler->border));
    }
}

int d3d12_describe_stage(const d3d12_describe_from_t* from, d3d12_describe_room_t* room,
                         uint32_t place, const gcn_info_t* info, const uint32_t* flat,
                         uint32_t flat_words, d3d12_draw_stage_t* stage) {
    uint32_t i;
    if (info->buffer_count > D3D12_DESCRIBE_BUFFERS || info->image_count > DXIL_EMIT_IMAGES_MAX ||
        info->sampler_count > DXIL_EMIT_SAMPLERS_MAX) {
        return 0;
    }
    for (i = 0; i < info->buffer_count; i++) {
        describe_buffer(from, info, &info->buffers[i], flat, flat_words, &room->buffers[place][i]);
    }
    for (i = 0; i < info->image_count; i++) {
        describe_image(&info->images[i], flat, &room->images[place][i]);
    }
    for (i = 0; i < info->sampler_count; i++) {
        describe_sampler(from, &info->samplers[i], flat, &room->samplers[place][i]);
    }
    stage->buffers = room->buffers[place];
    stage->buffer_count = info->buffer_count;
    stage->images = room->images[place];
    stage->image_count = info->image_count;
    stage->samplers = room->samplers[place];
    stage->sampler_count = info->sampler_count;
    return 1;
}

static d3d12_draw_buffer_t* describe_more(d3d12_describe_room_t* room, uint32_t place,
                                          d3d12_draw_stage_t* stage) {
    d3d12_draw_buffer_t* buffer;
    if (stage->buffer_count >= D3D12_DESCRIBE_BUFFERS) {
        return NULL;
    }
    buffer = &room->buffers[place][stage->buffer_count++];
    memset(buffer, 0, sizeof(*buffer));
    return buffer;
}

int d3d12_describe_window(const d3d12_describe_from_t* from, d3d12_describe_room_t* room,
                          uint32_t place, d3d12_draw_stage_t* stage) {
    /* Pixels to the clip space of the whole window, which is then the viewport (amdgpu_viewports):
     * the Vulkan renderer's push constants */
    static const float half_window = 8192.0f;
    const uint32_t control = from->regs[AMDGPU_REG_VIEWPORT_CONTROL];
    d3d12_draw_buffer_t* const buffer = describe_more(room, place, stage);
    uint32_t i;
    if (!buffer) {
        return 0;
    }
    for (i = 0; i < 4u; i++) {
        const float value = describe_float(from->regs, AMDGPU_REG_VIEWPORTS + i);
        const int is_offset = (int)(i & 1u);
        room->window[i] = (BIT(control, i) ? value
                           : is_offset     ? 0.0f
                                           : 1.0f) /
                              half_window -
                          (is_offset ? 1.0f : 0.0f);
    }
    buffer->data = room->window;
    buffer->bytes = sizeof(room->window);
    buffer->is_host = 1;
    return 1;
}

void d3d12_describe_scale(d3d12_describe_room_t* room, uint32_t place, d3d12_draw_stage_t* stage) {
    d3d12_draw_buffer_t* const buffer = describe_more(room, place, stage);
    if (buffer) {
        buffer->is_scale = 1;
    }
}

int d3d12_describe_positions(d3d12_describe_room_t* room, uint32_t place,
                             d3d12_draw_stage_t* stage) {
    d3d12_draw_buffer_t* const buffer = describe_more(room, place, stage);
    if (buffer) {
        buffer->is_positions = 1;
    }
    return buffer != NULL;
}

/* --- The rest of a draw --- */

/* To the nearest whole number, of two the even one. Nought for what is no number. */
static int32_t describe_nearest(float value) {
    const double below = floor(value);
    const double rest = value - below;
    if (value != value) {
        return 0;
    }
    return (int32_t)(rest > 0.5 || (rest == 0.5 && fmod(below, 2.0) != 0.0) ? below + 1.0 : below);
}

static void describe_depth_bias(const uint32_t* regs, d3d12_pipeline_key_t* key) {
    static const float most = 1073741824.0f; /* (of what a whole number holds) */
    const uint32_t host_bits = key->depth_format == DXGI_FORMAT_D16_UNORM ? 16u
                               : key->depth_format == DXGI_FORMAT_D24_UNORM_S8_UINT
                                   ? 24u
                                   : AMDGPU_DEPTH_IS_FLOAT;
    uint32_t control = key->polygon_control;
    amdgpu_depth_bias_t bias;
    float offsets[5];
    if (!BITS(control, 11, 3)) {
        return;
    }
    if (!liverpool_vk_primitive_culled(regs[AMDGPU_REG_PRIMITIVE_TYPE])) {
        control &= ~3u; /* it has no face to be culled */
    }
    memcpy(offsets, &regs[AMDGPU_REG_POLYGON_OFFSETS], sizeof(offsets));
    if (amdgpu_depth_bias(control, regs[AMDGPU_REG_POLYGON_OFFSET_FORMAT], offsets, host_bits,
                          &bias)) {
        const float constant = bias.constant > most    ? most
                               : bias.constant < -most ? -most
                                                       : bias.constant;
        key->depth_bias = describe_nearest(constant);
        key->depth_bias_clamp = bias.clamp;
        key->depth_bias_slope = bias.slope;
    }
}

void d3d12_describe_rest(const d3d12_describe_from_t* from, int has_domain, int has_no_clip,
                         d3d12_draw_t* draw) {
    const uint32_t* const regs = from->regs;
    d3d12_pipeline_key_t* const key = &draw->key;
    amdgpu_viewport_regs_t viewports;
    key->primitive_type = (uint8_t)regs[AMDGPU_REG_PRIMITIVE_TYPE];
    key->patch_control_points =
        (uint8_t)(has_domain ? BITS(regs[AMDGPU_REG_LS_HS_CONFIG], 8, 6) : 0u);
    key->depth_clip_enable = BITS(regs[AMDGPU_REG_CLIPPER_CONTROL], 26, 2) == 0;
    key->polygon_control = regs[AMDGPU_REG_POLYGON_CONTROL];
    describe_depth_bias(regs, key);
    memcpy(draw->blend_constants, &regs[AMDGPU_REG_BLEND_CONSTANTS], sizeof(draw->blend_constants));

    amdgpu_viewports_of(regs, &viewports);
    viewports.max_viewport_width = D3D12_VIEWPORT_BOUNDS_MAX;
    viewports.max_viewport_height = D3D12_VIEWPORT_BOUNDS_MAX;
    draw->viewport_count = amdgpu_viewports(&viewports, draw->viewports);
    if (has_no_clip && draw->viewport_count > 1u) {
        /* One window's scale is what the shader has: as the Vulkan renderer's */
        draw->viewport_count = 1;
    }
    if (draw->depth_clears != 0) {
        const int cleared =
            amdgpu_cleared_area(regs, draw->viewports, draw->viewport_count, draw->depth.width,
                                draw->depth.height, &draw->clear_area);
        if (cleared == AMDGPU_CLEAR_NOTHING) {
            draw->depth_clears = 0;
        } else if (cleared == AMDGPU_CLEAR_PART) {
            draw->clears_part = 1;
        }
    }
}

int d3d12_describe_vertices(const d3d12_describe_from_t* from, d3d12_describe_room_t* room,
                            const gcn_info_t* info, const uint32_t* user_data,
                            const gcn_fetch_t* fetch, int is_indirect, d3d12_draw_t* draw) {
    const uint32_t* const regs = from->regs;
    const uint32_t instances = regs[AMDGPU_REG_INSTANCE_COUNT];
    uint32_t i;
    /* (an indirect draw has its own, among its arguments) */
    draw->vertex_offset = is_indirect ? 0 : regs[AMDGPU_REG_INDEX_OFFSET];
    draw->vertex_count = is_indirect ? 0 : regs[AMDGPU_REG_INDEX_COUNT];
    draw->instance_count = is_indirect ? 0 : instances ? instances : 1u;
    draw->step_rate_0 = regs[AMDGPU_REG_INSTANCE_STEP_RATE_0];
    draw->step_rate_1 = regs[AMDGPU_REG_INSTANCE_STEP_RATE_1];
    if (!fetch || fetch->size == 0) {
        return 1;
    }
    if (fetch->num_attributes > D3D12_PIPELINE_VERTEX_INPUTS) {
        return 0;
    }
    for (i = 0; i < fetch->num_attributes; i++) {
        d3d12_vertex_attribute_t* const attribute = &room->attributes[i];
        uint32_t words[4];
        uint64_t address;
        uint32_t bytes;
        uint32_t data;
        gcn_info_attribute_sharp(info, user_data, &fetch->attributes[i], words);
        address = describe_buffer_address(words);
        bytes = describe_buffer_bytes(words);
        data = GCN_BUFFER_DATA_FORMAT(words);
        memset(attribute, 0, sizeof(*attribute));
        attribute->address = address;
        attribute->size =
            address != 0 && bytes != 0 ? (uint32_t)from->memory->clamp(address, bytes) : 0;
        attribute->stride = GCN_BUFFER_STRIDE(words);
        attribute->data_format = (uint8_t)gcn_map_data_format(data);
        attribute->number_format =
            (uint8_t)gcn_map_number_format(GCN_BUFFER_NUMBER_FORMAT(words), data);
        attribute->step = fetch->attributes[i].instance_data;
    }
    draw->attributes = room->attributes;
    draw->attribute_count = fetch->num_attributes;
    if (!is_indirect && draw->vertex_offset == 0 && fetch->vertex_offset_sgpr != -1) {
        draw->vertex_offset = user_data[fetch->vertex_offset_sgpr];
    }
    if (!is_indirect && fetch->instance_offset_sgpr != -1) {
        draw->first_instance = user_data[fetch->instance_offset_sgpr];
    }
    return 1;
}

void d3d12_describe_indices(const d3d12_describe_from_t* from, uint32_t index_offset,
                            int is_indirect, d3d12_draw_t* draw) {
    const uint32_t* const regs = from->regs;
    const int is_16_bits = BITS(regs[AMDGPU_REG_INDEX_TYPE], 0, 2) == 0;
    const uint32_t index_size = is_16_bits ? 2u : 4u;
    const uint32_t most = regs[AMDGPU_REG_INDEX_MOST];
    const uint32_t wanted = regs[AMDGPU_REG_INDEX_COUNT];
    const uint64_t address = ((uint64_t)(regs[AMDGPU_REG_INDEX_BASE] & 0xFFu) << 32 |
                              (regs[AMDGPU_REG_INDEX_BASE + 1] & ~1u)) +
                             (uint64_t)index_offset * index_size;
    /* All of them, for a draw that says elsewhere which it takes. As far as there is memory: the
     * indices are read where they are */
    const uint64_t bytes = (uint64_t)(is_indirect || wanted > most ? most : wanted) * index_size;
    draw->indices = (const void*)(uintptr_t)address;
    draw->index_size = index_size;
    draw->vertex_count = (uint32_t)(from->memory->there(address, bytes) / index_size);
    if (BIT(regs[AMDGPU_REG_PRIMITIVE_RESTART], 0)) {
        draw->key.strip_cut =
            is_16_bits ? D3D12_PIPELINE_STRIP_CUT_16 : D3D12_PIPELINE_STRIP_CUT_32;
    }
}

void d3d12_describe_groups(const uint32_t* program, const gcn_info_t* info, const uint32_t* flat,
                           d3d12_dispatch_t* dispatch) {
    uint32_t threads[3];
    uint32_t i;
    for (i = 0; i < 3u; i++) {
        threads[i] = program[AMDGPU_COMPUTE_THREADS_X + i] & 0xFFFFu;
        dispatch->groups[i] = program[AMDGPU_COMPUTE_GROUPS_X + i];
    }
    amdgpu_known_init(&dispatch->known, dispatch->groups, threads, info->has_bitwise_xor);
    for (i = 0; i < info->buffer_count; i++) {
        uint32_t words[4] = {0, 0, 0, 0};
        if (info->buffers[i].buffer_kind == GCN_BUFFER_GUEST) {
            gcn_buffer_sharp(&info->buffers[i], flat, info->pgm_base, words);
        }
        amdgpu_known_add_buffer(&dispatch->known, &info->buffers[i], words);
    }
    for (i = 0; i < info->image_count; i++) {
        amdgpu_known_add_image(&dispatch->known, info->images[i].is_written);
    }
}

/* --- Images in the game's memory --- */

static uint32_t describe_blocks(uint32_t texels, uint32_t side) {
    const uint32_t blocks = (texels + side - 1u) / side;
    return blocks ? blocks : 1u;
}

/* For the untiler; the format is the caller's */
static void describe_layout(const image_shape_t* shape, uint32_t levels,
                            d3d12_texture_desc_t* desc) {
    const uint32_t side = shape->props.is_block ? 4u : 1u;
    const uint32_t layers = shape->resources.layers ? shape->resources.layers : 1u;
    uint32_t mip;
    desc->address = shape->guest_address;
    desc->bytes = shape->guest_size;
    desc->texel_bits = shape->num_bits;
    desc->is_tiled = (uint8_t)shape->props.is_tiled;
    desc->is_macro_tiled =
        shape->props.is_tiled && amdgpu_tile_mode(shape->tile_mode)->is_macro != 0;
    desc->is_block = (uint8_t)shape->props.is_block;
    desc->bank_swizzle = shape->bank_swizzle;
    desc->micro_tiled_levels = shape->micro_tiled_mips;
    if (shape->props.is_tiled) {
        image_layout_tiling(shape->tile_mode, shape->num_bits, shape->num_samples, 0, desc->tiling);
    }
    for (mip = 0; mip < levels; mip++) {
        const image_layout_level_t* const from = &shape->mips_layout[mip];
        desc->levels[mip].pitch = describe_blocks(from->pitch, side);
        desc->levels[mip].height = describe_blocks(from->height, side);
        desc->levels[mip].offset = from->offset;
        desc->levels[mip].layer_bytes = shape->props.is_volume ? 0 : from->size / layers;
    }
    desc->image.dimensions = shape->props.is_volume ? 3u : 2u;
    desc->image.sample_count = 1;
    desc->image.mip_count = (uint8_t)levels;
    desc->image.width = shape->size.width;
    desc->image.height = shape->size.height;
    desc->image.depth_or_layers =
        (uint16_t)(shape->props.is_volume ? shape->size.depth : shape->resources.layers);
}

/* Only the slices from @first on: what is drawn into begins there. Returns 0 where slices do not
 * lie one after the other. */
static int describe_from_slice(uint32_t first, d3d12_texture_desc_t* desc) {
    const uint32_t bytes = desc->levels[0].layer_bytes;
    if (first == 0) {
        return 1;
    }
    if (first >= desc->image.depth_or_layers || bytes == 0) {
        return 0;
    }
    desc->address += (uint64_t)first * bytes;
    desc->bytes -= first * bytes;
    desc->image.depth_or_layers = (uint16_t)(desc->image.depth_or_layers - first);
    desc->first_layer = first;
    return 1;
}

/* A target's one level can be read, whichever of its slices */
static int describe_is_readable(const image_shape_t* shape) {
    return shape->guest_size != 0 && shape->resources.layers != 0 &&
           (shape->resources.layers == 1 || amdgpu_tile_mode(shape->tile_mode)->thickness <= 1);
}

int d3d12_describe_target_memory(const d3d12_describe_from_t* from, uint32_t slot,
                                 d3d12_texture_desc_t* desc) {
    const uint32_t* const regs = from->regs;
    liverpool_d3d12_format_t format;
    image_shape_t shape;
    if (slot == D3D12_DRAW_SLOT_DEPTH) {
        /* The depth; its stencil is in memory of its own, and is not read */
        const uint32_t* const words = &regs[AMDGPU_REG_DEPTH_BUFFER];
        const uint32_t first = describe_depth_first(regs);
        const uint32_t slices = describe_depth_slices(regs);
        if (!describe_has_depth(regs, 0) || AMDGPU_DEPTH_SAMPLES(words) != 1u) {
            return 0;
        }
        image_shape_of_depth(&shape, words, slices > first ? slices : first + 1u, 0,
                             from->depth_extent, 0);
        if (!describe_is_readable(&shape)) {
            return 0;
        }
        describe_layout(&shape, 1, desc);
        desc->image.format =
            (uint16_t)(shape.num_bits == 16u ? DXGI_FORMAT_R16_UNORM : DXGI_FORMAT_R32_FLOAT);
        return describe_from_slice(first, desc);
    }
    {
        const uint32_t* const words = describe_color_words(regs, slot - 1u);
        uint32_t number_format;
        if (!describe_has_color(regs, slot - 1u) || AMDGPU_COLOUR_SAMPLES(words) != 1u ||
            !describe_color_format(words, &number_format, &format)) {
            return 0;
        }
        image_shape_of_colour(&shape, words, from->color_extents[slot - 1u], from->is_pro);
        if (!describe_is_readable(&shape)) {
            return 0;
        }
        describe_layout(&shape, 1, desc);
        desc->image.format = (uint16_t)format.format;
        desc->is_turned = format.is_turned;
        return describe_from_slice(
            AMDGPU_COLOUR_IS_LINEAR_GENERAL(words) ? 0u : AMDGPU_COLOUR_FIRST_SLICE(words), desc);
    }
}

void d3d12_describe_shown(uint64_t address, uint32_t width, uint32_t height, int is_ten_bit,
                          int is_tiled, int is_pro, d3d12_texture_desc_t* desc) {
    image_shape_t shape;
    image_shape_of_shown(&shape, address, width, height,
                         is_ten_bit ? VK_FORMAT_A2B10G10R10_UNORM_PACK32 : VK_FORMAT_R8G8B8A8_SRGB,
                         is_tiled, is_pro);
    describe_layout(&shape, 1, desc);
    desc->image.format =
        (uint16_t)(is_ten_bit ? DXGI_FORMAT_R10G10B10A2_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM_SRGB);
}

int d3d12_describe_texture(const uint32_t words[8], int is_pro, d3d12_texture_desc_t* desc) {
    const uint32_t type = GCN_IMAGE_TYPE(words);
    const uint32_t data = GCN_IMAGE_DATA_FORMAT(words);
    liverpool_d3d12_format_t format;
    image_shape_t shape;
    uint32_t largest;
    uint32_t levels = 1;
    /* More than one sample is only ever drawn into, and a linear general image has no pitch the
     * layout knows of */
    if (!(type & 8u) ||
        ((type == IR_IMAGE_2D_MSAA || type == IR_IMAGE_2D_MSAA_ARRAY) &&
         GCN_IMAGE_LAST_LEVEL(words) != 0) ||
        BITS(words[3], 20, 5) == AMDGPU_TILE_DISPLAY_LINEAR_GENERAL ||
        !liverpool_d3d12_surface_format(gcn_map_data_format(data),
                                        gcn_map_number_format(GCN_IMAGE_NUMBER_FORMAT(words), data),
                                        &format)) {
        return 0;
    }
    image_shape_of_texture(&shape, words, 0, is_pro);
    if (shape.resources.levels > D3D12_TEXTURES_LEVELS || shape.guest_size == 0) {
        return 0;
    }
    /* No more levels than halve it to one texel */
    largest = shape.size.width > shape.size.height ? shape.size.width : shape.size.height;
    largest = shape.size.depth > largest ? shape.size.depth : largest;
    while (largest >>= 1) {
        levels++;
    }
    /* A line of texels is read as a picture one high, as the shaders have it (program_dump.c:
     * flat_image) */
    describe_layout(&shape, levels < shape.resources.levels ? levels : shape.resources.levels,
                    desc);
    desc->image.format = (uint16_t)format.format;
    desc->is_turned = format.is_turned;
    return 1;
}
