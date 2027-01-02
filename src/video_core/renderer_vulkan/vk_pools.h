/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VK_POOLS_H
#define VK_POOLS_H

/* What the renderer takes again and again and the GPU gives back by reaching
 * a tick (vk_timeline.h): command buffers, and descriptor sets for the
 * pipelines that do not push theirs. Vulkan's functions come from the
 * caller. Each pool is used by one thread. */

#include <stddef.h>
#include <stdint.h>

#include "common/u64_map.h"
#include "video_core/renderer_vulkan/vk_timeline.h"

#ifdef __cplusplus
extern "C" {
#endif

/* --- Which of a row of resources is free --- */

/* A resource's tick is that of the work it was last taken for */
typedef struct vk_tick_pool {
    uint64_t* ticks;
    size_t count;
    /* Where the next free one is likely to be: behind the last one taken */
    size_t hint;
} vk_tick_pool_t;

#define VK_TICK_POOL_NONE ((size_t)-1)

void vk_tick_pool_init(vk_tick_pool_t* pool);
void vk_tick_pool_free(vk_tick_pool_t* pool);
/* Takes a free resource for the work handed in next: its place, or
 * VK_TICK_POOL_NONE where every one is in use even after the GPU was asked
 * how far it is (or there is none yet). *@asked is what asking said. */
size_t vk_tick_pool_take(vk_tick_pool_t* pool, vk_timeline_t* timeline, VkResult* asked);
/* Makes room for @more resources, free ones, behind those there are. Returns
 * the place of the first, which is taken for the work handed in next, or
 * VK_TICK_POOL_NONE without memory. */
size_t vk_tick_pool_grow(vk_tick_pool_t* pool, const vk_timeline_t* timeline, size_t more);

/* --- Command buffers --- */

typedef struct vk_command_pool_fns {
    PFN_vkCreateCommandPool create;
    PFN_vkDestroyCommandPool destroy;
    PFN_vkAllocateCommandBuffers allocate;
} vk_command_pool_fns_t;

/* How many command buffers are made at once */
#define VK_COMMAND_POOL_STEP 4u

typedef struct vk_command_pool {
    vk_command_pool_fns_t fns;
    VkDevice device;
    vk_timeline_t* timeline;
    VkCommandPool pool;
    vk_tick_pool_t ticks;
    /* As many as ticks.count */
    VkCommandBuffer* buffers;
} vk_command_pool_t;

/* A pool of command buffers that are reset one by one, for @queue_family */
VkResult vk_command_pool_init(vk_command_pool_t* pool, const vk_command_pool_fns_t* fns,
                              VkDevice device, vk_timeline_t* timeline, uint32_t queue_family);
/* The command buffers go with the pool */
void vk_command_pool_free(vk_command_pool_t* pool);
/* A command buffer the GPU is done with, for the work handed in next; more
 * are made where there is none. VK_NULL_HANDLE where that failed, with why in
 * *@result (VK_ERROR_OUT_OF_HOST_MEMORY for the core's own memory). */
VkCommandBuffer vk_command_pool_take(vk_command_pool_t* pool, VkResult* result);

/* --- Descriptor sets --- */

typedef struct vk_descriptor_heap_fns {
    PFN_vkCreateDescriptorPool create;
    PFN_vkDestroyDescriptorPool destroy;
    PFN_vkResetDescriptorPool reset;
    PFN_vkAllocateDescriptorSets allocate;
} vk_descriptor_heap_fns_t;

/* How many sets of a layout are allocated at once */
#define VK_DESCRIPTOR_HEAP_BATCH 32u

/* A pool out of sets, with the tick after which it can be reset */
typedef struct vk_descriptor_heap_pending {
    VkDescriptorPool pool;
    uint64_t tick;
} vk_descriptor_heap_pending_t;

/* Sets allocated ahead for one layout, taken from the back */
typedef struct vk_descriptor_heap_batch {
    VkDescriptorSet sets[VK_DESCRIPTOR_HEAP_BATCH];
    uint32_t count;
} vk_descriptor_heap_batch_t;

typedef struct vk_descriptor_heap {
    vk_descriptor_heap_fns_t fns;
    VkDevice device;
    vk_timeline_t* timeline;
    /* Lent: what a pool is made of */
    const VkDescriptorPoolSize* pool_sizes;
    uint32_t pool_size_count;
    uint32_t max_sets;
    VkDescriptorPool current;
    /* The pools out of sets, oldest first: a ring that doubles when full */
    vk_descriptor_heap_pending_t* pending;
    uint32_t pending_capacity;
    uint32_t pending_head;
    uint32_t pending_count;
    /* Set layout handle -> vk_descriptor_heap_batch_t */
    u64_map_t batches;
} vk_descriptor_heap_t;

/* @pool_sizes must outlive the heap. A pool holds @max_sets sets. */
VkResult vk_descriptor_heap_init(vk_descriptor_heap_t* heap, const vk_descriptor_heap_fns_t* fns,
                                 VkDevice device, vk_timeline_t* timeline,
                                 const VkDescriptorPoolSize* pool_sizes, uint32_t pool_size_count,
                                 uint32_t max_sets);
/* Waits for the GPU to be done with the pools out of sets. Returns what the
 * first wait that failed said; the pools are destroyed either way. */
VkResult vk_descriptor_heap_free(vk_descriptor_heap_t* heap);
/* A set of @layout, which the caller writes and binds. When the pool is out
 * of sets it is put by until the GPU is done with it, and the oldest pool put
 * by is taken again if the GPU is done with that, else a new one is made.
 * VK_NULL_HANDLE where that failed, with why in *@result. */
VkDescriptorSet vk_descriptor_heap_take(vk_descriptor_heap_t* heap, VkDescriptorSetLayout layout,
                                        VkResult* result);

#ifdef __cplusplus
}
#endif

#endif /* VK_POOLS_H */
