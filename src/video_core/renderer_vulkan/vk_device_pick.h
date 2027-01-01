/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VK_DEVICE_PICK_H
#define VK_DEVICE_PICK_H

/* Which physical device the core runs on: the frontend's own where the
 * frontend names one (the picture is handed to it on the GPU, and an image's
 * memory cannot go from one GPU to another), else the one asked for by its
 * place in the list, else the best there is. And a driver's version as
 * people know it. Vulkan's functions come from the caller. */

#include <stddef.h>
#include <stdint.h>

#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include <vulkan/vulkan.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct vk_device_pick_fns {
    PFN_vkGetPhysicalDeviceProperties properties;
    PFN_vkGetPhysicalDeviceProperties2 properties2;
    PFN_vkGetPhysicalDeviceMemoryProperties memory;
} vk_device_pick_fns_t;

/* What one device is compared to another by */
typedef struct vk_device_worth {
    uint32_t api_version;
    /* (VkPhysicalDeviceType) */
    uint32_t device_type;
    /* The size of its biggest heap of memory of its own */
    uint64_t local_heap;
} vk_device_worth_t;

/* What @physical_device is worth */
void vk_device_worth(const vk_device_pick_fns_t* fns, VkPhysicalDevice physical_device,
                     vk_device_worth_t* worth);

/* Whether @left is the better to run on than @right: one with Vulkan
 * @api_version before one without, then a discrete GPU, then real hardware
 * (a software renderer says the system's memory is its own, and would win
 * the last comparison), then the most memory of its own. */
int vk_device_is_better(const vk_device_worth_t* left, const vk_device_worth_t* right,
                        uint32_t api_version);

/* How a device was picked */
#define VK_DEVICE_PICK_NONE 0     /* there is none, or none at the place asked for */
#define VK_DEVICE_PICK_FRONTEND 1 /* the frontend's */
#define VK_DEVICE_PICK_BEST 2
#define VK_DEVICE_PICK_ASKED 3 /* the one at the place asked for */

/* Picks among the @count devices at @devices, into *@picked its place in the
 * list. @frontend_id names the frontend's GPU, or is null for a frontend that
 * names none: VK_UUID_SIZE bytes of the device's UUID, or with
 * @frontend_is_luid VK_LUID_SIZE bytes of its LUID. Where no device is the
 * frontend's, @place is the one asked for, or negative for the best: the
 * first of equals. Returns how it was picked. */
int vk_device_pick(const vk_device_pick_fns_t* fns, const VkPhysicalDevice* devices, uint32_t count,
                   const uint8_t* frontend_id, int frontend_is_luid, int place,
                   uint32_t api_version, uint32_t* picked);

/* The memory of a device the core may fill */
typedef struct vk_device_budget {
    uint64_t total;
    /* The heaps that count toward it */
    uint32_t heaps[VK_MAX_MEMORY_HEAPS];
    uint32_t heap_count;
} vk_device_budget_t;

/* What of @memory the core may fill. A discrete GPU (@is_integrated zero) has
 * its own heaps only, less an eighth for the system, a GiB at most. An
 * integrated one has them all, less what is taken already and 8 GiB for the
 * system, and 2 GiB at least. @usage is what the driver says of each heap
 * (VK_EXT_memory_budget), or null for a device that says nothing: then a heap
 * is its size, and nothing of it is taken. */
void vk_device_budget(const VkPhysicalDeviceMemoryProperties* memory,
                      const VkPhysicalDeviceMemoryBudgetPropertiesEXT* usage, int is_integrated,
                      vk_device_budget_t* budget);

/* What there is of @budget's heaps now, into *@total, and what is taken of
 * them, into *@taken, as the driver says in @usage: other programs take of
 * it too. Never more than the budget. */
void vk_device_budget_now(const vk_device_budget_t* budget,
                          const VkPhysicalDeviceMemoryBudgetPropertiesEXT* usage, uint64_t* total,
                          uint64_t* taken);

/* The room a driver's version needs as text */
#define VK_DEVICE_VERSION_CHARS 48

/* @version of the driver @driver_id (VkDriverId) as people know it, into the
 * @size characters at @out, which is ended: NVIDIA's four numbers, Intel's
 * two on Windows, and Vulkan's three for the rest */
void vk_device_driver_version(uint32_t driver_id, uint32_t version, char* out, size_t size);

#ifdef __cplusplus
}
#endif

#endif /* VK_DEVICE_PICK_H */
