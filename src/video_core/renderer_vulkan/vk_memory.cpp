// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "common/assert.h"
#include "video_core/renderer_vulkan/vk_memory.h"

namespace Vulkan {

MemoryAllocator::MemoryAllocator(VkPhysicalDevice physical_device, VkDevice device,
                                 const VkPhysicalDeviceMemoryProperties& memory,
                                 const VkPhysicalDeviceLimits& limits, bool device_address,
                                 bool memory_budget) {
    vk_heap_info_t info{};
    info.physical_device = physical_device;
    info.device = device;
    info.memory = memory;
    info.buffer_image_granularity = limits.bufferImageGranularity;
    info.non_coherent_atom_size = limits.nonCoherentAtomSize;
    info.device_address = device_address;
    // The symbol wrapper's entry points
    info.fns.allocate_memory = vkAllocateMemory;
    info.fns.free_memory = vkFreeMemory;
    info.fns.map_memory = vkMapMemory;
    info.fns.unmap_memory = vkUnmapMemory;
    info.fns.flush_ranges = vkFlushMappedMemoryRanges;
    info.fns.invalidate_ranges = vkInvalidateMappedMemoryRanges;
    info.fns.get_memory_properties2 =
        memory_budget ? vkGetPhysicalDeviceMemoryProperties2 : nullptr;
    vk_allocator_fns_t fns;
    fns.create_image = vkCreateImage;
    fns.destroy_image = vkDestroyImage;
    fns.image_requirements = vkGetImageMemoryRequirements2;
    fns.bind_image = vkBindImageMemory;
    fns.create_buffer = vkCreateBuffer;
    fns.destroy_buffer = vkDestroyBuffer;
    fns.buffer_requirements = vkGetBufferMemoryRequirements2;
    fns.bind_buffer = vkBindBufferMemory;
    const int made = vk_allocator_init(&allocator, &info, &fns);
    ASSERT_MSG(made, "Failed to create the Vulkan memory heap");
}

MemoryAllocator::~MemoryAllocator() {
    vk_allocator_free(&allocator);
}

} // namespace Vulkan
