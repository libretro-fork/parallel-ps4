// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "common/types.h"
#include "video_core/renderer_vulkan/vk_common.h"
#include "video_core/renderer_vulkan/vk_pools.h"

namespace Vulkan {

class Instance;
class Semaphore;

/// Command buffers the GPU gives back by reaching a tick (vk_pools.h)
class CommandPool final {
public:
    explicit CommandPool(const Instance& instance, Semaphore* work_semaphore);
    ~CommandPool();

    CommandPool(const CommandPool&) = delete;
    CommandPool& operator=(const CommandPool&) = delete;

    VkCommandBuffer Commit();

private:
    const Instance& instance;
    Semaphore* work_semaphore;
    vk_command_pool_t pool;
};

/// Descriptor sets for the pipelines that do not push theirs (vk_pools.h)
class DescriptorHeap final {
public:
    DescriptorHeap(const DescriptorHeap&) = delete;
    DescriptorHeap& operator=(const DescriptorHeap&) = delete;

    /// @pool_sizes must outlive the heap
    explicit DescriptorHeap(const Instance& instance, Semaphore* work_semaphore,
                            const VkDescriptorPoolSize* pool_sizes, u32 num_pool_sizes,
                            u32 descriptor_heap_count = 1024);
    ~DescriptorHeap();

    VkDescriptorSet Commit(VkDescriptorSetLayout set_layout);

private:
    Semaphore* work_semaphore;
    vk_descriptor_heap_t heap;
};

} // namespace Vulkan
