/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* A graphics pipeline's key from the registers: a few by hand, and of many random ones a sum of all
 * that came out, which is that of the C++ this was before (compared with it byte for byte) */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "shader_recompiler/ir/passes/resources.h"
#include "video_core/amdgpu/graphics_key.h"
#include "video_core/amdgpu/liverpool_values.h"
#include "video_core/amdgpu/registers.h"
#include "video_core/amdgpu/targets.h"

#define REGISTERS 0xD000u
#define FORMAT_8_8_8_8 10u

static int failures;
static void check(int ok, const char* what) {
    if (!ok) {
        failures++;
        fprintf(stderr, "graphics_key_test: FAILED: %s\n", what);
    }
}

static uint32_t* regs;
static gcn_info_t pixel;
static amdgpu_key_host_t host;
static uint32_t inexact;

static amdgpu_graphics_key_t key_of(const gcn_info_t* with) {
    amdgpu_graphics_key_t key;
    memset(&key, 0xA5, sizeof(key)); /* all of it is given */
    amdgpu_graphics_key_begin(regs, &key);
    inexact = amdgpu_graphics_key_end(regs, &host, with, &key);
    return key;
}

static void begin(void) {
    memset(regs, 0, REGISTERS * sizeof(*regs));
    memset(&pixel, 0, sizeof(pixel));
    memset(&host, 0, sizeof(host));
    regs[AMDGPU_REG_COLOR_CONTROL] = 1u << 4 | (uint32_t)LIVERPOOL_LOGIC_COPY << 16;
    regs[AMDGPU_REG_PRIMITIVE_TYPE] = LIVERPOOL_PRIMITIVE_TRIANGLE_STRIP;
}

/* @order: 0 for red first, 1 for blue. @samples: the logarithm */
static void target(uint32_t index, uint32_t order, uint32_t samples) {
    uint32_t* const words = &regs[AMDGPU_REG_COLOR_BUFFERS + index * AMDGPU_COLOUR_WORDS];
    words[0] = 0x100u + index;
    words[4] = FORMAT_8_8_8_8 << 2 | order << 11;
    words[5] = samples << 15;
    regs[AMDGPU_REG_COLOR_TARGET_MASK] |= 15u << (index * 4u);
    regs[AMDGPU_REG_COLOR_SHADER_MASK] |= 15u << (index * 4u);
    regs[AMDGPU_REG_COLOR_EXPORT_FORMAT] |= 4u << (index * 4u);
    pixel.mrt_mask |= 1u << index;
}

static void depth(uint32_t samples) {
    regs[AMDGPU_REG_DEPTH_BUFFER] = (uint32_t)LIVERPOOL_Z_32_FLOAT | samples << 2;
    regs[AMDGPU_REG_DEPTH_BUFFER + 2] = 0x200;
}

static void targets(void) {
    amdgpu_graphics_key_t key;
    begin();
    target(0, 1, 0);
    target(2, 0, 0);
    /* Of the first, red and alpha alone */
    regs[AMDGPU_REG_COLOR_TARGET_MASK] = (regs[AMDGPU_REG_COLOR_TARGET_MASK] & ~15u) | 9u;
    amdgpu_graphics_key_begin(regs, &key);
    /* What the pixel shader is made for has the components' order where it looks for it */
    check(key.color_buffers[0].selectors[0] == LIVERPOOL_SWIZZLE_BLUE &&
              key.color_buffers[0].selectors[1] == LIVERPOOL_SWIZZLE_GREEN &&
              key.color_buffers[0].selectors[2] == LIVERPOOL_SWIZZLE_RED &&
              key.color_buffers[0].selectors[3] == LIVERPOOL_SWIZZLE_ALPHA &&
              key.color_buffers[0].export_format == 4,
          "a target with blue first");
    key = key_of(&pixel);
    check(key.mrt_mask == 5 && key.num_color_attachments == 3 && key.write_masks[0] == 12 &&
              key.write_masks[2] == 15 && key.color_buffers[0].export_format == 0 &&
              key.color_samples[0] == 1 && key.color_samples[1] == 0 && key.num_samples == 1,
          "what is written of two targets");
    check(key.prim_type == (uint32_t)LIVERPOOL_PRIMITIVE_TRIANGLE_LIST &&
              key.polygon_mode == (uint32_t)LIVERPOOL_POLYGON_FILL && key.depth_clamp_enable &&
              key.depth_clip_enable,
          "how it is drawn");
    host.has_write_masks_dynamic = 1;
    check(key_of(&pixel).write_masks[2] == 0, "that which is set for the draw is left out");
    /* The shader writes the first alone */
    pixel.mrt_mask = 1;
    key = key_of(&pixel);
    check(key.num_color_attachments == 1 && key.color_buffers[2].data_format == 0 &&
              key.color_samples[2] == 0,
          "a target it does not write is nothing to it");
    regs[AMDGPU_REG_COLOR_CONTROL] = (uint32_t)LIVERPOOL_LOGIC_INVERT << 16;
    key = key_of(&pixel);
    check(key.color_buffers[0].data_format == 0 && key.logic_op == (uint32_t)LIVERPOOL_LOGIC_COPY,
          "with the colors off");
    check(key_of(NULL).mrt_mask == 0, "without a pixel shader");
}

static void blends(void) {
    begin();
    target(0, 0, 0);
    regs[AMDGPU_REG_BLEND_CONTROL] = 1u << 30 | (uint32_t)LIVERPOOL_BLEND_SRC_ALPHA |
                                     (uint32_t)LIVERPOOL_BLEND_ONE_MINUS_SRC_ALPHA << 8;
    check(key_of(&pixel).blends[0] != 0 && inexact == 0, "a blend");
    regs[AMDGPU_REG_COLOR_BUFFERS + 4] |= 1u << 16;
    check(key_of(&pixel).blends[0] == 0, "a target that takes none");
    regs[AMDGPU_REG_COLOR_BUFFERS + 4] &= ~((uint32_t)1 << 16);
    /* The most of the colors each times itself: the shader squares its own */
    regs[AMDGPU_REG_BLEND_CONTROL] = 1u << 30 | (uint32_t)LIVERPOOL_BLEND_SRC_COLOR |
                                     (uint32_t)LIVERPOOL_BLEND_FUNC_MAX << 5 |
                                     (uint32_t)LIVERPOOL_BLEND_DST_COLOR << 8;
    check(key_of(&pixel).color_buffers[0].blend_self_scale == 1, "squared");
    regs[AMDGPU_REG_BLEND_CONTROL] = 1u << 30 | (uint32_t)LIVERPOOL_BLEND_SRC_ALPHA |
                                     (uint32_t)LIVERPOOL_BLEND_FUNC_MAX << 5 |
                                     (uint32_t)LIVERPOOL_BLEND_DST_ALPHA << 8;
    (void)key_of(&pixel);
    check(inexact == 1, "one a host does not do is told");
    host.has_blends_dynamic = 1;
    check(key_of(&pixel).blends[0] == 0 && inexact == 0, "one set for the draw is left out");
}

static void samples(void) {
    amdgpu_graphics_key_t key;
    begin();
    target(0, 0, 0);
    depth(2);
    key = key_of(&pixel);
    check(key.depth_samples == 4 && key.color_samples[0] == 4 && key.num_samples == 4,
          "colors get depth's samples");
    host.has_mixed_depth_samples = 1;
    key = key_of(&pixel);
    check(key.color_samples[0] == 1 && key.num_samples == 4, "not where the device can");
    pixel.loads[IR_ATTRIBUTE_SAMPLE_INDEX] = 1;
    check(key_of(&pixel).color_samples[0] == 4, "but for a shader that runs for each sample");
    regs[AMDGPU_REG_ALPHA_TO_MASK] = 1;
    check(key_of(&pixel).alpha_to_coverage == 1, "samples by the alpha");
    regs[AMDGPU_REG_AA_SAMPLE_LOCS] = 0x12345678;
    check(!key_of(&pixel).sample_locations, "samples moved, on a device that can not");
    host.sample_grids[2] = 1;
    check(key_of(&pixel).sample_locations, "and on one that can");
}

static uint32_t seed = 777;
static uint32_t any(void) {
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    return seed;
}

static void many(void) {
    uint32_t sum = 2166136261u;
    uint32_t round;
    begin();
    for (round = 0; round < 5000; round++) {
        const uint32_t flags = any();
        amdgpu_graphics_key_t key;
        const uint8_t* const bytes = (const uint8_t*)&key;
        size_t at;
        uint32_t i;
        for (i = 0xA000; i < 0xA400; i++) {
            regs[i] = any();
        }
        for (i = 0; i < 8; i++) {
            uint32_t* const words = &regs[AMDGPU_REG_COLOR_BUFFERS + i * AMDGPU_COLOUR_WORDS];
            words[0] = any() % 3u ? words[0] : 0;
            words[5] = (words[5] & ~(3u << 15)) | (any() % 3u ? 1u : any() & 3u) << 15;
        }
        regs[AMDGPU_REG_DEPTH_BUFFER + 2] = any() & 1u;
        regs[AMDGPU_REG_PRIMITIVE_TYPE] = any() % 24u;
        pixel.mrt_mask = any() & (flags & 1u ? 255u : 15u);
        pixel.loads[IR_ATTRIBUTE_SAMPLE_INDEX] = flags >> 1 & 1u;
        host.has_blends_dynamic = flags >> 2 & 1u;
        host.has_write_masks_dynamic = flags >> 3 & 1u;
        host.has_mixed_any_samples = flags >> 4 & 1u;
        host.has_mixed_depth_samples = flags >> 5 & 1u;
        host.sample_grids[1] = host.sample_grids[2] = host.sample_grids[3] =
            (uint8_t)((flags >> 6 & 3u) % 3u);
        key = key_of(flags >> 8 & 7u ? &pixel : NULL);
        for (at = 0; at < sizeof(key); at++) {
            sum = (sum ^ bytes[at]) * 16777619u;
        }
        for (i = 0; i < 8; i++) {
            check(key.num_samples >= key.color_samples[i], "the most samples there are");
        }
    }
    check(sum == 0xdcdc4ee3u, "many as they were");
    if (sum != 0xdcdc4ee3u) {
        fprintf(stderr, "graphics_key_test: the sum is 0x%08x\n", (unsigned)sum);
    }
}

int main(void) {
    regs = (uint32_t*)calloc(REGISTERS, sizeof(*regs));
    if (!regs) {
        return 1;
    }
    targets();
    blends();
    samples();
    many();
    free(regs);
    if (!failures) {
        printf("graphics_key_test: ok\n");
    }
    return failures != 0;
}
