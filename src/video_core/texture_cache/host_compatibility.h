/* SPDX-License-Identifier: GPL-2.0-or-later
 * Copyright (c) 2023 Skyline Team and Contributors (https://github.com/skyline-emu/)
 * Copyright (c) 2015-2023 The Khronos Group Inc.
 * Copyright (c) 2015-2023 Valve Corporation
 * Copyright (c) 2015-2023 LunarG, Inc. */

#ifndef SHADPS4_VIDEO_CORE_TEXTURE_CACHE_HOST_COMPATIBILITY_H
#define SHADPS4_VIDEO_CORE_TEXTURE_CACHE_HOST_COMPATIBILITY_H

#include <retro_common_api.h>
#include <stdint.h>
#include <vulkan/vulkan.h>

RETRO_BEGIN_DECLS

/* Whether an image of @base can be looked at as @view, by Vulkan's format compatibility rules */
int host_formats_compatible(VkFormat base, VkFormat view);

RETRO_END_DECLS

#endif
