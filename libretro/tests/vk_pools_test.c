/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The renderer's timeline (vk_timeline.h) and the pools that go by it
 * (vk_pools.h), with a device made up: a counter stands in for how far the
 * GPU is, and what Vulkan is asked for is counted. */

#include <stdio.h>
#include <string.h>

#include "video_core/renderer_vulkan/vk_pools.h"

static int failures;

#define CHECK(what)                                                                                \
    do {                                                                                           \
        if (!(what)) {                                                                             \
            printf("vk_pools_test: line %d: %s\n", __LINE__, #what);                               \
            failures++;                                                                            \
        }                                                                                          \
    } while (0)

/* Handles are pointers or 64-bit numbers by the machine; either is made of a number */
#define HANDLE(type, number) ((type)(size_t)(number))
#define NUMBER(handle) ((size_t)(handle))

/* --- The device --- */

static uint64_t test_gpu; /* how far the GPU is */
static VkResult test_counter_result;
static int test_counter_calls;
static int test_wait_calls;
static int test_wait_timeouts; /* waits that only time out first */
static VkResult test_wait_result;
static uint64_t test_wait_value;
static int test_semaphores; /* made and not destroyed */

static VKAPI_ATTR VkResult VKAPI_CALL test_create_semaphore(VkDevice device,
                                                            const VkSemaphoreCreateInfo* info,
                                                            const VkAllocationCallbacks* allocator,
                                                            VkSemaphore* semaphore) {
    const VkSemaphoreTypeCreateInfo* const type = (const VkSemaphoreTypeCreateInfo*)info->pNext;

    (void)device;
    (void)allocator;
    CHECK(info->sType == VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO);
    CHECK(type && type->sType == VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO);
    CHECK(type && type->semaphoreType == VK_SEMAPHORE_TYPE_TIMELINE && type->initialValue == 0);
    test_semaphores++;
    *semaphore = HANDLE(VkSemaphore, 0x77);
    return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL test_destroy_semaphore(VkDevice device, VkSemaphore semaphore,
                                                         const VkAllocationCallbacks* allocator) {
    (void)device;
    (void)allocator;
    CHECK(semaphore == HANDLE(VkSemaphore, 0x77));
    test_semaphores--;
}

static VKAPI_ATTR VkResult VKAPI_CALL test_counter(VkDevice device, VkSemaphore semaphore,
                                                   uint64_t* value) {
    (void)device;
    (void)semaphore;
    test_counter_calls++;
    *value = test_gpu;
    return test_counter_result;
}

static VKAPI_ATTR VkResult VKAPI_CALL test_wait(VkDevice device, const VkSemaphoreWaitInfo* info,
                                                uint64_t timeout) {
    (void)device;
    test_wait_calls++;
    CHECK(info->sType == VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO);
    CHECK(info->semaphoreCount == 1 && info->pSemaphores[0] == HANDLE(VkSemaphore, 0x77));
    CHECK(timeout == ~(uint64_t)0);
    test_wait_value = info->pValues[0];
    if (test_wait_timeouts > 0) {
        test_wait_timeouts--;
        return VK_TIMEOUT;
    }
    if (test_wait_result == VK_SUCCESS) {
        /* The GPU gets there */
        test_gpu = info->pValues[0];
    }
    return test_wait_result;
}

static void test_timeline_make(vk_timeline_t* timeline) {
    vk_timeline_fns_t fns;

    fns.create = test_create_semaphore;
    fns.destroy = test_destroy_semaphore;
    fns.counter = test_counter;
    fns.wait = test_wait;
    test_gpu = 0;
    test_counter_result = VK_SUCCESS;
    test_wait_result = VK_SUCCESS;
    test_wait_timeouts = 0;
    CHECK(vk_timeline_init(timeline, &fns, HANDLE(VkDevice, 1)) == VK_SUCCESS);
}

static void test_timeline(void) {
    vk_timeline_t timeline;

    test_timeline_make(&timeline);
    CHECK(test_semaphores == 1);
    CHECK(timeline.semaphore == HANDLE(VkSemaphore, 0x77));
    CHECK(vk_timeline_current_tick(&timeline) == 1);
    CHECK(vk_timeline_gpu_tick(&timeline) == 0);
    CHECK(vk_timeline_is_free(&timeline, 0));
    CHECK(!vk_timeline_is_free(&timeline, 1));

    /* Work is handed in with the tick there is, and the next has the one after */
    CHECK(vk_timeline_next_tick(&timeline) == 1);
    CHECK(vk_timeline_next_tick(&timeline) == 2);
    CHECK(vk_timeline_current_tick(&timeline) == 3);

    /* What is known only changes by asking */
    test_gpu = 2;
    CHECK(!vk_timeline_is_free(&timeline, 1));
    CHECK(vk_timeline_refresh(&timeline) == VK_SUCCESS);
    CHECK(vk_timeline_gpu_tick(&timeline) == 2);
    CHECK(vk_timeline_is_free(&timeline, 2) && !vk_timeline_is_free(&timeline, 3));
    /* ... and never goes back */
    test_gpu = 1;
    CHECK(vk_timeline_refresh(&timeline) == VK_SUCCESS);
    CHECK(vk_timeline_gpu_tick(&timeline) == 2);

    /* A wait for what is known to be reached asks nothing */
    test_counter_calls = 0;
    test_wait_calls = 0;
    CHECK(vk_timeline_wait(&timeline, 2) == VK_SUCCESS);
    CHECK(test_counter_calls == 0 && test_wait_calls == 0);
    /* One the GPU has reached since is found by asking */
    test_gpu = 4;
    CHECK(vk_timeline_wait(&timeline, 3) == VK_SUCCESS);
    CHECK(test_counter_calls == 1 && test_wait_calls == 0);
    CHECK(vk_timeline_gpu_tick(&timeline) == 4);
    /* Otherwise Vulkan waits, again for as long as it only times out */
    test_counter_calls = 0;
    test_wait_timeouts = 2;
    CHECK(vk_timeline_wait(&timeline, 9) == VK_SUCCESS);
    CHECK(test_wait_calls == 3 && test_wait_value == 9);
    CHECK(test_counter_calls == 2);
    CHECK(vk_timeline_gpu_tick(&timeline) == 9);

    /* A lost device ends the wait, and the question */
    test_wait_result = VK_ERROR_DEVICE_LOST;
    CHECK(vk_timeline_wait(&timeline, 20) == VK_ERROR_DEVICE_LOST);
    CHECK(vk_timeline_gpu_tick(&timeline) == 9);
    test_wait_result = VK_SUCCESS;
    test_counter_result = VK_ERROR_DEVICE_LOST;
    CHECK(vk_timeline_refresh(&timeline) == VK_ERROR_DEVICE_LOST);
    CHECK(vk_timeline_wait(&timeline, 20) == VK_ERROR_DEVICE_LOST);
    test_counter_result = VK_SUCCESS;

    vk_timeline_free(&timeline);
    CHECK(test_semaphores == 0);
    vk_timeline_free(&timeline);
    CHECK(test_semaphores == 0);
}

/* --- Command buffers --- */

static int test_command_pools;
static int test_allocations;
static size_t test_next_buffer;
static VkResult test_allocate_result;

static VKAPI_ATTR VkResult VKAPI_CALL
test_create_command_pool(VkDevice device, const VkCommandPoolCreateInfo* info,
                         const VkAllocationCallbacks* allocator, VkCommandPool* pool) {
    (void)device;
    (void)allocator;
    CHECK(info->sType == VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO);
    CHECK(info->flags ==
          (VK_COMMAND_POOL_CREATE_TRANSIENT_BIT | VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT));
    CHECK(info->queueFamilyIndex == 3);
    test_command_pools++;
    *pool = HANDLE(VkCommandPool, 0x88);
    return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL test_destroy_command_pool(
    VkDevice device, VkCommandPool pool, const VkAllocationCallbacks* allocator) {
    (void)device;
    (void)allocator;
    CHECK(pool == HANDLE(VkCommandPool, 0x88));
    test_command_pools--;
}

static VKAPI_ATTR VkResult VKAPI_CALL test_allocate_buffers(VkDevice device,
                                                            const VkCommandBufferAllocateInfo* info,
                                                            VkCommandBuffer* buffers) {
    uint32_t i;

    (void)device;
    CHECK(info->sType == VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO);
    CHECK(info->commandPool == HANDLE(VkCommandPool, 0x88));
    CHECK(info->level == VK_COMMAND_BUFFER_LEVEL_PRIMARY);
    CHECK(info->commandBufferCount == VK_COMMAND_POOL_STEP);
    if (test_allocate_result != VK_SUCCESS) {
        return test_allocate_result;
    }
    test_allocations++;
    for (i = 0; i < info->commandBufferCount; i++) {
        buffers[i] = HANDLE(VkCommandBuffer, 0x1000 + test_next_buffer++);
    }
    return VK_SUCCESS;
}

static void test_command_pool(void) {
    vk_timeline_t timeline;
    vk_command_pool_fns_t fns;
    vk_command_pool_t pool;
    VkCommandBuffer taken[6];
    VkResult result = VK_ERROR_UNKNOWN;
    uint32_t i;

    test_timeline_make(&timeline);
    fns.create = test_create_command_pool;
    fns.destroy = test_destroy_command_pool;
    fns.allocate = test_allocate_buffers;
    test_next_buffer = 0;
    test_allocations = 0;
    test_allocate_result = VK_SUCCESS;
    CHECK(vk_command_pool_init(&pool, &fns, HANDLE(VkDevice, 1), &timeline, 3) == VK_SUCCESS);
    CHECK(test_command_pools == 1 && test_allocations == 0);

    /* The first one makes a step of them; each work has its own while the GPU is at none */
    for (i = 0; i < 4; i++) {
        taken[i] = vk_command_pool_take(&pool, &result);
        CHECK(result == VK_SUCCESS);
        CHECK(taken[i] == HANDLE(VkCommandBuffer, 0x1000 + i));
        (void)vk_timeline_next_tick(&timeline);
    }
    CHECK(test_allocations == 1 && pool.ticks.count == 4);
    /* All four in use: another step */
    taken[4] = vk_command_pool_take(&pool, &result);
    CHECK(taken[4] == HANDLE(VkCommandBuffer, 0x1004));
    CHECK(test_allocations == 2 && pool.ticks.count == 8);
    (void)vk_timeline_next_tick(&timeline);

    /* The GPU has done the first two works: their buffers come back, found by asking, and
     * none is made */
    test_gpu = 2;
    test_next_buffer = 100;
    for (i = 0; i < 3; i++) {
        /* (the three of the second step that were never used are free as well) */
        taken[5] = vk_command_pool_take(&pool, &result);
        CHECK(NUMBER(taken[5]) >= 0x1005 && NUMBER(taken[5]) <= 0x1007);
        (void)vk_timeline_next_tick(&timeline);
    }
    taken[5] = vk_command_pool_take(&pool, &result);
    CHECK(taken[5] == taken[0]);
    (void)vk_timeline_next_tick(&timeline);
    taken[5] = vk_command_pool_take(&pool, &result);
    CHECK(taken[5] == taken[1]);
    CHECK(test_allocations == 2);
    /* The same work can take two: the second is not the first */
    CHECK(vk_command_pool_take(&pool, &result) != taken[1]);
    CHECK(result == VK_SUCCESS);

    /* A lost device is told, not papered over with more buffers */
    (void)vk_timeline_next_tick(&timeline);
    i = (uint32_t)test_allocations;
    while ((uint32_t)test_allocations == i) {
        /* (until every one there was is in use, and a step is made) */
        CHECK(vk_command_pool_take(&pool, &result) != VK_NULL_HANDLE);
    }
    for (i = 1; i < VK_COMMAND_POOL_STEP; i++) {
        CHECK(vk_command_pool_take(&pool, &result) != VK_NULL_HANDLE);
    }
    test_counter_result = VK_ERROR_DEVICE_LOST;
    CHECK(vk_command_pool_take(&pool, &result) == VK_NULL_HANDLE);
    CHECK(result == VK_ERROR_DEVICE_LOST);
    test_counter_result = VK_SUCCESS;
    /* ... and so is Vulkan having no more */
    test_allocate_result = VK_ERROR_OUT_OF_DEVICE_MEMORY;
    CHECK(vk_command_pool_take(&pool, &result) == VK_NULL_HANDLE);
    CHECK(result == VK_ERROR_OUT_OF_DEVICE_MEMORY);
    test_allocate_result = VK_SUCCESS;
    CHECK(vk_command_pool_take(&pool, &result) != VK_NULL_HANDLE);

    vk_command_pool_free(&pool);
    CHECK(test_command_pools == 0);
    vk_command_pool_free(&pool);
    vk_timeline_free(&timeline);
}

/* --- Descriptor sets --- */

static int test_descriptor_pools; /* made and not destroyed */
static int test_pools_made;
static int test_pool_resets;
static int test_set_allocations;
static size_t test_next_set;
static int test_pool_room; /* batches the pool at hand still has */
static VkDescriptorPool test_allocated_from;
static VkDescriptorPool test_reset_pool;

static VKAPI_ATTR VkResult VKAPI_CALL
test_create_descriptor_pool(VkDevice device, const VkDescriptorPoolCreateInfo* info,
                            const VkAllocationCallbacks* allocator, VkDescriptorPool* pool) {
    (void)device;
    (void)allocator;
    CHECK(info->sType == VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO);
    CHECK(info->flags == VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT);
    CHECK(info->maxSets == 512 && info->poolSizeCount == 2);
    test_descriptor_pools++;
    *pool = HANDLE(VkDescriptorPool, 0x200 + test_pools_made++);
    test_pool_room = 2;
    return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL test_destroy_descriptor_pool(
    VkDevice device, VkDescriptorPool pool, const VkAllocationCallbacks* allocator) {
    (void)device;
    (void)allocator;
    CHECK(NUMBER(pool) >= 0x200);
    test_descriptor_pools--;
}

static VKAPI_ATTR VkResult VKAPI_CALL test_reset_descriptor_pool(VkDevice device,
                                                                 VkDescriptorPool pool,
                                                                 VkDescriptorPoolResetFlags flags) {
    (void)device;
    (void)flags;
    test_pool_resets++;
    test_reset_pool = pool;
    test_pool_room = 2;
    return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL test_allocate_sets(VkDevice device,
                                                         const VkDescriptorSetAllocateInfo* info,
                                                         VkDescriptorSet* sets) {
    uint32_t i;

    (void)device;
    CHECK(info->sType == VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO);
    CHECK(info->descriptorSetCount == VK_DESCRIPTOR_HEAP_BATCH);
    for (i = 0; i < info->descriptorSetCount; i++) {
        CHECK(info->pSetLayouts[i] == info->pSetLayouts[0]);
    }
    if (test_pool_room == 0) {
        return VK_ERROR_OUT_OF_POOL_MEMORY;
    }
    test_pool_room--;
    test_set_allocations++;
    test_allocated_from = info->descriptorPool;
    for (i = 0; i < info->descriptorSetCount; i++) {
        sets[i] = HANDLE(VkDescriptorSet, 0x5000 + test_next_set++);
    }
    return VK_SUCCESS;
}

static void test_descriptor_heap(void) {
    static const VkDescriptorPoolSize sizes[2] = {{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 64},
                                                  {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 64}};
    const VkDescriptorSetLayout layout_a = HANDLE(VkDescriptorSetLayout, 0xa0);
    const VkDescriptorSetLayout layout_b = HANDLE(VkDescriptorSetLayout, 0xb0);
    vk_timeline_t timeline;
    vk_descriptor_heap_fns_t fns;
    vk_descriptor_heap_t heap;
    VkDescriptorSet set;
    VkDescriptorSet first;
    VkResult result = VK_ERROR_UNKNOWN;
    uint32_t i;

    test_timeline_make(&timeline);
    fns.create = test_create_descriptor_pool;
    fns.destroy = test_destroy_descriptor_pool;
    fns.reset = test_reset_descriptor_pool;
    fns.allocate = test_allocate_sets;
    test_pools_made = 0;
    test_pool_resets = 0;
    test_set_allocations = 0;
    test_next_set = 0;
    CHECK(vk_descriptor_heap_init(&heap, &fns, HANDLE(VkDevice, 1), &timeline, sizes, 2, 512) ==
          VK_SUCCESS);
    CHECK(test_pools_made == 1 && heap.current == HANDLE(VkDescriptorPool, 0x200));

    /* A batch is allocated at once, and its sets are handed out one by one, each once */
    first = vk_descriptor_heap_take(&heap, layout_a, &result);
    CHECK(result == VK_SUCCESS && first != VK_NULL_HANDLE);
    CHECK(test_set_allocations == 1 && test_allocated_from == HANDLE(VkDescriptorPool, 0x200));
    for (i = 1; i < VK_DESCRIPTOR_HEAP_BATCH; i++) {
        set = vk_descriptor_heap_take(&heap, layout_a, &result);
        CHECK(set != first && NUMBER(set) >= 0x5000 && NUMBER(set) < 0x5000 + 32);
    }
    CHECK(test_set_allocations == 1);
    /* Another layout has a batch of its own */
    set = vk_descriptor_heap_take(&heap, layout_b, &result);
    CHECK(NUMBER(set) >= 0x5000 + 32 && test_set_allocations == 2);

    /* The pool is out (the made-up one holds two batches): it is put by with the tick of the
     * work at hand, and the GPU not being done with it, a new one is made */
    set = vk_descriptor_heap_take(&heap, layout_a, &result);
    CHECK(result == VK_SUCCESS && set != VK_NULL_HANDLE);
    CHECK(test_pools_made == 2 && test_pool_resets == 0);
    CHECK(heap.pending_count == 1 && heap.pending[heap.pending_head].tick == 1);
    CHECK(test_allocated_from == HANDLE(VkDescriptorPool, 0x201));
    /* What layout b had allocated ahead was the old pool's: it starts again */
    i = (uint32_t)test_set_allocations;
    (void)vk_descriptor_heap_take(&heap, layout_b, &result);
    CHECK((uint32_t)test_set_allocations == i + 1);

    /* Once the GPU is done with the pool put by, it is the one taken again, reset */
    (void)vk_timeline_next_tick(&timeline);
    test_gpu = 1;
    CHECK(vk_timeline_refresh(&timeline) == VK_SUCCESS);
    for (i = 0; i < VK_DESCRIPTOR_HEAP_BATCH; i++) {
        set = vk_descriptor_heap_take(&heap, layout_a, &result);
    }
    CHECK(result == VK_SUCCESS && set != VK_NULL_HANDLE);
    CHECK(test_pools_made == 2 && test_pool_resets == 1);
    CHECK(test_reset_pool == HANDLE(VkDescriptorPool, 0x200));
    CHECK(heap.current == HANDLE(VkDescriptorPool, 0x200));
    CHECK(heap.pending_count == 1 && heap.pending[heap.pending_head].tick == 2);

    /* With the GPU stuck, pools pile up past the room made at the start, oldest first */
    for (i = 0; i < 12 * 2 * VK_DESCRIPTOR_HEAP_BATCH; i++) {
        set = vk_descriptor_heap_take(&heap, layout_a, &result);
        CHECK(result == VK_SUCCESS && set != VK_NULL_HANDLE);
    }
    CHECK(heap.pending_count > 8 && heap.pending_capacity == 16);
    CHECK(heap.pending[heap.pending_head].tick == 2);
    CHECK(test_descriptor_pools == (int)heap.pending_count + 1);

    /* Freed: the GPU is waited for, for what is put by, and every pool goes */
    test_wait_calls = 0;
    CHECK(vk_descriptor_heap_free(&heap) == VK_SUCCESS);
    CHECK(test_wait_calls == 1 && test_wait_value == 2);
    CHECK(test_descriptor_pools == 0);
    CHECK(vk_descriptor_heap_free(&heap) == VK_SUCCESS);
    vk_timeline_free(&timeline);
}

int main(void) {
    test_timeline();
    test_command_pool();
    test_descriptor_heap();
    if (failures) {
        printf("vk_pools_test: %d failed\n", failures);
        return 1;
    }
    printf("vk_pools_test: all passed\n");
    return 0;
}
