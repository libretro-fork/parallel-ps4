/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "video_core/texture_cache/view_shape.h"

#include "video_core/amdgpu/liverpool_values.h"
#include "video_core/renderer_vulkan/liverpool_vk.h"

/* Two are compared as bytes: none of them is left unsaid */
typedef char view_shape_is_all_said[sizeof(view_shape_t) == 20 ? 1 : -1];

void view_shape_init(view_shape_t* view) {
    memset(view, 0, sizeof(*view));
    view->format = VK_FORMAT_R8G8B8A8_UNORM;
    view->range.extent.levels = 1;
    view->range.extent.layers = 1;
    view->selectors = GCN_SELECTORS_IDENTITY;
    view->view_type = IR_IMAGE_2D;
}

/* --- From the game's --- */

/* As many as an image has layers */
static uint32_t view_shape_layers(const uint32_t words[8]) {
    const uint32_t type = GCN_IMAGE_TYPE(words);
    uint32_t layers = (words[4] & 0x1FFFu) + 1u;
    if (type == IR_IMAGE_3D) {
        layers = 1; /* its depth */
    } else if (type == IR_IMAGE_CUBE) {
        layers *= 6u;
    }
    if (words[3] >> 25 & 1u) {
        uint32_t rounded = 1;
        while (rounded < layers) {
            rounded <<= 1;
        }
        layers = rounded;
    }
    return layers;
}

void view_shape_of_texture(view_shape_t* view, const uint32_t words[8],
                           const gcn_image_resource_t* image) {
    const uint32_t data_format = GCN_IMAGE_DATA_FORMAT(words);
    const uint32_t first_level = GCN_IMAGE_FIRST_LEVEL(words);
    const uint32_t last_level = GCN_IMAGE_LAST_LEVEL(words);
    const uint32_t first_layer = words[5] & 0x1FFFu;
    const uint32_t layers = view_shape_layers(words);
    uint32_t end_layer = (words[5] >> 13 & 0x1FFFu) + 1u;
    uint32_t number_format = gcn_map_number_format(GCN_IMAGE_NUMBER_FORMAT(words), data_format);
    view_shape_init(view);
    view->is_storage = image->is_written != 0;
    if (view->is_storage && number_format == LIVERPOOL_NUMBER_SRGB) {
        number_format = LIVERPOOL_NUMBER_UNORM;
    }
    view->format =
        gcn_image_is_raw(image, words)
            ? VK_FORMAT_R32_UINT
            : liverpool_vk_surface_format_or_near(gcn_map_data_format(data_format), number_format);
    if (image->is_depth) {
        view->format = liverpool_vk_as_depth(view->format);
    }
    view->view_type = (uint8_t)gcn_image_view(words, image->is_array != 0);
    view->range.base.level = (uint16_t)first_level;
    view->range.base.layer = (uint16_t)(first_layer < layers - 1u ? first_layer : layers - 1u);
    switch (view->view_type) {
    case IR_IMAGE_2D_MSAA:
    case IR_IMAGE_2D_MSAA_ARRAY:
        break; /* (what would be its levels are its samples) */
    default:
        if (last_level > first_level) {
            view->range.extent.levels = (uint16_t)(last_level - first_level + 1u);
        }
        break;
    }
    switch (view->view_type) {
    case IR_IMAGE_1D:
    case IR_IMAGE_2D:
    case IR_IMAGE_2D_MSAA:
    case IR_IMAGE_3D:
        break;
    default:
        end_layer = end_layer < layers ? end_layer : layers;
        if (end_layer > first_layer) {
            view->range.extent.layers = (uint16_t)(end_layer - first_layer);
        }
        break;
    }
    view->min_lod = (uint16_t)(words[1] >> 8 & 0xFFFu);
    if (!view->is_storage) {
        view->selectors = (uint16_t)gcn_map_selectors(data_format, GCN_IMAGE_SELECTORS(words));
    }
}

static void view_shape_slices(view_shape_t* view, uint32_t first, uint32_t last) {
    view->range.base.layer = (uint16_t)first;
    view->range.extent.layers = (uint16_t)(last + 1u - first);
    view->view_type = view->range.extent.layers > 1u ? IR_IMAGE_2D_ARRAY : IR_IMAGE_2D;
}

void view_shape_of_colour(view_shape_t* view, const uint32_t words[AMDGPU_COLOUR_WORDS]) {
    const uint32_t data_format = AMDGPU_COLOUR_FORMAT(words);
    view_shape_init(view);
    view_shape_slices(
        view, AMDGPU_COLOUR_IS_LINEAR_GENERAL(words) ? 0u : AMDGPU_COLOUR_FIRST_SLICE(words),
        AMDGPU_COLOUR_LAST_SLICE(words));
    view->format = liverpool_vk_surface_format_or_near(
        gcn_map_data_format(data_format),
        gcn_map_number_format(amdgpu_colour_number(words), data_format));
}

void view_shape_of_depth(view_shape_t* view, const uint32_t words[AMDGPU_DEPTH_WORDS],
                         uint32_t slices, int is_written) {
    view_shape_init(view);
    view_shape_slices(view, slices & 0x7FFu, slices >> 13 & 0x7FFu);
    view->format =
        liverpool_vk_depth_format(AMDGPU_DEPTH_FORMAT(words), AMDGPU_DEPTH_STENCIL_FORMAT(words));
    view->is_storage = is_written != 0;
}

/* --- As Vulkan is asked --- */

static VkComponentSwizzle view_shape_component(const view_shape_t* view, uint32_t component) {
    return liverpool_vk_swizzle((uint32_t)view->selectors >> component * 3u & 7u);
}

void view_shape_ask(const view_shape_t* view, const view_shape_image_t* image, int has_min_lod,
                    view_shape_ask_t* ask) {
    const view_shape_range_t* const range = &view->range;
    memset(ask, 0, sizeof(*ask));
    ask->create.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    ask->create.pNext = &ask->usage;
    ask->usage.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO;
    ask->usage.usage = image->usage;
    if (!view->is_storage) {
        ask->usage.usage &= ~(VkImageUsageFlags)VK_IMAGE_USAGE_STORAGE_BIT;
    }
    if (view->min_lod != 0 && has_min_lod) {
        const float last_level = (float)(range->base.level + range->extent.levels - 1);
        const float least = (float)view->min_lod / 256.0f;
        ask->min_lod.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_MIN_LOD_CREATE_INFO_EXT;
        ask->min_lod.minLod = least < last_level ? least : last_level;
        ask->usage.pNext = &ask->min_lod;
    }
    ask->create.format = view->format;
    ask->create.subresourceRange.aspectMask = image->aspect;
    /* A texture of depth or stencil is said to be of a colour's format */
    if ((image->aspect & VK_IMAGE_ASPECT_DEPTH_BIT) &&
        liverpool_vk_is_like_depth(ask->create.format)) {
        ask->create.format = image->pixel_format;
        ask->create.subresourceRange.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
    }
    if ((image->aspect & VK_IMAGE_ASPECT_STENCIL_BIT) &&
        liverpool_vk_is_like_stencil(ask->create.format)) {
        ask->create.format = image->pixel_format;
        ask->create.subresourceRange.aspectMask = VK_IMAGE_ASPECT_STENCIL_BIT;
    }
    switch (view->view_type) {
    case IR_IMAGE_3D:
        ask->create.viewType = VK_IMAGE_VIEW_TYPE_3D;
        break;
    case IR_IMAGE_1D_ARRAY:
    case IR_IMAGE_2D_ARRAY:
    case IR_IMAGE_2D_MSAA_ARRAY:
    case IR_IMAGE_CUBE:
        ask->create.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
        break;
    default:
        ask->create.viewType = VK_IMAGE_VIEW_TYPE_2D;
        break;
    }
    if (view->selectors != GCN_SELECTORS_IDENTITY) {
        /* (each its own where nothing is: what Vulkan calls the identity is nought) */
        ask->create.components.r = view_shape_component(view, 0);
        ask->create.components.g = view_shape_component(view, 1);
        ask->create.components.b = view_shape_component(view, 2);
        ask->create.components.a = view_shape_component(view, 3);
    }
    ask->create.subresourceRange.baseMipLevel = range->base.level;
    ask->create.subresourceRange.levelCount = range->extent.levels;
    ask->create.subresourceRange.baseArrayLayer = range->base.layer;
    ask->create.subresourceRange.layerCount = range->extent.layers;
}

int view_shape_goes_with(const view_shape_t* view, uint32_t image_type) {
    return image_type == IMAGE_SHAPE_3D ||
           (view->view_type != IR_IMAGE_3D &&
            (image_type == IMAGE_SHAPE_1D || image_type == IMAGE_SHAPE_2D));
}

/* --- Samplers --- */

static int sampler_shape_is_aniso(uint32_t filter) {
    return filter == LIVERPOOL_FILTER_ANISO_POINT || filter == LIVERPOOL_FILTER_ANISO_LINEAR;
}

int sampler_shape_ask(const uint32_t words[4], const float* borders, int is_depth, float more_bias,
                      const sampler_shape_limits_t* limits, sampler_shape_ask_t* ask) {
    VkSamplerCreateInfo* const create = &ask->create;
    const uint32_t magnified = words[2] >> 20 & 3u;
    const uint32_t minified = words[2] >> 22 & 3u;
    const int32_t bias = (int32_t)((words[2] & 0x3FFFu) ^ 0x2000u) - 0x2000;
    int is_as_asked = 1;
    memset(ask, 0, sizeof(*ask));
    create->sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    create->magFilter = liverpool_vk_filter(magnified);
    create->minFilter = liverpool_vk_filter(minified);
    create->mipmapMode = liverpool_vk_mip_filter(words[2] >> 26 & 3u);
    create->addressModeU = liverpool_vk_address_mode(words[0] & 7u);
    create->addressModeV = liverpool_vk_address_mode(words[0] >> 3 & 7u);
    create->addressModeW = liverpool_vk_address_mode(words[0] >> 6 & 7u);
    create->mipLodBias = (float)bias / 256.0f + more_bias;
    if (create->mipLodBias > limits->most_bias) {
        create->mipLodBias = limits->most_bias;
    } else if (create->mipLodBias < -limits->most_bias) {
        create->mipLodBias = -limits->most_bias;
    }
    create->maxAnisotropy = 1.0f;
    if (limits->most_anisotropy > 0.0f &&
        (sampler_shape_is_aniso(magnified) || sampler_shape_is_aniso(minified))) {
        const uint32_t ratio = words[0] >> 9 & 7u;
        create->anisotropyEnable = VK_TRUE;
        create->maxAnisotropy = (float)(1u << (ratio < 4u ? ratio : 4u));
        if (create->maxAnisotropy > limits->most_anisotropy) {
            create->maxAnisotropy = limits->most_anisotropy;
        }
    }
    /* The console compares by the instruction; to read a sampler that compares without is undefined
     * in Vulkan */
    create->compareEnable = is_depth ? VK_TRUE : VK_FALSE;
    create->compareOp = liverpool_vk_compare(words[0] >> 12 & 7u);
    create->minLod = (float)(words[1] & 0xFFFu) / 256.0f;
    create->maxLod = (float)(words[1] >> 12 & 0xFFFu) / 256.0f;
    /* Coordinates in texels are the shader's to turn into these */
    create->unnormalizedCoordinates = VK_FALSE;
    create->borderColor = liverpool_vk_border(words[3] >> 30);
    if (create->borderColor == VK_BORDER_COLOR_FLOAT_CUSTOM_EXT) {
        if (limits->has_custom_border) {
            ask->border.sType = VK_STRUCTURE_TYPE_SAMPLER_CUSTOM_BORDER_COLOR_CREATE_INFO_EXT;
            memcpy(ask->border.customBorderColor.float32, borders + (words[3] & 0xFFFu) * 4u,
                   sizeof(ask->border.customBorderColor.float32));
            ask->border.format = VK_FORMAT_R32G32B32A32_SFLOAT;
            create->pNext = &ask->border;
        } else {
            create->borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK;
            is_as_asked = 0;
        }
    }
    return is_as_asked;
}

int sampler_shape_is_usable(const uint32_t words[4], int has_borders) {
    /* Anisotropy of up to sixteen (2 to the 4th), blending or the least or the most, and no
     * filter between levels or the nearest or both */
    if ((words[0] >> 9 & 7u) > 4u || (words[0] >> 29 & 3u) > 2u || (words[2] >> 26 & 3u) > 2u) {
        return 0;
    }
    return has_borders || words[3] >> 30 != 3u;
}
