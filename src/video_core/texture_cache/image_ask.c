/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "video_core/texture_cache/image_ask.h"

#include <string.h>

static uint32_t image_ask_part(uint32_t whole, uint32_t num, uint32_t den) {
    const uint32_t part = (uint32_t)((uint64_t)whole * num / den);
    return part ? part : 1u;
}

void image_ask_size(const image_shape_t* shape, uint32_t scale_num, uint32_t scale_den,
                    image_shape_extent_t* size) {
    *size = shape->size;
    if (scale_num != scale_den) {
        size->width = image_ask_part(size->width, scale_num, scale_den);
        size->height = image_ask_part(size->height, scale_num, scale_den);
    }
}

VkImageUsageFlags image_ask_usage(const image_shape_t* shape, const image_ask_device_t* device) {
    VkImageUsageFlags usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                              VK_IMAGE_USAGE_SAMPLED_BIT;
    if (shape->props.is_block) {
        /* Blocks are not written, but as the whole texels they can be looked at as */
        return usage | VK_IMAGE_USAGE_STORAGE_BIT;
    }
    if (shape->props.is_depth) {
        return usage | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    }
    usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    if (device->has_feedback_loops) {
        usage |= VK_IMAGE_USAGE_ATTACHMENT_FEEDBACK_LOOP_BIT_EXT;
    }
    /* Any may be written by a shader yet, and is not to be made anew for that. Of more samples only
     * where that leaves it more than one. */
    if (shape->num_samples == 1 || device->has_written_samples) {
        usage |= VK_IMAGE_USAGE_STORAGE_BIT;
    }
    return usage;
}

VkImageAspectFlags image_ask_aspect(const image_shape_t* shape) {
    if (!shape->props.is_depth) {
        return VK_IMAGE_ASPECT_COLOR_BIT;
    }
    return shape->props.has_stencil ? VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT
                                    : VK_IMAGE_ASPECT_DEPTH_BIT;
}

VkFormatFeatureFlags2 image_ask_features(VkImageUsageFlags usage) {
    static const struct {
        VkImageUsageFlags usage;
        VkFormatFeatureFlags feature;
    } needs[5] = {{VK_IMAGE_USAGE_TRANSFER_SRC_BIT, VK_FORMAT_FEATURE_TRANSFER_SRC_BIT},
                  {VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_FORMAT_FEATURE_TRANSFER_DST_BIT},
                  {VK_IMAGE_USAGE_SAMPLED_BIT, VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT},
                  {VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT},
                  {VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
                   VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT}};
    VkFormatFeatureFlags2 features = 0;
    uint32_t i;
    for (i = 0; i < 5u; i++) {
        if (usage & needs[i].usage) {
            features |= needs[i].feature; /* (the same bits in both sets) */
        }
    }
    return features;
}

void image_ask(const image_shape_t* shape, const image_shape_extent_t* size,
               const image_ask_device_t* device, VkImageCreateInfo* create) {
    memset(create, 0, sizeof(*create));
    create->sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    create->flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT | VK_IMAGE_CREATE_EXTENDED_USAGE_BIT;
    if (shape->props.is_volume) {
        create->flags |= VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT;
        if (device->has_volume_slices) {
            create->flags |= VK_IMAGE_CREATE_2D_VIEW_COMPATIBLE_BIT_EXT;
        }
    }
    if (shape->props.is_block && device->has_block_texels) {
        create->flags |= VK_IMAGE_CREATE_BLOCK_TEXEL_VIEW_COMPATIBLE_BIT;
    }
    if (shape->props.is_depth && shape->num_samples > 1 && device->has_sample_places) {
        /* A pass that moves its samples needs this of its depth buffer */
        create->flags |= VK_IMAGE_CREATE_SAMPLE_LOCATIONS_COMPATIBLE_DEPTH_BIT_EXT;
    }
    /* (one of a single dimension is one texel high) */
    create->imageType = shape->image_type == IMAGE_SHAPE_3D ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
    create->format = shape->pixel_format;
    create->extent.width = size->width;
    create->extent.height = size->height;
    create->extent.depth = size->depth;
    create->mipLevels = shape->resources.levels;
    create->arrayLayers = shape->resources.layers;
    create->samples = VK_SAMPLE_COUNT_1_BIT;
    create->tiling = VK_IMAGE_TILING_OPTIMAL;
    create->usage = image_ask_usage(shape, device);
    create->initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
}
