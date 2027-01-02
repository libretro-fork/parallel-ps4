/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Images and buffers with the heap's memory bound (vk_allocator.h), against
 * a stub driver: the kind of memory each use lands in, what is left behind
 * where a step fails (nothing), and four threads making and destroying
 * buffers at once, which the sanitizers watch. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <retro_atomic.h>
#include <rthreads/rthreads.h>

#include "video_core/renderer_vulkan/vk_allocator.h"

static int failures;

#define CHECK(what)                                                                                \
    do {                                                                                           \
        if (!(what)) {                                                                             \
            printf("vk_allocator_test: line %d: %s\n", __LINE__, #what);                           \
            failures++;                                                                            \
        }                                                                                          \
    } while (0)

#define MiB ((VkDeviceSize)1 << 20)
#define HANDLE(type, number) ((type)(size_t)(number))

/* ---- the stub driver: counts are atomic, for the threads ---- */

static retro_atomic_int_t live_memories;
static retro_atomic_int_t live_images;
static retro_atomic_int_t live_buffers;
static retro_atomic_int_t next_handle;
static int fail_memory;
static int fail_bind;
static int fail_create;
static int wants_dedicated;
static VkDeviceSize need_size = 4096;

typedef struct stub_memory {
    uint32_t type;
    int dedicated;
    unsigned char* data;
} stub_memory;

static VKAPI_ATTR VkResult VKAPI_CALL stub_allocate(VkDevice device,
                                                    const VkMemoryAllocateInfo* info,
                                                    const VkAllocationCallbacks* callbacks,
                                                    VkDeviceMemory* out) {
    const VkBaseInStructure* next = (const VkBaseInStructure*)info->pNext;
    stub_memory* memory;

    (void)device;
    (void)callbacks;
    if (fail_memory) {
        return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    }
    memory = (stub_memory*)calloc(1, sizeof(*memory));
    memory->type = info->memoryTypeIndex;
    memory->data = (unsigned char*)calloc(1, (size_t)info->allocationSize);
    for (; next; next = next->pNext) {
        if (next->sType == VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO) {
            memory->dedicated = 1;
        }
    }
    retro_atomic_fetch_add_int(&live_memories, 1);
    *out = (VkDeviceMemory)(size_t)memory;
    return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL stub_free(VkDevice device, VkDeviceMemory handle,
                                            const VkAllocationCallbacks* callbacks) {
    stub_memory* const memory = (stub_memory*)(size_t)handle;

    (void)device;
    (void)callbacks;
    free(memory->data);
    free(memory);
    retro_atomic_fetch_add_int(&live_memories, -1);
}

static VKAPI_ATTR VkResult VKAPI_CALL stub_map(VkDevice device, VkDeviceMemory handle,
                                               VkDeviceSize offset, VkDeviceSize size,
                                               VkMemoryMapFlags flags, void** data) {
    (void)device;
    (void)offset;
    (void)size;
    (void)flags;
    *data = ((stub_memory*)(size_t)handle)->data;
    return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL stub_unmap(VkDevice device, VkDeviceMemory handle) {
    (void)device;
    (void)handle;
}

static VKAPI_ATTR VkResult VKAPI_CALL stub_flush(VkDevice device, uint32_t count,
                                                 const VkMappedMemoryRange* ranges) {
    (void)device;
    (void)count;
    (void)ranges;
    return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL stub_create_image(VkDevice device,
                                                        const VkImageCreateInfo* info,
                                                        const VkAllocationCallbacks* callbacks,
                                                        VkImage* image) {
    (void)device;
    (void)info;
    (void)callbacks;
    if (fail_create) {
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    retro_atomic_fetch_add_int(&live_images, 1);
    *image = HANDLE(VkImage, 0x1000 + retro_atomic_fetch_add_int(&next_handle, 1));
    return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL stub_destroy_image(VkDevice device, VkImage image,
                                                     const VkAllocationCallbacks* callbacks) {
    (void)device;
    (void)callbacks;
    CHECK(image != VK_NULL_HANDLE);
    retro_atomic_fetch_add_int(&live_images, -1);
}

static void stub_requirements(VkMemoryRequirements2* requirements) {
    VkMemoryDedicatedRequirements* const dedicated =
        (VkMemoryDedicatedRequirements*)requirements->pNext;

    CHECK(requirements->sType == VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2);
    CHECK(dedicated && dedicated->sType == VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS);
    requirements->memoryRequirements.size = need_size;
    requirements->memoryRequirements.alignment = 256;
    requirements->memoryRequirements.memoryTypeBits = 0xf;
    dedicated->prefersDedicatedAllocation = wants_dedicated ? VK_TRUE : VK_FALSE;
}

static VKAPI_ATTR void VKAPI_CALL
stub_image_requirements(VkDevice device, const VkImageMemoryRequirementsInfo2* info,
                        VkMemoryRequirements2* requirements) {
    (void)device;
    CHECK(info->sType == VK_STRUCTURE_TYPE_IMAGE_MEMORY_REQUIREMENTS_INFO_2);
    CHECK(info->image != VK_NULL_HANDLE);
    stub_requirements(requirements);
}

static VKAPI_ATTR VkResult VKAPI_CALL stub_bind_image(VkDevice device, VkImage image,
                                                      VkDeviceMemory memory, VkDeviceSize offset) {
    (void)device;
    (void)offset;
    CHECK(image != VK_NULL_HANDLE && memory != VK_NULL_HANDLE);
    return fail_bind ? VK_ERROR_OUT_OF_DEVICE_MEMORY : VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL stub_create_buffer(VkDevice device,
                                                         const VkBufferCreateInfo* info,
                                                         const VkAllocationCallbacks* callbacks,
                                                         VkBuffer* buffer) {
    (void)device;
    (void)info;
    (void)callbacks;
    if (fail_create) {
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    retro_atomic_fetch_add_int(&live_buffers, 1);
    *buffer = HANDLE(VkBuffer, 0x1000 + retro_atomic_fetch_add_int(&next_handle, 1));
    return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL stub_destroy_buffer(VkDevice device, VkBuffer buffer,
                                                      const VkAllocationCallbacks* callbacks) {
    (void)device;
    (void)callbacks;
    CHECK(buffer != VK_NULL_HANDLE);
    retro_atomic_fetch_add_int(&live_buffers, -1);
}

static VKAPI_ATTR void VKAPI_CALL
stub_buffer_requirements(VkDevice device, const VkBufferMemoryRequirementsInfo2* info,
                         VkMemoryRequirements2* requirements) {
    (void)device;
    CHECK(info->sType == VK_STRUCTURE_TYPE_BUFFER_MEMORY_REQUIREMENTS_INFO_2);
    CHECK(info->buffer != VK_NULL_HANDLE);
    stub_requirements(requirements);
}

static VKAPI_ATTR VkResult VKAPI_CALL stub_bind_buffer(VkDevice device, VkBuffer buffer,
                                                       VkDeviceMemory memory, VkDeviceSize offset) {
    (void)device;
    (void)offset;
    CHECK(buffer != VK_NULL_HANDLE && memory != VK_NULL_HANDLE);
    return fail_bind ? VK_ERROR_OUT_OF_DEVICE_MEMORY : VK_SUCCESS;
}

/* Types: 0 device, 1 host coherent, 2 host cached and coherent, 3 device+host coherent */
static void make_allocator(vk_allocator_t* allocator) {
    vk_heap_info_t info;
    vk_allocator_fns_t fns;
    VkPhysicalDeviceMemoryProperties* const m = &info.memory;

    memset(&info, 0, sizeof(info));
    info.device = HANDLE(VkDevice, 1);
    m->memoryHeapCount = 2;
    m->memoryHeaps[0].size = 1024 * MiB;
    m->memoryHeaps[0].flags = VK_MEMORY_HEAP_DEVICE_LOCAL_BIT;
    m->memoryHeaps[1].size = 2048 * MiB;
    m->memoryTypeCount = 4;
    m->memoryTypes[0].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    m->memoryTypes[0].heapIndex = 0;
    m->memoryTypes[1].propertyFlags =
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    m->memoryTypes[1].heapIndex = 1;
    m->memoryTypes[2].propertyFlags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                      VK_MEMORY_PROPERTY_HOST_CACHED_BIT |
                                      VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    m->memoryTypes[2].heapIndex = 1;
    m->memoryTypes[3].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT |
                                      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                      VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    m->memoryTypes[3].heapIndex = 0;
    info.buffer_image_granularity = 1024;
    info.non_coherent_atom_size = 256;
    info.fns.allocate_memory = stub_allocate;
    info.fns.free_memory = stub_free;
    info.fns.map_memory = stub_map;
    info.fns.unmap_memory = stub_unmap;
    info.fns.flush_ranges = stub_flush;
    info.fns.invalidate_ranges = stub_flush;
    fns.create_image = stub_create_image;
    fns.destroy_image = stub_destroy_image;
    fns.image_requirements = stub_image_requirements;
    fns.bind_image = stub_bind_image;
    fns.create_buffer = stub_create_buffer;
    fns.destroy_buffer = stub_destroy_buffer;
    fns.buffer_requirements = stub_buffer_requirements;
    fns.bind_buffer = stub_bind_buffer;
    CHECK(vk_allocator_init(allocator, &info, &fns));
}

static int live(retro_atomic_int_t* count) {
    return retro_atomic_load_acquire_int(count);
}

static void test_requests(void) {
    vk_heap_request_t request;

    vk_allocator_request(VK_ALLOCATOR_DEVICE_LOCAL, &request);
    CHECK(request.flags == 0 && request.required == 0);
    CHECK(request.preferred == VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    CHECK(request.not_preferred == VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
    CHECK(request.image == VK_NULL_HANDLE && request.buffer == VK_NULL_HANDLE);
    vk_allocator_request(VK_ALLOCATOR_STREAM, &request);
    CHECK(request.flags == VK_HEAP_MAPPED);
    CHECK(request.preferred ==
          (VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT));
    CHECK(request.not_preferred == VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
    vk_allocator_request(VK_ALLOCATOR_UPLOAD, &request);
    CHECK(request.flags == VK_HEAP_MAPPED);
    CHECK(request.preferred == VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    CHECK(request.not_preferred ==
          (VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT));
    vk_allocator_request(VK_ALLOCATOR_DOWNLOAD, &request);
    CHECK(request.flags == VK_HEAP_MAPPED);
    CHECK(request.preferred ==
          (VK_MEMORY_PROPERTY_HOST_CACHED_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT));
    CHECK(request.not_preferred == VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
}

static void test_one_thread(void) {
    static const enum vk_allocator_usage usages[4] = {
        VK_ALLOCATOR_DEVICE_LOCAL, VK_ALLOCATOR_UPLOAD, VK_ALLOCATOR_DOWNLOAD, VK_ALLOCATOR_STREAM};
    static const uint32_t types[4] = {0, 1, 2, 3};
    vk_allocator_t allocator;
    VkImageCreateInfo image_info;
    VkBufferCreateInfo buffer_info;
    VkImage image = VK_NULL_HANDLE;
    VkBuffer buffer = VK_NULL_HANDLE;
    VkBuffer other = VK_NULL_HANDLE;
    vk_heap_alloc_t* allocation = 0;
    vk_heap_alloc_t* other_allocation = 0;
    uint32_t i;

    make_allocator(&allocator);
    memset(&image_info, 0, sizeof(image_info));
    image_info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    memset(&buffer_info, 0, sizeof(buffer_info));
    buffer_info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;

    /* An image: device memory that is not host visible, not mapped */
    CHECK(vk_allocator_image(&allocator, &image_info, 1, &image, &allocation) == VK_SUCCESS);
    CHECK(image != VK_NULL_HANDLE && allocation != 0);
    CHECK(allocation->type == 0 && allocation->mapped == 0);
    CHECK(live(&live_images) == 1 && live(&live_memories) == 1);
    /* Its block has room left, which is the slack of the device's heap */
    CHECK(vk_allocator_slack(&allocator, 0) > 0);
    CHECK(vk_allocator_slack(&allocator, 1) == 0);
    vk_allocator_image_destroy(&allocator, image, allocation);
    CHECK(live(&live_images) == 0);

    /* A buffer of each use lands in its kind of memory, mapped but for the device's */
    for (i = 0; i < 4; i++) {
        CHECK(vk_allocator_buffer(&allocator, &buffer_info, usages[i], 0, 1, &buffer,
                                  &allocation) == VK_SUCCESS);
        CHECK(buffer != VK_NULL_HANDLE && allocation != 0);
        CHECK(allocation->type == types[i]);
        CHECK((allocation->mapped != 0) == (i != 0));
        vk_allocator_buffer_destroy(&allocator, buffer, allocation);
    }
    CHECK(live(&live_buffers) == 0);

    /* Two buffers share a block, apart; one asked to be on its own has memory of its own, and
     * so has one the driver would rather have so */
    CHECK(vk_allocator_buffer(&allocator, &buffer_info, VK_ALLOCATOR_UPLOAD, 0, 1, &buffer,
                              &allocation) == VK_SUCCESS);
    CHECK(vk_allocator_buffer(&allocator, &buffer_info, VK_ALLOCATOR_UPLOAD, 0, 1, &other,
                              &other_allocation) == VK_SUCCESS);
    CHECK(allocation->memory == other_allocation->memory);
    CHECK(allocation->offset + allocation->size <= other_allocation->offset ||
          other_allocation->offset + other_allocation->size <= allocation->offset);
    vk_allocator_buffer_destroy(&allocator, other, other_allocation);
    CHECK(vk_allocator_buffer(&allocator, &buffer_info, VK_ALLOCATOR_UPLOAD, 1, 1, &other,
                              &other_allocation) == VK_SUCCESS);
    CHECK(allocation->memory != other_allocation->memory);
    CHECK(((stub_memory*)(size_t)other_allocation->memory)->dedicated);
    vk_allocator_buffer_destroy(&allocator, other, other_allocation);
    wants_dedicated = 1;
    CHECK(vk_allocator_buffer(&allocator, &buffer_info, VK_ALLOCATOR_UPLOAD, 0, 1, &other,
                              &other_allocation) == VK_SUCCESS);
    CHECK(allocation->memory != other_allocation->memory);
    wants_dedicated = 0;
    vk_allocator_buffer_destroy(&allocator, other, other_allocation);
    vk_allocator_buffer_destroy(&allocator, buffer, allocation);

    /* A step that fails leaves nothing behind: not made, no memory, not bound */
    fail_create = 1;
    CHECK(vk_allocator_image(&allocator, &image_info, 1, &image, &allocation) ==
          VK_ERROR_OUT_OF_HOST_MEMORY);
    CHECK(image == VK_NULL_HANDLE && allocation == 0);
    CHECK(vk_allocator_buffer(&allocator, &buffer_info, VK_ALLOCATOR_STREAM, 0, 1, &buffer,
                              &allocation) == VK_ERROR_OUT_OF_HOST_MEMORY);
    CHECK(buffer == VK_NULL_HANDLE && allocation == 0);
    fail_create = 0;
    fail_memory = 1;
    need_size = 200 * MiB; /* more than any block there is has room for */
    CHECK(vk_allocator_image(&allocator, &image_info, 1, &image, &allocation) != VK_SUCCESS);
    CHECK(image == VK_NULL_HANDLE && allocation == 0 && live(&live_images) == 0);
    CHECK(vk_allocator_buffer(&allocator, &buffer_info, VK_ALLOCATOR_STREAM, 0, 1, &buffer,
                              &allocation) != VK_SUCCESS);
    CHECK(buffer == VK_NULL_HANDLE && allocation == 0 && live(&live_buffers) == 0);
    fail_memory = 0;
    need_size = 4096;
    fail_bind = 1;
    /* (once first, for the blocks the heap keeps) */
    (void)vk_allocator_image(&allocator, &image_info, 1, &image, &allocation);
    (void)vk_allocator_buffer(&allocator, &buffer_info, VK_ALLOCATOR_DEVICE_LOCAL, 0, 1, &buffer,
                              &allocation);
    i = (uint32_t)vk_allocator_slack(&allocator, 0);
    CHECK(vk_allocator_image(&allocator, &image_info, 1, &image, &allocation) ==
          VK_ERROR_OUT_OF_DEVICE_MEMORY);
    CHECK(image == VK_NULL_HANDLE && allocation == 0 && live(&live_images) == 0);
    CHECK(vk_allocator_buffer(&allocator, &buffer_info, VK_ALLOCATOR_DEVICE_LOCAL, 0, 1, &buffer,
                              &allocation) == VK_ERROR_OUT_OF_DEVICE_MEMORY);
    CHECK(buffer == VK_NULL_HANDLE && allocation == 0 && live(&live_buffers) == 0);
    /* (the memory taken for them went back) */
    CHECK((uint32_t)vk_allocator_slack(&allocator, 0) == i);
    fail_bind = 0;

    /* Nothing to destroy is fine */
    vk_allocator_image_destroy(&allocator, VK_NULL_HANDLE, 0);
    vk_allocator_buffer_destroy(&allocator, VK_NULL_HANDLE, 0);

    vk_allocator_free(&allocator);
    CHECK(live(&live_memories) == 0);
    vk_allocator_free(&allocator);
}

/* ---- four threads at once ---- */

#define THREADS 4
#define ROUNDS 2000
#define HELD 8

static vk_allocator_t shared;

static void worker(void* arg) {
    const unsigned id = (unsigned)(size_t)arg;
    VkBufferCreateInfo buffer_info;
    VkBuffer buffers[HELD];
    vk_heap_alloc_t* allocations[HELD];
    unsigned seed = 12345u + id * 977u;
    unsigned i;

    memset(&buffer_info, 0, sizeof(buffer_info));
    buffer_info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    memset(buffers, 0, sizeof(buffers));
    memset(allocations, 0, sizeof(allocations));
    for (i = 0; i < ROUNDS; i++) {
        unsigned slot;

        seed = seed * 1103515245u + 12345u;
        slot = (seed >> 16) % HELD;
        if (allocations[slot]) {
            /* What was written is still there: nobody else was handed the same piece */
            CHECK(((unsigned char*)allocations[slot]->mapped)[0] == (unsigned char)(id + 1));
            CHECK(((unsigned char*)allocations[slot]->mapped)[4095] == (unsigned char)(id + 1));
            vk_allocator_buffer_destroy(&shared, buffers[slot], allocations[slot]);
            allocations[slot] = 0;
        } else {
            CHECK(vk_allocator_buffer(&shared, &buffer_info,
                                      (seed >> 20) & 1 ? VK_ALLOCATOR_UPLOAD : VK_ALLOCATOR_STREAM,
                                      0, 1, &buffers[slot], &allocations[slot]) == VK_SUCCESS);
            memset(allocations[slot]->mapped, (int)(id + 1), 4096);
        }
        if ((seed >> 24) % 16 == 0) {
            (void)vk_allocator_slack(&shared, 1);
        }
    }
    for (i = 0; i < HELD; i++) {
        if (allocations[i]) {
            vk_allocator_buffer_destroy(&shared, buffers[i], allocations[i]);
        }
    }
}

static void test_threads(void) {
    sthread_t* threads[THREADS];
    size_t i;

    make_allocator(&shared);
    for (i = 0; i < THREADS; i++) {
        threads[i] = sthread_create(worker, (void*)i);
        CHECK(threads[i] != 0);
    }
    for (i = 0; i < THREADS; i++) {
        sthread_join(threads[i]);
    }
    CHECK(live(&live_buffers) == 0);
    vk_allocator_free(&shared);
    CHECK(live(&live_memories) == 0);
}

int main(void) {
    test_requests();
    test_one_thread();
    test_threads();
    if (failures) {
        printf("vk_allocator_test: %d failed\n", failures);
        return 1;
    }
    printf("vk_allocator_test: all passed\n");
    return 0;
}
