// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <string.h>

#include "common/logging/log.h"
#include "shader_recompiler/resource.h"
#include "video_core/amdgpu/regs_color.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/texture_cache/image.h"
#include "video_core/texture_cache/image_view.h"

#include "common/enum_names.h"

namespace VideoCore {

ImageViewInfo::ImageViewInfo(const AmdGpu::Image& image,
                             const Shader::ImageResource& desc) noexcept {
    u32 words[sizeof(image) / sizeof(u32)];
    memcpy(words, &image, sizeof(words));
    view_shape_of_texture(this, words, &desc);
}

ImageViewInfo::ImageViewInfo(const AmdGpu::ColorBuffer& col_buffer) noexcept {
    view_shape_of_colour(this, col_buffer.Words());
}

ImageViewInfo::ImageViewInfo(const AmdGpu::DepthBuffer& depth_buffer, AmdGpu::DepthView view,
                             AmdGpu::DepthControl ctl) noexcept {
    u32 slices;
    static_assert(sizeof(slices) == sizeof(view));
    memcpy(&slices, &view, sizeof(slices));
    view_shape_of_depth(this, depth_buffer.Words(), slices, ctl.depth_write_enable);
}

ImageView::ImageView(const Vulkan::Instance& instance, const ImageViewInfo& info_,
                     const Image& image)
    : info{info_} {
    const view_shape_image_t shown = {
        .usage = static_cast<VkImageUsageFlags>(image.usage_flags),
        .aspect = static_cast<VkImageAspectFlags>(image.aspect_mask),
        .pixel_format = image.info.pixel_format,
    };
    view_shape_ask_t ask;
    view_shape_ask(&info, &shown, instance.IsImageViewMinLodSupported(), &ask);
    ask.create.image = static_cast<VkImage>(image.GetImage());
    ask.create.format = instance.GetSupportedFormat(ask.create.format,
                                                    VkFormatFeatureFlags2{image.format_features});
    if (!view_shape_goes_with(&info, image.info.image_type)) {
        LOG_ERROR(Render_Vulkan, "image view type %s is incompatible with image type %s",
                  enum_name(&enum_names_AmdGpu_ImageType, info.view_type),
                  enum_name(&enum_names_AmdGpu_ImageType, image.info.image_type));
    }

    device = instance.GetDevice();
    const VkResult view_result = vkCreateImageView(device, &ask.create, nullptr, &image_view);
    ASSERT_MSG(view_result == VK_SUCCESS, "Failed to create image view: %s",
               Vulkan::ResultName(view_result));

    const VkImageAspectFlags aspect = ask.create.subresourceRange.aspectMask;
    const char* const view_aspect = (aspect & VK_IMAGE_ASPECT_DEPTH_BIT)     ? "Depth"
                                    : (aspect & VK_IMAGE_ASPECT_STENCIL_BIT) ? "Stencil"
                                                                             : "Color";
    Vulkan::SetObjectName(
        instance.GetDevice(), Handle(), "ImageView %ux%ux%u 0x%" PRIxPTR ":0x%x %d:%d %d:%d (%s)",
        image.info.size.width, image.info.size.height, image.info.size.depth,
        image.info.guest_address, image.info.guest_size, info.range.base.level,
        info.range.base.level + info.range.extent.levels - 1, info.range.base.layer,
        info.range.base.layer + info.range.extent.layers - 1, view_aspect);
}

ImageView::~ImageView() {
    if (image_view != VK_NULL_HANDLE) {
        vkDestroyImageView(device, image_view, nullptr);
    }
}

ImageView::ImageView(ImageView&& other) noexcept
    : info{other.info}, device{other.device}, image_view{other.image_view} {
    other.image_view = VK_NULL_HANDLE;
}

ImageView& ImageView::operator=(ImageView&& other) noexcept {
    if (this != &other) {
        if (image_view != VK_NULL_HANDLE) {
            vkDestroyImageView(device, image_view, nullptr);
        }
        info = other.info;
        device = other.device;
        image_view = other.image_view;
        other.image_view = VK_NULL_HANDLE;
    }
    return *this;
}

} // namespace VideoCore
