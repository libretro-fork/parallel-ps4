// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "common/types.h"
#include "video_core/amdgpu/cb_db_extent.h"
#include "video_core/amdgpu/image_layout.h"
#include "video_core/amdgpu/tiling.h"
#include "video_core/renderer_vulkan/vk_common.h"
#include "video_core/texture_cache/image_shape.h"
#include "video_core/texture_cache/types.h"

namespace AmdGpu {
struct ColorBuffer;
struct DepthBuffer;
struct Image;
enum class ImageType : u64;
} // namespace AmdGpu

struct BufferAttributeGroup;

namespace Shader {
struct ImageResource;
}

namespace VideoCore {

using MipInfo = image_layout_level_t;
inline constexpr u32 MAX_MIPS = IMAGE_LAYOUT_LEVELS;

using ImageProperties = image_shape_props_t;

/// An image as the game's registers, a T# or its display describe it (image_shape.h)
struct ImageInfo : image_shape_t {
    ImageInfo() noexcept : image_shape_t{} {
        resources = {1, 1};
        meta_info.htile_clear_mask = -1;
    }
    ImageInfo(const BufferAttributeGroup& group, VAddr cpu_address) noexcept;
    /// Of a colour target, from its registers' words (targets.h)
    ImageInfo(const u32* colour_words, AmdGpu::CbDbExtent hint) noexcept;
    /// Of the depth target, from its registers' words
    ImageInfo(const u32* depth_words, u32 num_slices, VAddr htile_address, AmdGpu::CbDbExtent hint,
              bool write_buffer) noexcept;
    ImageInfo(const AmdGpu::Image& sharp, const Shader::ImageResource& desc) noexcept;

    bool IsTiled() const {
        return tile_mode != AMDGPU_TILE_DISPLAY_LINEAR_ALIGNED;
    }

    AmdGpu::ImageType Type() const {
        return static_cast<AmdGpu::ImageType>(image_type);
    }
};

} // namespace VideoCore
