/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The barriers of an image (image_states.h) against a plain model that has every level of every
 * layer by itself, over many random uses; and what Vulkan is asked for to hold one (image_ask.h).
 */

#include <stdio.h>
#include <string.h>

#include "video_core/texture_cache/image_ask.h"
#include "video_core/texture_cache/image_states.h"

#define LEVELS 5u
#define LAYERS 6u

static int failures;
static uint32_t seed = 1;

static void check(int ok, const char* what) {
    if (!ok) {
        if (failures < 20) {
            printf("image_states_test: FAILED: %s\n", what);
        }
        failures++;
    }
}

static uint32_t pick(uint32_t below) {
    seed = seed * 1664525u + 1013904223u;
    return (seed >> 8) % below;
}

/* The uses the renderer has */
static const image_state_t uses[13] = {
    {VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_SHADER_READ_BIT,
     VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
    {VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_READ_BIT,
     VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
    {VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_READ_BIT,
     VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
    {VK_PIPELINE_STAGE_2_ALL_GRAPHICS_BIT, VK_ACCESS_2_SHADER_READ_BIT,
     VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
    {VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
     VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT, VK_IMAGE_LAYOUT_GENERAL},
    {VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
     VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL},
    {VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT,
     VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL},
    {VK_PIPELINE_STAGE_2_BLIT_BIT, VK_ACCESS_2_TRANSFER_READ_BIT,
     VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL},
    {VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
     VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
     VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL},
    {VK_PIPELINE_STAGE_2_CLEAR_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
     VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL},
    /* Drawn into and sampled at once */
    {VK_PIPELINE_STAGE_2_ALL_GRAPHICS_BIT,
     VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT |
         VK_ACCESS_2_SHADER_READ_BIT,
     VK_IMAGE_LAYOUT_GENERAL},
    /* Depth that is only read: tested against as well, or not */
    {VK_PIPELINE_STAGE_2_ALL_GRAPHICS_BIT,
     VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_SHADER_READ_BIT,
     VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL},
    {VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_SHADER_READ_BIT,
     VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL}};

/* A level of a layer as Vulkan has it: its layout, and for which of the uses' stages what was
 * written last can be seen; and who has it in use since, for the next who writes */
#define DRAWN                                                                                      \
    (VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT)
#define EVERY                                                                                      \
    (DRAWN | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_COPY_BIT |               \
     VK_PIPELINE_STAGE_2_BLIT_BIT | VK_PIPELINE_STAGE_2_CLEAR_BIT)

typedef struct model_part {
    VkImageLayout layout;
    VkPipelineStageFlags2 seen_by;
    VkPipelineStageFlags2 used_by;
    VkAccessFlags2 seen_as; /* what the last barrier made it ready for */
    int is_written; /* and not made ready for any but who wrote it */
} model_part_t;

/* The single stages of a mask */
static VkPipelineStageFlags2 stages_of(VkPipelineStageFlags2 mask) {
    if (mask & VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT) {
        return EVERY;
    }
    return mask & VK_PIPELINE_STAGE_2_ALL_GRAPHICS_BIT ? (mask & EVERY) | DRAWN : mask & EVERY;
}

static int writes(VkAccessFlags2 access) {
    return (access & (VK_ACCESS_2_SHADER_WRITE_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT |
                      VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT)) != 0;
}

static void model_barrier(model_part_t* part, const VkImageMemoryBarrier2* barrier) {
    const VkPipelineStageFlags2 from = stages_of(barrier->srcStageMask);
    check(barrier->oldLayout == part->layout, "a barrier from the layout it is in");
    check((part->used_by & ~from) == 0, "a barrier waits for all that use it");
    check(!part->is_written || writes(barrier->srcAccessMask), "and for what they wrote");
    if (part->layout != barrier->newLayout || part->is_written) {
        part->seen_by = 0; /* a new layout is a write */
    }
    part->layout = barrier->newLayout;
    part->seen_by |= stages_of(barrier->dstStageMask);
    part->seen_as = barrier->dstAccessMask;
    part->used_by = 0;
    part->is_written = 0;
}

static void model_use(model_part_t* part, const image_state_t* use) {
    const VkPipelineStageFlags2 stages = stages_of(use->pl_stage);
    check(part->layout == use->layout, "used in its layout");
    check((stages & ~part->seen_by) == 0, "what was written can be seen by all who use it");
    check((use->access_mask & ~part->seen_as) == 0, "and in the way they do");
    /* A target drawn into again is in order by itself: nothing else is */
    check(!part->is_written || use->layout == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
          "what was written is waited for");
    part->used_by |= stages;
    if (writes(use->access_mask)) {
        part->is_written = 1;
        part->seen_by = stages;
    }
}

static void test_many(void) {
    uint32_t round;
    uint32_t merged = 0;
    uint32_t singles = 0;
    uint32_t ready = 0;
    for (round = 0; round < 400u; round++) {
        static model_part_t model[LEVELS * LAYERS];
        VkImageMemoryBarrier2 barriers[LEVELS * LAYERS + 1u];
        image_states_t states;
        image_shape_parts_t count;
        uint32_t step;
        uint32_t i;
        count.levels = (uint16_t)(1u + pick(LEVELS));
        count.layers = (uint16_t)(1u + pick(LAYERS));
        image_states_init(&states);
        for (i = 0; i < LEVELS * LAYERS; i++) {
            model[i].layout = VK_IMAGE_LAYOUT_UNDEFINED;
            model[i].seen_by = 0;
            model[i].used_by = 0;
            model[i].seen_as = 0;
            model[i].is_written = 0;
        }
        for (step = 0; step < 60u; step++) {
            const image_state_t* const use = &uses[pick(13)];
            view_shape_range_t range;
            const view_shape_range_t* const asked = pick(3) ? &range : NULL;
            uint32_t level;
            uint32_t layer;
            uint32_t made;
            uint32_t touched[LEVELS * LAYERS];
            int is_cut = 0;
            memset(touched, 0, sizeof(touched));
            range.base.level = (uint16_t)pick(count.levels);
            range.base.layer = (uint16_t)pick(count.layers);
            range.extent.levels = (uint16_t)(1u + pick(LEVELS));
            range.extent.layers = (uint16_t)(1u + pick(LAYERS));
            if (image_states_is_ready(&states, &count, asked, use)) {
                made = 0;
                ready++;
            } else {
                const uint32_t most = image_states_most(&states, &count, asked);
                check(most <= LEVELS * LAYERS + 1u, "room for the barriers");
                made = image_states_next(&states, &count, asked, use, barriers, &is_cut);
                check(made <= most, "no more barriers than were said");
                check(is_cut == (asked && (range.base.level + range.extent.levels > count.levels ||
                                           range.base.layer + range.extent.layers > count.layers)),
                      "whether the range was cut");
            }
            check(states.whole.layout == use->layout, "what it was asked for last");
            for (i = 0; i < made; i++) {
                const VkImageSubresourceRange* const at = &barriers[i].subresourceRange;
                const int is_all = at->levelCount == VK_REMAINING_MIP_LEVELS;
                const uint32_t levels = is_all ? count.levels : at->levelCount;
                const uint32_t layers = is_all ? count.layers : at->layerCount;
                merged += levels * layers > 1u;
                singles += levels * layers == 1u;
                for (level = at->baseMipLevel; level < at->baseMipLevel + levels; level++) {
                    for (layer = at->baseArrayLayer; layer < at->baseArrayLayer + layers; layer++) {
                        const uint32_t part = level * LAYERS + layer;
                        check(level < count.levels && layer < count.layers && !touched[part],
                              "a barrier for each part, once");
                        touched[part] = 1;
                        model_barrier(&model[part], &barriers[i]);
                    }
                }
            }
            for (level = 0; level < count.levels; level++) {
                for (layer = 0; layer < count.layers; layer++) {
                    const int is_in =
                        !asked || (level >= range.base.level && layer >= range.base.layer &&
                                   level < (uint32_t)range.base.level + range.extent.levels &&
                                   layer < (uint32_t)range.base.layer + range.extent.layers);
                    check(is_in || !touched[level * LAYERS + layer], "none for what is not used");
                    if (is_in) {
                        model_use(&model[level * LAYERS + layer], use);
                    }
                }
            }
        }
        image_states_free(&states);
    }
    check(merged > 1000u && singles > 100u && ready > 100u, "all kinds of them");
}

static void test_by_hand(void) {
    static const image_shape_parts_t count = {4, 6};
    VkImageMemoryBarrier2 barriers[25];
    image_states_t states;
    view_shape_range_t range;
    int is_cut;
    image_states_init(&states);
    check(image_states_next(&states, &count, NULL, &uses[5], barriers, &is_cut) == 1 &&
              barriers[0].oldLayout == VK_IMAGE_LAYOUT_UNDEFINED &&
              barriers[0].subresourceRange.levelCount == VK_REMAINING_MIP_LEVELS,
          "all of it in one");
    /* Two levels of three layers from the middle */
    range.base.level = 1;
    range.base.layer = 2;
    range.extent.levels = 2;
    range.extent.layers = 3;
    check(image_states_next(&states, &count, &range, &uses[0], barriers, &is_cut) == 1 &&
              barriers[0].subresourceRange.baseMipLevel == 1 &&
              barriers[0].subresourceRange.levelCount == 2 &&
              barriers[0].subresourceRange.baseArrayLayer == 2 &&
              barriers[0].subresourceRange.layerCount == 3,
          "six parts in one barrier");
    check(states.part_count == 24, "each by itself");
    /* The rest round them: a level above, the layers on both sides, a level below */
    check(image_states_next(&states, &count, NULL, &uses[0], barriers, &is_cut) == 4 &&
              barriers[1].subresourceRange.levelCount == 2 &&
              barriers[2].subresourceRange.levelCount == 2 && states.part_count == 0,
          "what is left in four, and all in one again");
    check(image_states_is_ready(&states, &count, NULL, &uses[1]) &&
              image_states_next(&states, &count, NULL, &uses[1], barriers, &is_cut) == 0,
          "read by some of those that could already");
    /* Seen by the pixel shader alone, then read by a dispatch */
    image_states_next(&states, &count, NULL, &uses[8], barriers, &is_cut);
    image_states_next(&states, &count, NULL, &uses[1], barriers, &is_cut);
    check(!image_states_is_ready(&states, &count, NULL, &uses[2]) &&
              image_states_next(&states, &count, NULL, &uses[2], barriers, &is_cut) == 1 &&
              image_states_is_ready(&states, &count, NULL, &uses[1]),
          "a stage more is waited for once, and then both are there");
    check(image_states_next(&states, &count, NULL, &uses[5], barriers, &is_cut) == 1 &&
              barriers[0].srcStageMask == (VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT |
                                           VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT),
          "who writes next waits for both");
    /* Parts that were ready for all, and others that are so by now, are alike */
    image_states_next(&states, &count, NULL, &uses[1], barriers, &is_cut);
    image_states_next(&states, &count, &range, &uses[5], barriers, &is_cut);
    image_states_next(&states, &count, &range, &uses[0], barriers, &is_cut);
    check(image_states_next(&states, &count, NULL, &uses[0], barriers, &is_cut) == 4 &&
              states.part_count == 0,
          "in one state by two ways");
    image_states_free(&states);
}

static void test_ask(void) {
    static const image_ask_device_t all = {1, 1, 1, 1, 1};
    static const image_ask_device_t none = {0, 0, 0, 0, 0};
    const VkImageUsageFlags copied = VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                     VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    const VkImageCreateFlags plain =
        VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT | VK_IMAGE_CREATE_EXTENDED_USAGE_BIT;
    image_shape_t shape;
    image_shape_extent_t size;
    VkImageCreateInfo create;
    memset(&shape, 0, sizeof(shape));
    shape.pixel_format = VK_FORMAT_R8G8B8A8_UNORM;
    shape.size.width = 1920;
    shape.size.height = 1;
    shape.size.depth = 1;
    shape.resources.levels = 3;
    shape.resources.layers = 2;
    shape.image_type = IMAGE_SHAPE_2D;
    shape.num_samples = 1;
    image_ask_size(&shape, 1, 1, &size);
    check(size.width == 1920 && size.height == 1, "as large as it is");
    image_ask_size(&shape, 2, 3, &size);
    check(size.width == 1280 && size.height == 1 && size.depth == 1, "smaller, and no less than 1");
    image_ask(&shape, &size, &none, &create);
    check(create.flags == plain && create.imageType == VK_IMAGE_TYPE_2D &&
              create.extent.width == 1280 && create.mipLevels == 3 && create.arrayLayers == 2 &&
              create.format == shape.pixel_format &&
              create.usage ==
                  (copied | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_STORAGE_BIT),
          "a picture");
    check(image_ask_features(create.usage) ==
              (VK_FORMAT_FEATURE_2_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_2_TRANSFER_DST_BIT |
               VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_2_COLOR_ATTACHMENT_BIT),
          "what its format is to be good for");
    shape.num_samples = 4;
    check(!(image_ask_usage(&shape, &none) & VK_IMAGE_USAGE_STORAGE_BIT) &&
              (image_ask_usage(&shape, &all) & VK_IMAGE_USAGE_STORAGE_BIT) &&
              (image_ask_usage(&shape, &all) & VK_IMAGE_USAGE_ATTACHMENT_FEEDBACK_LOOP_BIT_EXT),
          "samples written where they can be");
    shape.props.is_depth = 1;
    shape.props.has_stencil = 1;
    image_ask(&shape, &size, &all, &create);
    check(create.usage == (copied | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT) &&
              create.flags == (plain | VK_IMAGE_CREATE_SAMPLE_LOCATIONS_COMPATIBLE_DEPTH_BIT_EXT) &&
              image_ask_aspect(&shape) ==
                  (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT) &&
              image_ask_features(create.usage) ==
                  (VK_FORMAT_FEATURE_2_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_2_TRANSFER_DST_BIT |
                   VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_BIT |
                   VK_FORMAT_FEATURE_2_DEPTH_STENCIL_ATTACHMENT_BIT),
          "depth of more samples");
    shape.num_samples = 1;
    image_ask(&shape, &size, &all, &create);
    check(create.flags == plain, "and of one");
    memset(&shape.props, 0, sizeof(shape.props));
    shape.props.is_volume = 1;
    shape.image_type = IMAGE_SHAPE_3D;
    image_ask(&shape, &size, &all, &create);
    check(create.imageType == VK_IMAGE_TYPE_3D &&
              create.flags == (plain | VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT |
                               VK_IMAGE_CREATE_2D_VIEW_COMPATIBLE_BIT_EXT) &&
              image_ask_aspect(&shape) == VK_IMAGE_ASPECT_COLOR_BIT,
          "a volume");
    memset(&shape.props, 0, sizeof(shape.props));
    shape.props.is_block = 1;
    shape.image_type = IMAGE_SHAPE_1D;
    image_ask(&shape, &size, &all, &create);
    check(create.imageType == VK_IMAGE_TYPE_2D &&
              create.flags == (plain | VK_IMAGE_CREATE_BLOCK_TEXEL_VIEW_COMPATIBLE_BIT) &&
              create.usage == (copied | VK_IMAGE_USAGE_STORAGE_BIT),
          "blocks");
}

int main(void) {
    test_by_hand();
    test_many();
    test_ask();
    if (!failures) {
        printf("image_states_test: ok\n");
    }
    return failures != 0;
}
