// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <string.h>

#include "video_core/amdgpu/pixel_format.h"
#include "video_core/amdgpu/regs.h"
#include "video_core/amdgpu/resource.h"
#include "video_core/renderer_vulkan/liverpool_vk.h"
#include "video_core/renderer_vulkan/vk_common.h"

/// liverpool_vk.h for the registers' own types
namespace Vulkan::LiverpoolToVK {

inline VkFormat SurfaceFormat(AmdGpu::DataFormat data_format, AmdGpu::NumberFormat number_format) {
    return liverpool_vk_surface_format_or_near(static_cast<u32>(data_format),
                                               static_cast<u32>(number_format));
}

} // namespace Vulkan::LiverpoolToVK
