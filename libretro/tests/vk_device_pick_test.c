/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Which physical device is run on, and a driver's version as text
 * (video_core/renderer_vulkan/vk_device_pick.h), against made-up devices. */

#include <stdio.h>
#include <string.h>

#include "video_core/renderer_vulkan/vk_device_pick.h"

static int failures;

#define CHECK(what)                                                                                \
    do {                                                                                           \
        if (!(what)) {                                                                             \
            printf("vk_device_pick_test: line %d: %s\n", __LINE__, #what);                         \
            failures++;                                                                            \
        }                                                                                          \
    } while (0)

#define API_WANTED VK_API_VERSION_1_3
#define GIB ((VkDeviceSize)1 << 30)

typedef struct made_up_device {
    uint32_t api_version;
    VkPhysicalDeviceType type;
    VkDeviceSize local_heap;
    VkDeviceSize shared_heap;
    uint8_t uuid[VK_UUID_SIZE];
    uint8_t luid[VK_LUID_SIZE];
    int has_luid;
} made_up_device_t;

static uint32_t made_up_id_asks;

static void VKAPI_CALL made_up_properties(VkPhysicalDevice device,
                                          VkPhysicalDeviceProperties* out) {
    const made_up_device_t* const made_up = (const made_up_device_t*)device;

    out->apiVersion = made_up->api_version;
    out->deviceType = made_up->type;
}

static void VKAPI_CALL made_up_properties2(VkPhysicalDevice device,
                                           VkPhysicalDeviceProperties2* out) {
    const made_up_device_t* const made_up = (const made_up_device_t*)device;
    VkPhysicalDeviceIDProperties* const ids = (VkPhysicalDeviceIDProperties*)out->pNext;

    made_up_id_asks++;
    CHECK(out->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2);
    CHECK(ids && ids->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES);
    memcpy(ids->deviceUUID, made_up->uuid, VK_UUID_SIZE);
    memcpy(ids->deviceLUID, made_up->luid, VK_LUID_SIZE);
    ids->deviceLUIDValid = made_up->has_luid ? VK_TRUE : VK_FALSE;
}

static void VKAPI_CALL made_up_memory(VkPhysicalDevice device,
                                      VkPhysicalDeviceMemoryProperties* out) {
    const made_up_device_t* const made_up = (const made_up_device_t*)device;

    /* The shared one first and bigger: it is not the one that counts */
    out->memoryHeapCount = 3;
    out->memoryHeaps[0].size = made_up->shared_heap;
    out->memoryHeaps[0].flags = 0;
    out->memoryHeaps[1].size = made_up->local_heap / 2;
    out->memoryHeaps[1].flags = VK_MEMORY_HEAP_DEVICE_LOCAL_BIT;
    out->memoryHeaps[2].size = made_up->local_heap;
    out->memoryHeaps[2].flags = VK_MEMORY_HEAP_DEVICE_LOCAL_BIT;
}

static made_up_device_t made_up[4];
static VkPhysicalDevice handles[4];
static vk_device_pick_fns_t fns;

static void device_is(uint32_t at, uint32_t api_version, VkPhysicalDeviceType type,
                      VkDeviceSize local_gib, uint8_t id) {
    memset(&made_up[at], 0, sizeof(made_up[at]));
    made_up[at].api_version = api_version;
    made_up[at].type = type;
    made_up[at].local_heap = local_gib * GIB;
    made_up[at].shared_heap = 64 * GIB;
    memset(made_up[at].uuid, id, VK_UUID_SIZE);
    memset(made_up[at].luid, id + 0x40, VK_LUID_SIZE);
    made_up[at].has_luid = 1;
    handles[at] = (VkPhysicalDevice)&made_up[at];
}

static void test_worth(void) {
    vk_device_worth_t worth;
    vk_device_worth_t other;

    device_is(0, VK_API_VERSION_1_3, VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU, 24, 1);
    vk_device_worth(&fns, handles[0], &worth);
    CHECK(worth.api_version == VK_API_VERSION_1_3);
    CHECK(worth.device_type == (uint32_t)VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU);
    CHECK(worth.local_heap == 24 * GIB);

    other = worth;
    CHECK(!vk_device_is_better(&worth, &other, API_WANTED));
    /* The version wanted before everything else */
    other.api_version = VK_API_VERSION_1_2;
    other.local_heap = 48 * GIB;
    CHECK(vk_device_is_better(&worth, &other, API_WANTED));
    CHECK(!vk_device_is_better(&other, &worth, API_WANTED));
    /* Neither has it: the rest decides */
    worth.api_version = VK_API_VERSION_1_1;
    CHECK(vk_device_is_better(&other, &worth, API_WANTED));
    /* A discrete GPU before an integrated one with more memory */
    worth.api_version = other.api_version = VK_API_VERSION_1_3;
    other.device_type = (uint32_t)VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU;
    CHECK(vk_device_is_better(&worth, &other, API_WANTED));
    CHECK(!vk_device_is_better(&other, &worth, API_WANTED));
    /* Real hardware before a software renderer with more memory */
    worth.device_type = (uint32_t)VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU;
    other.device_type = (uint32_t)VK_PHYSICAL_DEVICE_TYPE_CPU;
    CHECK(vk_device_is_better(&worth, &other, API_WANTED));
    CHECK(!vk_device_is_better(&other, &worth, API_WANTED));
    /* Then the most memory */
    other.device_type = (uint32_t)VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU;
    CHECK(vk_device_is_better(&other, &worth, API_WANTED));
    CHECK(!vk_device_is_better(&worth, &other, API_WANTED));
}

static void test_pick(void) {
    uint8_t id[VK_UUID_SIZE];
    uint32_t picked = 99;

    device_is(0, VK_API_VERSION_1_3, VK_PHYSICAL_DEVICE_TYPE_CPU, 64, 1);
    device_is(1, VK_API_VERSION_1_3, VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU, 8, 2);
    device_is(2, VK_API_VERSION_1_3, VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU, 32, 3);
    device_is(3, VK_API_VERSION_1_3, VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU, 32, 4);

    /* None */
    CHECK(vk_device_pick(&fns, handles, 0, 0, 0, -1, API_WANTED, &picked) == VK_DEVICE_PICK_NONE);
    CHECK(picked == 99);

    /* The best, and the first of equals */
    made_up_id_asks = 0;
    CHECK(vk_device_pick(&fns, handles, 4, 0, 0, -1, API_WANTED, &picked) == VK_DEVICE_PICK_BEST);
    CHECK(picked == 2);
    CHECK(made_up_id_asks == 0);
    made_up[3].local_heap = 48 * GIB;
    CHECK(vk_device_pick(&fns, handles, 4, 0, 0, -1, API_WANTED, &picked) == VK_DEVICE_PICK_BEST);
    CHECK(picked == 3);
    CHECK(vk_device_pick(&fns, handles, 2, 0, 0, -1, API_WANTED, &picked) == VK_DEVICE_PICK_BEST);
    CHECK(picked == 1);
    CHECK(vk_device_pick(&fns, handles, 1, 0, 0, -1, API_WANTED, &picked) == VK_DEVICE_PICK_BEST);
    CHECK(picked == 0);
    /* A discrete GPU too old for the core is not it */
    made_up[2].api_version = made_up[3].api_version = VK_API_VERSION_1_2;
    CHECK(vk_device_pick(&fns, handles, 4, 0, 0, -1, API_WANTED, &picked) == VK_DEVICE_PICK_BEST);
    CHECK(picked == 1);
    made_up[2].api_version = made_up[3].api_version = VK_API_VERSION_1_3;

    /* The one asked for by its place */
    CHECK(vk_device_pick(&fns, handles, 4, 0, 0, 0, API_WANTED, &picked) == VK_DEVICE_PICK_ASKED);
    CHECK(picked == 0);
    CHECK(vk_device_pick(&fns, handles, 4, 0, 0, 3, API_WANTED, &picked) == VK_DEVICE_PICK_ASKED);
    CHECK(picked == 3);
    picked = 99;
    CHECK(vk_device_pick(&fns, handles, 4, 0, 0, 4, API_WANTED, &picked) == VK_DEVICE_PICK_NONE);
    CHECK(picked == 99);

    /* The frontend's, whatever else is asked for or better */
    memset(id, 2, sizeof(id));
    CHECK(vk_device_pick(&fns, handles, 4, id, 0, -1, API_WANTED, &picked) ==
          VK_DEVICE_PICK_FRONTEND);
    CHECK(picked == 1);
    CHECK(vk_device_pick(&fns, handles, 4, id, 0, 3, API_WANTED, &picked) ==
          VK_DEVICE_PICK_FRONTEND);
    CHECK(picked == 1);
    /* By its adapter's number: the first bytes only, and only where the device has one */
    memset(id, 0xee, sizeof(id));
    memset(id, 0x43, VK_LUID_SIZE);
    CHECK(vk_device_pick(&fns, handles, 4, id, 1, -1, API_WANTED, &picked) ==
          VK_DEVICE_PICK_FRONTEND);
    CHECK(picked == 2);
    made_up[2].has_luid = 0;
    CHECK(vk_device_pick(&fns, handles, 4, id, 1, -1, API_WANTED, &picked) == VK_DEVICE_PICK_BEST);
    CHECK(picked == 3);
    made_up[2].has_luid = 1;
    /* A frontend on a GPU that is not in the list: as if it named none */
    memset(id, 9, sizeof(id));
    CHECK(vk_device_pick(&fns, handles, 4, id, 0, -1, API_WANTED, &picked) == VK_DEVICE_PICK_BEST);
    CHECK(picked == 3);
    CHECK(vk_device_pick(&fns, handles, 4, id, 0, 0, API_WANTED, &picked) == VK_DEVICE_PICK_ASKED);
    CHECK(picked == 0);
}

static void test_version(void) {
    char text[VK_DEVICE_VERSION_CHARS + 2];

    /* NVIDIA 566.36.0.0 */
    memset(text, '#', sizeof(text));
    vk_device_driver_version((uint32_t)VK_DRIVER_ID_NVIDIA_PROPRIETARY, (566u << 22) | (36u << 14),
                             text, VK_DEVICE_VERSION_CHARS);
    CHECK(strcmp(text, "566.36.0.0") == 0);
    CHECK(text[VK_DEVICE_VERSION_CHARS] == '#');
    vk_device_driver_version((uint32_t)VK_DRIVER_ID_NVIDIA_PROPRIETARY,
                             (1023u << 22) | (255u << 14) | (255u << 6) | 63u, text,
                             VK_DEVICE_VERSION_CHARS);
    CHECK(strcmp(text, "1023.255.255.63") == 0);
    /* Intel on Windows 101.5333 */
    vk_device_driver_version((uint32_t)VK_DRIVER_ID_INTEL_PROPRIETARY_WINDOWS, (101u << 14) | 5333u,
                             text, VK_DEVICE_VERSION_CHARS);
    CHECK(strcmp(text, "101.5333") == 0);
    /* The rest: Vulkan's three */
    vk_device_driver_version((uint32_t)VK_DRIVER_ID_MESA_RADV, VK_MAKE_VERSION(25, 0, 7), text,
                             VK_DEVICE_VERSION_CHARS);
    CHECK(strcmp(text, "25.0.7") == 0);
    vk_device_driver_version((uint32_t)VK_DRIVER_ID_MESA_LLVMPIPE, 0, text,
                             VK_DEVICE_VERSION_CHARS);
    CHECK(strcmp(text, "0.0.0") == 0);
    vk_device_driver_version(0, 0xffffffffu, text, VK_DEVICE_VERSION_CHARS);
    CHECK(strcmp(text, "1023.1023.4095") == 0);
    /* Room for less than it is: cut, ended, and nothing written past it */
    memset(text, '#', sizeof(text));
    vk_device_driver_version((uint32_t)VK_DRIVER_ID_NVIDIA_PROPRIETARY, (566u << 22) | (36u << 14),
                             text, 6);
    CHECK(strcmp(text, "566.3") == 0);
    CHECK(text[6] == '#');
    memset(text, '#', sizeof(text));
    vk_device_driver_version(0, VK_MAKE_VERSION(1, 2, 3), text, 1);
    CHECK(text[0] == '\0' && text[1] == '#');
    vk_device_driver_version(0, VK_MAKE_VERSION(1, 2, 3), text, 0);
    CHECK(text[0] == '\0' && text[1] == '#');
    memset(text, '#', sizeof(text));
    vk_device_driver_version(0, VK_MAKE_VERSION(1, 2, 3), text, 3);
    CHECK(strcmp(text, "1.") == 0 && text[3] == '#');
}

static void test_budget(void) {
    VkPhysicalDeviceMemoryProperties memory;
    VkPhysicalDeviceMemoryBudgetPropertiesEXT usage;
    vk_device_budget_t budget;
    uint64_t total;
    uint64_t taken;

    memset(&memory, 0, sizeof(memory));
    memset(&usage, 0, sizeof(usage));
    memory.memoryHeapCount = 3;
    memory.memoryHeaps[0].size = 32 * GIB;
    memory.memoryHeaps[0].flags = VK_MEMORY_HEAP_DEVICE_LOCAL_BIT;
    memory.memoryHeaps[1].size = 64 * GIB;
    memory.memoryHeaps[2].size = GIB / 4;
    memory.memoryHeaps[2].flags = VK_MEMORY_HEAP_DEVICE_LOCAL_BIT;
    usage.heapBudget[0] = 30 * GIB;
    usage.heapUsage[0] = 3 * GIB;
    usage.heapBudget[1] = 60 * GIB;
    usage.heapUsage[1] = 20 * GIB;
    usage.heapBudget[2] = GIB / 4;

    /* A discrete GPU: its own heaps, less a GiB for the system */
    vk_device_budget(&memory, &usage, 0, &budget);
    CHECK(budget.heap_count == 2 && budget.heaps[0] == 0 && budget.heaps[1] == 2);
    CHECK(budget.total == 30 * GIB + GIB / 4 - GIB);
    /* One that says nothing of its heaps: their sizes */
    vk_device_budget(&memory, 0, 0, &budget);
    CHECK(budget.heap_count == 2);
    CHECK(budget.total == 32 * GIB + GIB / 4 - GIB);
    /* A small one: less an eighth */
    memory.memoryHeaps[0].size = 4 * GIB;
    memory.memoryHeaps[2].size = 0;
    vk_device_budget(&memory, 0, 0, &budget);
    CHECK(budget.total == 4 * GIB - GIB / 2);
    memory.memoryHeaps[0].size = 32 * GIB;
    memory.memoryHeaps[2].size = GIB / 4;

    /* An integrated one: every heap, less what is taken and 8 GiB */
    vk_device_budget(&memory, &usage, 1, &budget);
    CHECK(budget.heap_count == 3 && budget.heaps[1] == 1);
    CHECK(budget.total == 90 * GIB + GIB / 4 - 23 * GIB - 8 * GIB);
    vk_device_budget(&memory, 0, 1, &budget);
    CHECK(budget.total == 96 * GIB + GIB / 4 - 8 * GIB);
    /* With little left, and with more taken than there is: 2 GiB */
    usage.heapUsage[1] = 58 * GIB;
    usage.heapUsage[0] = 24 * GIB;
    vk_device_budget(&memory, &usage, 1, &budget);
    CHECK(budget.total == 2 * GIB);
    usage.heapUsage[1] = 200 * GIB;
    vk_device_budget(&memory, &usage, 1, &budget);
    CHECK(budget.total == 2 * GIB);
    usage.heapUsage[1] = 50 * GIB;
    usage.heapUsage[0] = 20 * GIB;
    vk_device_budget(&memory, &usage, 1, &budget);
    CHECK(budget.total == 90 * GIB + GIB / 4 - 70 * GIB - 8 * GIB);

    /* Now: what the driver says of the heaps that count, and never more than the budget */
    usage.heapUsage[0] = 3 * GIB;
    usage.heapUsage[1] = 20 * GIB;
    vk_device_budget(&memory, &usage, 0, &budget);
    usage.heapBudget[0] = 12 * GIB;
    usage.heapUsage[0] = 5 * GIB;
    usage.heapUsage[2] = GIB / 8;
    vk_device_budget_now(&budget, &usage, &total, &taken);
    CHECK(total == 12 * GIB + GIB / 4);
    CHECK(taken == 5 * GIB + GIB / 8);
    usage.heapBudget[0] = 31 * GIB;
    vk_device_budget_now(&budget, &usage, &total, &taken);
    CHECK(total == budget.total);
    /* A device with more heaps than there are: the rest left out */
    memory.memoryHeapCount = VK_MAX_MEMORY_HEAPS + 4;
    vk_device_budget(&memory, 0, 1, &budget);
    CHECK(budget.heap_count == VK_MAX_MEMORY_HEAPS);
}

int main(void) {
    fns.properties = made_up_properties;
    fns.properties2 = made_up_properties2;
    fns.memory = made_up_memory;
    test_worth();
    test_pick();
    test_version();
    test_budget();
    if (failures) {
        printf("vk_device_pick_test: %d did not pass\n", failures);
        return 1;
    }
    printf("vk_device_pick_test: all passed\n");
    return 0;
}
