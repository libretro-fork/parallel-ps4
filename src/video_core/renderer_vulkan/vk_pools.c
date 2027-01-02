/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <stdlib.h>
#include <string.h>

#include "video_core/renderer_vulkan/vk_pools.h"

/* Pools waiting on the GPU there is room for from the start */
#define DESCRIPTOR_HEAP_PENDING 8u
/* Set layouts in use there is room for from the start */
#define DESCRIPTOR_HEAP_LAYOUTS 256u

void vk_tick_pool_init(vk_tick_pool_t* pool) {
    pool->ticks = 0;
    pool->count = 0;
    pool->hint = 0;
}

void vk_tick_pool_free(vk_tick_pool_t* pool) {
    free(pool->ticks);
    vk_tick_pool_init(pool);
}

/* The first free resource in [begin, end), taken; @end when none */
static size_t tick_pool_search(vk_tick_pool_t* pool, const vk_timeline_t* timeline, size_t begin,
                               size_t end, uint64_t gpu_tick) {
    size_t i;

    for (i = begin; i < end; i++) {
        if (gpu_tick >= pool->ticks[i]) {
            pool->ticks[i] = vk_timeline_current_tick(timeline);
            return i;
        }
    }
    return end;
}

size_t vk_tick_pool_take(vk_tick_pool_t* pool, vk_timeline_t* timeline, VkResult* asked) {
    uint64_t gpu_tick = vk_timeline_gpu_tick(timeline);
    /* From the hint to the end first */
    size_t found = tick_pool_search(pool, timeline, pool->hint, pool->count, gpu_tick);

    *asked = VK_SUCCESS;
    if (found == pool->count) {
        *asked = vk_timeline_refresh(timeline);
        gpu_tick = vk_timeline_gpu_tick(timeline);
        found = tick_pool_search(pool, timeline, pool->hint, pool->count, gpu_tick);
    }
    if (found == pool->count) {
        /* Then from the beginning to the hint */
        found = tick_pool_search(pool, timeline, 0, pool->hint, gpu_tick);
        if (found == pool->hint) {
            return VK_TICK_POOL_NONE;
        }
    }
    pool->hint = (found + 1) % pool->count;
    return found;
}

size_t vk_tick_pool_grow(vk_tick_pool_t* pool, const vk_timeline_t* timeline, size_t more) {
    const size_t first = pool->count;
    uint64_t* const grown = (uint64_t*)realloc(pool->ticks, (first + more) * sizeof(uint64_t));

    if (!grown || more == 0) {
        return VK_TICK_POOL_NONE;
    }
    pool->ticks = grown;
    memset(grown + first, 0, more * sizeof(uint64_t));
    pool->count = first + more;
    grown[first] = vk_timeline_current_tick(timeline);
    pool->hint = (first + 1) % pool->count;
    return first;
}

VkResult vk_command_pool_init(vk_command_pool_t* pool, const vk_command_pool_fns_t* fns,
                              VkDevice device, vk_timeline_t* timeline, uint32_t queue_family) {
    VkCommandPoolCreateInfo info;

    pool->fns = *fns;
    pool->device = device;
    pool->timeline = timeline;
    pool->pool = VK_NULL_HANDLE;
    pool->buffers = 0;
    vk_tick_pool_init(&pool->ticks);

    memset(&info, 0, sizeof(info));
    info.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    info.flags =
        VK_COMMAND_POOL_CREATE_TRANSIENT_BIT | VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    info.queueFamilyIndex = queue_family;
    return fns->create(device, &info, 0, &pool->pool);
}

void vk_command_pool_free(vk_command_pool_t* pool) {
    if (pool->pool != VK_NULL_HANDLE) {
        pool->fns.destroy(pool->device, pool->pool, 0);
        pool->pool = VK_NULL_HANDLE;
    }
    free(pool->buffers);
    pool->buffers = 0;
    vk_tick_pool_free(&pool->ticks);
}

VkCommandBuffer vk_command_pool_take(vk_command_pool_t* pool, VkResult* result) {
    VkCommandBufferAllocateInfo info;
    VkCommandBuffer* grown;
    size_t found = VK_TICK_POOL_NONE;

    if (pool->ticks.count) {
        found = vk_tick_pool_take(&pool->ticks, pool->timeline, result);
        if (*result != VK_SUCCESS) {
            return VK_NULL_HANDLE;
        }
    }
    if (found != VK_TICK_POOL_NONE) {
        return pool->buffers[found];
    }

    /* Every one is in use: more of them, made before they are counted */
    *result = VK_ERROR_OUT_OF_HOST_MEMORY;
    grown = (VkCommandBuffer*)realloc(pool->buffers, (pool->ticks.count + VK_COMMAND_POOL_STEP) *
                                                         sizeof(VkCommandBuffer));
    if (!grown) {
        return VK_NULL_HANDLE;
    }
    pool->buffers = grown;
    memset(&info, 0, sizeof(info));
    info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    info.commandPool = pool->pool;
    info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    info.commandBufferCount = VK_COMMAND_POOL_STEP;
    *result = pool->fns.allocate(pool->device, &info, grown + pool->ticks.count);
    if (*result != VK_SUCCESS) {
        return VK_NULL_HANDLE;
    }
    found = vk_tick_pool_grow(&pool->ticks, pool->timeline, VK_COMMAND_POOL_STEP);
    if (found == VK_TICK_POOL_NONE) {
        *result = VK_ERROR_OUT_OF_HOST_MEMORY;
        return VK_NULL_HANDLE;
    }
    return pool->buffers[found];
}

static VkResult descriptor_heap_new_pool(vk_descriptor_heap_t* heap) {
    VkDescriptorPoolCreateInfo info;

    memset(&info, 0, sizeof(info));
    info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    info.flags = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT;
    info.maxSets = heap->max_sets;
    info.poolSizeCount = heap->pool_size_count;
    info.pPoolSizes = heap->pool_sizes;
    return heap->fns.create(heap->device, &info, 0, &heap->current);
}

VkResult vk_descriptor_heap_init(vk_descriptor_heap_t* heap, const vk_descriptor_heap_fns_t* fns,
                                 VkDevice device, vk_timeline_t* timeline,
                                 const VkDescriptorPoolSize* pool_sizes, uint32_t pool_size_count,
                                 uint32_t max_sets) {
    memset(heap, 0, sizeof(*heap));
    heap->fns = *fns;
    heap->device = device;
    heap->timeline = timeline;
    heap->pool_sizes = pool_sizes;
    heap->pool_size_count = pool_size_count;
    heap->max_sets = max_sets;
    heap->current = VK_NULL_HANDLE;
    /* Made here; either doubles only past that */
    heap->pending = (vk_descriptor_heap_pending_t*)malloc(DESCRIPTOR_HEAP_PENDING *
                                                          sizeof(vk_descriptor_heap_pending_t));
    if (!heap->pending) {
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    heap->pending_capacity = DESCRIPTOR_HEAP_PENDING;
    if (!u64_map_init(&heap->batches, sizeof(vk_descriptor_heap_batch_t),
                      DESCRIPTOR_HEAP_LAYOUTS)) {
        free(heap->pending);
        heap->pending = 0;
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    return descriptor_heap_new_pool(heap);
}

VkResult vk_descriptor_heap_free(vk_descriptor_heap_t* heap) {
    VkResult result = VK_SUCCESS;
    uint32_t i;

    if (!heap->pending) {
        return VK_SUCCESS;
    }
    u64_map_free(&heap->batches);
    if (heap->current != VK_NULL_HANDLE) {
        heap->fns.destroy(heap->device, heap->current, 0);
        heap->current = VK_NULL_HANDLE;
    }
    for (i = 0; i < heap->pending_count; i++) {
        const vk_descriptor_heap_pending_t* const pending =
            &heap->pending[(heap->pending_head + i) % heap->pending_capacity];
        const VkResult waited = vk_timeline_wait(heap->timeline, pending->tick);

        if (waited != VK_SUCCESS && result == VK_SUCCESS) {
            result = waited;
        }
        heap->fns.destroy(heap->device, pending->pool, 0);
    }
    free(heap->pending);
    heap->pending = 0;
    heap->pending_count = 0;
    return result;
}

/* Puts the pool by that is out of sets, in a ring twice the size where it is full */
static int descriptor_heap_put_by(vk_descriptor_heap_t* heap) {
    vk_descriptor_heap_pending_t* slot;

    if (heap->pending_count == heap->pending_capacity) {
        vk_descriptor_heap_pending_t* const grown = (vk_descriptor_heap_pending_t*)malloc(
            heap->pending_capacity * 2 * sizeof(vk_descriptor_heap_pending_t));
        uint32_t i;

        if (!grown) {
            return 0;
        }
        for (i = 0; i < heap->pending_count; i++) {
            grown[i] = heap->pending[(heap->pending_head + i) % heap->pending_capacity];
        }
        free(heap->pending);
        heap->pending = grown;
        heap->pending_capacity *= 2;
        heap->pending_head = 0;
    }
    slot = &heap->pending[(heap->pending_head + heap->pending_count) % heap->pending_capacity];
    slot->pool = heap->current;
    slot->tick = vk_timeline_current_tick(heap->timeline);
    heap->pending_count++;
    heap->current = VK_NULL_HANDLE;
    return 1;
}

VkDescriptorSet vk_descriptor_heap_take(vk_descriptor_heap_t* heap, VkDescriptorSetLayout layout,
                                        VkResult* result) {
    const uint64_t key = (uint64_t)layout;
    vk_descriptor_heap_batch_t* batch =
        (vk_descriptor_heap_batch_t*)u64_map_insert(&heap->batches, key, 0);
    VkDescriptorSetLayout layouts[VK_DESCRIPTOR_HEAP_BATCH];
    VkDescriptorSetAllocateInfo info;
    const vk_descriptor_heap_pending_t* oldest;
    uint32_t i;

    *result = VK_ERROR_OUT_OF_HOST_MEMORY;
    if (!batch) {
        return VK_NULL_HANDLE;
    }
    *result = VK_SUCCESS;
    /* One allocated ahead */
    if (batch->count != 0) {
        return batch->sets[--batch->count];
    }

    for (i = 0; i < VK_DESCRIPTOR_HEAP_BATCH; i++) {
        layouts[i] = layout;
    }
    memset(&info, 0, sizeof(info));
    info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    info.descriptorPool = heap->current;
    info.descriptorSetCount = VK_DESCRIPTOR_HEAP_BATCH;
    info.pSetLayouts = layouts;
    /* A batch, straight into the table */
    *result = heap->fns.allocate(heap->device, &info, batch->sets);
    if (*result == VK_SUCCESS) {
        batch->count = VK_DESCRIPTOR_HEAP_BATCH - 1;
        return batch->sets[VK_DESCRIPTOR_HEAP_BATCH - 1];
    }
    if (*result != VK_ERROR_OUT_OF_POOL_MEMORY && *result != VK_ERROR_FRAGMENTED_POOL) {
        return VK_NULL_HANDLE;
    }

    /* The pool has run out */
    if (!descriptor_heap_put_by(heap)) {
        *result = VK_ERROR_OUT_OF_HOST_MEMORY;
        return VK_NULL_HANDLE;
    }
    oldest = &heap->pending[heap->pending_head];
    if (vk_timeline_is_free(heap->timeline, oldest->tick)) {
        heap->current = oldest->pool;
        heap->pending_head = (heap->pending_head + 1) % heap->pending_capacity;
        heap->pending_count--;
        *result = heap->fns.reset(heap->device, heap->current, 0);
    } else {
        *result = descriptor_heap_new_pool(heap);
    }
    if (*result != VK_SUCCESS) {
        return VK_NULL_HANDLE;
    }

    /* The sets allocated ahead were the old pool's */
    u64_map_clear(&heap->batches);
    batch = (vk_descriptor_heap_batch_t*)u64_map_insert(&heap->batches, key, 0);
    if (!batch) {
        *result = VK_ERROR_OUT_OF_HOST_MEMORY;
        return VK_NULL_HANDLE;
    }
    info.descriptorPool = heap->current;
    *result = heap->fns.allocate(heap->device, &info, batch->sets);
    if (*result != VK_SUCCESS) {
        return VK_NULL_HANDLE;
    }
    batch->count = VK_DESCRIPTOR_HEAP_BATCH - 1;
    return batch->sets[VK_DESCRIPTOR_HEAP_BATCH - 1];
}
