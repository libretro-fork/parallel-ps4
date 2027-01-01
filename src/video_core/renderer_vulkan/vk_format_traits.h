/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The size and block of each Vulkan format, made from the Vulkan headers' format traits
 * (vulkan_format_traits.hpp) by a script, for the C API. */

#ifndef VK_FORMAT_TRAITS_H
#define VK_FORMAT_TRAITS_H

#include <vulkan/vulkan.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The bytes of one texel block of @format; 0 for a format of none */
unsigned vk_format_block_size(VkFormat format);

/* The texels across, down and deep one block of @format covers */
void vk_format_block_extent(VkFormat format, unsigned* width, unsigned* height, unsigned* depth);

/* The most formats that can stand in for one */
#define VK_FORMAT_STAND_INS 2

/* The formats to use for @format on a device without it, the better first,
 * into @stand_ins; returns how many, 0 for a format nothing stands in for.
 * Depth of 16 bits with stencil has depth of more bits; four bits a channel
 * has its colours in other places, and five with one of alpha has each colour
 * a bit off, both put right by the image's view; sRGB of one and two channels
 * has the plain ones. */
unsigned vk_format_stand_ins(VkFormat format, VkFormat* stand_ins);

#ifdef __cplusplus
}
#endif

#endif
