/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <string.h>

#include "video_core/renderer_vulkan/vk_timeline.h"

/* As long as Vulkan waits at once */
#define TIMELINE_WAIT_FOREVER (~(uint64_t)0)

VkResult vk_timeline_init(vk_timeline_t* timeline, const vk_timeline_fns_t* fns, VkDevice device) {
    VkSemaphoreTypeCreateInfo type_info;
    VkSemaphoreCreateInfo info;

    timeline->fns = *fns;
    timeline->device = device;
    timeline->semaphore = VK_NULL_HANDLE;
    retro_atomic_store_release_64(&timeline->gpu_tick, 0);
    retro_atomic_store_release_64(&timeline->current_tick, 1);

    memset(&type_info, 0, sizeof(type_info));
    type_info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO;
    type_info.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    type_info.initialValue = 0;
    memset(&info, 0, sizeof(info));
    info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    info.pNext = &type_info;
    return fns->create(device, &info, 0, &timeline->semaphore);
}

void vk_timeline_free(vk_timeline_t* timeline) {
    if (timeline->semaphore != VK_NULL_HANDLE) {
        timeline->fns.destroy(timeline->device, timeline->semaphore, 0);
        timeline->semaphore = VK_NULL_HANDLE;
    }
}

VkResult vk_timeline_refresh(vk_timeline_t* timeline) {
    for (;;) {
        const uint64_t known = vk_timeline_gpu_tick(timeline);
        uint64_t counter = 0;
        const VkResult result =
            timeline->fns.counter(timeline->device, timeline->semaphore, &counter);

        if (result != VK_SUCCESS) {
            return result;
        }
        if (counter < known) {
            /* Another thread has asked since, and knows more */
            return VK_SUCCESS;
        }
        if (retro_atomic_cas_64(&timeline->gpu_tick, (int64_t)known, (int64_t)counter)) {
            return VK_SUCCESS;
        }
    }
}

VkResult vk_timeline_wait(vk_timeline_t* timeline, uint64_t tick) {
    VkSemaphoreWaitInfo wait_info;
    VkResult result;

    if (vk_timeline_is_free(timeline, tick)) {
        return VK_SUCCESS;
    }
    result = vk_timeline_refresh(timeline);
    if (result != VK_SUCCESS) {
        return result;
    }
    if (vk_timeline_is_free(timeline, tick)) {
        return VK_SUCCESS;
    }

    memset(&wait_info, 0, sizeof(wait_info));
    wait_info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO;
    wait_info.semaphoreCount = 1;
    wait_info.pSemaphores = &timeline->semaphore;
    wait_info.pValues = &tick;
    do {
        result = timeline->fns.wait(timeline->device, &wait_info, TIMELINE_WAIT_FOREVER);
    } while (result == VK_TIMEOUT);
    if (result != VK_SUCCESS) {
        return result;
    }
    return vk_timeline_refresh(timeline);
}
