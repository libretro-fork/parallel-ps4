/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* What an image is and where it is in the game's memory, and what two images in the same memory
 * have to do with each other: one may be the other, a view of it, a level or a layer of it, or
 * another image the game put there since. Nothing here touches a device or the game's memory. */

#ifndef SHADPS4_TEXTURE_CACHE_IMAGE_SHAPE_H
#define SHADPS4_TEXTURE_CACHE_IMAGE_SHAPE_H

#include <retro_common_api.h>
#include <stdint.h>
#include <vulkan/vulkan.h>

#include "video_core/amdgpu/image_layout.h"
#include "video_core/amdgpu/targets.h"

RETRO_BEGIN_DECLS

/* image_shape_t.image_type: the console's numbers, as a T# has them */
#define IMAGE_SHAPE_1D 8u
#define IMAGE_SHAPE_2D 9u
#define IMAGE_SHAPE_3D 10u

typedef struct image_shape_extent {
    uint32_t width;
    uint32_t height;
    uint32_t depth;
} image_shape_extent_t;

typedef struct image_shape_parts {
    uint16_t levels;
    uint16_t layers;
} image_shape_parts_t;

typedef struct image_shape_props {
    uint32_t is_volume : 1;
    uint32_t is_tiled : 1;
    uint32_t is_pow2 : 1;
    uint32_t is_block : 1;
    uint32_t is_depth : 1;
    uint32_t has_stencil : 1;
} image_shape_props_t;

typedef struct image_shape_meta {
    uint64_t cmask_addr;
    uint64_t fmask_addr;
    uint64_t htile_addr;
    int32_t htile_clear_mask;
} image_shape_meta_t;

/* What finding an image looks at comes first and the levels last, so that it is in one or two
 * lines of the CPU's cache */
typedef struct image_shape {
    uint64_t guest_address;
    uint32_t guest_size;
    VkFormat pixel_format;
    image_shape_extent_t size;
    image_shape_parts_t resources;
    uint32_t image_type; /* IMAGE_SHAPE_* */
    image_shape_props_t props;
    uint32_t num_bits; /* of a texel, or a compressed block */
    uint32_t num_samples;
    uint32_t pitch;
    uint32_t tile_mode;  /* AMDGPU_TILE_* */
    uint32_t array_mode; /* AMDGPU_ARRAY_* */
    uint32_t micro_tiled_mips;
    uint32_t stencil_size;
    uint64_t stencil_addr;
    image_shape_meta_t meta_info;
    uint8_t bank_swizzle;
    uint8_t alt_tile;
    image_layout_level_t mips_layout[IMAGE_LAYOUT_LEVELS];
} image_shape_t;

/* What an image is asked for as: TextureCache::BindingType */
typedef enum image_shape_use {
    IMAGE_SHAPE_USE_TEXTURE = 0,
    IMAGE_SHAPE_USE_STORAGE,
    IMAGE_SHAPE_USE_COLOUR,
    IMAGE_SHAPE_USE_DEPTH,
    IMAGE_SHAPE_USE_SHOWN
} image_shape_use_t;

/* What becomes of an image there is when one is asked for at its address */
typedef enum image_shape_overlap {
    IMAGE_SHAPE_OTHER = 0,  /* another image: the old one is done for */
    IMAGE_SHAPE_REUSED,     /* the same, of a texture whose memory got a new texture */
    IMAGE_SHAPE_ODD,        /* the same, though nothing says why: worth a line in the log */
    IMAGE_SHAPE_IT,         /* it is the one asked for */
    IMAGE_SHAPE_VIEW,       /* it is, through a view of the format asked for */
    IMAGE_SHAPE_LARGER,     /* one as asked for is made and takes over what it has */
    IMAGE_SHAPE_DEPTH_AGAIN /* one of the larger of both counts is made of it: _of_both */
} image_shape_overlap_t;

/* --- What the game's registers and descriptors describe. @is_pro: the console is a PS4 Pro. Of the
 * levels as many are set as there are. --- */

/* A colour target (amdgpu/targets.h). @extent: its size as the game last said it, the height in the
 * upper half; 0: as large as its tiles are. */
void image_shape_of_colour(image_shape_t* shape, const uint32_t words[AMDGPU_COLOUR_WORDS],
                           uint32_t extent, int is_pro);
/* The depth target, or its stencil when there is no depth: the one that is read, or with
 * @is_written the other. @htile_addr is taken when it has one. */
void image_shape_of_depth(image_shape_t* shape, const uint32_t words[AMDGPU_DEPTH_WORDS],
                          uint32_t layers, uint64_t htile_addr, uint32_t extent, int is_written);
/* A T#, with @is_depth one that is compared with. Its tile mode is not
 * AMDGPU_TILE_DISPLAY_LINEAR_GENERAL. */
void image_shape_of_texture(image_shape_t* shape, const uint32_t words[8], int is_depth,
                            int is_pro);
/* A picture on the display, of 32 bits a texel */
void image_shape_of_shown(image_shape_t* shape, uint64_t address, uint32_t width, uint32_t height,
                          VkFormat format, int is_tiled, int is_pro);

/* guest_size, micro_tiled_mips and mips_layout from the rest */
void image_shape_lay_out(image_shape_t* shape);

/* @kept is what @asked describes: of its place and size, and of a format it can be looked at in.
 * With @is_same_format of its format. */
int image_shape_is(const image_shape_t* kept, const image_shape_t* asked, int is_same_format);

/* The level of @whole that @part is, or is a layer of; -1 for none. @part's place in it is
 * image_shape_layer_of's to say. */
int32_t image_shape_level_of(const image_shape_t* part, const image_shape_t* whole);
/* The layer of @whole's level @level that @part begins at; -1 for none */
int32_t image_shape_layer_of(const image_shape_t* part, const image_shape_t* whole, uint32_t level);

/* The volume @kept can be drawn into as the layers @asked has */
int image_shape_is_volume_of_layers(const image_shape_t* kept, const image_shape_t* asked,
                                    image_shape_use_t use);

/* What becomes of @kept, when @asked is asked for at the same address as @use. @is_drawn: the GPU
 * wrote it; @is_rewritten: and the CPU wrote its memory since, and it is out of use. */
image_shape_overlap_t image_shape_overlap(const image_shape_t* kept, const image_shape_t* asked,
                                          image_shape_use_t use, int is_drawn, int is_rewritten);

/* @asked with the levels and layers of @kept where those are more. Each of the two counts the
 * larger: an image with the levels of one and the layers of the other lost the layers or levels
 * of the one it did not take, and the views asking for them ran past it. */
void image_shape_of_both(const image_shape_t* kept, const image_shape_t* asked,
                         image_shape_t* both);

RETRO_END_DECLS

#endif
