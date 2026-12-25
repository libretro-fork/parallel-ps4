// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "common/assert.h"
#include "common/logging/log.h"
#include "core/emulator_settings.h"
#include "libretro/libretro_bridge.h"
#include "video_core/renderer_d3d12/d3d12_lent_images.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_output_images.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"

namespace Vulkan {

OutputImages::OutputImages(const Instance& instance_)
    : instance{instance_}, device{instance_.GetDevice()} {
    // Ten bits a channel, so a game that outputs ten (A2R10G10B10) reaches the frontend with
    // all of them: RetroArch draws from an image of any format. A frame read back for a
    // frontend that cannot share the images is narrowed to its XRGB8888 there, once
    // (vk_presenter.cpp). Eight bits where the device cannot draw to, blit from and sample
    // the ten-bit format, which Vulkan requires of every device.
    static constexpr VkFormatFeatureFlags2 Needed =
        VK_FORMAT_FEATURE_2_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_2_COLOR_ATTACHMENT_BLEND_BIT |
        VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_2_BLIT_SRC_BIT |
        VK_FORMAT_FEATURE_2_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_2_TRANSFER_DST_BIT;
    format = instance.IsFormatSupported(VK_FORMAT_A2B10G10R10_UNORM_PACK32, Needed)
                 ? VK_FORMAT_A2B10G10R10_UNORM_PACK32
                 : VK_FORMAT_B8G8R8A8_UNORM;
    // HDR10 is ten bits a channel, which Vulkan requires of every device; without them PQ
    // would not fit
    if (emu_settings_get_hdr_allowed() && format != VK_FORMAT_A2B10G10R10_UNORM_PACK32) {
        LOG_ERROR(Render_Vulkan, "HDR Output without ten-bit frames: the picture will be wrong");
    }
}

OutputImages::~OutputImages() {
    // The presenter has finished its schedulers before
    DestroySet(device, Take());
}

void OutputImages::DestroySet(VkDevice device, const Set& set) {
    for (u32 i = 0; i < set.count; ++i) {
        vkDestroyImageView(device, set.views[i], nullptr);
        vkDestroyImage(device, set.images[i], nullptr);
        vkFreeMemory(device, set.memory[i], nullptr);
        for (u32 kind = 0; kind < 2 && set.has_inputs; ++kind) {
            vkDestroyImageView(device, set.input_views[kind][i], nullptr);
            vkDestroyImage(device, set.input_images[kind][i], nullptr);
            vkFreeMemory(device, set.input_memory[kind][i], nullptr);
        }
    }
}

OutputImages::Set OutputImages::Take() {
    Set set{};
    set.count = count;
    for (u32 i = 0; i < count; ++i) {
        set.images[i] = images[i];
        set.views[i] = views[i];
        set.memory[i] = memory[i];
        images[i] = VK_NULL_HANDLE;
        views[i] = VK_NULL_HANDLE;
        memory[i] = VK_NULL_HANDLE;
        for (u32 kind = 0; kind < 2; ++kind) {
            set.input_images[kind][i] = input_images[kind][i];
            set.input_views[kind][i] = input_views[kind][i];
            set.input_memory[kind][i] = input_memory[kind][i];
            input_images[kind][i] = VK_NULL_HANDLE;
            input_views[kind][i] = VK_NULL_HANDLE;
            input_memory[kind][i] = VK_NULL_HANDLE;
        }
    }
    set.has_inputs = has_inputs;
    has_inputs = false;
    is_direct3d12 = false;
    count = 0;
    return set;
}

void OutputImages::Create(u32 width, u32 height, Scheduler& scheduler) {
    if (Libretro::GpuFramesActive() && count != 0) {
        // Shared with the frontend, which draws from them: kept, unless the picture is
        // another size now (the frontend's upscaler asks for one, or stops) and they can be
        // made and shared again
        if (extent.width == (width > 1 ? width : 1u) &&
            extent.height == (height > 1 ? height : 1u) &&
            (has_inputs || !Libretro::UpscalerPicture())) {
            return;
        }
        const int restart = Libretro::GpuFramesRestart();
        if (restart <= 0) {
            if (restart < 0) {
                Libretro::RetryGameSize();
            }
            return;
        }
    }

    // The images so far, destroyed once the GPU has drawn the last frame into them: the
    // frames already submitted go on without waiting
    if (count != 0) {
        // (kept apart from the operation, which has room for a few words: this happens when
        // the picture's size changes, not as frames are drawn)
        Set* const old = new Set(Take());
        scheduler.DeferOperation([device = device, old] {
            OutputImages::DestroySet(device, *old);
            delete old;
        });
    }

    extent = VkExtent2D{width > 1 ? width : 1u, height > 1 ? height : 1u};
    index = 0;
    // Handed to the frontend on the GPU where that can be done; otherwise each finished frame
    // is read back, as before.
    count = Libretro::GpuFrameImages();
    ASSERT_MSG(count <= MaxCount, "The frontend shares more images (%u) than are kept", count);
    // With Resolution: Default they are shared once the game's size is known
    if (Libretro::GameSizePending() || !CreateSharedImages()) {
        count = OffscreenCount;
        CreateOffscreenImages();
    }
    CreateViews();
}

void OutputImages::Acquire() {
    // An image the frontend is not showing, when it shows them itself.
    index = Libretro::GpuFramesActive() ? Libretro::AcquireImage(generation) : (index + 1) % count;
}

bool OutputImages::CreateImage(VkImage& image, VkDeviceMemory& image_memory,
                               const VkImageCreateInfo& image_ci, const void* allocate_next,
                               VkDeviceSize* out_size) {
    VkResult result = vkCreateImage(device, &image_ci, nullptr, &image);
    if (result != VK_SUCCESS) {
        LOG_WARNING(Render_Vulkan, "No image for the frames: %s", ResultName(result));
        return false;
    }
    VkMemoryRequirements requirements;
    vkGetImageMemoryRequirements(device, image, &requirements);
    if (memory_type == ~0u) {
        VkPhysicalDeviceMemoryProperties memory_properties;
        vkGetPhysicalDeviceMemoryProperties(instance.GetPhysicalDevice(), &memory_properties);
        for (u32 type = 0; type < memory_properties.memoryTypeCount; ++type) {
            if ((requirements.memoryTypeBits & (1u << type)) != 0 &&
                (memory_properties.memoryTypes[type].propertyFlags &
                 VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) != 0) {
                memory_type = type;
                break;
            }
        }
    }
    if (memory_type == ~0u || (requirements.memoryTypeBits & (1u << memory_type)) == 0) {
        LOG_WARNING(Render_Vulkan, "No device memory type for the frames' images");
        return false;
    }
    const VkMemoryAllocateInfo allocate_info = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .pNext = allocate_next,
        .allocationSize = requirements.size,
        .memoryTypeIndex = memory_type,
    };
    result = vkAllocateMemory(device, &allocate_info, nullptr, &image_memory);
    if (result != VK_SUCCESS) {
        LOG_WARNING(Render_Vulkan, "No memory for the frames' images: %s", ResultName(result));
        return false;
    }
    result = vkBindImageMemory(device, image, image_memory, 0);
    if (result != VK_SUCCESS) {
        LOG_WARNING(Render_Vulkan, "The frames' image memory could not be bound: %s",
                    ResultName(result));
        return false;
    }
    *out_size = requirements.size;
    return true;
}

bool OutputImages::CreateDirect3D12Images() {
#if defined(_WIN32)
    const VkImageUsageFlags usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                                    VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                    VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    const VkPhysicalDeviceExternalImageFormatInfo external_format_info = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO,
        .handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT,
    };
    const VkPhysicalDeviceImageFormatInfo2 format_info = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2,
        .pNext = &external_format_info,
        .format = format,
        .type = VK_IMAGE_TYPE_2D,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = usage,
    };
    VkExternalImageFormatProperties external_props = {
        .sType = VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES,
    };
    VkImageFormatProperties2 props = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2,
        .pNext = &external_props,
    };
    if (vkGetPhysicalDeviceImageFormatProperties2(instance.GetPhysicalDevice(), &format_info,
                                                  &props) != VK_SUCCESS ||
        !(external_props.externalMemoryProperties.externalMemoryFeatures &
          VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT)) {
        Libretro::GpuFramesFailed("the emulator's Vulkan device opens no images of Direct3D 12's");
        return false;
    }

    // The frontend's adapter, which this device was picked for (Instance::PickPhysicalDevice)
    u8 adapter[VK_LUID_SIZE]{};
    u64 handles[MaxCount]{};
    char why[128]{};
    const u32 dxgi_format = format == VK_FORMAT_A2B10G10R10_UNORM_PACK32
                                ? D3D12_LENT_FORMAT_R10G10B10A2
                                : D3D12_LENT_FORMAT_B8G8R8A8;
    if (!Libretro::FrontendAdapter(adapter) ||
        !d3d12_lent_images_create(adapter, extent.width, extent.height, count, dxgi_format, handles,
                                  why, sizeof(why))) {
        Libretro::GpuFramesFailed(why[0] ? why : "the frontend's adapter is not known");
        return false;
    }
    bool made = true;
    for (u32 i = 0; i < count && made; ++i) {
        const VkExternalMemoryImageCreateInfo external_info = {
            .sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO,
            .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT,
        };
        const VkImageCreateInfo image_ci = {
            .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
            .pNext = &external_info,
            .imageType = VK_IMAGE_TYPE_2D,
            .format = format,
            .extent = {extent.width, extent.height, 1},
            .mipLevels = 1,
            .arrayLayers = 1,
            .samples = VK_SAMPLE_COUNT_1_BIT,
            .tiling = VK_IMAGE_TILING_OPTIMAL,
            .usage = usage,
            .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
            .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
        };
        u64 imported = 0;
        made = vkCreateImage(device, &image_ci, nullptr, &images[i]) == VK_SUCCESS &&
               Libretro::ImportDirect3D12Image(device, reinterpret_cast<u64>(images[i]), handles[i],
                                               reinterpret_cast<void*>(vkGetDeviceProcAddr),
                                               &imported);
        memory[i] = reinterpret_cast<VkDeviceMemory>(imported);
    }
    // Sent: the handles stay open for the core, which duplicates them later
    if (made && Libretro::ShareImagesDirect3D12(handles, count, extent.width, extent.height,
                                                dxgi_format, adapter)) {
        is_direct3d12 = true;
        return true;
    }
    Libretro::GpuFramesFailed(made ? "the images for the frontend could not be sent"
                                   : "the emulator's Vulkan device could not open the images made "
                                     "for the frontend's Direct3D 12");
    for (u32 i = 0; i < count; ++i) {
        Libretro::CloseImageMemory(handles[i]);
    }
    // Made just now: the GPU has never seen them
    DestroySet(device, Take());
    return false;
#else
    return false;
#endif
}

bool OutputImages::CreateSharedImages() {
#if defined(__linux__) || defined(_WIN32)
    // When they are first made, and again when the picture's size changes while a game runs
    // (Create, GpuFramesRestart): each time a set of them is sent to the frontend.
    if (!Libretro::GpuFramesWanted() || Libretro::GpuFramesActive()) {
        return false;
    }
    if (!instance.IsExternalMemoryExportSupported()) {
        Libretro::GpuFramesFailed("the emulator's Vulkan device cannot export memory");
        return false;
    }
#if defined(_WIN32)
    if (Libretro::GpuFramesWantedDirect3D12()) {
        return CreateDirect3D12Images();
    }
#endif
    const VkPhysicalDevice physical_device = instance.GetPhysicalDevice();
#if defined(_WIN32)
    const VkExternalMemoryHandleTypeFlagBits handle_type =
        VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT;
#else
    const VkExternalMemoryHandleTypeFlagBits handle_type =
        VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
#endif
    // The frontend makes the same images on this memory (libretro/gpu_frames.cpp, Import):
    // what is set here is what it is told.
    const VkImageUsageFlags usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                                    VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                    VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    {
        // Images of this format can be exported: else they are read back, as when sharing fails
        const VkPhysicalDeviceExternalImageFormatInfo external_format_info = {
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO,
            .handleType = handle_type,
        };
        const VkPhysicalDeviceImageFormatInfo2 format_info = {
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2,
            .pNext = &external_format_info,
            .format = format,
            .type = VK_IMAGE_TYPE_2D,
            .tiling = VK_IMAGE_TILING_OPTIMAL,
            .usage = usage,
        };
        VkExternalImageFormatProperties external_props = {
            .sType = VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES,
        };
        VkImageFormatProperties2 props = {
            .sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2,
            .pNext = &external_props,
        };
        const VkResult result =
            vkGetPhysicalDeviceImageFormatProperties2(physical_device, &format_info, &props);
        if (result != VK_SUCCESS ||
            !(external_props.externalMemoryProperties.externalMemoryFeatures &
              VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT)) {
            Libretro::GpuFramesFailed("the emulator's images cannot be exported in their format");
            return false;
        }
    }

    // The pictures', then, when the set has them, the depth images' and the motion images'
    u64 handles[3 * MaxCount]{};
    u64 sizes[3 * MaxCount]{};
    u32 num_handles = 0;
    u32 num_input_handles = 0;
    bool made = true;
    for (u32 i = 0; i < count && made; ++i) {
        const VkExternalMemoryImageCreateInfo external_info = {
            .sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO,
            .handleTypes = static_cast<VkExternalMemoryHandleTypeFlags>(handle_type),
        };
        const VkImageCreateInfo image_ci = {
            .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
            .pNext = &external_info,
            .imageType = VK_IMAGE_TYPE_2D,
            .format = format,
            .extent = {extent.width, extent.height, 1},
            .mipLevels = 1,
            .arrayLayers = 1,
            .samples = VK_SAMPLE_COUNT_1_BIT,
            .tiling = VK_IMAGE_TILING_OPTIMAL,
            .usage = usage,
            .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
            .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
        };
        const VkExportMemoryAllocateInfo export_info = {
            .sType = VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO,
            .handleTypes = static_cast<VkExternalMemoryHandleTypeFlags>(handle_type),
        };
        VkDeviceSize size = 0;
        made = CreateImage(images[i], memory[i], image_ci, &export_info, &size);
        if (made) {
            made = Libretro::ExportImageMemory(device, reinterpret_cast<u64>(memory[i]),
                                               reinterpret_cast<void*>(vkGetDeviceProcAddr),
                                               handles[num_handles]);
            if (made) {
                sizes[num_handles++] = size;
            } else {
                LOG_WARNING(Render_Vulkan, "The frontend's images could not be exported");
            }
        }
    }

    // While frames are made for the frontend's temporal upscaler: a depth image and an image
    // of motion vectors for each picture, shared the same way. A device that will not make
    // them shareable shares the pictures alone, and the frames are shown without upscaling.
    bool inputs = made && Libretro::UpscalerPicture();
    const VkImageUsageFlags inputs_usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                                           VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                                           VK_IMAGE_USAGE_SAMPLED_BIT;
    for (u32 kind = 0; kind < 2 && inputs; ++kind) {
        for (u32 i = 0; i < count && inputs; ++i) {
            const VkExternalMemoryImageCreateInfo external_info = {
                .sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO,
                .handleTypes = static_cast<VkExternalMemoryHandleTypeFlags>(handle_type),
            };
            const VkImageCreateInfo image_ci = {
                .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                .pNext = &external_info,
                .imageType = VK_IMAGE_TYPE_2D,
                .format = kind == 0 ? DepthFormat : MotionFormat,
                .extent = {extent.width, extent.height, 1},
                .mipLevels = 1,
                .arrayLayers = 1,
                .samples = VK_SAMPLE_COUNT_1_BIT,
                .tiling = VK_IMAGE_TILING_OPTIMAL,
                .usage = inputs_usage,
                .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
                .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
            };
            const VkExportMemoryAllocateInfo export_info = {
                .sType = VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO,
                .handleTypes = static_cast<VkExternalMemoryHandleTypeFlags>(handle_type),
            };
            VkDeviceSize size = 0;
            inputs =
                CreateImage(input_images[kind][i], input_memory[kind][i], image_ci, &export_info,
                            &size) &&
                Libretro::ExportImageMemory(device, reinterpret_cast<u64>(input_memory[kind][i]),
                                            reinterpret_cast<void*>(vkGetDeviceProcAddr),
                                            handles[count + num_input_handles]);
            if (inputs) {
                sizes[count + num_input_handles++] = size;
            }
        }
    }
    if (made && !inputs) {
        if (Libretro::UpscalerPicture()) {
            // Nothing to feed an upscaler with: frames are not to be made for one
            Libretro::UpscalerReady(false);
        }
        // None, or not all of them: the pictures alone
        for (u32 i = 0; i < num_input_handles; ++i) {
            Libretro::CloseImageMemory(handles[count + i]);
        }
        num_input_handles = 0;
        for (u32 kind = 0; kind < 2; ++kind) {
            for (u32 i = 0; i < count; ++i) {
                if (input_images[kind][i] != VK_NULL_HANDLE) {
                    vkDestroyImage(device, input_images[kind][i], nullptr);
                    input_images[kind][i] = VK_NULL_HANDLE;
                }
                if (input_memory[kind][i] != VK_NULL_HANDLE) {
                    vkFreeMemory(device, input_memory[kind][i], nullptr);
                    input_memory[kind][i] = VK_NULL_HANDLE;
                }
            }
        }
    }
    has_inputs = inputs;

    if (made) {
        if (inputs) {
            Libretro::ShareImageInputs(static_cast<u32>(DepthFormat),
                                       static_cast<u32>(MotionFormat),
                                       static_cast<u32>(inputs_usage));
        }
        VkPhysicalDeviceIDProperties ids = {
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES,
        };
        VkPhysicalDeviceProperties2 properties = {
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,
            .pNext = &ids,
        };
        vkGetPhysicalDeviceProperties2(physical_device, &properties);
        made = Libretro::ShareImages(handles, count, extent.width, extent.height,
                                     static_cast<u32>(format), static_cast<u32>(usage), memory_type,
                                     sizes, ids.deviceUUID, ids.driverUUID);
    }
    if (!made) {
        Libretro::GpuFramesFailed("the images for the frontend could not be made or sent");
        for (u32 i = 0; i < num_handles; ++i) {
            Libretro::CloseImageMemory(handles[i]);
        }
        for (u32 i = 0; i < num_input_handles; ++i) {
            Libretro::CloseImageMemory(handles[count + i]);
        }
        // Made just now: the GPU has never seen them
        DestroySet(device, Take());
        memory_type = ~0u;
        return false;
    }
#if !defined(_WIN32)
    // Sent: the frontend's process has its own copies of them now. On Windows the core
    // duplicates them from this process later, so they stay open.
    for (u32 i = 0; i < num_handles; ++i) {
        Libretro::CloseImageMemory(handles[i]);
    }
    for (u32 i = 0; i < num_input_handles; ++i) {
        Libretro::CloseImageMemory(handles[count + i]);
    }
#endif
    return true;
#else
    return false;
#endif
}

void OutputImages::CreateOffscreenImages() {
    const VkImageCreateInfo image_ci = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .imageType = VK_IMAGE_TYPE_2D,
        .format = format,
        .extent = {extent.width, extent.height, 1},
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                 VK_IMAGE_USAGE_TRANSFER_DST_BIT,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
    };
    for (u32 i = 0; i < count; ++i) {
        VkDeviceSize size = 0;
        const bool made = CreateImage(images[i], memory[i], image_ci, nullptr, &size);
        ASSERT_MSG(made, "No offscreen image for the frames");
    }
}

void OutputImages::CreateViews() {
    const VkDevice vk_device{device};
    for (u32 i = 0; i < count; ++i) {
        const VkImageViewCreateInfo view_ci = {
            .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
            .image = images[i],
            .viewType = VK_IMAGE_VIEW_TYPE_2D,
            .format = format,
            .subresourceRange =
                {
                    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                    .levelCount = 1,
                    .layerCount = 1,
                },
        };
        const VkResult result = vkCreateImageView(device, &view_ci, nullptr, &views[i]);
        ASSERT_MSG(result == VK_SUCCESS, "Failed to create image view: %s", ResultName(result));
        SetObjectName(vk_device, images[i], "Output Image %u", i);
        SetObjectName(vk_device, views[i], "Output ImageView %u", i);
        for (u32 kind = 0; kind < 2 && has_inputs; ++kind) {
            const VkImageViewCreateInfo input_view_ci = {
                .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                .image = input_images[kind][i],
                .viewType = VK_IMAGE_VIEW_TYPE_2D,
                .format = kind == 0 ? DepthFormat : MotionFormat,
                .subresourceRange =
                    {
                        .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                        .levelCount = 1,
                        .layerCount = 1,
                    },
            };
            const VkResult input_result =
                vkCreateImageView(device, &input_view_ci, nullptr, &input_views[kind][i]);
            ASSERT_MSG(input_result == VK_SUCCESS, "Failed to create image view: %s",
                       ResultName(input_result));
            SetObjectName(vk_device, input_images[kind][i],
                          kind == 0 ? "Output Depth %u" : "Output Motion %u", i);
        }
    }
}

} // namespace Vulkan
