/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VK_ALLOCATOR_H
#define VK_ALLOCATOR_H

/* Images and buffers with memory of the renderer's heap (vk_heap.h) bound.
 * The heap is one thread's at a time, and images and buffers are made from
 * several: only the taking and giving back of memory is serialized, in a
 * combiner (common/combine.h), which no thread waits in behind a lock; the
 * image or buffer itself is made, bound and destroyed outside it. Vulkan's
 * functions come from the caller. */

#include <stdint.h>

#include "common/combine.h"
#include "video_core/renderer_vulkan/vk_heap.h"

#ifdef __cplusplus
extern "C" {
#endif

/* What a buffer's memory is for */
enum vk_allocator_usage {
    /* Device local, never mapped */
    VK_ALLOCATOR_DEVICE_LOCAL,
    /* Mapped, written by the host in order; host memory preferred */
    VK_ALLOCATOR_UPLOAD,
    /* Mapped, read back by the host; cached host memory preferred */
    VK_ALLOCATOR_DOWNLOAD,
    /* Mapped, written by the host in order; device local preferred */
    VK_ALLOCATOR_STREAM
};

typedef struct vk_allocator_fns {
    PFN_vkCreateImage create_image;
    PFN_vkDestroyImage destroy_image;
    PFN_vkGetImageMemoryRequirements2 image_requirements;
    PFN_vkBindImageMemory bind_image;
    PFN_vkCreateBuffer create_buffer;
    PFN_vkDestroyBuffer destroy_buffer;
    PFN_vkGetBufferMemoryRequirements2 buffer_requirements;
    PFN_vkBindBufferMemory bind_buffer;
} vk_allocator_fns_t;

typedef struct vk_allocator {
    vk_allocator_fns_t fns;
    VkDevice device;
    vk_heap_t* heap;
    combiner_t combiner;
} vk_allocator_t;

/* Makes the heap of @heap_info. Returns 0 without memory for it. */
int vk_allocator_init(vk_allocator_t* allocator, const vk_heap_info_t* heap_info,
                      const vk_allocator_fns_t* fns);
void vk_allocator_free(vk_allocator_t* allocator);

/* The kinds of memory asked of the heap for @usage */
void vk_allocator_request(enum vk_allocator_usage usage, vk_heap_request_t* request);

/* An image with device local memory bound. Over the heap's budget it fails
 * with VK_ERROR_OUT_OF_DEVICE_MEMORY if @within_budget. Nothing is left
 * behind where it fails, and *@image and *@allocation are null. */
VkResult vk_allocator_image(vk_allocator_t* allocator, const VkImageCreateInfo* info,
                            int within_budget, VkImage* image, vk_heap_alloc_t** allocation);
/* A buffer with memory for @usage bound; @dedicated gives it memory of its
 * own. As vk_allocator_image otherwise. */
VkResult vk_allocator_buffer(vk_allocator_t* allocator, const VkBufferCreateInfo* info,
                             enum vk_allocator_usage usage, int dedicated, int within_budget,
                             VkBuffer* buffer, vk_heap_alloc_t** allocation);

/* Either may be null */
void vk_allocator_image_destroy(vk_allocator_t* allocator, VkImage image,
                                vk_heap_alloc_t* allocation);
void vk_allocator_buffer_destroy(vk_allocator_t* allocator, VkBuffer buffer,
                                 vk_heap_alloc_t* allocation);

/* The bytes that are free in the blocks taken of the memory heap @heap_index */
uint64_t vk_allocator_slack(vk_allocator_t* allocator, uint32_t heap_index);

#ifdef __cplusplus
}
#endif

#endif /* VK_ALLOCATOR_H */
