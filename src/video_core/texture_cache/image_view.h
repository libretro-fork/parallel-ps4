// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "video_core/amdgpu/regs_depth.h"
#include "video_core/amdgpu/resource.h"
#include "video_core/renderer_vulkan/vk_common.h"
#include "video_core/texture_cache/types.h"
#include "video_core/texture_cache/view_shape.h"

namespace AmdGpu {
struct ColorBuffer;
}

namespace Shader {
struct ImageResource;
}

namespace Vulkan {
class Instance;
class Scheduler;
} // namespace Vulkan

namespace VideoCore {

/// How an image is looked at (view_shape.h)
struct ImageViewInfo : view_shape_t {
    ImageViewInfo() noexcept {
        view_shape_init(this);
    }
    ImageViewInfo(const AmdGpu::Image& image, const Shader::ImageResource& desc) noexcept;
    /// Of a colour target, from its registers' words (targets.h)
    explicit ImageViewInfo(const u32* colour_words) noexcept;
    /// Of the depth target, from its registers' words and DB_DEPTH_VIEW's
    ImageViewInfo(const u32* depth_words, u32 depth_view, bool writes_depth) noexcept;

    bool operator==(const ImageViewInfo& other) const noexcept {
        return view_shape_same(this, &other) != 0;
    }
};
static_assert(sizeof(ImageViewInfo) == sizeof(view_shape_t));

struct Image;

struct ImageView {
    ImageView(const Vulkan::Instance& instance, const ImageViewInfo& info, const Image& image);
    ~ImageView();

    ImageView(const ImageView&) = delete;
    ImageView& operator=(const ImageView&) = delete;

    ImageView(ImageView&& other) noexcept;
    ImageView& operator=(ImageView&& other) noexcept;

    VkImageView Handle() const noexcept {
        return image_view;
    }

    ImageViewInfo info;

private:
    VkDevice device{VK_NULL_HANDLE};
    VkImageView image_view{VK_NULL_HANDLE};
};

} // namespace VideoCore
