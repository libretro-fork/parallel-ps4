/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VK_TIMELINE_H
#define VK_TIMELINE_H

/* The timeline the renderer's work goes by: a Vulkan timeline semaphore the
 * GPU moves on as it finishes what was handed in, and two ticks beside it,
 * the one the next work is handed in with and the last one the GPU is known
 * to have reached. What is in use by the GPU is marked with the tick of the
 * work that uses it, and is free once the GPU has reached that tick.
 *
 * The ticks are read and moved from more than one thread, without a lock.
 * Vulkan's functions come from the caller. */

#include <stdint.h>

#include <retro_atomic.h>
#include <retro_inline.h>

#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include <vulkan/vulkan.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct vk_timeline_fns {
    PFN_vkCreateSemaphore create;
    PFN_vkDestroySemaphore destroy;
    PFN_vkGetSemaphoreCounterValue counter;
    PFN_vkWaitSemaphores wait;
} vk_timeline_fns_t;

typedef struct vk_timeline {
    vk_timeline_fns_t fns;
    VkDevice device;
    VkSemaphore semaphore;
    /* The last tick the GPU is known to have reached */
    retro_atomic_64_t gpu_tick;
    /* The tick the next work is handed in with */
    retro_atomic_64_t current_tick;
} vk_timeline_t;

/* Makes the semaphore, at 0, with the next work's tick 1 */
VkResult vk_timeline_init(vk_timeline_t* timeline, const vk_timeline_fns_t* fns, VkDevice device);
void vk_timeline_free(vk_timeline_t* timeline);

static INLINE uint64_t vk_timeline_current_tick(const vk_timeline_t* timeline) {
    return (uint64_t)retro_atomic_load_acquire_64(&timeline->current_tick);
}

static INLINE uint64_t vk_timeline_gpu_tick(const vk_timeline_t* timeline) {
    return (uint64_t)retro_atomic_load_acquire_64(&timeline->gpu_tick);
}

/* Whether the GPU is known to have reached @tick */
static INLINE int vk_timeline_is_free(const vk_timeline_t* timeline, uint64_t tick) {
    return vk_timeline_gpu_tick(timeline) >= tick;
}

/* The tick work is handed in with now; the next work has the one after */
static INLINE uint64_t vk_timeline_next_tick(vk_timeline_t* timeline) {
    return (uint64_t)retro_atomic_fetch_add_64(&timeline->current_tick, 1);
}

/* Asks the GPU how far it is. The known tick only ever moves on. Returns what
 * Vulkan said: VK_ERROR_DEVICE_LOST where the device is gone. */
VkResult vk_timeline_refresh(vk_timeline_t* timeline);

/* Waits until the GPU has reached @tick: not at all where it is known to
 * have, else after asking it, else in Vulkan's own wait, which is gone back
 * into for as long as it only times out. Returns VK_SUCCESS once reached, or
 * the error that ended the wait (VK_ERROR_DEVICE_LOST: no wait ends any
 * more). */
VkResult vk_timeline_wait(vk_timeline_t* timeline, uint64_t tick);

#ifdef __cplusplus
}
#endif

#endif /* VK_TIMELINE_H */
