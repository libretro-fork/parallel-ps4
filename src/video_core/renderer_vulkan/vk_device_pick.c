/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <string.h>

#include "video_core/renderer_vulkan/vk_device_pick.h"

void vk_device_worth(const vk_device_pick_fns_t* fns, VkPhysicalDevice physical_device,
                     vk_device_worth_t* worth) {
    VkPhysicalDeviceProperties properties;
    VkPhysicalDeviceMemoryProperties memory;
    uint32_t i;

    memset(&properties, 0, sizeof(properties));
    memset(&memory, 0, sizeof(memory));
    fns->properties(physical_device, &properties);
    fns->memory(physical_device, &memory);
    worth->api_version = properties.apiVersion;
    worth->device_type = (uint32_t)properties.deviceType;
    worth->local_heap = 0;
    for (i = 0; i < memory.memoryHeapCount && i < VK_MAX_MEMORY_HEAPS; i++) {
        const VkMemoryHeap* const heap = &memory.memoryHeaps[i];

        if ((heap->flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) && heap->size > worth->local_heap) {
            worth->local_heap = heap->size;
        }
    }
}

int vk_device_is_better(const vk_device_worth_t* left, const vk_device_worth_t* right,
                        uint32_t api_version) {
    const int left_has_api = left->api_version >= api_version;
    const int right_has_api = right->api_version >= api_version;
    const int left_is_discrete =
        left->device_type == (uint32_t)VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU;
    const int right_is_discrete =
        right->device_type == (uint32_t)VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU;
    const int left_is_cpu = left->device_type == (uint32_t)VK_PHYSICAL_DEVICE_TYPE_CPU;
    const int right_is_cpu = right->device_type == (uint32_t)VK_PHYSICAL_DEVICE_TYPE_CPU;

    if (left_has_api != right_has_api) {
        return left_has_api;
    }
    if (left_is_discrete != right_is_discrete) {
        return left_is_discrete;
    }
    if (left_is_cpu != right_is_cpu) {
        return right_is_cpu;
    }
    return left->local_heap > right->local_heap;
}

static int device_is_frontends(const vk_device_pick_fns_t* fns, VkPhysicalDevice physical_device,
                               const uint8_t* frontend_id, int frontend_is_luid) {
    VkPhysicalDeviceIDProperties ids;
    VkPhysicalDeviceProperties2 properties;

    memset(&ids, 0, sizeof(ids));
    ids.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES;
    memset(&properties, 0, sizeof(properties));
    properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    properties.pNext = &ids;
    fns->properties2(physical_device, &properties);
    if (frontend_is_luid) {
        return ids.deviceLUIDValid && memcmp(ids.deviceLUID, frontend_id, VK_LUID_SIZE) == 0;
    }
    return memcmp(ids.deviceUUID, frontend_id, VK_UUID_SIZE) == 0;
}

int vk_device_pick(const vk_device_pick_fns_t* fns, const VkPhysicalDevice* devices, uint32_t count,
                   const uint8_t* frontend_id, int frontend_is_luid, int place,
                   uint32_t api_version, uint32_t* picked) {
    vk_device_worth_t best;
    uint32_t i;

    if (count == 0) {
        return VK_DEVICE_PICK_NONE;
    }
    if (frontend_id) {
        for (i = 0; i < count; i++) {
            if (device_is_frontends(fns, devices[i], frontend_id, frontend_is_luid)) {
                *picked = i;
                return VK_DEVICE_PICK_FRONTEND;
            }
        }
    }
    if (place >= 0) {
        if ((uint32_t)place >= count) {
            return VK_DEVICE_PICK_NONE;
        }
        *picked = (uint32_t)place;
        return VK_DEVICE_PICK_ASKED;
    }
    *picked = 0;
    vk_device_worth(fns, devices[0], &best);
    for (i = 1; i < count; i++) {
        vk_device_worth_t worth;

        vk_device_worth(fns, devices[i], &worth);
        if (vk_device_is_better(&worth, &best, api_version)) {
            best = worth;
            *picked = i;
        }
    }
    return VK_DEVICE_PICK_BEST;
}

/* @number in decimal at @out, which has room for @room more characters and
 * the end; returns how many were written */
static size_t version_number(uint32_t number, char* out, size_t room) {
    char digits[10];
    size_t count = 0;
    size_t written = 0;

    do {
        digits[count++] = (char)('0' + number % 10u);
        number /= 10u;
    } while (number != 0);
    while (count != 0 && written < room) {
        out[written++] = digits[--count];
    }
    return written;
}

void vk_device_driver_version(uint32_t driver_id, uint32_t version, char* out, size_t size) {
    uint32_t numbers[4];
    uint32_t count;
    uint32_t i;
    size_t at = 0;

    if (size == 0) {
        return;
    }
    /* As vulkan.gpuinfo.org reads them */
    if (driver_id == (uint32_t)VK_DRIVER_ID_NVIDIA_PROPRIETARY) {
        numbers[0] = (version >> 22) & 0x3ffu;
        numbers[1] = (version >> 14) & 0x0ffu;
        numbers[2] = (version >> 6) & 0x0ffu;
        numbers[3] = version & 0x003fu;
        count = 4;
    } else if (driver_id == (uint32_t)VK_DRIVER_ID_INTEL_PROPRIETARY_WINDOWS) {
        numbers[0] = version >> 14;
        numbers[1] = version & 0x3fffu;
        count = 2;
    } else {
        numbers[0] = VK_VERSION_MAJOR(version);
        numbers[1] = VK_VERSION_MINOR(version);
        numbers[2] = VK_VERSION_PATCH(version);
        count = 3;
    }
    for (i = 0; i < count; i++) {
        if (i != 0 && at < size - 1) {
            out[at++] = '.';
        }
        at += version_number(numbers[i], out + at, size - 1 - at);
    }
    out[at] = '\0';
}

#define BUDGET_GIB ((uint64_t)1 << 30)

void vk_device_budget(const VkPhysicalDeviceMemoryProperties* memory,
                      const VkPhysicalDeviceMemoryBudgetPropertiesEXT* usage, int is_integrated,
                      vk_device_budget_t* budget) {
    uint64_t taken = 0;
    uint32_t i;

    budget->total = 0;
    budget->heap_count = 0;
    for (i = 0; i < memory->memoryHeapCount && i < VK_MAX_MEMORY_HEAPS; i++) {
        const VkMemoryHeap* const heap = &memory->memoryHeaps[i];

        if (!is_integrated && !(heap->flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)) {
            continue;
        }
        budget->heaps[budget->heap_count++] = i;
        if (usage) {
            taken += usage->heapUsage[i];
            budget->total += usage->heapBudget[i];
        } else {
            budget->total += heap->size;
        }
    }
    if (!is_integrated) {
        const uint64_t eighth = budget->total / 8;

        budget->total -= eighth < BUDGET_GIB ? eighth : BUDGET_GIB;
    } else {
        /* (what is taken can be more than the budget: the driver counts other programs) */
        const uint64_t left = budget->total > taken ? budget->total - taken : 0;

        budget->total = left > 10 * BUDGET_GIB ? left - 8 * BUDGET_GIB : 2 * BUDGET_GIB;
    }
}

void vk_device_budget_now(const vk_device_budget_t* budget,
                          const VkPhysicalDeviceMemoryBudgetPropertiesEXT* usage, uint64_t* total,
                          uint64_t* taken) {
    uint32_t i;

    *total = 0;
    *taken = 0;
    for (i = 0; i < budget->heap_count; i++) {
        *total += usage->heapBudget[budget->heaps[i]];
        *taken += usage->heapUsage[budget->heaps[i]];
    }
    if (*total > budget->total) {
        *total = budget->total;
    }
}
