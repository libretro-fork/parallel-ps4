/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* What two images in the same memory of the game are to each other (image_shape.h): cases by
 * hand, and a sum over many random pairs of what the C++ this was converted from said. */

#include <stdio.h>
#include <string.h>

#include "video_core/amdgpu/tiling.h"
#include "video_core/texture_cache/image_shape.h"

static int failures;

static void check(int ok, const char* what) {
    if (!ok) {
        printf("image_shape_test: FAILED: %s\n", what);
        failures++;
    }
}

static const struct {
    VkFormat format;
    uint8_t bits, is_block, is_depth, has_stencil;
} formats[9] = {
    {VK_FORMAT_R8G8B8A8_UNORM, 32, 0, 0, 0},       {VK_FORMAT_R8G8B8A8_SRGB, 32, 0, 0, 0},
    {VK_FORMAT_R32_SFLOAT, 32, 0, 0, 0},           {VK_FORMAT_D32_SFLOAT, 32, 0, 1, 0},
    {VK_FORMAT_D32_SFLOAT_S8_UINT, 32, 0, 1, 1},   {VK_FORMAT_R16G16B16A16_SFLOAT, 64, 0, 0, 0},
    {VK_FORMAT_BC1_RGBA_UNORM_BLOCK, 64, 1, 0, 0}, {VK_FORMAT_BC3_UNORM_BLOCK, 128, 1, 0, 0},
    {VK_FORMAT_R32G32B32A32_UINT, 128, 0, 0, 0}};

static image_shape_t make(uint32_t format, uint32_t type, uint32_t width, uint32_t height,
                          uint32_t depth, uint32_t levels, uint32_t layers) {
    image_shape_t shape;
    memset(&shape, 0, sizeof(shape));
    shape.guest_address = 0x100000000u;
    shape.pixel_format = formats[format].format;
    shape.num_bits = formats[format].bits;
    shape.props.is_block = formats[format].is_block;
    shape.props.is_depth = formats[format].is_depth;
    shape.props.has_stencil = formats[format].has_stencil;
    shape.props.is_volume = type == IMAGE_SHAPE_3D;
    shape.props.is_tiled = 1;
    shape.image_type = type;
    shape.size.width = width;
    shape.size.height = height;
    shape.size.depth = depth;
    shape.pitch = (width + 7u) & ~7u;
    shape.resources.levels = (uint16_t)levels;
    shape.resources.layers = (uint16_t)layers;
    shape.num_samples = 1;
    shape.tile_mode = AMDGPU_TILE_THIN_2D_THIN;
    shape.array_mode = amdgpu_tile_mode(shape.tile_mode)->array_mode;
    image_shape_lay_out(&shape);
    return shape;
}

/* Layer @layer of level @level of @whole by itself, as a game draws into it */
static image_shape_t part_of(const image_shape_t* whole, uint32_t level, uint32_t layer) {
    image_shape_t part = *whole;
    const uint32_t depth = whole->size.depth >> level;
    part.resources.levels = 1;
    part.resources.layers = 1;
    part.size.width = whole->size.width >> level ? whole->size.width >> level : 1u;
    part.size.height = whole->size.height >> level ? whole->size.height >> level : 1u;
    part.size.depth = depth ? depth : 1u;
    part.pitch = whole->mips_layout[level].pitch;
    image_shape_lay_out(&part);
    part.guest_address =
        whole->guest_address + whole->mips_layout[level].offset +
        (uint64_t)layer * (whole->mips_layout[level].size / whole->resources.layers);
    return part;
}

static void by_hand(void) {
    const image_shape_t frame = make(0, IMAGE_SHAPE_2D, 1920, 1080, 1, 1, 1);
    image_shape_t other;
    image_shape_t part;
    image_shape_t both;
    /* The frame drawn without the sRGB curve and sampled through it */
    other = make(1, IMAGE_SHAPE_2D, 1920, 1080, 1, 1, 1);
    check(image_shape_is(&frame, &other, 0) && !image_shape_is(&frame, &other, 1),
          "a view, but not the same format");
    check(image_shape_overlap(&frame, &other, IMAGE_SHAPE_USE_TEXTURE, 1, 0) == IMAGE_SHAPE_VIEW,
          "a frame sampled in another format");
    /* A colour that becomes depth, and depth sampled as a colour */
    other = make(3, IMAGE_SHAPE_2D, 1920, 1080, 1, 1, 1);
    check(image_shape_overlap(&frame, &other, IMAGE_SHAPE_USE_DEPTH, 1, 0) ==
              IMAGE_SHAPE_DEPTH_AGAIN,
          "a colour as depth is made again");
    check(image_shape_overlap(&other, &frame, IMAGE_SHAPE_USE_TEXTURE, 1, 0) == IMAGE_SHAPE_IT,
          "depth sampled as a colour is read as it is");
    check(image_shape_overlap(&other, &frame, IMAGE_SHAPE_USE_COLOUR, 1, 0) ==
              IMAGE_SHAPE_DEPTH_AGAIN,
          "depth drawn into as a colour is made again");
    part = make(4, IMAGE_SHAPE_2D, 1920, 1080, 1, 1, 1);
    check(image_shape_overlap(&other, &part, IMAGE_SHAPE_USE_DEPTH, 1, 0) ==
              IMAGE_SHAPE_DEPTH_AGAIN,
          "depth that gets a stencil is made again");
    /* Another texture where one was. One the GPU drew stays until the CPU writes there */
    other = frame;
    other.size.width = 1900;
    check(image_shape_overlap(&frame, &other, IMAGE_SHAPE_USE_TEXTURE, 0, 0) == IMAGE_SHAPE_REUSED,
          "a slot of the pool with another texture");
    check(image_shape_overlap(&frame, &other, IMAGE_SHAPE_USE_TEXTURE, 1, 0) == IMAGE_SHAPE_VIEW,
          "a drawn frame sampled in another size");
    check(image_shape_overlap(&frame, &other, IMAGE_SHAPE_USE_TEXTURE, 1, 1) == IMAGE_SHAPE_REUSED,
          "a drawn frame whose memory was written again");
    /* A cascade more */
    other = make(0, IMAGE_SHAPE_2D, 1920, 1080, 1, 1, 4);
    check(image_shape_overlap(&frame, &other, IMAGE_SHAPE_USE_COLOUR, 1, 0) == IMAGE_SHAPE_LARGER,
          "more layers are made room for");
    /* A cube to be drawn into where a texture with levels was: it has no second layer to view,
     * though it has more levels, and takes more of the memory */
    part = make(0, IMAGE_SHAPE_2D, 256, 256, 1, 9, 1);
    other = make(0, IMAGE_SHAPE_2D, 256, 256, 1, 1, 2);
    check(image_shape_overlap(&part, &other, IMAGE_SHAPE_USE_COLOUR, 0, 0) == IMAGE_SHAPE_OTHER &&
              image_shape_overlap(&part, &other, IMAGE_SHAPE_USE_COLOUR, 1, 0) == IMAGE_SHAPE_OTHER,
          "more layers than there are, and fewer levels");
    other.pixel_format = VK_FORMAT_R32_SFLOAT;
    check(image_shape_overlap(&part, &other, IMAGE_SHAPE_USE_COLOUR, 1, 0) == IMAGE_SHAPE_OTHER,
          "the same in another format");
    /* Levels there are none of, in another format */
    part = make(0, IMAGE_SHAPE_2D, 256, 256, 1, 1, 1);
    other = make(0, IMAGE_SHAPE_2D, 256, 256, 1, 9, 1);
    other.pixel_format = VK_FORMAT_R32_SFLOAT;
    check(image_shape_overlap(&part, &other, IMAGE_SHAPE_USE_TEXTURE, 1, 0) == IMAGE_SHAPE_LARGER,
          "more levels in another format are made room for");
    /* Larger for no reason there is */
    other = frame;
    other.guest_size += 0x10000u;
    check(image_shape_overlap(&frame, &other, IMAGE_SHAPE_USE_COLOUR, 1, 0) == IMAGE_SHAPE_ODD,
          "larger, but the same");
    other.alt_tile = 1;
    check(image_shape_overlap(&frame, &other, IMAGE_SHAPE_USE_COLOUR, 1, 0) == IMAGE_SHAPE_OTHER,
          "larger by the alternate tiling");
    /* Larger for being padded to a power of two alone, which no texel is in */
    other = frame;
    other.guest_size += 0x10000u;
    other.props.is_pow2 = 1;
    check(image_shape_overlap(&frame, &other, IMAGE_SHAPE_USE_COLOUR, 1, 0) == IMAGE_SHAPE_VIEW,
          "padded to a power of two");
    other.resources.layers = 2;
    check(image_shape_overlap(&frame, &other, IMAGE_SHAPE_USE_COLOUR, 1, 0) == IMAGE_SHAPE_LARGER,
          "padded, and of more layers");
    /* A single texel is a line, a picture and a volume alike; more are not */
    part = make(0, IMAGE_SHAPE_2D, 1, 1, 1, 1, 1);
    other = part;
    other.image_type = IMAGE_SHAPE_1D;
    check(image_shape_is(&part, &other, 0), "a single texel of another kind");
    part.size.width = other.size.width = 2;
    check(!image_shape_is(&part, &other, 0), "two texels of another kind");
    part.size.width = other.size.width = 1;
    part.size.height = other.size.height = 2;
    check(!image_shape_is(&part, &other, 0), "two lines of another kind");
    part.size.height = other.size.height = 1;
    part.size.depth = other.size.depth = 2;
    check(!image_shape_is(&part, &other, 0), "two slices of another kind");
    /* A volume filled slice by slice */
    other = make(5, IMAGE_SHAPE_3D, 32, 32, 32, 1, 1);
    part = other;
    part.image_type = IMAGE_SHAPE_2D;
    part.props.is_volume = 0;
    part.size.depth = 1;
    part.resources.layers = 32;
    check(image_shape_overlap(&other, &part, IMAGE_SHAPE_USE_COLOUR, 1, 0) == IMAGE_SHAPE_IT &&
              image_shape_overlap(&other, &part, IMAGE_SHAPE_USE_TEXTURE, 1, 0) ==
                  IMAGE_SHAPE_LARGER,
          "a volume drawn into as layers");
    /* The third side of the second level of a cube */
    other = make(0, IMAGE_SHAPE_2D, 256, 256, 1, 5, 6);
    part = part_of(&other, 1, 2);
    check(image_shape_level_of(&part, &other) == 1 && image_shape_layer_of(&part, &other, 1) == 2,
          "a side of a cube's level");
    /* The second cube of three, and two sides from the last on, which are not all there */
    other = make(0, IMAGE_SHAPE_2D, 256, 256, 1, 1, 18);
    part = part_of(&other, 0, 6);
    part.resources.layers = 6;
    image_shape_lay_out(&part);
    check(image_shape_level_of(&part, &other) == 0 && image_shape_layer_of(&part, &other, 0) == 6,
          "a cube of several");
    part.guest_address += part.guest_size / 6;
    check(image_shape_layer_of(&part, &other, 0) == 7, "six layers from any on");
    part = part_of(&other, 0, 17);
    part.resources.layers = 2;
    image_shape_lay_out(&part);
    check(image_shape_layer_of(&part, &other, 0) == -1, "more layers than there are");
    other = make(0, IMAGE_SHAPE_2D, 256, 256, 1, 5, 6);
    part = part_of(&other, 1, 2);
    part.guest_address += 256;
    check(image_shape_level_of(&part, &other) == -1, "not where a side begins");
    /* Of both, the more levels and the more layers */
    part = make(3, IMAGE_SHAPE_2D, 256, 256, 1, 1, 8);
    image_shape_of_both(&other, &part, &both);
    check(both.resources.levels == 5 && both.resources.layers == 8 &&
              both.pixel_format == part.pixel_format && both.guest_size > part.guest_size,
          "the larger of each count");
    /* What is not worked out yet has no parts, and is none */
    memset(&both, 0, sizeof(both));
    check(image_shape_level_of(&both, &other) == -1 && image_shape_level_of(&other, &both) == -1 &&
              image_shape_layer_of(&both, &both, 0) == -1,
          "an empty one");
}

static uint32_t seed = 1;
static uint32_t pick(uint32_t below) {
    seed = seed * 1664525u + 1013904223u;
    return (seed >> 8) % below;
}

static uint32_t sum = 2166136261u;
static void add(uint32_t word) {
    sum = (sum ^ word) * 16777619u;
    sum ^= sum >> 15;
}

static image_shape_t random_shape(void) {
    static const uint8_t modes[3] = {AMDGPU_TILE_THIN_2D_THIN, AMDGPU_TILE_DISPLAY_LINEAR_ALIGNED,
                                     AMDGPU_TILE_THIN_1D_THIN};
    const uint32_t format = pick(9);
    const uint32_t type = pick(5) ? IMAGE_SHAPE_2D : IMAGE_SHAPE_3D;
    const uint32_t width = 1u << pick(7);
    const uint32_t height = 1u << pick(7);
    const uint32_t depth = type == IMAGE_SHAPE_3D ? 1u << pick(4) : 1u;
    const uint32_t levels = pick(2) ? 1u : 1u + pick(6);
    const uint32_t layers = type == IMAGE_SHAPE_3D || pick(2) ? 1u : 1u + pick(8);
    image_shape_t shape = make(format, type, width, height, depth, levels, layers);
    shape.num_samples = pick(8) ? 1u : 4u;
    shape.props.is_pow2 = pick(4) == 0;
    shape.alt_tile = pick(8) == 0;
    shape.tile_mode = modes[pick(3)];
    shape.array_mode = amdgpu_tile_mode(shape.tile_mode)->array_mode;
    image_shape_lay_out(&shape);
    return shape;
}

static uint32_t many_layers;
static uint32_t known_layers;
static uint32_t wrong_layers;
static uint32_t lacking;
static uint32_t wrong_views;

static void by_the_many(void) {
    uint32_t round;
    for (round = 0; round < 300000; round++) {
        const image_shape_t kept = random_shape();
        image_shape_t asked;
        const uint32_t use = pick(5);
        const uint32_t is_drawn = pick(2);
        const uint32_t is_rewritten = is_drawn && pick(2);
        image_shape_overlap_t overlap;
        int32_t level;
        uint32_t of_level = UINT32_MAX;
        uint32_t of_layer = 0;
        switch (pick(4)) {
        case 0:
            asked = random_shape();
            break;
        case 1:
            asked = kept;
            asked.pixel_format = formats[pick(9)].format;
            break;
        case 2:
            asked = kept;
            asked.resources.layers = (uint16_t)(1u + pick(8));
            image_shape_lay_out(&asked);
            break;
        default:
            of_level = pick(kept.resources.levels);
            of_layer = pick(kept.resources.layers);
            asked = part_of(&kept, of_level, of_layer);
            break;
        }
        overlap = image_shape_overlap(&kept, &asked, (image_shape_use_t)use, (int)is_drawn,
                                      (int)is_rewritten);
        add((uint32_t)overlap);
        if (asked.resources.levels > kept.resources.levels ||
            asked.resources.layers > kept.resources.layers) {
            lacking++;
            wrong_views +=
                overlap == IMAGE_SHAPE_VIEW ||
                (overlap == IMAGE_SHAPE_IT &&
                 !image_shape_is_volume_of_layers(&kept, &asked, (image_shape_use_t)use));
        }
        add((uint32_t)image_shape_is(&kept, &asked, 0));
        add((uint32_t)image_shape_is(&kept, &asked, 1));
        level = image_shape_level_of(&asked, &kept);
        add((uint32_t)level);
        if (level >= 0) {
            const int32_t layer = image_shape_layer_of(&asked, &kept, (uint32_t)level);
            if ((uint32_t)level == of_level && asked.image_type == kept.image_type) {
                known_layers++;
                wrong_layers += layer != (int32_t)of_layer;
            }
            if (asked.resources.layers == 1) {
                add((uint32_t)layer);
            } else if (layer >= 0) {
                many_layers++;
                wrong_layers += (uint32_t)layer + asked.resources.layers > kept.resources.layers;
            }
        }
    }
}

int main(void) {
    by_hand();
    by_the_many();
    check(sum == 0x5b8c1b19u, "many pairs as they were");
    check(many_layers > 1000 && known_layers > 10000 && wrong_layers == 0,
          "all the layers of a part are there");
    check(lacking > 10000 && wrong_views == 0, "no view of levels or layers there are none of");
    if (!failures) {
        printf("image_shape_test: ok\n");
    }
    return failures != 0;
}
