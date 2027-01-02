// SPDX-FileCopyrightText: Copyright 2020 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_semaphore.h"

#include "common/assert.h"

namespace Vulkan {

Semaphore::Semaphore(const Instance& instance_) : instance{instance_} {
    vk_timeline_fns_t fns;
    fns.create = vkCreateSemaphore;
    fns.destroy = vkDestroySemaphore;
    fns.counter = vkGetSemaphoreCounterValue;
    fns.wait = vkWaitSemaphores;
    const VkResult result = vk_timeline_init(&timeline, &fns, instance_.GetDevice());
    ASSERT_MSG(result == VK_SUCCESS, "Failed to create master semaphore: %s", ResultName(result));
}

Semaphore::~Semaphore() {
    vk_timeline_free(&timeline);
}

void Semaphore::Check(VkResult result, const char* what) const {
    if (result == VK_ERROR_DEVICE_LOST) {
        // Every wait gives this at once from now on, and none ever ends
        instance.ReportDeviceLost();
    }
    ASSERT_MSG(result == VK_SUCCESS, "%s: %s", what, ResultName(result));
}

void Semaphore::Refresh() {
    Check(vk_timeline_refresh(&timeline), "Failed to get master semaphore value");
}

void Semaphore::Wait(u64 tick) {
    Check(vk_timeline_wait(&timeline, tick), "Failed waiting for the GPU");
}

} // namespace Vulkan
