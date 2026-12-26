// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <string.h>

#include "common/assert.h"
#include "core/libraries/kernel/process.h"
#include "core/libraries/videoout/buffer.h"
#include "shader_recompiler/resource.h"
#include "video_core/amdgpu/regs_color.h"
#include "video_core/amdgpu/regs_depth.h"
#include "video_core/amdgpu/resource.h"
#include "video_core/amdgpu/tiling.h"
#include "video_core/texture_cache/image_info.h"

namespace VideoCore {

static VkFormat ConvertPixelFormat(const VideoOutPixelFormat format) {
    switch (format) {
    case VIDEO_OUT_PIXEL_FORMAT_A8B8G8R8_SRGB:
    // Remaining formats are mapped to RGBA for internal consistency and changed to BGRA in the
    // frame image view.
    case VIDEO_OUT_PIXEL_FORMAT_A8R8G8B8_SRGB:
        return VK_FORMAT_R8G8B8A8_SRGB;
    case VIDEO_OUT_PIXEL_FORMAT_A2R10G10B10:
    case VIDEO_OUT_PIXEL_FORMAT_A2R10G10B10_SRGB:
    case VIDEO_OUT_PIXEL_FORMAT_A2R10G10B10_BT2020_PQ:
        return VK_FORMAT_A2B10G10R10_UNORM_PACK32;
    default:
        break;
    }
    UNREACHABLE_MSG("Unknown format=%u", static_cast<u32>(format));
    return {};
}

static_assert(static_cast<u32>(AmdGpu::ImageType::Color1D) == IMAGE_SHAPE_1D &&
              static_cast<u32>(AmdGpu::ImageType::Color2D) == IMAGE_SHAPE_2D &&
              static_cast<u32>(AmdGpu::ImageType::Color3D) == IMAGE_SHAPE_3D);

ImageInfo::ImageInfo(const BufferAttributeGroup& group, VAddr cpu_address) noexcept {
    const BufferAttribute& attrib = group.attrib;
    image_shape_of_shown(
        this, cpu_address, attrib.width, attrib.height, ConvertPixelFormat(attrib.pixel_format),
        attrib.tiling_mode == VIDEO_OUT_TILING_MODE_TILE, Libraries::Kernel::sceKernelIsNeoMode());
}

ImageInfo::ImageInfo(const AmdGpu::ColorBuffer& buffer, AmdGpu::CbDbExtent hint) noexcept {
    image_shape_of_colour(this, buffer.Words(), hint.raw, Libraries::Kernel::sceKernelIsNeoMode());
}

ImageInfo::ImageInfo(const AmdGpu::DepthBuffer& buffer, u32 num_slices, VAddr htile_address,
                     AmdGpu::CbDbExtent hint, bool write_buffer) noexcept {
    image_shape_of_depth(this, buffer.Words(), num_slices, htile_address, hint.raw, write_buffer);
}

ImageInfo::ImageInfo(const AmdGpu::Image& sharp, const Shader::ImageResource& desc) noexcept {
    ASSERT_MSG(sharp.GetTileMode() != AMDGPU_TILE_DISPLAY_LINEAR_GENERAL,
               "Unhandled array mode: ArrayLinearGeneral");
    u32 words[sizeof(sharp) / sizeof(u32)];
    memcpy(words, &sharp, sizeof(words));
    image_shape_of_texture(this, words, desc.is_depth, Libraries::Kernel::sceKernelIsNeoMode());
}

} // namespace VideoCore
