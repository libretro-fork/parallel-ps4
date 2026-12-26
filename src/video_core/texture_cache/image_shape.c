/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "video_core/texture_cache/host_compatibility.h"
#include "video_core/texture_cache/image_shape.h"

/* Sides in texels, or in blocks of 4 by 4 */
typedef struct shape_blocks {
    uint32_t width;
    uint32_t height;
} shape_blocks_t;

static uint32_t shape_some(uint32_t value) {
    return value ? value : 1u;
}

static uint32_t shape_block_log2(const image_shape_t* shape) {
    return shape->props.is_block ? 2u : 0u;
}

static shape_blocks_t shape_level_blocks(const image_shape_t* shape, uint32_t level) {
    const uint32_t shift = level + shape_block_log2(shape);
    shape_blocks_t blocks;
    blocks.width = shape_some(shape->size.width >> shift);
    blocks.height = shape_some(shape->size.height >> shift);
    return blocks;
}

static int shape_same_size(const image_shape_t* a, const image_shape_t* b) {
    return a->size.width == b->size.width && a->size.height == b->size.height &&
           a->size.depth == b->size.depth;
}

/* By levels, then layers */
static int shape_has_fewer(const image_shape_t* a, const image_shape_t* b) {
    return a->resources.levels != b->resources.levels ? a->resources.levels < b->resources.levels
                                                      : a->resources.layers < b->resources.layers;
}

static int shape_has_one(const image_shape_t* shape) {
    return shape->resources.levels == 1 && shape->resources.layers == 1;
}

static int shape_goes_with(const image_shape_t* a, const image_shape_t* b) {
    return a->num_samples == b->num_samples && a->num_bits == b->num_bits &&
           (host_formats_compatible(a->pixel_format, b->pixel_format) ||
            host_formats_compatible(b->pixel_format, a->pixel_format));
}

void image_shape_lay_out(image_shape_t* shape) {
    image_layout_request_t request;
    image_layout_t layout;
    request.pitch = shape->pitch;
    request.height = shape->size.height;
    request.depth = shape->size.depth;
    request.levels = shape->resources.levels;
    request.layers = shape->resources.layers;
    request.bits = shape->num_bits;
    request.samples = shape->num_samples;
    request.tile_mode = shape->tile_mode;
    request.is_block = (uint8_t)shape->props.is_block;
    request.is_pow2 = (uint8_t)shape->props.is_pow2;
    request.is_alt = shape->alt_tile;
    layout = image_layout_make(&request, shape->mips_layout);
    shape->guest_size = layout.size;
    shape->micro_tiled_mips = layout.micro_tiled_levels;
}

int image_shape_is(const image_shape_t* kept, const image_shape_t* asked, int is_same_format) {
    if (kept->guest_address != asked->guest_address || kept->guest_size != asked->guest_size ||
        !shape_same_size(kept, asked)) {
        return 0;
    }
    /* (a single texel is a line, a picture and a volume) */
    if (kept->image_type != asked->image_type &&
        (asked->size.width != 1 || asked->size.height != 1 || asked->size.depth != 1)) {
        return 0;
    }
    return kept->pixel_format == asked->pixel_format ||
           (!is_same_format && host_formats_compatible(kept->pixel_format, asked->pixel_format));
}

int32_t image_shape_level_of(const image_shape_t* part, const image_shape_t* whole) {
    const uint32_t pitch = part->pitch >> shape_block_log2(part);
    const uint32_t levels = whole->resources.levels < IMAGE_LAYOUT_LEVELS ? whole->resources.levels
                                                                          : IMAGE_LAYOUT_LEVELS;
    shape_blocks_t part_blocks;
    shape_blocks_t level_blocks;
    uint32_t level;
    /* Only a single level is ever copied */
    if (part->resources.levels != 1 || part->array_mode != whole->array_mode ||
        whole->resources.layers == 0 || !shape_goes_with(part, whole)) {
        return -1;
    }
    for (level = 0; level < levels; level++) {
        const image_layout_level_t* const at = &whole->mips_layout[level];
        const uint64_t begin = whole->guest_address + at->offset;
        const uint32_t layer_bytes = at->size / whole->resources.layers;
        if (layer_bytes != 0 && part->guest_address >= begin &&
            part->guest_address - begin < at->size &&
            (part->guest_address - begin) % layer_bytes == 0 &&
            pitch == ((uint32_t)at->pitch >> shape_block_log2(whole))) {
            break;
        }
    }
    if (level == levels) {
        return -1;
    }
    part_blocks = shape_level_blocks(part, 0);
    level_blocks = shape_level_blocks(whole, level);
    if (part_blocks.width != level_blocks.width || part_blocks.height != level_blocks.height) {
        return -1;
    }
    if (whole->image_type == IMAGE_SHAPE_3D && part->image_type == IMAGE_SHAPE_2D) {
        /* Layers of a volume: all of them */
        return part->resources.layers == shape_some(whole->size.depth >> level) ? (int32_t)level
                                                                                : -1;
    }
    return part->image_type == whole->image_type ? (int32_t)level : -1;
}

int32_t image_shape_layer_of(const image_shape_t* part, const image_shape_t* whole,
                             uint32_t level) {
    const image_layout_level_t* const at = &whole->mips_layout[level];
    const shape_blocks_t part_blocks = shape_level_blocks(part, 0);
    const shape_blocks_t level_blocks = shape_level_blocks(whole, level);
    uint64_t offset;
    uint32_t layer_bytes;
    if (part->image_type != whole->image_type || whole->resources.layers == 0 ||
        !shape_goes_with(part, whole)) {
        return -1;
    }
    if (part_blocks.width != level_blocks.width || part_blocks.height != level_blocks.height ||
        shape_some(part->pitch >> shape_block_log2(part)) !=
            shape_some((uint32_t)at->pitch >> shape_block_log2(whole))) {
        return -1;
    }
    layer_bytes = at->size / whole->resources.layers;
    if (layer_bytes == 0 || part->guest_size == 0 || part->guest_size % layer_bytes != 0) {
        return -1;
    }
    offset = part->guest_address - (whole->guest_address + at->offset);
    return offset % part->guest_size == 0 ? (int32_t)(offset / part->guest_size) : -1;
}

int image_shape_is_volume_of_layers(const image_shape_t* kept, const image_shape_t* asked,
                                    image_shape_use_t use) {
    return use == IMAGE_SHAPE_USE_COLOUR && kept->props.is_volume &&
           asked->image_type != IMAGE_SHAPE_3D && kept->guest_address == asked->guest_address &&
           kept->guest_size == asked->guest_size && kept->resources.levels == 1 &&
           asked->resources.levels == 1 && asked->num_samples == 1 && kept->num_samples == 1 &&
           kept->size.width == asked->size.width && kept->size.height == asked->size.height &&
           asked->resources.layers <= kept->size.depth &&
           host_formats_compatible(kept->pixel_format, asked->pixel_format);
}

/* One of the two is depth: whether what there is will do, or it has to be made again */
static image_shape_overlap_t shape_depth_overlap(const image_shape_t* kept,
                                                 const image_shape_t* asked,
                                                 image_shape_use_t use) {
    int is_again = shape_has_fewer(kept, asked);
    switch (use) {
    case IMAGE_SHAPE_USE_TEXTURE:
        /* Read as depth, and it is a colour */
        is_again |= asked->props.is_depth && !kept->props.is_depth;
        break;
    case IMAGE_SHAPE_USE_STORAGE:
        /* Written by a shader, or drawn into as a colour: depth can not be */
    case IMAGE_SHAPE_USE_COLOUR:
        is_again |= kept->props.is_depth;
        break;
    case IMAGE_SHAPE_USE_DEPTH:
        /* A colour becomes depth, and depth has to be of as many bits and with a stencil or
         * without as asked */
        is_again |= !kept->props.is_depth || kept->props.has_stencil != asked->props.has_stencil ||
                    kept->num_bits != asked->num_bits;
        break;
    default:
        break;
    }
    return is_again ? IMAGE_SHAPE_DEPTH_AGAIN : IMAGE_SHAPE_IT;
}

image_shape_overlap_t image_shape_overlap(const image_shape_t* kept, const image_shape_t* asked,
                                          image_shape_use_t use, int is_drawn, int is_rewritten) {
    const uint32_t kept_shift = shape_block_log2(kept);
    const uint32_t asked_shift = shape_block_log2(asked);
    if (kept->pitch >> kept_shift != asked->pitch >> asked_shift ||
        kept->size.height >> kept_shift != asked->size.height >> asked_shift ||
        kept->num_bits * kept->num_samples != asked->num_bits * asked->num_samples) {
        /* Very likely memory from a pool */
        return IMAGE_SHAPE_OTHER;
    }
    if (kept->props.is_depth || asked->props.is_depth) {
        return shape_depth_overlap(kept, asked, use);
    }
    /* Texels looked at as compressed blocks of the same size */
    if (asked->props.is_block && !kept->props.is_block) {
        return IMAGE_SHAPE_LARGER;
    }
    if (asked->guest_size == kept->guest_size &&
        (asked->image_type == IMAGE_SHAPE_3D || kept->image_type == IMAGE_SHAPE_3D)) {
        /* A volume the game draws into as layers (a colour table or a volume of light it fills
         * slice by slice, then samples as a volume): drawn into as it is, through a view of its
         * slices as layers. Made anew as an array here and as a volume again at the next sample,
         * it cost two images, two uploads of the game's memory and two copies of the whole
         * volume every frame. */
        return image_shape_is_volume_of_layers(kept, asked, use) ? IMAGE_SHAPE_IT
                                                                 : IMAGE_SHAPE_LARGER;
    }
    /* A texture of another size at the address of one the CPU wrote is another texture in a
     * reused slot of the game's texture pool, not a view of the cached one. Viewed through the
     * old image its texels were read with the old size, which shows as blocks of colour (Shadow
     * of the Colossus after a load, as its PC port found). An image the GPU wrote is the same
     * case once the CPU wrote its memory again; without a CPU write it stays a view, as a target
     * drawn by the GPU and sampled in another size is. */
    if (use == IMAGE_SHAPE_USE_TEXTURE && asked->props.is_block == kept->props.is_block &&
        (!is_drawn || is_rewritten) &&
        (asked->size.width != kept->size.width || asked->size.height != kept->size.height)) {
        return IMAGE_SHAPE_REUSED;
    }
    /* As large at most, or larger only by being padded to a power of two: a view of it */
    if (asked->pixel_format != kept->pixel_format || asked->guest_size <= kept->guest_size ||
        (asked->props.is_pow2 != kept->props.is_pow2 && asked->tile_mode == kept->tile_mode &&
         asked->pitch == kept->pitch && shape_same_size(asked, kept) && shape_has_one(asked) &&
         shape_has_one(kept))) {
        return IMAGE_SHAPE_VIEW;
    }
    if (asked->image_type == kept->image_type && shape_has_fewer(kept, asked)) {
        return IMAGE_SHAPE_LARGER;
    }
    /* Larger, and not by its levels or layers. The address is likely reused for an image of
     * another tiling: Shadow of the Colossus asks for its 1920x1080 target again with the
     * alternate one, which is larger in the game's memory (as its PC port has it) */
    if (asked->tile_mode != kept->tile_mode || asked->alt_tile != kept->alt_tile) {
        return IMAGE_SHAPE_OTHER;
    }
    /* (Sekiro, after a while in game) */
    return IMAGE_SHAPE_ODD;
}

void image_shape_of_both(const image_shape_t* kept, const image_shape_t* asked,
                         image_shape_t* both) {
    *both = *asked;
    if (both->resources.levels < kept->resources.levels) {
        both->resources.levels = kept->resources.levels;
    }
    if (both->resources.layers < kept->resources.layers) {
        both->resources.layers = kept->resources.layers;
    }
    image_shape_lay_out(both);
}
