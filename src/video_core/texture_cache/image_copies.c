/* SPDX-FileCopyrightText: Copyright 2025-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <string.h>

#include "video_core/renderer_vulkan/vk_format_traits.h"
#include "video_core/texture_cache/image_copies.h"

static uint32_t copies_min(uint32_t a, uint32_t b) {
    return a < b ? a : b;
}

static uint32_t copies_at_level(uint32_t size, uint32_t level) {
    const uint32_t at = size >> level;
    return at ? at : 1u;
}

/* What of @from texels there is place for in @to of them, where a block is @from_block and
 * @to_block of them: in texels of the first. It is counted in whole blocks, of which each image has
 * the last one whole wherever in it the image ends. */
static uint32_t copies_across(uint32_t from, uint32_t from_block, uint32_t to, uint32_t to_block) {
    const uint32_t blocks =
        copies_min((from + from_block - 1u) / from_block, (to + to_block - 1u) / to_block);
    return copies_min(blocks * from_block, from);
}

static int copies_is_volume(const image_copies_side_t* side) {
    return side->shape->image_type == IMAGE_SHAPE_3D;
}

/* The layers, or slices, of level @level */
static uint32_t copies_layers(const image_copies_side_t* side, uint32_t level) {
    return copies_is_volume(side) ? copies_at_level(side->gpu_size.depth, level)
                                  : side->shape->resources.layers;
}

static void copies_place(const image_copies_side_t* side, uint32_t level, uint32_t layer,
                         uint32_t count, VkImageSubresourceLayers* part, VkOffset3D* offset) {
    const int is_volume = copies_is_volume(side);
    part->aspectMask = side->aspect;
    part->mipLevel = level;
    part->baseArrayLayer = is_volume ? 0u : layer;
    part->layerCount = is_volume ? 1u : count;
    offset->z = is_volume ? (int32_t)layer : 0;
}

static int copies_region(const image_copies_side_t* from, uint32_t from_level, uint32_t from_layer,
                         const image_copies_side_t* to, uint32_t to_level, uint32_t to_layer,
                         uint32_t layers, VkImageCopy* region) {
    const uint32_t from_layers = copies_layers(from, from_level);
    const uint32_t to_layers = copies_layers(to, to_level);
    unsigned from_block[3];
    unsigned to_block[3];
    if (from_layer >= from_layers || to_layer >= to_layers) {
        return 0;
    }
    layers = copies_min(layers, copies_min(from_layers - from_layer, to_layers - to_layer));
    vk_format_block_extent(from->gpu_format, &from_block[0], &from_block[1], &from_block[2]);
    vk_format_block_extent(to->gpu_format, &to_block[0], &to_block[1], &to_block[2]);
    memset(region, 0, sizeof(*region));
    copies_place(from, from_level, from_layer, layers, &region->srcSubresource, &region->srcOffset);
    copies_place(to, to_level, to_layer, layers, &region->dstSubresource, &region->dstOffset);
    region->extent.width =
        copies_across(copies_at_level(from->gpu_size.width, from_level), from_block[0],
                      copies_at_level(to->gpu_size.width, to_level), to_block[0]);
    region->extent.height =
        copies_across(copies_at_level(from->gpu_size.height, from_level), from_block[1],
                      copies_at_level(to->gpu_size.height, to_level), to_block[1]);
    region->extent.depth = copies_is_volume(from) || copies_is_volume(to) ? layers : 1u;
    return layers != 0 && region->extent.width != 0 && region->extent.height != 0;
}

uint32_t image_copies_whole(const image_copies_side_t* from, const image_copies_side_t* to,
                            VkImageCopy* regions) {
    const uint32_t levels =
        copies_min(copies_min(from->shape->resources.levels, to->shape->resources.levels),
                   IMAGE_LAYOUT_LEVELS);
    uint32_t count = 0;
    uint32_t level;
    for (level = 0; level < levels; level++) {
        count += (uint32_t)copies_region(from, level, 0, to, level, 0, UINT32_MAX, &regions[count]);
    }
    return count;
}

uint32_t image_copies_level(const image_copies_side_t* from, view_shape_base_t from_base,
                            const image_copies_side_t* to, view_shape_base_t to_base,
                            uint32_t layers, VkImageCopy* region) {
    return from_base.level < from->shape->resources.levels &&
                   to_base.level < to->shape->resources.levels
               ? (uint32_t)copies_region(from, from_base.level, from_base.layer, to, to_base.level,
                                         to_base.layer, layers, region)
               : 0u;
}

uint32_t image_copies_stretched(const image_copies_side_t* from, const image_copies_side_t* to,
                                uint32_t level, uint32_t layer, VkImageBlit* regions) {
    const image_shape_parts_t* const has = &from->shape->resources;
    const image_shape_parts_t* const takes = &to->shape->resources;
    uint32_t count;
    uint32_t i;
    if (level >= takes->levels || layer >= takes->layers) {
        return 0;
    }
    count = copies_min(copies_min(has->levels, takes->levels - level), IMAGE_LAYOUT_LEVELS);
    for (i = 0; i < count; i++) {
        VkImageBlit* const region = &regions[i];
        const uint32_t layers = copies_min(has->layers, takes->layers - layer);
        memset(region, 0, sizeof(*region));
        copies_place(from, i, 0, layers, &region->srcSubresource, &region->srcOffsets[0]);
        copies_place(to, level + i, layer, layers, &region->dstSubresource, &region->dstOffsets[0]);
        region->srcOffsets[1].x = (int32_t)copies_at_level(from->gpu_size.width, i);
        region->srcOffsets[1].y = (int32_t)copies_at_level(from->gpu_size.height, i);
        region->srcOffsets[1].z = 1;
        region->dstOffsets[1].x = (int32_t)copies_at_level(to->gpu_size.width, level + i);
        region->dstOffsets[1].y = (int32_t)copies_at_level(to->gpu_size.height, level + i);
        region->dstOffsets[1].z = 1;
    }
    return count;
}

/* --- Colour and depth --- */

/* The bits of the depth of a format, as Vulkan copies it to a buffer; 0 for one without */
static uint32_t copies_depth_bits(VkFormat format) {
    switch (format) {
    case VK_FORMAT_D16_UNORM:
    case VK_FORMAT_D16_UNORM_S8_UINT:
        return 16;
    case VK_FORMAT_X8_D24_UNORM_PACK32:
    case VK_FORMAT_D24_UNORM_S8_UINT:
    case VK_FORMAT_D32_SFLOAT:
    case VK_FORMAT_D32_SFLOAT_S8_UINT:
        return 32;
    default:
        return 0;
    }
}

/* The bits of depth Vulkan takes a colour format for, with VK_KHR_maintenance8 */
static uint32_t copies_colour_bits(VkFormat format) {
    switch (format) {
    case VK_FORMAT_R16_SFLOAT:
    case VK_FORMAT_R16_UNORM:
    case VK_FORMAT_R16_SNORM:
    case VK_FORMAT_R16_UINT:
    case VK_FORMAT_R16_SINT:
        return 16;
    case VK_FORMAT_R32_SFLOAT:
    case VK_FORMAT_R32_UINT:
    case VK_FORMAT_R32_SINT:
        return 32;
    default:
        return 0;
    }
}

int image_copies_is_direct(const image_copies_side_t* from, const image_copies_side_t* to,
                           int has_maintenance_8) {
    const image_copies_side_t* depth = from;
    const image_copies_side_t* colour = to;
    if (from->aspect == to->aspect) {
        return 1;
    }
    if (from->aspect == VK_IMAGE_ASPECT_COLOR_BIT) {
        depth = to;
        colour = from;
    }
    return has_maintenance_8 && depth->aspect == VK_IMAGE_ASPECT_DEPTH_BIT &&
           colour->aspect == VK_IMAGE_ASPECT_COLOR_BIT &&
           copies_depth_bits(depth->gpu_format) != 0 &&
           copies_depth_bits(depth->gpu_format) == copies_colour_bits(colour->gpu_format);
}

static uint32_t copies_texel_bytes(VkFormat format, VkImageAspectFlags aspect) {
    return aspect == VK_IMAGE_ASPECT_DEPTH_BIT     ? copies_depth_bits(format) / 8u
           : aspect == VK_IMAGE_ASPECT_STENCIL_BIT ? 1u
                                                   : vk_format_block_size(format);
}

static uint64_t copies_bytes(const VkBufferImageCopy* copy, VkFormat format, uint32_t bytes) {
    const uint32_t row = copy->bufferRowLength ? copy->bufferRowLength : copy->imageExtent.width;
    const uint32_t lines =
        copy->bufferImageHeight ? copy->bufferImageHeight : copy->imageExtent.height;
    const uint32_t slices = copy->imageExtent.depth * copy->imageSubresource.layerCount;
    unsigned block[3];
    uint64_t row_bytes;
    uint64_t slice_bytes;
    vk_format_block_extent(format, &block[0], &block[1], &block[2]);
    row_bytes = (uint64_t)((row + block[0] - 1u) / block[0]) * bytes;
    slice_bytes = (uint64_t)((lines + block[1] - 1u) / block[1]) * row_bytes;
    return slices == 0
               ? 0u
               : (slices - 1u) * slice_bytes +
                     ((copy->imageExtent.height + block[1] - 1u) / block[1] - 1u) * row_bytes +
                     (uint64_t)((copy->imageExtent.width + block[0] - 1u) / block[0]) * bytes;
}

uint64_t image_copies_bytes(const VkBufferImageCopy* copy, VkFormat format) {
    return copies_bytes(copy, format,
                        copies_texel_bytes(format, copy->imageSubresource.aspectMask));
}

uint64_t image_copies_through(const image_copies_side_t* from, const image_copies_side_t* to,
                              const VkImageCopy* regions, uint32_t count, uint64_t offset,
                              VkBufferImageCopy* out, VkBufferImageCopy* in) {
    const uint32_t bytes = copies_texel_bytes(from->gpu_format, from->aspect);
    unsigned from_block[3];
    unsigned to_block[3];
    uint64_t end = offset;
    uint32_t i;
    if (bytes == 0 || bytes != copies_texel_bytes(to->gpu_format, to->aspect)) {
        return 0;
    }
    vk_format_block_extent(from->gpu_format, &from_block[0], &from_block[1], &from_block[2]);
    vk_format_block_extent(to->gpu_format, &to_block[0], &to_block[1], &to_block[2]);
    for (i = 0; i < count; i++) {
        const uint32_t level = regions[i].dstSubresource.mipLevel;
        const VkExtent3D* const extent = &regions[i].extent;
        memset(&out[i], 0, sizeof(out[i]));
        out[i].bufferOffset = (end + 15u) & ~(uint64_t)15;
        out[i].imageSubresource = regions[i].srcSubresource;
        out[i].imageOffset = regions[i].srcOffset;
        out[i].imageExtent = regions[i].extent;
        if (regions[i].srcSubresource.layerCount > 1u) {
            /* The slices are its layers */
            out[i].imageExtent.depth = 1;
        }
        in[i] = out[i];
        in[i].imageSubresource = regions[i].dstSubresource;
        in[i].imageOffset = regions[i].dstOffset;
        /* As many blocks, in the texels of the other */
        in[i].imageExtent.width =
            copies_min((extent->width + from_block[0] - 1u) / from_block[0] * to_block[0],
                       copies_at_level(to->gpu_size.width, level));
        in[i].imageExtent.height =
            copies_min((extent->height + from_block[1] - 1u) / from_block[1] * to_block[1],
                       copies_at_level(to->gpu_size.height, level));
        in[i].imageExtent.depth =
            regions[i].dstSubresource.layerCount > 1u ? 1u : regions[i].extent.depth;
        end = out[i].bufferOffset + copies_bytes(&out[i], from->gpu_format, bytes);
    }
    return end - offset;
}

static uint32_t copies_extent(uint32_t size, uint32_t level, uint32_t most) {
    size = size >> level ? size >> level : 1u;
    return most != 0 && most < size ? most : size;
}

uint32_t image_copies_levels(const image_shape_t* shape, VkImageAspectFlags aspect, uint64_t offset,
                             VkBufferImageCopy* copies) {
    const uint32_t count = shape->resources.levels < IMAGE_LAYOUT_LEVELS ? shape->resources.levels
                                                                         : IMAGE_LAYOUT_LEVELS;
    uint32_t level;
    memset(copies, 0, count * sizeof(*copies));
    for (level = 0; level < count; level++) {
        const image_layout_level_t* const at = &shape->mips_layout[level];
        VkBufferImageCopy* const copy = &copies[level];
        copy->bufferOffset = offset + at->offset;
        copy->bufferRowLength = at->pitch;
        copy->bufferImageHeight = at->height;
        copy->imageSubresource.aspectMask =
            aspect & ~(VkImageAspectFlags)VK_IMAGE_ASPECT_STENCIL_BIT;
        copy->imageSubresource.mipLevel = level;
        copy->imageSubresource.layerCount = shape->resources.layers;
        copy->imageExtent.width = copies_extent(shape->size.width, level, at->pitch);
        copy->imageExtent.height = copies_extent(shape->size.height, level, at->height);
        copy->imageExtent.depth =
            shape->props.is_volume ? copies_extent(shape->size.depth, level, 0) : 1u;
    }
    return count;
}
