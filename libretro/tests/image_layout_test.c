/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Where images are in the game's memory (image_layout.h), what the tile modes are (tiling.h), and
 * which formats Vulkan looks at as each other (host_compatibility.h). The sums are of what the C++
 * these were converted from gave for the same images and modes. */

#include <stdio.h>
#include <string.h>

#include "video_core/amdgpu/data_format.h"
#include "video_core/amdgpu/image_layout.h"
#include "video_core/amdgpu/tiling.h"
#include "video_core/texture_cache/host_compatibility.h"

static int failures;

static void check(int ok, const char* what) {
    if (!ok) {
        printf("image_layout_test: FAILED: %s\n", what);
        failures++;
    }
}

static uint32_t sum = 2166136261u;
static void add(uint32_t word) {
    sum = (sum ^ word) * 16777619u;
    sum ^= sum >> 15;
}

static uint32_t seed = 1;
static uint32_t pick(uint32_t below) {
    seed = seed * 1664525u + 1013904223u;
    return (seed >> 8) % below;
}

static void sum_modes(void) {
    static const uint8_t bits[5] = {8, 16, 32, 64, 128};
    uint32_t mode;
    for (mode = 0; mode < AMDGPU_TILE_MODES; mode++) {
        const amdgpu_tile_mode_t* const m = amdgpu_tile_mode(mode);
        uint32_t b;
        uint32_t samples;
        if (mode > AMDGPU_TILE_THICK_3D_XTHICK && mode < AMDGPU_TILE_DISPLAY_LINEAR_GENERAL) {
            continue;
        }
        add(m->array_mode);
        add(m->micro_mode);
        add(m->thickness);
        add(m->is_macro);
        for (b = 0; m->is_macro && b < 5; b++) {
            for (samples = 1; samples <= 8; samples *= 2) {
                uint32_t params[12];
                uint32_t i;
                image_layout_tiling(mode, bits[b], samples, 0, params);
                for (i = 0; i < 12; i++) {
                    add(params[i]);
                }
                add(amdgpu_macro_mode(mode, bits[b], samples)->alt_banks);
            }
        }
    }
}

static void sum_layouts(void) {
    static const uint8_t bits[5] = {8, 16, 32, 64, 128};
    uint32_t round;
    for (round = 0; round < 200000; round++) {
        image_layout_request_t request;
        image_layout_level_t levels[IMAGE_LAYOUT_LEVELS];
        image_layout_t layout;
        uint32_t i;
        memset(&request, 0, sizeof(request));
        request.tile_mode = pick(27);
        request.bits = bits[pick(5)];
        request.samples = 1u << pick(4);
        i = 1u << (1u + pick(10)); /* (from 512 MiB a slice on the C++ ran over) */
        request.pitch = 1u + pick(i);
        request.height = 1u + pick(i);
        request.depth = pick(3) ? 1u : 1u + pick(64);
        request.levels = 1u + pick(12);
        request.layers = pick(2) ? 1u : 1u + pick(12);
        request.is_block = (uint8_t)pick(2);
        request.is_pow2 = (uint8_t)pick(2);
        request.is_alt = (uint8_t)pick(2);
        layout = image_layout_make(&request, levels);
        add(layout.size);
        add(layout.micro_tiled_levels);
        for (i = 0; i < request.levels; i++) {
            add(levels[i].size);
            add(levels[i].pitch);
            add(levels[i].height);
            add(levels[i].offset);
        }
        add(image_layout_rows(request.pitch, request.height, request.bits, request.samples));
    }
}

static void sum_formats(void) {
    uint32_t base;
    uint32_t view;
    for (base = 0; base < AMDGPU_DATA_FORMATS; base++) {
        const amdgpu_data_format_t* const format = &amdgpu_data_formats[base];
        check(format->name != NULL, "every format has a name");
        if (base <= 41) {
            /* (none was -1 bits, and what comes after was read past the tables' end) */
            add(format->components);
            add(format->block_bits);
            add(format->texel_bits);
        }
    }
    /* (those after, which no game has, ended the run) */
    for (base = 0; base <= VK_FORMAT_BC7_SRGB_BLOCK; base++) {
        for (view = 0; view <= VK_FORMAT_BC7_SRGB_BLOCK; view++) {
            add((uint32_t)host_formats_compatible((VkFormat)base, (VkFormat)view));
        }
    }
}

int main(void) {
    image_layout_request_t request;
    image_layout_level_t levels[IMAGE_LAYOUT_LEVELS];
    image_layout_level_t others[IMAGE_LAYOUT_LEVELS];
    image_layout_t layout;
    uint32_t mode;
    /* By hand: 1920 by 1080 of 32 bits, as the display has it: macro tiles of 128 by 64, 1088
     * lines and no more a row */
    memset(&request, 0, sizeof(request));
    request.pitch = 1920;
    request.height = 1080;
    request.depth = request.levels = request.layers = request.samples = 1;
    request.bits = 32;
    request.tile_mode = AMDGPU_TILE_DISPLAY_2D_THIN;
    layout = image_layout_make(&request, levels);
    check(layout.size == 1920u * 1088u * 4u && levels[0].pitch == 1920 &&
              levels[0].height == 1088 && levels[0].offset == 0 && layout.micro_tiled_levels == 0,
          "a tiled frame");
    request.tile_mode = AMDGPU_TILE_DISPLAY_LINEAR_ALIGNED;
    layout = image_layout_make(&request, levels);
    check(layout.size == 1920u * 1080u * 4u && layout.size == image_layout_rows(1920, 1080, 32, 1),
          "a frame in rows");
    check(image_layout_rows(1, 1, 32, 1) == 256, "a row is 256 bytes at least");
    /* A mode the hardware has not is the display's: no table is read past its end */
    for (mode = 0; mode < 64; mode++) {
        if (mode % 32u <= AMDGPU_TILE_THICK_3D_XTHICK ||
            mode % 32u == AMDGPU_TILE_DISPLAY_LINEAR_GENERAL) {
            continue;
        }
        request.levels = 5;
        request.tile_mode = mode;
        layout = image_layout_make(&request, levels);
        request.tile_mode = AMDGPU_TILE_DISPLAY_2D_THIN;
        check(layout.size == image_layout_make(&request, others).size &&
                  memcmp(levels, others, 5 * sizeof(levels[0])) == 0,
              "a mode there is none of");
    }
    request.levels = 100;
    image_layout_make(&request, levels);
    check(host_formats_compatible(VK_FORMAT_ASTC_4x4_UNORM_BLOCK, VK_FORMAT_ASTC_4x4_UNORM_BLOCK) &&
              !host_formats_compatible(VK_FORMAT_ASTC_4x4_UNORM_BLOCK, VK_FORMAT_R8_UNORM) &&
              !host_formats_compatible(VK_FORMAT_R8_UNORM, VK_FORMAT_ASTC_4x4_UNORM_BLOCK),
          "a format of no class is itself alone");
    check(host_formats_compatible(VK_FORMAT_BC1_RGBA_UNORM_BLOCK, VK_FORMAT_R16G16B16A16_UINT) &&
              !host_formats_compatible(VK_FORMAT_R16G16B16A16_UINT, VK_FORMAT_BC1_RGBA_UNORM_BLOCK),
          "compressed blocks looked at as texels, not texels as blocks");
    sum_modes();
    check(sum == 0xbc8e51c0u, "the tile modes as they were");
    sum_layouts();
    check(sum == 0xfeec0c3du, "the images as they were");
    sum_formats();
    check(sum == 0x5c817bf4u, "the formats as they were");
    if (!failures) {
        printf("image_layout_test: ok\n");
    }
    return failures != 0;
}
