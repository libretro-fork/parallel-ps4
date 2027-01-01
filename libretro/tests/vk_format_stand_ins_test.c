/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The formats that stand in for one a device is without
 * (video_core/renderer_vulkan/vk_format_traits.h). */

#include <stdio.h>

#include "video_core/renderer_vulkan/vk_format_traits.h"

static int failures;

#define CHECK(what)                                                                                \
    do {                                                                                           \
        if (!(what)) {                                                                             \
            printf("vk_format_stand_ins_test: line %d: %s\n", __LINE__, #what);                    \
            failures++;                                                                            \
        }                                                                                          \
    } while (0)

int main(void) {
    VkFormat stand_ins[VK_FORMAT_STAND_INS + 1];
    int format;

    stand_ins[VK_FORMAT_STAND_INS] = VK_FORMAT_UNDEFINED;
    /* Depth with more bits, the fewer first */
    CHECK(vk_format_stand_ins(VK_FORMAT_D16_UNORM_S8_UINT, stand_ins) == 2);
    CHECK(stand_ins[0] == VK_FORMAT_D24_UNORM_S8_UINT);
    CHECK(stand_ins[1] == VK_FORMAT_D32_SFLOAT_S8_UINT);
    CHECK(vk_format_stand_ins(VK_FORMAT_A4R4G4B4_UNORM_PACK16, stand_ins) == 1);
    CHECK(stand_ins[0] == VK_FORMAT_B4G4R4A4_UNORM_PACK16);
    CHECK(vk_format_stand_ins(VK_FORMAT_R5G5B5A1_UNORM_PACK16, stand_ins) == 1);
    CHECK(stand_ins[0] == VK_FORMAT_A1R5G5B5_UNORM_PACK16);
    CHECK(vk_format_stand_ins(VK_FORMAT_R8_SRGB, stand_ins) == 1);
    CHECK(stand_ins[0] == VK_FORMAT_R8_UNORM);
    CHECK(vk_format_stand_ins(VK_FORMAT_R8G8_SRGB, stand_ins) == 1);
    CHECK(stand_ins[0] == VK_FORMAT_R8G8_UNORM);
    /* Nothing for the rest, a stand-in among them, and never more than there is room for */
    CHECK(vk_format_stand_ins(VK_FORMAT_D24_UNORM_S8_UINT, stand_ins) == 0);
    CHECK(vk_format_stand_ins(VK_FORMAT_R8G8B8A8_SRGB, stand_ins) == 0);
    CHECK(vk_format_stand_ins(VK_FORMAT_UNDEFINED, stand_ins) == 0);
    for (format = 0; format < 200; format++) {
        const unsigned count = vk_format_stand_ins((VkFormat)format, stand_ins);
        unsigned i;

        CHECK(count <= VK_FORMAT_STAND_INS);
        for (i = 0; i < count; i++) {
            CHECK(stand_ins[i] != (VkFormat)format && stand_ins[i] != VK_FORMAT_UNDEFINED);
        }
    }
    CHECK(stand_ins[VK_FORMAT_STAND_INS] == VK_FORMAT_UNDEFINED);
    if (failures) {
        printf("vk_format_stand_ins_test: %d did not pass\n", failures);
        return 1;
    }
    printf("vk_format_stand_ins_test: all passed\n");
    return 0;
}
