/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* How images are looked at and what samplers are asked for (view_shape.h): cases by hand, and a sum
 * over many descriptors, which was taken when each was beside what the C++ these were converted
 * from said of it. */

#include <stdio.h>
#include <string.h>

#include "video_core/amdgpu/liverpool_values.h"
#include "video_core/texture_cache/view_shape.h"

static int failures;
static uint32_t seed = 1;

static void check(int ok, const char* what) {
    if (!ok) {
        printf("view_shape_test: FAILED: %s\n", what);
        failures++;
    }
}

static uint32_t pick(uint32_t below) {
    seed = seed * 1664525u + 1013904223u;
    return (seed >> 8) % below;
}

/* A texture of 8_8_8_8, @type, with levels and layers from one to another */
static void texture_words(uint32_t words[8], uint32_t type, uint32_t first_level,
                          uint32_t last_level, uint32_t depth, uint32_t first_layer,
                          uint32_t last_layer) {
    memset(words, 0, 32);
    words[1] = (uint32_t)LIVERPOOL_FORMAT_8_8_8_8 << 20;
    words[3] = GCN_SELECTORS_IDENTITY | first_level << 12 | last_level << 16 | type << 28;
    words[4] = depth - 1u;
    words[5] = first_layer | last_layer << 13;
}

static int is_range(const view_shape_t* view, uint32_t type, uint32_t level, uint32_t levels,
                    uint32_t layer, uint32_t layers) {
    return view->view_type == type && view->range.base.level == level &&
           view->range.extent.levels == levels && view->range.base.layer == layer &&
           view->range.extent.layers == layers;
}

static void test_textures(void) {
    gcn_image_resource_t image;
    view_shape_t view;
    view_shape_t other;
    uint32_t words[8];
    memset(&image, 0, sizeof(image));
    texture_words(words, IR_IMAGE_2D_ARRAY, 1, 4, 6, 2, 9);
    view_shape_of_texture(&view, words, &image);
    check(is_range(&view, IR_IMAGE_2D, 1, 4, 2, 1), "one layer of an array, for a shader of one");
    image.is_array = 1;
    view_shape_of_texture(&view, words, &image);
    check(is_range(&view, IR_IMAGE_2D_ARRAY, 1, 4, 2, 4), "no more layers than there are");
    check(view.format == VK_FORMAT_R8G8B8A8_UNORM && view.selectors == GCN_SELECTORS_IDENTITY &&
              !view.is_storage && view.min_lod == 0,
          "and the rest of it");
    texture_words(words, IR_IMAGE_CUBE, 0, 0, 1, 0, 5);
    view_shape_of_texture(&view, words, &image);
    check(is_range(&view, IR_IMAGE_CUBE, 0, 1, 0, 6), "six faces");
    texture_words(words, IR_IMAGE_3D, 0, 2, 32, 0, 0);
    view_shape_of_texture(&view, words, &image);
    check(is_range(&view, IR_IMAGE_3D, 0, 3, 0, 1), "a volume has no layers");
    texture_words(words, IR_IMAGE_2D_MSAA, 0, 2, 1, 0, 0);
    view_shape_of_texture(&view, words, &image);
    check(is_range(&view, IR_IMAGE_2D_MSAA, 0, 1, 0, 1), "samples are no levels");
    texture_words(words, IR_IMAGE_2D_ARRAY, 0, 0, 5, 7, 7);
    words[3] |= 1u << 25;
    view_shape_of_texture(&view, words, &image);
    check(is_range(&view, IR_IMAGE_2D_ARRAY, 0, 1, 7, 1), "layers made a power of two");
    /* Written: as it is stored, whole */
    words[1] |= (uint32_t)LIVERPOOL_NUMBER_SRGB << 26 | 0x180u << 8;
    words[3] ^= 7u;
    view_shape_of_texture(&view, words, &image);
    check(view.format == VK_FORMAT_R8G8B8A8_SRGB && view.min_lod == 0x180u &&
              view.selectors != GCN_SELECTORS_IDENTITY,
          "one with a curve, and a least level");
    image.is_written = 1;
    view_shape_of_texture(&other, words, &image);
    check(other.format == VK_FORMAT_R8G8B8A8_UNORM && other.is_storage &&
              other.selectors == GCN_SELECTORS_IDENTITY && !view_shape_same(&view, &other),
          "the same written");
    view = other;
    check(view_shape_same(&view, &other), "a copy is the same");
}

static void test_targets(void) {
    uint32_t words[AMDGPU_COLOUR_WORDS];
    view_shape_t view;
    memset(words, 0, sizeof(words));
    words[3] = 3u | 5u << 13;
    words[4] = (uint32_t)LIVERPOOL_FORMAT_8_8_8_8 << 2 | (uint32_t)LIVERPOOL_NUMBER_SNORM_NZ << 8;
    view_shape_of_colour(&view, words);
    check(is_range(&view, IR_IMAGE_2D_ARRAY, 0, 1, 3, 3) && view.format == VK_FORMAT_R8G8B8A8_SRGB,
          "three slices of a target");
    words[3] = 2u | 2u << 13;
    words[4] = (uint32_t)LIVERPOOL_FORMAT_8_8 << 2 | (uint32_t)LIVERPOOL_NUMBER_USCALED << 8;
    view_shape_of_colour(&view, words);
    check(is_range(&view, IR_IMAGE_2D, 0, 1, 2, 1) && view.format == VK_FORMAT_R8G8_UINT,
          "one, of numbers that are scaled");
    memset(words, 0, sizeof(words));
    words[0] = LIVERPOOL_Z_32_FLOAT;
    words[1] = LIVERPOOL_STENCIL_FORMAT_8;
    view_shape_of_depth(&view, words, 1u | 4u << 13, 1);
    check(is_range(&view, IR_IMAGE_2D_ARRAY, 0, 1, 1, 4) && view.is_storage &&
              view.format == VK_FORMAT_D32_SFLOAT_S8_UINT,
          "slices of depth");
}

static void test_asks(void) {
    static const view_shape_image_t colour = {VK_IMAGE_USAGE_SAMPLED_BIT |
                                                  VK_IMAGE_USAGE_STORAGE_BIT,
                                              VK_IMAGE_ASPECT_COLOR_BIT, VK_FORMAT_R8G8B8A8_UNORM};
    static const view_shape_image_t depth = {
        VK_IMAGE_USAGE_SAMPLED_BIT, VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT,
        VK_FORMAT_D32_SFLOAT_S8_UINT};
    view_shape_t view;
    view_shape_ask_t ask;
    view_shape_init(&view);
    view.range.base.level = 1;
    view.range.extent.levels = 3;
    view.range.base.layer = 4;
    view.range.extent.layers = 5;
    view.view_type = IR_IMAGE_2D_ARRAY;
    view.min_lod = 0x180;
    view_shape_ask(&view, &colour, 1, &ask);
    check(ask.create.pNext == &ask.usage && ask.usage.usage == VK_IMAGE_USAGE_SAMPLED_BIT &&
              ask.usage.pNext == &ask.min_lod && ask.min_lod.minLod == 1.5f &&
              ask.create.viewType == VK_IMAGE_VIEW_TYPE_2D_ARRAY &&
              ask.create.format == VK_FORMAT_R8G8B8A8_UNORM && ask.create.components.r == 0 &&
              ask.create.subresourceRange.aspectMask == VK_IMAGE_ASPECT_COLOR_BIT &&
              ask.create.subresourceRange.baseMipLevel == 1 &&
              ask.create.subresourceRange.levelCount == 3 &&
              ask.create.subresourceRange.baseArrayLayer == 4 &&
              ask.create.subresourceRange.layerCount == 5,
          "a view asked for");
    view.min_lod = 0;
    view_shape_ask(&view, &colour, 1, &ask);
    check(ask.usage.pNext == NULL, "no least level");
    view.min_lod = 0xF00;
    view_shape_ask(&view, &colour, 1, &ask);
    check(ask.min_lod.minLod == 3.0f, "a least level past the last");
    view.is_storage = 1;
    view.selectors = LIVERPOOL_SWIZZLE_BLUE | LIVERPOOL_SWIZZLE_ONE << 3 |
                     LIVERPOOL_SWIZZLE_ZERO << 6 | LIVERPOOL_SWIZZLE_ALPHA << 9;
    view_shape_ask(&view, &colour, 0, &ask);
    check(ask.usage.pNext == NULL && ask.usage.usage == colour.usage &&
              ask.create.components.r == VK_COMPONENT_SWIZZLE_B &&
              ask.create.components.g == VK_COMPONENT_SWIZZLE_ONE &&
              ask.create.components.b == VK_COMPONENT_SWIZZLE_ZERO &&
              ask.create.components.a == VK_COMPONENT_SWIZZLE_A,
          "one written, by a device without, and with components moved");
    view.format = VK_FORMAT_R32_SFLOAT;
    view_shape_ask(&view, &depth, 0, &ask);
    check(ask.create.format == depth.pixel_format &&
              ask.create.subresourceRange.aspectMask == VK_IMAGE_ASPECT_DEPTH_BIT,
          "depth read as a colour");
    view.format = VK_FORMAT_R8_UINT;
    view_shape_ask(&view, &depth, 0, &ask);
    check(ask.create.format == depth.pixel_format &&
              ask.create.subresourceRange.aspectMask == VK_IMAGE_ASPECT_STENCIL_BIT,
          "and stencil");
    view.view_type = IR_IMAGE_3D;
    check(view_shape_goes_with(&view, IMAGE_SHAPE_3D) &&
              !view_shape_goes_with(&view, IMAGE_SHAPE_2D),
          "a volume's view is of a volume");
    view.view_type = IR_IMAGE_2D_ARRAY;
    check(view_shape_goes_with(&view, IMAGE_SHAPE_3D) &&
              view_shape_goes_with(&view, IMAGE_SHAPE_2D),
          "its slices' is too");
}

static void test_samplers(void) {
    static const float borders[8] = {0.0f, 0.0f, 0.0f, 0.0f, 0.1f, 0.2f, 0.3f, 0.4f};
    sampler_shape_limits_t limits;
    sampler_shape_ask_t ask;
    uint32_t words[4];
    limits.most_anisotropy = 8.0f;
    limits.most_bias = 4.0f;
    limits.has_custom_border = 1;
    words[0] = 4u << 9 | 3u << 12 | 2u | 1u << 3;
    words[1] = 0x80u | 0xA00u << 12;
    words[2] = 0x3F80u | (uint32_t)LIVERPOOL_FILTER_ANISO_LINEAR << 20 |
               (uint32_t)LIVERPOOL_FILTER_BILINEAR << 22 |
               (uint32_t)LIVERPOOL_MIP_FILTER_LINEAR << 26;
    words[3] = 1u | (uint32_t)LIVERPOOL_BORDER_CUSTOM << 30;
    check(sampler_shape_ask(words, borders, 1, -1.0f, &limits, &ask) &&
              ask.create.anisotropyEnable && ask.create.maxAnisotropy == 8.0f &&
              ask.create.mipLodBias == -1.5f && ask.create.minLod == 0.5f &&
              ask.create.maxLod == 10.0f && ask.create.compareEnable &&
              ask.create.compareOp == VK_COMPARE_OP_LESS_OR_EQUAL &&
              ask.create.addressModeU == VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE &&
              ask.create.addressModeV == VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT &&
              ask.create.addressModeW == VK_SAMPLER_ADDRESS_MODE_REPEAT &&
              ask.create.mipmapMode == VK_SAMPLER_MIPMAP_MODE_LINEAR &&
              ask.create.pNext == &ask.border && ask.border.customBorderColor.float32[3] == 0.4f,
          "a sampler with all there is");
    limits.has_custom_border = 0;
    limits.most_anisotropy = 0.0f;
    check(!sampler_shape_ask(words, borders, 0, -9.0f, &limits, &ask) &&
              ask.create.borderColor == VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK && !ask.create.pNext &&
              !ask.create.anisotropyEnable && ask.create.maxAnisotropy == 1.0f &&
              ask.create.mipLodBias == -4.0f && !ask.create.compareEnable,
          "what a device has not");

    /* The S#s a sampler is not asked for from */
    {
        uint32_t s[4] = {0, 0, 0, 0};
        uint32_t n;
        check(sampler_shape_is_usable(s, 0), "the S# of all zeroes is one");
        for (n = 0; n < 8; n++) {
            s[0] = n << 9 | 0x1FFu | 7u << 12;
            check(sampler_shape_is_usable(s, 0) == (n <= 4), "anisotropy of up to sixteen");
        }
        for (n = 0; n < 4; n++) {
            s[0] = n << 29;
            check(sampler_shape_is_usable(s, 0) == (n <= 2), "the ways of filtering there are");
        }
        s[0] = 0;
        for (n = 0; n < 4; n++) {
            s[2] = n << 26 | 0x03FFFFFFu;
            check(sampler_shape_is_usable(s, 0) == (n <= 2), "the filters between levels");
        }
        s[2] = 0;
        for (n = 0; n < 4; n++) {
            s[3] = n << 30 | 0xFFFu;
            check(sampler_shape_is_usable(s, 0) == (n != 3) && sampler_shape_is_usable(s, 1),
                  "a border colour of the game's own needs its table");
        }
    }
}

/* Many: as when they were compared */
static void test_many(void) {
    uint32_t sum = 2166136261u;
    uint32_t i;
    uint32_t k;
    for (i = 0; i < 20000u; i++) {
        gcn_image_resource_t image;
        view_shape_t view[2];
        uint32_t part[10];
        uint32_t words[AMDGPU_COLOUR_WORDS];
        for (k = 0; k < AMDGPU_COLOUR_WORDS; k++) {
            words[k] = pick(65536) << 16 | pick(65536);
        }
        words[3] |= 1u << 31;
        memset(&image, 0, sizeof(image));
        image.is_written = pick(2);
        image.is_array = pick(2);
        image.is_depth = pick(4) == 0;
        image.is_atomic_on_bits = pick(8) == 0;
        view_shape_of_texture(&view[0], words, &image);
        view_shape_of_colour(&view[1], words);
        memcpy(part, view, sizeof(part));
        for (k = 0; k < sizeof(part) / sizeof(part[0]); k++) {
            sum = (sum ^ part[k]) * 16777619u;
            sum ^= sum >> 15;
        }
    }
    if (sum != 0xeaa8fdb9u) {
        printf("view_shape_test: the sum is 0x%08x\n", (unsigned)sum);
    }
    check(sum == 0xeaa8fdb9u, "views as they were");
}

int main(void) {
    test_textures();
    test_targets();
    test_asks();
    test_samplers();
    test_many();
    if (!failures) {
        printf("view_shape_test: ok\n");
    }
    return failures != 0;
}
