// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "common/types.h"
#include "video_core/renderer_vulkan/vk_allocator.h"
#include "video_core/renderer_vulkan/vk_common.h"

namespace Vulkan {

/// A piece of device memory handed out by the MemoryAllocator: its memory, offset, size,
/// mapped pointer and property flags are read off it directly while it lives.
using MemoryAllocation = vk_heap_alloc_t*;

/// What a buffer's memory is for (vk_allocator.h)
enum class MemoryUsage : u8 {
    DeviceLocal = VK_ALLOCATOR_DEVICE_LOCAL, ///< Device local, never mapped
    Upload = VK_ALLOCATOR_UPLOAD, ///< Mapped, written by the host in order; host memory preferred
    Download =
        VK_ALLOCATOR_DOWNLOAD,    ///< Mapped, read back by the host; cached host memory preferred
    Stream = VK_ALLOCATOR_STREAM, ///< Mapped, written by the host in order; device local preferred
};

/// The renderer's device memory, and the images and buffers made with it (vk_allocator.h):
/// images and buffers are created and bound on the thread that asks, and only the taking and
/// giving back of memory is serialized.
class MemoryAllocator {
public:
    MemoryAllocator(VkPhysicalDevice physical_device, VkDevice device,
                    const VkPhysicalDeviceMemoryProperties& memory,
                    const VkPhysicalDeviceLimits& limits, bool device_address, bool memory_budget);
    ~MemoryAllocator();

    MemoryAllocator(const MemoryAllocator&) = delete;
    MemoryAllocator& operator=(const MemoryAllocator&) = delete;

    /// Creates an image with device local memory bound. Over the heap's budget it fails with
    /// eErrorOutOfDeviceMemory unless !@within_budget.
    VkResult CreateImage(const VkImageCreateInfo& image_ci, bool within_budget, VkImage& image,
                         MemoryAllocation& allocation) {
        return vk_allocator_image(&allocator, &image_ci, within_budget, &image, &allocation);
    }

    /// Creates a buffer with memory for @usage bound; @dedicated gives it memory of its own.
    VkResult CreateBuffer(const VkBufferCreateInfo& buffer_ci, MemoryUsage usage, bool dedicated,
                          bool within_budget, VkBuffer& buffer, MemoryAllocation& allocation) {
        return vk_allocator_buffer(&allocator, &buffer_ci,
                                   static_cast<vk_allocator_usage>(static_cast<u8>(usage)),
                                   dedicated, within_budget, &buffer, &allocation);
    }

    void DestroyImage(VkImage image, MemoryAllocation allocation) {
        vk_allocator_image_destroy(&allocator, image, allocation);
    }

    /// The bytes that are free in the blocks taken of a memory heap
    u64 Slack(u32 heap_index) {
        return vk_allocator_slack(&allocator, heap_index);
    }

    void DestroyBuffer(VkBuffer buffer, MemoryAllocation allocation) {
        vk_allocator_buffer_destroy(&allocator, buffer, allocation);
    }

    /// For noncoherent memory; nothing to do for coherent memory. From any thread.
    void Flush(MemoryAllocation allocation, u64 offset, u64 size) const {
        vk_heap_flush(allocator.heap, allocation, offset, size);
    }
    void Invalidate(MemoryAllocation allocation, u64 offset, u64 size) const {
        vk_heap_invalidate(allocator.heap, allocation, offset, size);
    }

private:
    vk_allocator_t allocator;
};

} // namespace Vulkan
