/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <stddef.h>
#include <string.h>

#include "shader_recompiler/gcn_sharp.h"
#include "video_core/amdgpu/data_format.h"
#include "video_core/amdgpu/liverpool_values.h"
#include "video_core/amdgpu/tiling.h"
#include "video_core/renderer_vulkan/liverpool_vk.h"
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

/* Whether there are as many of both in @a as in @b */
static int shape_has_all(const image_shape_t* a, const image_shape_t* b) {
    return a->resources.levels >= b->resources.levels && a->resources.layers >= b->resources.layers;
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

/* --- From registers and descriptors --- */

/* All nought but the levels, one of each part, and a target cleared as nothing says yet */
static void shape_begin(image_shape_t* shape, uint32_t tile_mode) {
    memset(shape, 0, offsetof(image_shape_t, mips_layout));
    shape->resources.levels = 1;
    shape->resources.layers = 1;
    shape->size.depth = 1;
    shape->num_samples = 1;
    shape->image_type = IMAGE_SHAPE_2D;
    shape->meta_info.htile_clear_mask = -1;
    shape->tile_mode = tile_mode;
    shape->array_mode = amdgpu_tile_mode(tile_mode)->array_mode;
    shape->props.is_tiled = tile_mode != AMDGPU_TILE_DISPLAY_LINEAR_ALIGNED &&
                            tile_mode != AMDGPU_TILE_DISPLAY_LINEAR_GENERAL;
}

static void shape_set_extent(image_shape_t* shape, uint32_t extent, uint32_t width,
                             uint32_t height) {
    shape->pitch = width;
    shape->size.width = extent ? extent & 0xFFFFu : width;
    shape->size.height = extent ? extent >> 16 : height;
}

/* A target's one level: @tiles of 8 by 8 texels a layer when it is tiled, else rows. Returns its
 * bytes. */
static uint32_t shape_target_bytes(const image_shape_t* shape, uint32_t tiles, uint32_t bits) {
    const uint32_t bytes =
        shape->props.is_tiled
            ? bits / 8u * tiles * 64u * shape->num_samples
            : image_layout_rows(shape->pitch, shape->size.height, bits, shape->num_samples);
    return bytes * shape->resources.layers;
}

static void shape_set_level(image_shape_t* shape, uint32_t bytes, uint32_t tiled_height) {
    shape->guest_size = bytes;
    shape->mips_layout[0].size = bytes;
    shape->mips_layout[0].pitch = (uint16_t)shape->pitch;
    shape->mips_layout[0].height =
        (uint16_t)(shape->props.is_tiled ? tiled_height : shape->size.height);
    shape->mips_layout[0].offset = 0;
}

void image_shape_of_colour(image_shape_t* shape, const uint32_t words[AMDGPU_COLOUR_WORDS],
                           uint32_t extent, int is_pro) {
    const uint32_t data = AMDGPU_COLOUR_FORMAT(words);
    const uint32_t pitch = AMDGPU_COLOUR_PITCH(words);
    const uint32_t tiles = AMDGPU_COLOUR_TILES(words);
    const uint32_t height = tiles * 64u / pitch;
    const int is_general = (int)AMDGPU_COLOUR_IS_LINEAR_GENERAL(words);
    shape_begin(shape,
                is_general ? AMDGPU_TILE_DISPLAY_LINEAR_GENERAL : AMDGPU_COLOUR_TILE_MODE(words));
    shape_set_extent(shape, extent, pitch, height);
    shape->guest_address =
        AMDGPU_COLOUR_BASE(words) | (is_general ? AMDGPU_COLOUR_FIRST_SLICE(words) & 0xFFu : 0u);
    shape->pixel_format = liverpool_vk_surface_format_or_near(
        gcn_map_data_format(data), gcn_map_number_format(amdgpu_colour_number(words), data));
    shape->num_samples = AMDGPU_COLOUR_SAMPLES(words);
    shape->num_bits = amdgpu_data_formats[data].block_bits;
    shape->resources.layers = (uint16_t)(AMDGPU_COLOUR_LAST_SLICE(words) + 1u);
    shape->alt_tile = is_pro && AMDGPU_COLOUR_IS_ALT_TILED(words);
    if (AMDGPU_COLOUR_IS_FAST_CLEAR(words)) {
        shape->meta_info.cmask_addr = AMDGPU_COLOUR_CMASK(words);
    }
    if (AMDGPU_COLOUR_IS_COMPRESSED(words)) {
        shape->meta_info.fmask_addr = AMDGPU_COLOUR_FMASK(words);
    }
    shape_set_level(shape, shape_target_bytes(shape, tiles, shape->num_bits), height);
}

void image_shape_of_depth(image_shape_t* shape, const uint32_t words[AMDGPU_DEPTH_WORDS],
                          uint32_t layers, uint64_t htile_addr, uint32_t extent, int is_written) {
    const uint32_t format = AMDGPU_DEPTH_FORMAT(words);
    const uint32_t tiles = AMDGPU_DEPTH_TILES(words);
    const uint32_t height = AMDGPU_DEPTH_HEIGHT(words);
    shape_begin(shape, AMDGPU_DEPTH_TILE_MODE(words));
    shape_set_extent(shape, extent, AMDGPU_DEPTH_PITCH(words), height);
    shape->pixel_format = liverpool_vk_depth_format(format, AMDGPU_DEPTH_STENCIL_FORMAT(words));
    shape->props.is_depth = 1;
    shape->props.has_stencil = AMDGPU_DEPTH_STENCIL_FORMAT(words) == LIVERPOOL_STENCIL_FORMAT_8;
    shape->num_samples = AMDGPU_DEPTH_SAMPLES(words);
    shape->num_bits = format == LIVERPOOL_Z_32_FLOAT ? 32u : format == LIVERPOOL_Z_16 ? 16u : 0u;
    shape->resources.layers = (uint16_t)layers;
    if (AMDGPU_DEPTH_HAS_HTILE(words)) {
        shape->meta_info.htile_addr = htile_addr;
    }
    shape->stencil_addr = AMDGPU_DEPTH_STENCIL(words, is_written);
    if (shape->props.has_stencil) {
        shape->stencil_size = shape_target_bytes(shape, tiles, 8);
    }
    if (format != LIVERPOOL_Z_INVALID) {
        shape->guest_address = AMDGPU_DEPTH_ADDRESS(words, is_written);
        shape_set_level(shape, shape_target_bytes(shape, tiles, shape->num_bits), height);
    } else {
        /* The stencil alone */
        shape->guest_address = shape->stencil_addr;
        shape->num_bits = 8;
        shape_set_level(shape, shape->stencil_size, height);
    }
}

void image_shape_of_texture(image_shape_t* shape, const uint32_t words[8], int is_depth,
                            int is_pro) {
    const uint32_t raw_data = GCN_IMAGE_DATA_FORMAT(words);
    const uint32_t data = gcn_map_data_format(raw_data);
    const uint32_t type = GCN_IMAGE_TYPE(words);
    const uint32_t last_level = GCN_IMAGE_LAST_LEVEL(words);
    const uint32_t depth = (words[4] & 0x1FFFu) + 1u;
    const int is_multisampled = type == 14u || type == 15u;
    shape_begin(shape, words[3] >> 20 & 31u);
    shape->guest_address = (uint64_t)(words[1] & 0x3Fu) << 40 | (uint64_t)words[0] << 8;
    shape->pixel_format = liverpool_vk_surface_format_or_near(
        data, gcn_map_number_format(GCN_IMAGE_NUMBER_FORMAT(words), raw_data));
    if (is_depth) {
        shape->pixel_format = liverpool_vk_as_depth(shape->pixel_format);
        shape->props.is_depth = 1;
    }
    /* Lines in layers are lines, and all of pictures but volumes are pictures */
    shape->image_type = type == 12u                                   ? IMAGE_SHAPE_1D
                        : type == 11u || (type >= 13u && type <= 15u) ? IMAGE_SHAPE_2D
                                                                      : type;
    shape->props.is_volume = shape->image_type == IMAGE_SHAPE_3D;
    shape->props.is_pow2 = words[3] >> 25 & 1u;
    shape->props.is_block = data >= LIVERPOOL_FORMAT_BC1 && data <= LIVERPOOL_FORMAT_BC7;
    shape->size.width = GCN_IMAGE_WIDTH(words) + 1u;
    shape->size.height = GCN_IMAGE_HEIGHT(words) + 1u;
    shape->pitch = (words[4] >> 13 & 0x3FFFu) + 1u;
    shape->num_bits = amdgpu_data_formats[data].block_bits;
    if (is_multisampled) {
        shape->num_samples = 1u << last_level;
    } else {
        shape->resources.levels = (uint16_t)(last_level + 1u);
    }
    if (shape->props.is_volume) {
        shape->size.depth = depth;
    } else {
        /* Of cubes it says how many there are */
        shape->resources.layers = (uint16_t)(type == 11u ? depth * 6u : depth);
    }
    if (shape->props.is_pow2) {
        uint32_t layers = 1;
        while (layers < shape->resources.layers) {
            layers *= 2u;
        }
        shape->resources.layers = (uint16_t)layers;
    }
    if (words[6] >> 24 & 1u) {
        /* Tiled as only a Pro does */
        if (data != LIVERPOOL_FORMAT_INVALID && amdgpu_tile_mode(shape->tile_mode)->is_macro) {
            const uint32_t banks =
                amdgpu_macro_mode(shape->tile_mode, amdgpu_data_formats[data].texel_bits,
                                  shape->num_samples)
                    ->alt_banks;
            shape->bank_swizzle = (uint8_t)(((banks - 1u) << 4 & words[0]) >> 4);
        }
        shape->alt_tile = is_pro != 0;
    }
    image_shape_lay_out(shape);
}

void image_shape_of_shown(image_shape_t* shape, uint64_t address, uint32_t width, uint32_t height,
                          VkFormat format, int is_tiled, int is_pro) {
    shape_begin(shape, is_tiled ? AMDGPU_TILE_DISPLAY_2D_THIN : AMDGPU_TILE_DISPLAY_LINEAR_ALIGNED);
    shape->guest_address = address;
    shape->pixel_format = format;
    shape->size.width = width;
    shape->size.height = height;
    shape->pitch = is_tiled ? (width + 127u) & ~127u : width;
    shape->num_bits = 32;
    /* On a PS4 Pro the tiled display buffers use the alternate tiling, as the colour buffers the
     * game renders into them do: without it the two are different images at one address, and what
     * the game drew was not what was shown (Shadow of the Colossus, as its PC port has it) */
    shape->alt_tile = is_pro && is_tiled;
    image_shape_lay_out(shape);
}

/* --- Of two --- */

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
    /* The part can be several layers: all of them are to be there */
    /* (a level by itself can take more of the memory than in the whole: it is not told by bytes) */
    return offset % layer_bytes == 0 &&
                   offset / layer_bytes + part->resources.layers <= whole->resources.layers
               ? (int32_t)(offset / layer_bytes)
               : -1;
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
    int is_again = !shape_has_all(kept, asked);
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
    if (!shape_has_all(kept, asked)) {
        /* Levels or layers there are none of: no view of it can have them, whatever its format and
         * however large it is. With more of the one and fewer of the other it is another image: a
         * level begins behind all layers of the one before, so they lie elsewhere. (Code Vein,
         * after going from one place to another, used the second layer of an image of nine levels
         * and one layer.) */
        return shape_has_all(asked, kept) && asked->image_type == kept->image_type &&
                       host_formats_compatible(kept->pixel_format, asked->pixel_format)
                   ? IMAGE_SHAPE_LARGER
                   : IMAGE_SHAPE_OTHER;
    }
    /* As large at most, or larger only by being padded to a power of two: a view of it */
    if (asked->pixel_format != kept->pixel_format || asked->guest_size <= kept->guest_size ||
        (asked->props.is_pow2 != kept->props.is_pow2 && asked->tile_mode == kept->tile_mode &&
         asked->pitch == kept->pitch && shape_same_size(asked, kept) && shape_has_one(asked) &&
         shape_has_one(kept))) {
        return IMAGE_SHAPE_VIEW;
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
