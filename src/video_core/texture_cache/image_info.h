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
        Begin();
    }
    ImageInfo(const BufferAttributeGroup& group, VAddr cpu_address) noexcept;
    ImageInfo(const AmdGpu::ColorBuffer& buffer, AmdGpu::CbDbExtent hint) noexcept;
    ImageInfo(const AmdGpu::DepthBuffer& buffer, u32 num_slices, VAddr htile_address,
              AmdGpu::CbDbExtent hint, bool write_buffer = false) noexcept;
    ImageInfo(const AmdGpu::Image& sharp, const Shader::ImageResource& desc) noexcept;

    bool IsTiled() const {
        return tile_mode != AMDGPU_TILE_DISPLAY_LINEAR_ALIGNED;
    }

    AmdGpu::ImageType Type() const {
        return static_cast<AmdGpu::ImageType>(image_type);
    }

private:
    /// What none of the constructors but a few sets
    void Begin() noexcept {
        resources = {1, 1};
        meta_info = {0, 0, 0, -1};
        micro_tiled_mips = 0;
        bank_swizzle = 0;
        alt_tile = 0;
        stencil_addr = 0;
        stencil_size = 0;
    }
};

} // namespace VideoCore
