/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* What the registers of colour and depth targets and the descriptors of textures describe
 * (image_shape.h), what a fast clear makes of a target (targets.h), and the values Vulkan has for
 * the console's (liverpool_vk.h): cases by hand, and sums over many, which were beside what the C++
 * these were converted from said when they were taken. */

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "shader_recompiler/gcn_sharp.h"
#include "video_core/amdgpu/liverpool_values.h"
#include "video_core/amdgpu/tiling.h"
#include "video_core/renderer_vulkan/liverpool_vk.h"
#include "video_core/texture_cache/image_shape.h"

static int failures;
static uint32_t seed = 1;
static uint32_t sum = 2166136261u;

static void check(int ok, const char* what) {
    if (!ok) {
        printf("targets_test: FAILED: %s\n", what);
        failures++;
    }
}

static void add(uint32_t word) {
    sum = (sum ^ word) * 16777619u;
    sum ^= sum >> 15;
}

static uint32_t pick(uint32_t below) {
    seed = seed * 1664525u + 1013904223u;
    return (seed >> 8) % below;
}

static uint32_t any(void) {
    return pick(65536) << 16 | pick(65536);
}

static void colour_words(uint32_t words[AMDGPU_COLOUR_WORDS], uint32_t format, uint32_t number,
                         uint32_t order, uint32_t clear0, uint32_t clear1) {
    memset(words, 0, AMDGPU_COLOUR_WORDS * sizeof(words[0]));
    words[4] = format << 2 | number << 8 | order << 11;
    words[11] = clear0;
    words[12] = clear1;
}

static int is_near(const uint32_t words[AMDGPU_COLOUR_WORDS], float red, float green, float blue,
                   float alpha) {
    amdgpu_clear_t clear;
    amdgpu_clear_colour(words, &clear);
    return fabs(clear.numbers[0] - red) < 1e-4 && fabs(clear.numbers[1] - green) < 1e-4 &&
           fabs(clear.numbers[2] - blue) < 1e-4 && fabs(clear.numbers[3] - alpha) < 1e-4;
}

static void test_clear(void) {
    uint32_t words[AMDGPU_COLOUR_WORDS];
    amdgpu_clear_t clear;
    uint32_t order;
    /* The words are what is in memory: whatever the order a shader's components go there in */
    for (order = 0; order < 4; order++) {
        colour_words(words, LIVERPOOL_FORMAT_8_8_8_8, LIVERPOOL_NUMBER_UNORM, order, 0xFF336600u,
                     0);
        check(is_near(words, 0.0f, 0.4f, 0.2f, 1.0f), "four bytes");
        colour_words(words, LIVERPOOL_FORMAT_8, LIVERPOOL_NUMBER_UNORM, order, 0x33u, 0);
        check(is_near(words, 0.2f, 0.0f, 0.0f, 1.0f), "one byte");
    }
    /* Grey as it is stored: a device puts the colour through the curve again. Not the alpha. (6 is
     * the target's own number for it.) */
    colour_words(words, LIVERPOOL_FORMAT_8_8_8_8, 6, 0, 0x80808080u, 0);
    check(is_near(words, 0.21586f, 0.21586f, 0.21586f, 0.50196f), "through the sRGB curve");
    /* Less than nought */
    colour_words(words, LIVERPOOL_FORMAT_8_8_8_8, LIVERPOOL_NUMBER_SNORM, 0, 0x7F8081FFu, 0);
    check(is_near(words, -1.0f / 127.0f, -1.0f, -1.0f, 1.0f), "bytes with a sign");
    colour_words(words, LIVERPOOL_FORMAT_2_10_10_10, LIVERPOOL_NUMBER_SNORM, 0,
                 0x201u | 0x3FFu << 10 | 0x1FFu << 20 | 3u << 30, 0);
    check(is_near(words, -1.0f, -1.0f / 511.0f, 1.0f, -1.0f), "ten bits with a sign");
    colour_words(words, LIVERPOOL_FORMAT_16_16, LIVERPOOL_NUMBER_SINT, 0, 0xFFFE0003u, 0);
    amdgpu_clear_colour(words, &clear);
    check(clear.bits[0] == 3 && clear.bits[1] == (uint32_t)-2 && clear.bits[3] == 1,
          "whole numbers with a sign");
    /* The 16 bits of a texel, whatever is above them */
    colour_words(words, LIVERPOOL_FORMAT_5_6_5, LIVERPOOL_NUMBER_UNORM, 0, 0xF800F800u, 0);
    check(is_near(words, 1.0f, 0.0f, 0.0f, 1.0f), "five, six and five bits");
    colour_words(words, LIVERPOOL_FORMAT_4_4_4_4, LIVERPOOL_NUMBER_UNORM, 0, 0xABCD0F30u, 0);
    check(is_near(words, 1.0f, 0.2f, 0.0f, 0.0f), "four bits each");
    colour_words(words, LIVERPOOL_FORMAT_5_5_5_1, LIVERPOOL_NUMBER_UNORM, 0, 0xFFFFF801u, 0);
    check(is_near(words, 1.0f, 0.0f, 0.0f, 1.0f), "five bits each over one");
    colour_words(words, LIVERPOOL_FORMAT_1_5_5_5, LIVERPOOL_NUMBER_UNORM, 0, 0xFFFF7C00u, 0);
    check(is_near(words, 1.0f, 0.0f, 0.0f, 0.0f), "one bit over five each");
    /* Halves, small floats, and two words */
    colour_words(words, LIVERPOOL_FORMAT_16_16_16_16, LIVERPOOL_NUMBER_FLOAT, 1, 0xC0003C00u,
                 0x3C003800u);
    check(is_near(words, 1.0f, -2.0f, 0.5f, 1.0f), "halves");
    colour_words(words, LIVERPOOL_FORMAT_10_11_11, LIVERPOOL_NUMBER_FLOAT, 0,
                 15u << 6 | 14u << 17 | 16u << 27, 0);
    check(is_near(words, 1.0f, 0.5f, 2.0f, 1.0f), "floats of eleven bits and ten");
    colour_words(words, LIVERPOOL_FORMAT_32_32_32_32, LIVERPOOL_NUMBER_FLOAT, 0, 0x40000000u,
                 0x3F000000u);
    check(is_near(words, 2.0f, 2.0f, 2.0f, 0.5f), "four whole words of two");
}

/* What is drawn into a target is what a texture there reads, by its own selectors */
static void test_orders(void) {
    static const uint8_t formats[] = {7, 8, 10, 12, 16, 17, 18, 19};
    uint32_t i;
    for (i = 0; i < sizeof(formats); i++) {
        uint32_t selectors;
        for (selectors = 0; selectors < 4096u; selectors++) {
            const uint32_t drawn = gcn_map_order(formats[i], selectors);
            /* The console's x, y, z and w as a shader reads them */
            const uint32_t read = gcn_map_selectors(formats[i], GCN_SELECTORS_IDENTITY);
            uint32_t k;
            for (k = 0; k < 4; k++) {
                const uint32_t host = (read >> 3u * k & 7u) - LIVERPOOL_SWIZZLE_RED;
                if ((drawn >> 3u * host & 7u) != (selectors >> 3u * k & 7u)) {
                    check(0, "read as it was drawn");
                    return;
                }
            }
        }
    }
    check(gcn_map_selectors(19, 04444u) == 06666u && gcn_map_selectors(19, 01000u) == 01000u,
          "one component for all, and nothing");
    /* Blue first, as a display has it, and one component that is the shader's alpha */
    {
        uint32_t words[AMDGPU_COLOUR_WORDS];
        colour_words(words, LIVERPOOL_FORMAT_8_8_8_8, LIVERPOOL_NUMBER_UNORM, 1, 0, 0);
        check(amdgpu_colour_selectors(words) == 07456u, "blue first");
        colour_words(words, LIVERPOOL_FORMAT_8, LIVERPOOL_NUMBER_UNORM, 3, 0, 0);
        check((amdgpu_colour_selectors(words) & 7u) == LIVERPOOL_SWIZZLE_ALPHA, "alpha alone");
        colour_words(words, LIVERPOOL_FORMAT_5_6_5, LIVERPOOL_NUMBER_UNORM, 0, 0, 0);
        check((amdgpu_colour_selectors(words) & 0777u) == 0456u, "red in the low bits");
    }
    /* A target of one component that is the shader's alpha stays so; a texture's is its red */
    check(gcn_map_order(1, 07u) == 07u && gcn_map_selectors(1, 07000u) == 04000u,
          "the alpha of one component");
}

static void add_shape(const image_shape_t* shape) {
    uint32_t i;
    add((uint32_t)shape->guest_address);
    add((uint32_t)(shape->guest_address >> 32));
    add(shape->guest_size);
    add((uint32_t)shape->pixel_format);
    add(shape->size.width);
    add(shape->size.height);
    add(shape->size.depth);
    add((uint32_t)shape->resources.levels << 16 | shape->resources.layers);
    add(shape->image_type);
    add((uint32_t)shape->props.is_volume | (uint32_t)shape->props.is_tiled << 1 |
        (uint32_t)shape->props.is_pow2 << 2 | (uint32_t)shape->props.is_block << 3 |
        (uint32_t)shape->props.is_depth << 4 | (uint32_t)shape->props.has_stencil << 5);
    add(shape->num_bits);
    add(shape->num_samples);
    add(shape->pitch);
    add(shape->tile_mode);
    add(shape->array_mode);
    add(shape->micro_tiled_mips);
    add(shape->stencil_size);
    add((uint32_t)(shape->stencil_addr >> 8));
    add((uint32_t)(shape->meta_info.cmask_addr >> 8));
    add((uint32_t)(shape->meta_info.fmask_addr >> 8));
    add((uint32_t)(shape->meta_info.htile_addr >> 8));
    add((uint32_t)shape->meta_info.htile_clear_mask);
    add((uint32_t)shape->bank_swizzle << 8 | shape->alt_tile);
    for (i = 0; i < shape->resources.levels; i++) {
        add(shape->mips_layout[i].size);
        add((uint32_t)shape->mips_layout[i].pitch << 16 | shape->mips_layout[i].height);
        add(shape->mips_layout[i].offset);
    }
}

static void test_shapes(void) {
    static const uint8_t modes[7] = {8, 9, 10, 13, 14, 14, 14};
    image_shape_t shape;
    uint32_t words[AMDGPU_COLOUR_WORDS];
    uint32_t round;
    /* A frame of 1920 by 1080 with its 1088 lines of tiles */
    memset(words, 0, sizeof(words));
    words[0] = 0x123456u;
    words[1] = 1920u / 8u - 1u;
    words[2] = 1920u * 1088u / 64u - 1u;
    words[4] = LIVERPOOL_FORMAT_8_8_8_8 << 2 | 6u << 8;
    words[5] = AMDGPU_TILE_DISPLAY_2D_THIN;
    image_shape_of_colour(&shape, words, 1080u << 16 | 1920u, 0);
    check(shape.guest_address == 0x12345600u && shape.guest_size == 1920u * 1088u * 4u &&
              shape.size.width == 1920 && shape.size.height == 1080 && shape.pitch == 1920 &&
              shape.mips_layout[0].height == 1088 &&
              shape.pixel_format == VK_FORMAT_R8G8B8A8_SRGB && shape.resources.layers == 1,
          "a frame");
    for (round = 0; round < 60000; round++) {
        uint32_t i;
        uint32_t pitch = pick(256);
        for (i = 0; i < AMDGPU_COLOUR_WORDS; i++) {
            words[i] = any();
        }
        words[1] = (words[1] & ~0x7FFu) | pitch;
        words[2] = (pitch + 1u) * (1u + pick(256)) - 1u;
        words[3] = pick(16) << 13 | pick(16);
        words[4] = (words[4] & ~0xFCu) | (1u + pick(12)) << 2;
        words[5] = (words[5] & ~31u) | modes[pick(7)];
        image_shape_of_colour(&shape, words, pick(2) ? any() & 0x7FF07FFu : 0u, (int)pick(2));
        add_shape(&shape);
        words[0] = (words[0] & ~3u) | (pick(2) ? LIVERPOOL_Z_16 : LIVERPOOL_Z_32_FLOAT);
        words[6] = pick(256) | pick(256) << 11;
        words[7] = pick(65536);
        image_shape_of_depth(&shape, words, 1u + pick(16), (uint64_t)any() << 8,
                             pick(2) ? any() & 0x7FF07FFu : 0u, (int)pick(2));
        add_shape(&shape);
        words[1] = (words[1] & 0xC00FFFFFu) | (1u + pick(12)) << 20;
        words[2] = pick(1u << (1u + pick(11))) | pick(1u << (1u + pick(11))) << 14;
        i = 8u + pick(8);
        words[3] = (words[3] & 0x0E00FFFFu) | pick(i >= 14u ? 4 : 12) << 16 |
                   (uint32_t)modes[pick(7)] << 20 | i << 28;
        words[4] = pick(i == 10u ? 64 : 12) | ((words[2] & 0x3FFFu) | 7u) << 13;
        image_shape_of_texture(&shape, words, 0, (int)pick(2));
        add_shape(&shape);
    }
    check(sum == 0x6e984a14u, "shapes as they were");
    /* What there is no depth of does not end the run */
    check(liverpool_vk_as_depth(VK_FORMAT_R8G8B8A8_UNORM) == VK_FORMAT_D32_SFLOAT, "a depth");
    check(liverpool_vk_is_like_depth(VK_FORMAT_R32_SFLOAT) &&
              liverpool_vk_is_like_depth(VK_FORMAT_R32_UINT) &&
              liverpool_vk_is_like_depth(VK_FORMAT_D16_UNORM) &&
              liverpool_vk_is_like_depth(VK_FORMAT_R16_UNORM) &&
              liverpool_vk_is_like_depth(VK_FORMAT_D32_SFLOAT) &&
              !liverpool_vk_is_like_depth(VK_FORMAT_R8_UINT),
          "read as depth");
    check(liverpool_vk_is_like_stencil(VK_FORMAT_R8_UINT) &&
              liverpool_vk_is_like_stencil(VK_FORMAT_R8_UNORM) &&
              liverpool_vk_is_like_stencil(VK_FORMAT_S8_UINT) &&
              !liverpool_vk_is_like_stencil(VK_FORMAT_R16_UNORM),
          "read as stencil");
}

static void test_blends(void) {
    static const VkBlendOp ops[3] = {VK_BLEND_OP_ADD, VK_BLEND_OP_MIN, VK_BLEND_OP_MAX};
    static const VkBlendFactor factors[3] = {VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_ONE,
                                             VK_BLEND_FACTOR_SRC_ALPHA};
    uint32_t i;
    for (i = 0; i < 81u; i++) {
        static const uint8_t numbers[3] = {LIVERPOOL_NUMBER_UNORM, LIVERPOOL_NUMBER_SRGB,
                                           LIVERPOOL_NUMBER_FLOAT};
        const uint32_t at_op = i % 3u;
        const uint32_t at_source = i / 3u % 3u;
        const uint32_t at_target = i / 9u % 3u;
        const uint32_t at_number = i / 27u;
        /* Of nought to one, and at least one of the two taken nought times */
        const int is_plain = at_op != 0 && at_number != 2u && at_source != 2u && at_target != 2u &&
                             (at_source == 0 || at_target == 0);
        VkBlendOp op = ops[at_op];
        VkBlendFactor source = factors[at_source];
        VkBlendFactor target = factors[at_target];
        liverpool_vk_plain_blend(&op, &source, &target, numbers[at_number]);
        check(op == (is_plain ? VK_BLEND_OP_ADD : ops[at_op]), "a blend's operation");
        if (is_plain && at_op == 1u) {
            check(source == VK_BLEND_FACTOR_ZERO && target == VK_BLEND_FACTOR_ZERO,
                  "the least of something and nothing");
        } else {
            check(source == factors[at_source] && target == factors[at_target],
                  "a blend's factors");
        }
    }
}

static void test_values(void) {
    uint32_t i;
    sum = 2166136261u;
    for (i = 0; i < 256u; i++) {
        /* Every number has an answer */
        add((uint32_t)liverpool_vk_stencil_op(i));
        add((uint32_t)liverpool_vk_compare(i));
        add((uint32_t)liverpool_vk_topology(i));
        add((uint32_t)liverpool_vk_primitive_culled(i));
        add((uint32_t)liverpool_vk_polygon_mode(i));
        add((uint32_t)liverpool_vk_cull_mode(i));
        add((uint32_t)liverpool_vk_front_face(i));
        add((uint32_t)liverpool_vk_blend_factor(i));
        add((uint32_t)liverpool_vk_is_dual_source(i));
        add((uint32_t)liverpool_vk_blend_op(i));
        add((uint32_t)liverpool_vk_logic_op(i));
        add((uint32_t)liverpool_vk_address_mode(i));
        add((uint32_t)liverpool_vk_filter(i));
        add((uint32_t)liverpool_vk_reduction(i));
        add((uint32_t)liverpool_vk_mip_filter(i));
        add((uint32_t)liverpool_vk_border(i));
        add((uint32_t)liverpool_vk_swizzle(i));
        add((uint32_t)liverpool_vk_samples(1u << (i & 3u), 1u | (i >> 2)));
        add((uint32_t)liverpool_vk_depth_format(i & 3u, i >> 2 & 1u));
    }
    for (i = 0; i < 1024u; i++) {
        const VkFormatFeatureFlags2 features = liverpool_vk_surface_features(i >> 4, i & 15u);
        add((uint32_t)liverpool_vk_surface_format(i >> 4, i & 15u));
        add((uint32_t)liverpool_vk_surface_format_or_near(i >> 4, i & 15u));
        add((uint32_t)features ^ (uint32_t)(features >> 32));
    }
    check(liverpool_vk_surface_format(LIVERPOOL_FORMAT_5_5_5_1, LIVERPOOL_NUMBER_UNORM) ==
                  VK_FORMAT_R5G5B5A1_UNORM_PACK16 &&
              liverpool_vk_surface_format(LIVERPOOL_FORMAT_4_4_4_4, LIVERPOOL_NUMBER_UNORM) ==
                  VK_FORMAT_A4R4G4B4_UNORM_PACK16,
          "formats with the bits gcn_map_order has them in");
    check(sum == 0x9de4831cu, "values as they were");
}

int main(void) {
    test_clear();
    test_orders();
    test_shapes();
    test_blends();
    test_values();
    if (!failures) {
        printf("targets_test: ok\n");
    }
    return failures != 0;
}
