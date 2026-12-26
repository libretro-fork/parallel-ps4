/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* What Vulkan is asked for to hold an image of the game's (image_shape.h). Nothing here touches a
 * device. */

#ifndef SHADPS4_TEXTURE_CACHE_IMAGE_ASK_H
#define SHADPS4_TEXTURE_CACHE_IMAGE_ASK_H

#include <retro_common_api.h>
#include <stdint.h>
#include <vulkan/vulkan.h>

#include "video_core/texture_cache/image_shape.h"

RETRO_BEGIN_DECLS

typedef struct image_ask_device {
    int has_feedback_loops;  /* VK_EXT_attachment_feedback_loop_layout */
    int has_written_samples; /* shaders can write multisampled images */
    int has_volume_slices;   /* VK_EXT_image_2d_view_of_3d */
    int has_block_texels;    /* compressed blocks can be looked at as whole texels */
    int has_sample_places;   /* for as many samples as the image has */
} image_ask_device_t;

/* The size it is made in: @scale_num of @scale_den of the game's, and no less than a texel */
void image_ask_size(const image_shape_t* shape, uint32_t scale_num, uint32_t scale_den,
                    image_shape_extent_t* size);
VkImageUsageFlags image_ask_usage(const image_shape_t* shape, const image_ask_device_t* device);
VkImageAspectFlags image_ask_aspect(const image_shape_t* shape);
/* What the format has to be good for. (Not for shaders to write: that is asked for of all, for some
 * of their views.) */
VkFormatFeatureFlags2 image_ask_features(VkImageUsageFlags usage);
/* All but the format and the samples, which are the shape's: the device may have to do with
 * others */
void image_ask(const image_shape_t* shape, const image_shape_extent_t* size,
               const image_ask_device_t* device, VkImageCreateInfo* create);

RETRO_END_DECLS

#endif
