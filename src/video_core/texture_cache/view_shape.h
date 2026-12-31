/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* What part of an image is looked at and how, and what a sampler reads it with: from the game's
 * registers and descriptors, and as Vulkan is asked for them. Nothing here touches a device or the
 * game's memory but for a border's colour. */

#ifndef SHADPS4_TEXTURE_CACHE_VIEW_SHAPE_H
#define SHADPS4_TEXTURE_CACHE_VIEW_SHAPE_H

#include <retro_common_api.h>
#include <stdint.h>
#include <string.h>
#include <vulkan/vulkan.h>

#include "shader_recompiler/gcn_sharp.h"
#include "video_core/amdgpu/targets.h"
#include "video_core/texture_cache/image_shape.h"

RETRO_BEGIN_DECLS

typedef struct view_shape_base {
    uint16_t level;
    uint16_t layer;
} view_shape_base_t;

typedef struct view_shape_range {
    view_shape_base_t base;
    image_shape_parts_t extent;
} view_shape_range_t;

/* Every texture of every draw is looked for among its image's views: small, and all of it said, so
 * that two are the same where their bytes are */
typedef struct view_shape {
    VkFormat format;
    view_shape_range_t range;
    uint16_t selectors; /* LIVERPOOL_SWIZZLE_*, three bits each, red's lowest */
    uint16_t min_lod;   /* in 256ths */
    uint8_t view_type;  /* IR_IMAGE_* */
    uint8_t is_storage;
    uint16_t is_nought;
} view_shape_t;

/* The first level and layer of a picture as it is */
void view_shape_init(view_shape_t* view);

static INLINE int view_shape_same(const view_shape_t* a, const view_shape_t* b) {
    return memcmp(a, b, sizeof(*a)) == 0;
}

/* Of a T#, as the shader has it for @image */
void view_shape_of_texture(view_shape_t* view, const uint32_t words[8],
                           const gcn_image_resource_t* image);
void view_shape_of_colour(view_shape_t* view, const uint32_t words[AMDGPU_COLOUR_WORDS]);
/* @slices: the register DB_DEPTH_VIEW. @is_written: the draw writes depth. */
void view_shape_of_depth(view_shape_t* view, const uint32_t words[AMDGPU_DEPTH_WORDS],
                         uint32_t slices, int is_written);

/* What an image is, as far as its views care */
typedef struct view_shape_image {
    VkImageUsageFlags usage;
    VkImageAspectFlags aspect;
    VkFormat pixel_format;
} view_shape_image_t;

/* Filled in as one that has to stay where it is: the first names the others */
typedef struct view_shape_ask {
    VkImageViewCreateInfo create;
    VkImageViewUsageCreateInfo usage;
    VkImageViewMinLodCreateInfoEXT min_lod;
} view_shape_ask_t;

/* The view of an image, but for the image itself. The format is the one wanted: the device may
 * have to be asked for another. @has_min_lod: it has VK_EXT_image_view_min_lod. */
void view_shape_ask(const view_shape_t* view, const view_shape_image_t* image, int has_min_lod,
                    view_shape_ask_t* ask);
/* Whether an image of @image_type (IMAGE_SHAPE_*) has such views */
int view_shape_goes_with(const view_shape_t* view, uint32_t image_type);

/* --- Samplers --- */

typedef struct sampler_shape_limits {
    float most_anisotropy; /* 0: there is none */
    float most_bias;
    int has_custom_border;
} sampler_shape_limits_t;

typedef struct sampler_shape_ask {
    VkSamplerCreateInfo create;
    VkSamplerCustomBorderColorCreateInfoEXT border; /* named by the first */
} sampler_shape_ask_t;

/* An S#. @borders: the game's table of border colours, four floats each. @more_bias is added to the
 * level the hardware picks. Returns 0 when it asks for a colour of the game's and the device has
 * none: it is black then. */
int sampler_shape_ask(const uint32_t words[4], const float* borders, int is_depth, float more_bias,
                      const sampler_shape_limits_t* limits, sampler_shape_ask_t* ask);

/* Whether a sampler is asked for from an S#: not from one whose anisotropy, way of filtering or
 * filter between levels is a number there is none of, nor from one with a border colour of the
 * game's own where the game has no table of them (@has_borders is 0). The renderer binds the
 * S# of all zeroes in place of such a one. */
int sampler_shape_is_usable(const uint32_t words[4], int has_borders);

RETRO_END_DECLS

#endif
