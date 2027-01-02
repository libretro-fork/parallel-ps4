/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <string.h>

#include "video_core/renderer_vulkan/vk_allocator.h"

int vk_allocator_init(vk_allocator_t* allocator, const vk_heap_info_t* heap_info,
                      const vk_allocator_fns_t* fns) {
    allocator->fns = *fns;
    allocator->device = heap_info->device;
    allocator->heap = vk_heap_create(heap_info);
    if (!allocator->heap) {
        return 0;
    }
    combiner_init(&allocator->combiner);
    return 1;
}

void vk_allocator_free(vk_allocator_t* allocator) {
    if (allocator->heap) {
        combiner_free(&allocator->combiner);
        vk_heap_destroy(allocator->heap);
        allocator->heap = 0;
    }
}

void vk_allocator_request(enum vk_allocator_usage usage, vk_heap_request_t* request) {
    memset(request, 0, sizeof(*request));
    switch (usage) {
    case VK_ALLOCATOR_DEVICE_LOCAL:
        request->preferred = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
        /* Leaves the host visible device memory (the BAR) to what is mapped */
        request->not_preferred = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
        break;
    case VK_ALLOCATOR_STREAM:
        request->flags = VK_HEAP_MAPPED;
        request->preferred =
            VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        request->not_preferred = VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
        break;
    case VK_ALLOCATOR_UPLOAD:
        request->flags = VK_HEAP_MAPPED;
        request->preferred = VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        request->not_preferred =
            VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
        break;
    case VK_ALLOCATOR_DOWNLOAD:
        request->flags = VK_HEAP_MAPPED;
        request->preferred =
            VK_MEMORY_PROPERTY_HOST_CACHED_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        request->not_preferred = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
        break;
    }
}

/* What runs in the combiner */
typedef struct allocator_take {
    vk_heap_t* heap;
    const VkMemoryRequirements* requirements;
    int driver_dedicated;
    const vk_heap_request_t* request;
    vk_heap_alloc_t** allocation;
    VkResult result;
} allocator_take_t;

static void allocator_take_run(void* ctx) {
    allocator_take_t* const take = (allocator_take_t*)ctx;

    take->result = vk_heap_alloc(take->heap, take->requirements, take->driver_dedicated,
                                 take->request, take->allocation);
}

typedef struct allocator_give {
    vk_heap_t* heap;
    vk_heap_alloc_t* allocation;
} allocator_give_t;

static void allocator_give_run(void* ctx) {
    allocator_give_t* const give = (allocator_give_t*)ctx;

    vk_heap_free(give->heap, give->allocation);
}

typedef struct allocator_usage {
    vk_heap_t* heap;
    uint32_t heap_index;
    uint64_t slack;
} allocator_usage_t;

static void allocator_usage_run(void* ctx) {
    allocator_usage_t* const usage = (allocator_usage_t*)ctx;
    VkDeviceSize reserved = 0;
    VkDeviceSize used = 0;

    vk_heap_usage(usage->heap, usage->heap_index, &reserved, &used);
    usage->slack = reserved > used ? reserved - used : 0;
}

static VkResult allocator_take(vk_allocator_t* allocator, const VkMemoryRequirements2* requirements,
                               const VkMemoryDedicatedRequirements* dedicated,
                               const vk_heap_request_t* request, vk_heap_alloc_t** allocation) {
    allocator_take_t take;

    take.heap = allocator->heap;
    take.requirements = &requirements->memoryRequirements;
    take.driver_dedicated =
        dedicated->requiresDedicatedAllocation || dedicated->prefersDedicatedAllocation;
    take.request = request;
    take.allocation = allocation;
    take.result = VK_ERROR_UNKNOWN;
    combiner_run(&allocator->combiner, allocator_take_run, &take);
    return take.result;
}

static void allocator_give(vk_allocator_t* allocator, vk_heap_alloc_t* allocation) {
    allocator_give_t give;

    if (!allocation) {
        return;
    }
    give.heap = allocator->heap;
    give.allocation = allocation;
    combiner_run(&allocator->combiner, allocator_give_run, &give);
}

static void allocator_requirements(VkMemoryRequirements2* requirements,
                                   VkMemoryDedicatedRequirements* dedicated) {
    memset(dedicated, 0, sizeof(*dedicated));
    dedicated->sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS;
    memset(requirements, 0, sizeof(*requirements));
    requirements->sType = VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2;
    requirements->pNext = dedicated;
}

VkResult vk_allocator_image(vk_allocator_t* allocator, const VkImageCreateInfo* info,
                            int within_budget, VkImage* image, vk_heap_alloc_t** allocation) {
    VkImageMemoryRequirementsInfo2 requirements_info;
    VkMemoryDedicatedRequirements dedicated;
    VkMemoryRequirements2 requirements;
    vk_heap_request_t request;
    VkImage made = VK_NULL_HANDLE;
    VkResult result;

    *image = VK_NULL_HANDLE;
    *allocation = 0;
    result = allocator->fns.create_image(allocator->device, info, 0, &made);
    if (result != VK_SUCCESS) {
        return result;
    }
    memset(&requirements_info, 0, sizeof(requirements_info));
    requirements_info.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_REQUIREMENTS_INFO_2;
    requirements_info.image = made;
    allocator_requirements(&requirements, &dedicated);
    allocator->fns.image_requirements(allocator->device, &requirements_info, &requirements);

    vk_allocator_request(VK_ALLOCATOR_DEVICE_LOCAL, &request);
    request.image = made;
    if (info->tiling == VK_IMAGE_TILING_LINEAR) {
        request.flags |= VK_HEAP_LINEAR;
    }
    if (within_budget) {
        request.flags |= VK_HEAP_WITHIN_BUDGET;
    }
    result = allocator_take(allocator, &requirements, &dedicated, &request, allocation);
    if (result == VK_SUCCESS) {
        result = allocator->fns.bind_image(allocator->device, made, (*allocation)->memory,
                                           (*allocation)->offset);
    }
    if (result != VK_SUCCESS) {
        allocator->fns.destroy_image(allocator->device, made, 0);
        allocator_give(allocator, *allocation);
        *allocation = 0;
        return result;
    }
    *image = made;
    return VK_SUCCESS;
}

VkResult vk_allocator_buffer(vk_allocator_t* allocator, const VkBufferCreateInfo* info,
                             enum vk_allocator_usage usage, int dedicated_memory, int within_budget,
                             VkBuffer* buffer, vk_heap_alloc_t** allocation) {
    VkBufferMemoryRequirementsInfo2 requirements_info;
    VkMemoryDedicatedRequirements dedicated;
    VkMemoryRequirements2 requirements;
    vk_heap_request_t request;
    VkBuffer made = VK_NULL_HANDLE;
    VkResult result;

    *buffer = VK_NULL_HANDLE;
    *allocation = 0;
    result = allocator->fns.create_buffer(allocator->device, info, 0, &made);
    if (result != VK_SUCCESS) {
        return result;
    }
    memset(&requirements_info, 0, sizeof(requirements_info));
    requirements_info.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_REQUIREMENTS_INFO_2;
    requirements_info.buffer = made;
    allocator_requirements(&requirements, &dedicated);
    allocator->fns.buffer_requirements(allocator->device, &requirements_info, &requirements);

    vk_allocator_request(usage, &request);
    request.buffer = made;
    request.flags |= VK_HEAP_LINEAR;
    if (dedicated_memory) {
        request.flags |= VK_HEAP_DEDICATED;
    }
    if (within_budget) {
        request.flags |= VK_HEAP_WITHIN_BUDGET;
    }
    result = allocator_take(allocator, &requirements, &dedicated, &request, allocation);
    if (result == VK_SUCCESS) {
        result = allocator->fns.bind_buffer(allocator->device, made, (*allocation)->memory,
                                            (*allocation)->offset);
    }
    if (result != VK_SUCCESS) {
        allocator->fns.destroy_buffer(allocator->device, made, 0);
        allocator_give(allocator, *allocation);
        *allocation = 0;
        return result;
    }
    *buffer = made;
    return VK_SUCCESS;
}

void vk_allocator_image_destroy(vk_allocator_t* allocator, VkImage image,
                                vk_heap_alloc_t* allocation) {
    if (image != VK_NULL_HANDLE) {
        allocator->fns.destroy_image(allocator->device, image, 0);
    }
    allocator_give(allocator, allocation);
}

void vk_allocator_buffer_destroy(vk_allocator_t* allocator, VkBuffer buffer,
                                 vk_heap_alloc_t* allocation) {
    if (buffer != VK_NULL_HANDLE) {
        allocator->fns.destroy_buffer(allocator->device, buffer, 0);
    }
    allocator_give(allocator, allocation);
}

uint64_t vk_allocator_slack(vk_allocator_t* allocator, uint32_t heap_index) {
    allocator_usage_t usage;

    usage.heap = allocator->heap;
    usage.heap_index = heap_index;
    usage.slack = 0;
    combiner_run(&allocator->combiner, allocator_usage_run, &usage);
    return usage.slack;
}
