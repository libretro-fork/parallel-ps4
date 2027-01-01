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

int main(void) {
    test_all();
    test_rules();
    test_links();
    if (failures) {
        printf("vk_device_make_test: %d did not pass\n", failures);
        return 1;
    }
    printf("vk_device_make_test: all passed\n");
    return 0;
}
