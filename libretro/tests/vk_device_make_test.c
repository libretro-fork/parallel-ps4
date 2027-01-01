/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Which extensions a device is made with and which features are linked for
 * it (video_core/renderer_vulkan/vk_device_make.h), against made-up devices. */

#include <stdio.h>
#include <string.h>

#include "video_core/renderer_vulkan/vk_device_make.h"

static int failures;

#define CHECK(what)                                                                                \
    do {                                                                                           \
        if (!(what)) {                                                                             \
            printf("vk_device_make_test: line %d: %s\n", __LINE__, #what);                         \
            failures++;                                                                            \
        }                                                                                          \
    } while (0)

static VkExtensionProperties made_up[VK_DEVICE_EXT_COUNT + 2];

/* A device with every extension of the table but those of @without (two at most, -1 for none) */
static uint32_t device_without(int first, int second) {
    uint32_t count = 0;
    uint32_t ext;

    memset(made_up, 0, sizeof(made_up));
    strcpy(made_up[count++].extensionName, "VK_KHR_something_else");
    for (ext = 0; ext < VK_DEVICE_EXT_COUNT; ext++) {
        if ((int)ext == first || (int)ext == second || !vk_device_ext_name(ext)) {
            continue;
        }
        strcpy(made_up[count++].extensionName, vk_device_ext_name(ext));
    }
    return count;
}

static int names_have(const vk_device_exts_t* exts, uint32_t ext) {
    uint32_t i;

    for (i = 0; i < exts->name_count; i++) {
        if (strcmp(exts->names[i], vk_device_ext_name(ext)) == 0) {
            return 1;
        }
    }
    return 0;
}

/* How many structures are linked behind @enables's first, and whether @wanted is among them */
static uint32_t links(const vk_device_enables_t* enables, const void* wanted, int* has_wanted) {
    const VkBaseInStructure* link = (const VkBaseInStructure*)enables->features.pNext;
    uint32_t count = 0;

    *has_wanted = 0;
    while (link) {
        CHECK(link->sType != 0);
        *has_wanted |= (const void*)link == wanted;
        link = link->pNext;
        count++;
        if (count > 64) {
            break;
        }
    }
    return count;
}

static void test_all(void) {
    vk_device_exts_t exts;
    uint32_t count = device_without(-1, -1);
    uint32_t ext;
    uint32_t enabled = 0;

    CHECK(vk_device_exts_choose(made_up, count, 0, 1, &exts));
    for (ext = 0; ext < VK_DEVICE_EXT_COUNT; ext++) {
        if (ext == VK_DEVICE_EXT_FRAGMENT_SHADER_BARYCENTRIC) {
            /* AMD's is there */
            CHECK(exts.outcomes[ext] == VK_DEVICE_EXT_LEFT);
            CHECK(!names_have(&exts, ext));
            continue;
        }
        CHECK(exts.outcomes[ext] == VK_DEVICE_EXT_ENABLED);
        CHECK(names_have(&exts, ext));
        enabled++;
    }
    CHECK(exts.name_count == enabled);
    /* In the table's order */
    CHECK(strcmp(exts.names[0], "VK_KHR_swapchain") == 0);
    CHECK(strcmp(exts.names[exts.name_count - 1], "VK_KHR_shader_clock") == 0);
}

static void test_rules(void) {
    vk_device_exts_t exts;
    uint32_t count;

    /* Sample positions that are not the game's */
    count = device_without(-1, -1);
    CHECK(vk_device_exts_choose(made_up, count, 0, 0, &exts));
    CHECK(exts.outcomes[VK_DEVICE_EXT_SAMPLE_LOCATIONS] == VK_DEVICE_EXT_LEFT);
    CHECK(!names_have(&exts, VK_DEVICE_EXT_SAMPLE_LOCATIONS));

    /* The driver that is slow at lists with a restart index */
    CHECK(vk_device_exts_choose(made_up, count, (uint32_t)VK_DRIVER_ID_MESA_KOSMICKRISP, 1, &exts));
    CHECK(exts.outcomes[VK_DEVICE_EXT_LIST_RESTART] == VK_DEVICE_EXT_LEFT);
    CHECK(!names_have(&exts, VK_DEVICE_EXT_LIST_RESTART));
    CHECK(VK_DEVICE_EXT_IS(&exts, VK_DEVICE_EXT_PROVOKING_VERTEX));

    /* Without AMD's, the other one that says where in the triangle a pixel is */
    count = device_without(VK_DEVICE_EXT_AMD_EXPLICIT_VERTEX_PARAMETER, -1);
    CHECK(vk_device_exts_choose(made_up, count, 0, 1, &exts));
    CHECK(exts.outcomes[VK_DEVICE_EXT_AMD_EXPLICIT_VERTEX_PARAMETER] == VK_DEVICE_EXT_MISSING);
    CHECK(VK_DEVICE_EXT_IS(&exts, VK_DEVICE_EXT_FRAGMENT_SHADER_BARYCENTRIC));

    /* Of the two for a target that is read while it is drawn into, both or neither */
    count = device_without(VK_DEVICE_EXT_FEEDBACK_LOOP_DYNAMIC_STATE, -1);
    CHECK(vk_device_exts_choose(made_up, count, 0, 1, &exts));
    CHECK(exts.outcomes[VK_DEVICE_EXT_FEEDBACK_LOOP_LAYOUT] == VK_DEVICE_EXT_ALONE);
    CHECK(exts.outcomes[VK_DEVICE_EXT_FEEDBACK_LOOP_DYNAMIC_STATE] == VK_DEVICE_EXT_MISSING);
    CHECK(!names_have(&exts, VK_DEVICE_EXT_FEEDBACK_LOOP_LAYOUT));
    CHECK(!names_have(&exts, VK_DEVICE_EXT_FEEDBACK_LOOP_DYNAMIC_STATE));
    CHECK(names_have(&exts, VK_DEVICE_EXT_MAINTENANCE_8));
    CHECK(names_have(&exts, VK_DEVICE_EXT_DEPTH_RANGE_UNRESTRICTED));
    count = device_without(VK_DEVICE_EXT_FEEDBACK_LOOP_LAYOUT, -1);
    CHECK(vk_device_exts_choose(made_up, count, 0, 1, &exts));
    CHECK(exts.outcomes[VK_DEVICE_EXT_FEEDBACK_LOOP_LAYOUT] == VK_DEVICE_EXT_MISSING);
    CHECK(exts.outcomes[VK_DEVICE_EXT_FEEDBACK_LOOP_DYNAMIC_STATE] == VK_DEVICE_EXT_LEFT);
    CHECK(!names_have(&exts, VK_DEVICE_EXT_FEEDBACK_LOOP_DYNAMIC_STATE));

    /* One that has to be there */
    count = device_without(VK_DEVICE_EXT_ROBUSTNESS_2, -1);
    CHECK(!vk_device_exts_choose(made_up, count, 0, 1, &exts));
    CHECK(exts.outcomes[VK_DEVICE_EXT_ROBUSTNESS_2] == VK_DEVICE_EXT_MISSING);
    /* One that does not */
    count = device_without(VK_DEVICE_EXT_MAINTENANCE_5, VK_DEVICE_EXT_SHADER_CLOCK);
    CHECK(vk_device_exts_choose(made_up, count, 0, 1, &exts));
    CHECK(exts.outcomes[VK_DEVICE_EXT_MAINTENANCE_5] == VK_DEVICE_EXT_MISSING);

    /* A device with nothing */
    CHECK(!vk_device_exts_choose(made_up, 0, 0, 1, &exts));
    CHECK(exts.name_count == 0);
}

static void test_links(void) {
    vk_device_exts_t exts;
    vk_device_has_t has;
    vk_device_enables_t enables;
    uint32_t count;
    int has_wanted;

    memset(&has, 0, sizeof(has));
    has.features.geometryShader = VK_TRUE;
    has.features.shaderInt64 = VK_TRUE;
    has.features.textureCompressionBC = VK_TRUE; /* (not one that is asked for) */
    has.vk11.shaderDrawParameters = VK_TRUE;
    has.vk12.bufferDeviceAddress = VK_TRUE;
    has.vk12.descriptorIndexing = VK_TRUE; /* (nor this) */
    has.vk13.dynamicRendering = VK_TRUE;
    has.dynamic_state_3.extendedDynamicState3ColorWriteMask = VK_TRUE;
    has.dynamic_state_3.extendedDynamicState3PolygonMode = VK_TRUE; /* (nor this) */
    has.list_restart.primitiveTopologyListRestart = VK_TRUE;
    has.shader_clock.shaderSubgroupClock = VK_TRUE;

    /* Everything: all but the one for the extension that is left */
    count = device_without(-1, -1);
    CHECK(vk_device_exts_choose(made_up, count, 0, 1, &exts));
    CHECK(vk_device_enables_link(&enables, &has, &exts) == 23);
    CHECK(links(&enables, &enables.barycentric, &has_wanted) == 23);
    CHECK(!has_wanted);
    CHECK(enables.features.sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2);
    CHECK(enables.features.pNext == (void*)&enables.vk11);
    CHECK(enables.features.features.geometryShader == VK_TRUE);
    CHECK(enables.features.features.shaderInt64 == VK_TRUE);
    CHECK(enables.features.features.tessellationShader == VK_FALSE);
    CHECK(enables.features.features.textureCompressionBC == VK_FALSE);
    CHECK(enables.vk11.shaderDrawParameters == VK_TRUE);
    CHECK(enables.vk12.bufferDeviceAddress == VK_TRUE);
    CHECK(enables.vk12.descriptorIndexing == VK_FALSE);
    CHECK(enables.vk13.dynamicRendering == VK_TRUE);
    CHECK(enables.vk13.synchronization2 == VK_FALSE);
    CHECK(enables.dynamic_state_3.extendedDynamicState3ColorWriteMask == VK_TRUE);
    CHECK(enables.dynamic_state_3.extendedDynamicState3PolygonMode == VK_FALSE);
    CHECK(enables.list_restart.primitiveTopologyListRestart == VK_TRUE);
    CHECK(enables.list_restart.primitiveTopologyPatchListRestart == VK_FALSE);
    CHECK(enables.shader_clock.shaderSubgroupClock == VK_TRUE);
    CHECK(enables.robustness2.nullDescriptor == VK_TRUE);
    CHECK(enables.divisor.vertexAttributeInstanceRateDivisor == VK_TRUE);
    CHECK(enables.feedback_layout.attachmentFeedbackLoopLayout == VK_TRUE);
    CHECK(enables.feedback_dynamic.attachmentFeedbackLoopDynamicState == VK_TRUE);
    CHECK(enables.shader_clock.pNext == 0);

    /* Only what has to be there: the three versions' and the two that go with those */
    count = 0;
    memset(made_up, 0, sizeof(made_up));
    strcpy(made_up[count++].extensionName, "VK_KHR_swapchain");
    strcpy(made_up[count++].extensionName, "VK_KHR_push_descriptor");
    strcpy(made_up[count++].extensionName, "VK_EXT_vertex_attribute_divisor");
    strcpy(made_up[count++].extensionName, "VK_EXT_robustness2");
    CHECK(vk_device_exts_choose(made_up, count, 0, 1, &exts));
    CHECK(exts.name_count == 4);
    CHECK(vk_device_enables_link(&enables, &has, &exts) == 5);
    CHECK(links(&enables, &enables.divisor, &has_wanted) == 5);
    CHECK(has_wanted);
    CHECK(enables.vk13.pNext == (void*)&enables.robustness2);
    CHECK(enables.robustness2.pNext == (void*)&enables.divisor);
    CHECK(enables.divisor.pNext == 0);
    CHECK(enables.border_color.sType == 0);

    /* One more, and it is linked where it was before */
    strcpy(made_up[count++].extensionName, "VK_EXT_provoking_vertex");
    strcpy(made_up[count++].extensionName, "VK_KHR_fragment_shader_barycentric");
    CHECK(vk_device_exts_choose(made_up, count, 0, 1, &exts));
    CHECK(vk_device_enables_link(&enables, &has, &exts) == 7);
    CHECK(enables.robustness2.pNext == (void*)&enables.barycentric);
    CHECK(enables.barycentric.pNext == (void*)&enables.provoking);
    CHECK(enables.provoking.pNext == (void*)&enables.divisor);
    CHECK(enables.barycentric.fragmentShaderBarycentric == VK_TRUE);
    CHECK(enables.provoking.provokingVertexLast == VK_TRUE);
}

/* A made-up physical device */
static uint32_t made_up_asks;
static uint32_t made_up_family_count;
static VkQueueFlags made_up_family_flags[40];
static uint32_t made_up_family_calls;
static VkDeviceCreateInfo made_up_info;
static uint32_t made_up_info_links;
static uint32_t made_up_info_family;
static int made_up_device;

static void VKAPI_CALL made_up_features2(VkPhysicalDevice device, VkPhysicalDeviceFeatures2* out) {
    VkBaseOutStructure* link = (VkBaseOutStructure*)out->pNext;

    (void)device;
    CHECK(out->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2);
    out->features.geometryShader = VK_TRUE;
    while (link) {
        made_up_asks++;
        if (link->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT) {
            ((VkPhysicalDeviceRobustness2FeaturesEXT*)link)->nullDescriptor = VK_TRUE;
        } else if (link->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES) {
            ((VkPhysicalDeviceVulkan11Features*)link)->storageBuffer16BitAccess = VK_TRUE;
        } else if (link->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES) {
            ((VkPhysicalDeviceVulkan12Features*)link)->bufferDeviceAddress = VK_TRUE;
        } else if (link->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES) {
            ((VkPhysicalDeviceVulkan13Features*)link)->dynamicRendering = VK_TRUE;
        } else if (link->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_CLOCK_FEATURES_KHR) {
            ((VkPhysicalDeviceShaderClockFeaturesKHR*)link)->shaderSubgroupClock = VK_TRUE;
        } else if (link->sType ==
                   VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_2D_VIEW_OF_3D_FEATURES_EXT) {
            ((VkPhysicalDeviceImage2DViewOf3DFeaturesEXT*)link)->sampler2DViewOf3D = VK_TRUE;
        }
        link = link->pNext;
    }
}

static float made_up_range_end = 0.9375f;

static void VKAPI_CALL made_up_properties2(VkPhysicalDevice device,
                                           VkPhysicalDeviceProperties2* out) {
    VkBaseOutStructure* link = (VkBaseOutStructure*)out->pNext;

    (void)device;
    CHECK(out->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2);
    while (link) {
        made_up_asks++;
        if (link->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_PROPERTIES) {
            ((VkPhysicalDeviceVulkan11Properties*)link)->subgroupSize = 4;
        } else if (link->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES) {
            ((VkPhysicalDeviceVulkan12Properties*)link)->maxTimelineSemaphoreValueDifference = 7;
        } else if (link->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_PROPERTIES) {
            ((VkPhysicalDeviceVulkan13Properties*)link)->maxSubgroupSize = 64;
        } else if (link->sType ==
                   VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PUSH_DESCRIPTOR_PROPERTIES_KHR) {
            ((VkPhysicalDevicePushDescriptorPropertiesKHR*)link)->maxPushDescriptors = 32;
        } else if (link->sType ==
                   VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SAMPLE_LOCATIONS_PROPERTIES_EXT) {
            VkPhysicalDeviceSampleLocationsPropertiesEXT* const places =
                (VkPhysicalDeviceSampleLocationsPropertiesEXT*)link;
            places->sampleLocationSampleCounts = VK_SAMPLE_COUNT_2_BIT | VK_SAMPLE_COUNT_4_BIT;
            places->sampleLocationSubPixelBits = 4;
            places->sampleLocationCoordinateRange[0] = 0.0f;
            places->sampleLocationCoordinateRange[1] = made_up_range_end;
        } else if (link->sType ==
                   VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_MEMORY_HOST_PROPERTIES_EXT) {
            ((VkPhysicalDeviceExternalMemoryHostPropertiesEXT*)link)
                ->minImportedHostPointerAlignment = 4096;
        }
        link = link->pNext;
    }
}

static void VKAPI_CALL made_up_multisample(VkPhysicalDevice device, VkSampleCountFlagBits samples,
                                           VkMultisamplePropertiesEXT* out) {
    (void)device;
    CHECK(out->sType == VK_STRUCTURE_TYPE_MULTISAMPLE_PROPERTIES_EXT);
    CHECK(samples == VK_SAMPLE_COUNT_2_BIT || samples == VK_SAMPLE_COUNT_4_BIT);
    out->maxSampleLocationGridSize.width = samples == VK_SAMPLE_COUNT_2_BIT ? 4 : 8;
    out->maxSampleLocationGridSize.height = samples == VK_SAMPLE_COUNT_2_BIT ? 1 : 8;
}

static void VKAPI_CALL made_up_families(VkPhysicalDevice device, uint32_t* count,
                                        VkQueueFamilyProperties* out) {
    uint32_t i;

    (void)device;
    made_up_family_calls++;
    if (!out) {
        *count = made_up_family_count;
        return;
    }
    CHECK(*count <= made_up_family_count);
    CHECK(*count <= VK_DEVICE_QUEUE_FAMILIES);
    for (i = 0; i < *count; i++) {
        out[i].queueFlags = made_up_family_flags[i];
        out[i].queueCount = 1;
    }
}

static VkResult VKAPI_CALL made_up_create(VkPhysicalDevice physical_device,
                                          const VkDeviceCreateInfo* info,
                                          const VkAllocationCallbacks* allocator,
                                          VkDevice* device) {
    const VkBaseInStructure* link = (const VkBaseInStructure*)info->pNext;

    (void)physical_device;
    CHECK(allocator == 0);
    made_up_info = *info;
    made_up_info_links = 0;
    while (link) {
        made_up_info_links++;
        link = link->pNext;
    }
    CHECK(info->queueCreateInfoCount == 1);
    CHECK(info->pQueueCreateInfos[0].sType == VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO);
    CHECK(info->pQueueCreateInfos[0].queueCount == 1);
    CHECK(info->pQueueCreateInfos[0].pQueuePriorities[0] == 1.0f);
    made_up_info_family = info->pQueueCreateInfos[0].queueFamilyIndex;
    if (info->enabledExtensionCount == 4) {
        return VK_ERROR_FEATURE_NOT_PRESENT;
    }
    *device = (VkDevice)&made_up_device;
    return VK_SUCCESS;
}

static void test_asking(void) {
    vk_device_fns_t fns;
    vk_device_asked_t asked;
    vk_device_exts_t exts;
    VkPhysicalDeviceSampleLocationsPropertiesEXT places;
    uint32_t grids[VK_DEVICE_SAMPLE_GRIDS];
    uint32_t family = 99;
    uint32_t count;
    VkDevice device = 0;

    fns.features2 = made_up_features2;
    fns.properties2 = made_up_properties2;
    fns.multisample = made_up_multisample;
    fns.queue_families = made_up_families;
    fns.create_device = made_up_create;

    /* Every structure in one ask each, and none left linked */
    memset(&asked, 0xa5, sizeof(asked));
    made_up_asks = 0;
    vk_device_ask(&fns, 0, &asked);
    CHECK(made_up_asks == 10 + 4);
    CHECK(asked.has.features.geometryShader == VK_TRUE);
    CHECK(asked.has.features.tessellationShader == VK_FALSE);
    CHECK(asked.has.vk11.storageBuffer16BitAccess == VK_TRUE);
    CHECK(asked.has.vk12.bufferDeviceAddress == VK_TRUE);
    CHECK(asked.has.vk13.dynamicRendering == VK_TRUE);
    CHECK(asked.has.shader_clock.shaderSubgroupClock == VK_TRUE);
    CHECK(asked.has.view_2d_of_3d.sampler2DViewOf3D == VK_TRUE);
    CHECK(asked.has.view_2d_of_3d.image2DViewOf3D == VK_FALSE);
    CHECK(asked.robustness2.nullDescriptor == VK_TRUE);
    CHECK(asked.robustness2.robustBufferAccess2 == VK_FALSE);
    CHECK(asked.vk11_props.subgroupSize == 4);
    CHECK(asked.vk12_props.maxTimelineSemaphoreValueDifference == 7);
    CHECK(asked.vk13_props.maxSubgroupSize == 64);
    CHECK(asked.push_descriptor_props.maxPushDescriptors == 32);
    CHECK(asked.has.vk11.pNext == 0 && asked.has.vk12.pNext == 0 && asked.has.vk13.pNext == 0);
    CHECK(asked.robustness2.pNext == 0 && asked.has.shader_clock.pNext == 0);
    CHECK(asked.has.dynamic_state_3.pNext == 0 && asked.has.list_restart.pNext == 0);
    CHECK(asked.has.atomic_float2.pNext == 0 && asked.has.workgroup_layout.pNext == 0);
    CHECK(asked.has.view_2d_of_3d.pNext == 0);
    CHECK(asked.vk11_props.pNext == 0 && asked.vk12_props.pNext == 0);
    CHECK(asked.vk13_props.pNext == 0 && asked.push_descriptor_props.pNext == 0);

    /* Where samples can be put: the smaller side, two at most, and nothing for eight */
    grids[0] = 9;
    grids[1] = grids[2] = grids[3] = 0;
    vk_device_ask_sample_locations(&fns, 0, grids, &places);
    CHECK(grids[0] == 9 && grids[1] == 1 && grids[2] == 2 && grids[3] == 0);
    CHECK(places.sampleLocationSubPixelBits == 4 && places.pNext == 0);
    /* Not anywhere in the pixel: none */
    made_up_range_end = 0.5f;
    grids[1] = grids[2] = grids[3] = 0;
    vk_device_ask_sample_locations(&fns, 0, grids, &places);
    CHECK(grids[1] == 0 && grids[2] == 0 && grids[3] == 0);
    made_up_range_end = 0.9375f;

    CHECK(vk_device_ask_host_alignment(&fns, 0) == 4096);

    /* The last family that draws */
    made_up_family_count = 0;
    CHECK(vk_device_queue_family(&fns, 0, &family) == 0);
    CHECK(family == 99);
    made_up_family_count = 3;
    made_up_family_flags[0] = VK_QUEUE_COMPUTE_BIT;
    made_up_family_flags[1] = VK_QUEUE_TRANSFER_BIT;
    made_up_family_flags[2] = VK_QUEUE_COMPUTE_BIT | VK_QUEUE_TRANSFER_BIT;
    CHECK(vk_device_queue_family(&fns, 0, &family) == -1);
    CHECK(family == 99);
    made_up_family_flags[0] |= VK_QUEUE_GRAPHICS_BIT;
    CHECK(vk_device_queue_family(&fns, 0, &family) == 3);
    CHECK(family == 0);
    made_up_family_flags[1] |= VK_QUEUE_GRAPHICS_BIT;
    CHECK(vk_device_queue_family(&fns, 0, &family) == 3);
    CHECK(family == 1);
    /* More families than are looked at: the rest left out, and nothing written past the room */
    made_up_family_count = 40;
    made_up_family_flags[39] = VK_QUEUE_GRAPHICS_BIT;
    CHECK(vk_device_queue_family(&fns, 0, &family) == 40);
    CHECK(family == 1);

    /* The making: what was chosen and linked is what the device is asked for */
    count = device_without(VK_DEVICE_EXT_MAINTENANCE_6, -1);
    CHECK(vk_device_exts_choose(made_up, count, 0, 1, &exts));
    CHECK(vk_device_create(&fns, 0, &asked.has, &exts, 1, &device) == VK_SUCCESS);
    CHECK(device == (VkDevice)&made_up_device);
    CHECK(made_up_info.sType == VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO);
    CHECK(made_up_info.enabledExtensionCount == exts.name_count);
    CHECK(made_up_info.ppEnabledExtensionNames == exts.names);
    CHECK(made_up_info.pEnabledFeatures == 0);
    CHECK(made_up_info_links == 1 + 22);
    CHECK(made_up_info_family == 1);
    /* A driver that refuses */
    count = 0;
    memset(made_up, 0, sizeof(made_up));
    strcpy(made_up[count++].extensionName, "VK_KHR_swapchain");
    strcpy(made_up[count++].extensionName, "VK_KHR_push_descriptor");
    strcpy(made_up[count++].extensionName, "VK_EXT_vertex_attribute_divisor");
    strcpy(made_up[count++].extensionName, "VK_EXT_robustness2");
    CHECK(vk_device_exts_choose(made_up, count, 0, 1, &exts));
    device = 0;
    CHECK(vk_device_create(&fns, 0, &asked.has, &exts, 0, &device) == VK_ERROR_FEATURE_NOT_PRESENT);
    CHECK(device == 0);
    CHECK(made_up_info_links == 1 + 5);
}

int main(void) {
    test_all();
    test_rules();
    test_links();
    test_asking();
    if (failures) {
        printf("vk_device_make_test: %d did not pass\n", failures);
        return 1;
    }
    printf("vk_device_make_test: all passed\n");
    return 0;
}
