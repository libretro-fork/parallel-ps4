// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "common/assert.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_resource_pool.h"
#include "video_core/renderer_vulkan/vk_semaphore.h"

namespace Vulkan {

CommandPool::CommandPool(const Instance& instance_, Semaphore* work_semaphore_)
    : instance{instance_}, work_semaphore{work_semaphore_} {
    vk_command_pool_fns_t fns;
    fns.create = vkCreateCommandPool;
    fns.destroy = vkDestroyCommandPool;
    fns.allocate = vkAllocateCommandBuffers;
    const VkResult result =
        vk_command_pool_init(&pool, &fns, instance.GetDevice(), work_semaphore->Timeline(),
                             instance.GetGraphicsQueueFamilyIndex());
    ASSERT_MSG(result == VK_SUCCESS, "Failed to create command pool: %s", ResultName(result));
    SetObjectName(instance.GetDevice(), pool.pool, "CommandPool");
}

CommandPool::~CommandPool() {
    vk_command_pool_free(&pool);
}

VkCommandBuffer CommandPool::Commit() {
    const size_t had = pool.ticks.count;
    VkResult result = VK_SUCCESS;
    const VkCommandBuffer cmdbuf = vk_command_pool_take(&pool, &result);
    if (cmdbuf == VK_NULL_HANDLE) {
        work_semaphore->Check(result, "Failed to get a command buffer");
    }
    // The ones made just now, named for a debugger
    for (size_t i = had; i < pool.ticks.count; ++i) {
        SetObjectName(instance.GetDevice(), pool.buffers[i], "CommandPool: Command Buffer %zu", i);
    }
    return cmdbuf;
}

DescriptorHeap::DescriptorHeap(const Instance& instance, Semaphore* work_semaphore_,
                               const VkDescriptorPoolSize* pool_sizes, u32 num_pool_sizes,
                               u32 descriptor_heap_count)
    : work_semaphore{work_semaphore_} {
    vk_descriptor_heap_fns_t fns;
    fns.create = vkCreateDescriptorPool;
    fns.destroy = vkDestroyDescriptorPool;
    fns.reset = vkResetDescriptorPool;
    fns.allocate = vkAllocateDescriptorSets;
    const VkResult result =
        vk_descriptor_heap_init(&heap, &fns, instance.GetDevice(), work_semaphore->Timeline(),
                                pool_sizes, num_pool_sizes, descriptor_heap_count);
    ASSERT_MSG(result == VK_SUCCESS, "Failed to create descriptor pool: %s", ResultName(result));
}

DescriptorHeap::~DescriptorHeap() {
    work_semaphore->Check(vk_descriptor_heap_free(&heap), "Failed waiting for the GPU");
}

VkDescriptorSet DescriptorHeap::Commit(VkDescriptorSetLayout set_layout) {
    VkResult result = VK_SUCCESS;
    const VkDescriptorSet set = vk_descriptor_heap_take(&heap, set_layout, &result);
    ASSERT_MSG(result == VK_SUCCESS, "Unexpected error during descriptor set allocation: %s",
               ResultName(result));
    return set;
}

} // namespace Vulkan
