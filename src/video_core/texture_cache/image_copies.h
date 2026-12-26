/* SPDX-FileCopyrightText: Copyright 2025-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* What Vulkan is asked to copy when an image takes over what another has: the regions of it. Each
 * is inside both images, whatever the two are: as much is copied as both have. A slice of a volume
 * is to an image of layers what a layer is. */

#ifndef SHADPS4_VIDEO_CORE_TEXTURE_CACHE_IMAGE_COPIES_H
#define SHADPS4_VIDEO_CORE_TEXTURE_CACHE_IMAGE_COPIES_H

#include <retro_common_api.h>
#include <stdint.h>
#include <vulkan/vulkan.h>

#include "video_core/texture_cache/image_shape.h"
#include "video_core/texture_cache/view_shape.h"

RETRO_BEGIN_DECLS

typedef struct image_copies_side {
    const image_shape_t* shape;
    image_shape_extent_t gpu_size; /* that it is made at, which can be less than the game's */
    VkFormat gpu_format;
    VkImageAspectFlags aspect;
} image_copies_side_t;

/* All of the levels both have, IMAGE_LAYOUT_LEVELS at most. Returns how many regions. */
uint32_t image_copies_whole(const image_copies_side_t* from, const image_copies_side_t* to,
                            VkImageCopy* regions);
/* One level into another, from a layer of each on, at most @layers of them. Returns 0 when there is
 * nothing both have, else 1. */
uint32_t image_copies_level(const image_copies_side_t* from, view_shape_base_t from_base,
                            const image_copies_side_t* to, view_shape_base_t to_base,
                            uint32_t layers, VkImageCopy* region);
/* The levels of @from into those from @level on, stretched to their size, from layer @layer on.
 * Neither is a volume. */
uint32_t image_copies_stretched(const image_copies_side_t* from, const image_copies_side_t* to,
                                uint32_t level, uint32_t layer, VkImageBlit* regions);

/* Whether Vulkan copies the one to the other; if not, it goes through a buffer.
 * @has_maintenance_8: VK_KHR_maintenance8, which copies between a colour and depth. */
int image_copies_is_direct(const image_copies_side_t* from, const image_copies_side_t* to,
                           int has_maintenance_8);
/* The same regions through a buffer from @offset on: @out of the one image, @in to the other.
 * Returns the bytes of the buffer it takes; 0 when the texels of the two are not of one size. */
uint64_t image_copies_through(const image_copies_side_t* from, const image_copies_side_t* to,
                              const VkImageCopy* regions, uint32_t count, uint64_t offset,
                              VkBufferImageCopy* out, VkBufferImageCopy* in);

/* Each level of an image, all its layers, to or from its place in the game's memory, which is at
 * @offset. Of @aspect but the stencil. @copies has room for IMAGE_LAYOUT_LEVELS. Returns how many
 * there are; the levels are one after another, and all of guest_size. */
uint32_t image_copies_levels(const image_shape_t* shape, VkImageAspectFlags aspect, uint64_t offset,
                             VkBufferImageCopy* copies);

/* From the first byte of a buffer that is copied to the last */
uint64_t image_copies_bytes(const VkBufferImageCopy* copy, VkFormat format);

RETRO_END_DECLS

#endif
