// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <retro_atomic.h>

#include "common/assert.h"
#include "video_core/renderer_vulkan/liverpool_vk.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_memory.h"
#include "video_core/renderer_vulkan/vk_runtime.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/texture_cache/image.h"
#include "video_core/texture_cache/image_ask.h"

namespace VideoCore {

using namespace Vulkan;

Common::IncrementalIdProvider<u64> Image::global_image_uid{};

UniqueImage::~UniqueImage() {
    if (image) {
        allocator->DestroyImage(image, allocation);
    }
}

void UniqueImage::Destroy() {
    if (image) {
        allocator->DestroyImage(image, allocation);
        image = VkImage{};
        allocation = {};
    }
}

void UniqueImage::Create(const VkImageCreateInfo& image_ci) {
    this->image_ci = image_ci;
    ASSERT(!image);
    VkResult result = allocator->CreateImage(image_ci, true, image, allocation);
    if (result == VK_ERROR_OUT_OF_DEVICE_MEMORY) {
        LOG_WARNING(Render_Vulkan, "Allocating image of %ux%ux%u over budget.",
                    image_ci.extent.width, image_ci.extent.height, image_ci.extent.depth);
        result = allocator->CreateImage(image_ci, false, image, allocation);
    }
    ASSERT_MSG(result == VK_SUCCESS, "Failed allocating image with error %s",
               Vulkan::ResultName(result));
    size_bytes = allocation->size;
}

Image::Image(const Vulkan::Instance& instance, Vulkan::Runtime& runtime_,
             Common::SlotVector<ImageView>& slot_image_views_, const ImageInfo& info_,
             u32 scale_num_, u32 scale_den_)
    : runtime{&runtime_}, slot_image_views{&slot_image_views_}, info{info_},
      scale_num{scale_num_}, scale_den{scale_den_} {
    image_watch_init(&watch, info.guest_address, info.guest_size);
    if (info.pixel_format == VK_FORMAT_UNDEFINED) {
        return;
    }

    image_uid = global_image_uid.Next();
    const image_ask_device_t device = {
        .has_feedback_loops = instance.IsAttachmentFeedbackLoopLayoutSupported(),
        .has_written_samples = instance.IsMultisampleStorageImageSupported(),
        .has_volume_slices = instance.Is2dViewOf3dSupported(),
        .has_block_texels = instance.IsBlockTexelViewSupported(),
        .has_sample_places = instance.SampleLocationGrid(info.num_samples) != 0,
    };
    const Extent3D host_size = HostSize();
    VkImageCreateInfo image_ci;
    image_ask(&info, &host_size, &device, &image_ci);
    usage_flags = image_ci.usage;
    format_features = image_ask_features(usage_flags);
    aspect_mask = image_ask_aspect(&info);
    image_ci.format =
        instance.GetSupportedFormat(info.pixel_format, VkFormatFeatureFlags2{format_features});

    VkPhysicalDeviceImageFormatInfo2 format_info{};
    format_info.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2;
    format_info.format = image_ci.format;
    format_info.type = image_ci.imageType;
    format_info.tiling = image_ci.tiling;
    format_info.usage = image_ci.usage;
    format_info.flags = image_ci.flags;
    VkImageFormatProperties2 image_format_properties{};
    image_format_properties.sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2;
    const VkResult format_result = vkGetPhysicalDeviceImageFormatProperties2(
        instance.GetPhysicalDevice(), &format_info, &image_format_properties);
    if (format_result == VK_ERROR_FORMAT_NOT_SUPPORTED) {
        LOG_ERROR(Render_Vulkan,
                  "image format %d type %d is not supported (flags 0x%x, usage 0x%x)",
                  static_cast<int>(image_ci.format), static_cast<int>(image_ci.imageType),
                  static_cast<unsigned>(image_ci.flags), static_cast<unsigned>(image_ci.usage));
    }
    supported_samples = format_result == VK_SUCCESS
                            ? image_format_properties.imageFormatProperties.sampleCounts
                            : VK_SAMPLE_COUNT_1_BIT;
    image_ci.samples = liverpool_vk_samples(info.num_samples, supported_samples);

    backing = &backing_images.emplace_back();
    backing->num_samples = info.num_samples;
    backing->image = UniqueImage{instance.GetDevice(), instance.GetAllocator()};
    backing->image.Create(image_ci);

    Vulkan::SetObjectName(
        instance.GetDevice(), GetImage(),
        "Image %ux%ux%u %s format %d 0x%" PRIx64 ":0x%x L:%u M:%u S:%u", info.size.width,
        info.size.height, info.size.depth, amdgpu_tile_mode_name(info.tile_mode),
        static_cast<int>(info.pixel_format), info.guest_address, info.guest_size,
        static_cast<unsigned>(info.resources.layers), static_cast<unsigned>(info.resources.levels),
        static_cast<unsigned>(info.num_samples));
}

Image::~Image() {
    image_watch_free(&watch);
}

ImageView& Image::FindView(const ImageViewInfo& view_info, bool ensure_guest_samples) {
    if (ensure_guest_samples && backing->num_samples > 1 != info.num_samples > 1) {
        runtime->SetBackingSamples(this, info.num_samples);
    }
    const Common::SmallVector<ImageViewInfo, 2>& view_infos = backing->image_view_infos;
    for (size_t i = 0; i < view_infos.size(); ++i) {
        if (view_infos[i] == view_info) {
            return (*slot_image_views)[backing->image_view_ids[i]];
        }
    }
    const ImageViewId view_id = slot_image_views->Insert(runtime->GetInstance(), view_info, *this);
    backing->image_view_infos.emplace_back(view_info);
    backing->image_view_ids.emplace_back(view_id);
    return (*slot_image_views)[view_id];
}

void Image::GetBarriers(Barriers& barriers, VkImageLayout dst_layout, VkAccessFlags2 dst_mask,
                        VkPipelineStageFlags2 dst_stage, const view_shape_range_t* subres_range) {
    // A volume has no layers: the layers of a range are its slices (a target drawn into
    // through a view of the slices as layers), which are all in the one subresource of
    // the level
    view_shape_range_t volume_range;
    if (subres_range && info.props.is_volume) {
        volume_range = *subres_range;
        volume_range.base.layer = 0;
        volume_range.extent.layers = 1;
        subres_range = &volume_range;
    }
    const image_state_t next = {
        .pl_stage = dst_stage,
        .access_mask = dst_mask,
        .layout = dst_layout,
    };
    if (image_states_is_ready(&backing->states, &info.resources, subres_range, &next)) {
        return;
    }
    const size_t before = barriers.size();
    barriers.resize(before + image_states_most(&backing->states, &info.resources, subres_range));
    int is_cut = 0;
    const u32 count = image_states_next(&backing->states, &info.resources, subres_range, &next,
                                        barriers.data() + before, &is_cut);
    barriers.resize(before + count);
    for (size_t i = before; i < before + count; ++i) {
        barriers[i].image = GetImage();
        barriers[i].subresourceRange.aspectMask = aspect_mask;
    }
    if (is_cut) [[unlikely]] {
        static retro_atomic_int_t said{0};
        if (retro_atomic_exchange_int(&said, 1) == 0) {
            LOG_WARNING(Render_Vulkan,
                        "Image 0x%" PRIx64 " (%u levels, %u layers): a transition of %u levels "
                        "from %u, %u layers from %u cut to it (said once)",
                        info.guest_address, static_cast<unsigned>(info.resources.levels),
                        static_cast<unsigned>(info.resources.layers),
                        static_cast<unsigned>(subres_range->extent.levels),
                        static_cast<unsigned>(subres_range->base.level),
                        static_cast<unsigned>(subres_range->extent.layers),
                        static_cast<unsigned>(subres_range->base.layer));
        }
    }
}

} // namespace VideoCore
