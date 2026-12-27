/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* What is done about the images in the memory of one that is asked for (image_find.h), and what is
 * kept beside targets (surface_metas.h) */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "video_core/amdgpu/tiling.h"
#include "video_core/texture_cache/image_find.h"
#include "video_core/texture_cache/surface_metas.h"

#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            printf("image_find_test: line %d: %s\n", __LINE__, #cond);                             \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)

static uint32_t test_state = 2463534242u;

static uint32_t pick(uint32_t below) {
    test_state ^= test_state << 13;
    test_state ^= test_state >> 17;
    test_state ^= test_state << 5;
    return test_state % below;
}

static image_shape_t make(VkFormat format, uint32_t bits, uint32_t width, uint32_t height,
                          uint32_t levels, uint32_t layers) {
    image_shape_t shape;
    memset(&shape, 0, sizeof(shape));
    shape.guest_address = 0x100000000u;
    shape.pixel_format = format;
    shape.num_bits = bits;
    shape.props.is_tiled = 1;
    shape.props.is_depth = format == VK_FORMAT_D32_SFLOAT;
    shape.image_type = IMAGE_SHAPE_2D;
    shape.size.width = width;
    shape.size.height = height;
    shape.size.depth = 1;
    shape.pitch = (width + 7u) & ~7u;
    shape.resources.levels = (uint16_t)levels;
    shape.resources.layers = (uint16_t)layers;
    shape.num_samples = 1;
    shape.tile_mode = AMDGPU_TILE_THIN_1D_THIN;
    shape.array_mode = amdgpu_tile_mode(shape.tile_mode)->array_mode;
    image_shape_lay_out(&shape);
    return shape;
}

static image_shape_t part_of(const image_shape_t* whole, uint32_t level, uint32_t layer) {
    image_shape_t part = make(whole->pixel_format, whole->num_bits, whole->size.width >> level,
                              whole->size.height >> level, 1, 1);
    part.pitch = whole->mips_layout[level].pitch;
    image_shape_lay_out(&part);
    part.guest_address = whole->guest_address + whole->mips_layout[level].offset +
                         layer * (whole->mips_layout[level].size / whole->resources.layers);
    return part;
}

static image_find_result_t find(const image_shape_t* kept, uint32_t idle, int is_drawn,
                                int is_written, int is_under_newer, const image_shape_t* asked,
                                image_shape_use_t use, int has_found) {
    image_find_kept_t what;
    image_find_result_t result;
    what.shape = kept;
    what.idle_frames = idle;
    what.is_drawn = is_drawn;
    what.is_written = is_written;
    what.is_under_newer = is_under_newer;
    image_find_overlap(&what, asked, use, has_found, &result);
    return result;
}

static void parts(void) {
    const image_shape_t whole = make(VK_FORMAT_R8G8B8A8_UNORM, 32, 512, 256, 5, 6);
    uint32_t level, layer;
    for (level = 0; level < 5; level++) {
        for (layer = 0; layer < 6; layer++) {
            const image_shape_t part = part_of(&whole, level, layer);
            image_shape_t beside = part;
            image_find_result_t is;
            if (level == 0 && layer == 0) {
                continue;
            }
            /* The part is asked for, and the whole is there */
            is = find(&whole, 99, (int)pick(2), (int)pick(2), (int)pick(2), &part,
                      IMAGE_SHAPE_USE_COLOUR, (int)pick(2));
            CHECK(is.step == IMAGE_FIND_TAKE && is.level == level && is.layer == layer);
            /* The other way round: only what the GPU alone has is copied */
            is = find(&part, 0, 1, 0, 0, &whole, IMAGE_SHAPE_USE_TEXTURE, 0);
            CHECK(is.step == IMAGE_FIND_COPY_IN && is.level == level && is.layer == layer);
            CHECK(find(&part, 0, 0, 0, 0, &whole, IMAGE_SHAPE_USE_TEXTURE, 0).step ==
                  IMAGE_FIND_ABSORB);
            CHECK(find(&part, 0, 0, 1, 0, &whole, IMAGE_SHAPE_USE_TEXTURE, 1).step ==
                  IMAGE_FIND_ABSORB);
            CHECK(find(&part, 0, 1, 0, 1, &whole, IMAGE_SHAPE_USE_TEXTURE, 0).step ==
                  IMAGE_FIND_ABSORB);
            CHECK(find(&part, IMAGE_FIND_FRAMES_UNUSED, 1, 1, 0, &whole, IMAGE_SHAPE_USE_TEXTURE, 0)
                      .step == IMAGE_FIND_COPY_IN);
            CHECK(find(&part, IMAGE_FIND_FRAMES_UNUSED + 1u, 1, 1, 0, &whole,
                       IMAGE_SHAPE_USE_TEXTURE, 0)
                      .step == IMAGE_FIND_ABSORB);
            /* Not quite a part */
            beside.guest_address += 256;
            CHECK(find(&whole, IMAGE_FIND_FRAMES_STALE, 1, 0, 0, &beside, IMAGE_SHAPE_USE_COLOUR, 0)
                      .step == IMAGE_FIND_LEAVE);
            CHECK(find(&whole, IMAGE_FIND_FRAMES_STALE + 1u, 1, 0, 0, &beside,
                       IMAGE_SHAPE_USE_COLOUR, 0)
                      .step == IMAGE_FIND_DROP);
            CHECK(find(&beside, 99, 1, 0, 0, &whole, IMAGE_SHAPE_USE_COLOUR, 0).step ==
                  IMAGE_FIND_LEAVE);
        }
    }
}

static void at_one_place(void) {
    const image_shape_t kept = make(VK_FORMAT_R8G8B8A8_UNORM, 32, 512, 256, 1, 1);
    const image_shape_t as_float = make(VK_FORMAT_R32_SFLOAT, 32, 512, 256, 1, 1);
    const image_shape_t as_depth = make(VK_FORMAT_D32_SFLOAT, 32, 512, 256, 1, 1);
    const image_shape_t with_layers = make(VK_FORMAT_R8G8B8A8_UNORM, 32, 512, 256, 1, 4);
    const image_shape_t with_levels = make(VK_FORMAT_R8G8B8A8_UNORM, 32, 512, 256, 9, 1);
    const image_shape_t other = make(VK_FORMAT_R16G16B16A16_SFLOAT, 64, 256, 128, 1, 1);
    const image_shape_t narrower = make(VK_FORMAT_R8G8B8A8_UNORM, 32, 510, 256, 1, 1);
    image_find_result_t is;
    CHECK(find(&kept, 0, 1, 0, 0, &as_float, IMAGE_SHAPE_USE_TEXTURE, 0).step == IMAGE_FIND_TAKE);
    /* With what was found before it that stays */
    CHECK(find(&kept, 0, 1, 0, 0, &as_float, IMAGE_SHAPE_USE_TEXTURE, 1).step == IMAGE_FIND_LEAVE);
    CHECK(find(&kept, 0, 1, 0, 0, &as_depth, IMAGE_SHAPE_USE_DEPTH, 0).step == IMAGE_FIND_REMAKE);
    CHECK(find(&as_depth, 0, 1, 0, 0, &as_depth, IMAGE_SHAPE_USE_DEPTH, 0).step == IMAGE_FIND_TAKE);
    CHECK(find(&kept, 0, 1, 0, 0, &with_layers, IMAGE_SHAPE_USE_COLOUR, 0).step ==
          IMAGE_FIND_ENLARGE);
    CHECK(find(&kept, 32, 1, 0, 0, &other, IMAGE_SHAPE_USE_COLOUR, 0).step == IMAGE_FIND_LEAVE);
    CHECK(find(&kept, 33, 1, 0, 0, &other, IMAGE_SHAPE_USE_COLOUR, 0).step == IMAGE_FIND_DROP);
    /* Another texture where the CPU wrote one; where the GPU drew, once it is out of use */
    is = find(&kept, 33, 0, 1, 0, &narrower, IMAGE_SHAPE_USE_TEXTURE, 0);
    CHECK(is.step == IMAGE_FIND_DROP && is.overlap == IMAGE_SHAPE_REUSED && !is.is_rewritten);
    is = find(&kept, 33, 1, 1, 0, &narrower, IMAGE_SHAPE_USE_TEXTURE, 0);
    CHECK(is.step == IMAGE_FIND_LEAVE && is.overlap == IMAGE_SHAPE_REUSED && is.is_rewritten);
    is = find(&kept, 2, 1, 1, 0, &narrower, IMAGE_SHAPE_USE_TEXTURE, 0);
    CHECK(is.step == IMAGE_FIND_TAKE && is.overlap == IMAGE_SHAPE_VIEW);
    CHECK(find(&kept, 33, 1, 0, 0, &narrower, IMAGE_SHAPE_USE_TEXTURE, 0).step == IMAGE_FIND_TAKE);

    CHECK(image_find_will_do(&kept, &as_float, IMAGE_SHAPE_USE_TEXTURE, 0));
    CHECK(!image_find_will_do(&kept, &as_float, IMAGE_SHAPE_USE_TEXTURE, 1));
    CHECK(image_find_will_do(&with_layers, &kept, IMAGE_SHAPE_USE_TEXTURE, 1));
    CHECK(!image_find_will_do(&kept, &with_layers, IMAGE_SHAPE_USE_TEXTURE, 0));
    /* More levels do not make up for layers that are not there */
    CHECK(!image_find_will_do(&with_levels, &with_layers, IMAGE_SHAPE_USE_COLOUR, 0));
    CHECK(find(&with_levels, 0, 1, 0, 0, &with_layers, IMAGE_SHAPE_USE_COLOUR, 0).step ==
          IMAGE_FIND_LEAVE);
}

#define TARGETS 40u

static void beside_targets(void) {
    static unsigned char cleared[TARGETS][SURFACE_METAS_LAYERS + 8u];
    static uint32_t owners[TARGETS]; /* 0: none */
    static uint32_t kinds[TARGETS];
    surface_metas_t metas;
    uint32_t step;
    CHECK(surface_metas_init(&metas));
    for (step = 0; step < 200000u; step++) {
        const uint32_t at = pick(TARGETS);
        const uint64_t address = ((uint64_t)at + 1u) << 33;
        const uint32_t layer = pick(SURFACE_METAS_LAYERS + 8u);
        const bool is_clear = pick(2) != 0;
        const surface_meta_t* meta;
        uint32_t i;
        switch (pick(8)) {
        case 0: {
            const uint32_t owner = 1u + pick(2);
            const uint32_t kind = pick(3) ? SURFACE_META_CMASK : SURFACE_META_HTILE;
            CHECK(surface_metas_put(&metas, address, (surface_meta_kind_t)kind, at + step, owner,
                                    step, is_clear));
            if (owners[at] != owner || kinds[at] != kind) {
                memset(cleared[at], is_clear, SURFACE_METAS_LAYERS);
            }
            owners[at] = owner;
            kinds[at] = kind;
            meta = surface_metas_find(&metas, address);
            CHECK(meta && meta->owner_image == at + step && meta->sample_count == step);
            break;
        }
        case 1: {
            const uint32_t owner = 1u + pick(2);
            surface_metas_remove(&metas, address, owner);
            if (owners[at] == owner) {
                owners[at] = 0;
                memset(cleared[at], 0, sizeof(cleared[at]));
            }
            break;
        }
        case 2:
            if (pick(8) == 0) {
                CHECK(surface_metas_fill(&metas, address, is_clear) == (owners[at] != 0));
                if (owners[at]) {
                    memset(cleared[at], is_clear ? 1 : 0, SURFACE_METAS_LAYERS);
                }
            }
            break;
        default:
            surface_metas_touch(&metas, address, layer, is_clear);
            if (owners[at] && layer < SURFACE_METAS_LAYERS) {
                cleared[at][layer] = is_clear;
            }
            break;
        }
        meta = surface_metas_find(&metas, address);
        CHECK((meta != NULL) == (owners[at] != 0));
        CHECK(!meta || (meta->owner_uid == owners[at] && meta->meta_kind == kinds[at]));
        for (i = 0; i < 8; i++) {
            const uint32_t which = pick(SURFACE_METAS_LAYERS + 8u);
            CHECK(surface_metas_is_cleared(&metas, address, which) == (cleared[at][which] != 0));
        }
    }
    surface_metas_free(&metas);
}

int main(void) {
    parts();
    at_one_place();
    beside_targets();
    printf("image_find_test: all passed\n");
    return 0;
}
