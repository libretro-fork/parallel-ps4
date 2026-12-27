/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "video_core/texture_cache/image_states.h"

#include <stdlib.h>
#include <string.h>

/* What is written as these is waited for by whatever is next, the same again too. (A target drawn
 * into again is not: its draws are in order by themselves.) */
#define IMAGE_STATES_WRITES                                                                        \
    (VK_ACCESS_2_TRANSFER_WRITE_BIT | VK_ACCESS_2_SHADER_WRITE_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT)

void image_states_init(image_states_t* states) {
    memset(states, 0, sizeof(*states));
    states->whole.pl_stage = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    states->whole.access_mask = VK_ACCESS_2_NONE;
    states->whole.layout = VK_IMAGE_LAYOUT_UNDEFINED;
}

void image_states_free(image_states_t* states) {
    free(states->parts);
    image_states_init(states);
}

/* Whether what was made ready for @had is for @wanted */
static int image_states_covers(VkPipelineStageFlags2 had, VkPipelineStageFlags2 wanted) {
    const VkPipelineStageFlags2 not_drawn =
        VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT |
        VK_PIPELINE_STAGE_2_COPY_BIT | VK_PIPELINE_STAGE_2_BLIT_BIT |
        VK_PIPELINE_STAGE_2_RESOLVE_BIT | VK_PIPELINE_STAGE_2_CLEAR_BIT |
        VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_HOST_BIT;
    return (had & VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT) != 0 || (wanted & ~had) == 0 ||
           ((had & VK_PIPELINE_STAGE_2_ALL_GRAPHICS_BIT) != 0 && (wanted & not_drawn) == 0);
}

/* What a draw both draws into and samples: the next draw's shader waits for what it drew */
static int image_states_is_loop(const image_state_t* state) {
    return (state->access_mask & VK_ACCESS_2_SHADER_READ_BIT) != 0 &&
           (state->layout == VK_IMAGE_LAYOUT_GENERAL ||
            state->layout == VK_IMAGE_LAYOUT_ATTACHMENT_FEEDBACK_LOOP_OPTIMAL_EXT) &&
           (state->access_mask & (VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT |
                                  VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT)) != 0;
}

/* (made ready for more than is asked for now is ready too) */
static int image_states_is_there(const image_state_t* state, const image_state_t* next) {
    return state->layout == next->layout && (next->access_mask & ~state->access_mask) == 0 &&
           (state->access_mask & IMAGE_STATES_WRITES) == 0 && !image_states_is_loop(state) &&
           image_states_covers(state->pl_stage, next->pl_stage);
}

static int image_states_same(const image_state_t* a, const image_state_t* b) {
    return a->layout == b->layout && a->access_mask == b->access_mask && a->pl_stage == b->pl_stage;
}

static void image_states_put(VkImageMemoryBarrier2* barrier, const image_state_t* from,
                             const image_state_t* next, uint32_t level, uint32_t levels,
                             uint32_t layer, uint32_t layers) {
    memset(barrier, 0, sizeof(*barrier));
    barrier->sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
    barrier->srcStageMask = from->pl_stage;
    barrier->srcAccessMask = from->access_mask;
    barrier->dstStageMask = next->pl_stage;
    barrier->dstAccessMask = next->access_mask;
    barrier->oldLayout = from->layout;
    barrier->newLayout = next->layout;
    barrier->srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier->dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier->subresourceRange.baseMipLevel = level;
    barrier->subresourceRange.levelCount = levels;
    barrier->subresourceRange.baseArrayLayer = layer;
    barrier->subresourceRange.layerCount = layers;
}

/* The same layers of the level before, from the same state */
static int image_states_goes_on(const VkImageMemoryBarrier2* above, const image_state_t* from,
                                uint32_t level, uint32_t layer, uint32_t layers) {
    return above->oldLayout == from->layout && above->srcAccessMask == from->access_mask &&
           above->srcStageMask == from->pl_stage &&
           above->subresourceRange.baseMipLevel + above->subresourceRange.levelCount == level &&
           above->subresourceRange.baseArrayLayer == layer &&
           above->subresourceRange.layerCount == layers;
}

/* The state after: what only reads as before, by more stages, is waited for by all of them */
static void image_states_enter(image_state_t* state, const image_state_t* next) {
    const VkPipelineStageFlags2 before = state->pl_stage;
    const int is_read_again = state->layout == next->layout &&
                              state->access_mask == next->access_mask &&
                              (state->access_mask & IMAGE_STATES_WRITES) == 0;
    *state = *next;
    if (is_read_again) {
        state->pl_stage |= before;
        if (state->pl_stage & VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT) {
            /* One name for the same, so that parts are seen to be alike */
            state->pl_stage = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        }
    }
}

static int image_states_is_part(const image_shape_parts_t* count, const view_shape_range_t* range) {
    return range &&
           (range->base.level != 0 || range->base.layer != 0 ||
            range->extent.levels != count->levels || range->extent.layers != count->layers);
}

/* Each level and layer by itself from here on. Returns 0 without memory. */
static int image_states_split(image_states_t* states, uint32_t count) {
    uint32_t i;
    if (states->part_room < count) {
        image_state_t* const parts = (image_state_t*)malloc((size_t)count * sizeof(*parts));
        if (!parts) {
            return 0;
        }
        free(states->parts);
        states->parts = parts;
        states->part_room = count;
    }
    for (i = 0; i < count; i++) {
        states->parts[i] = states->whole;
    }
    states->part_count = count;
    return 1;
}

int image_states_is_ready(const image_states_t* states, const image_shape_parts_t* count,
                          const view_shape_range_t* range, const image_state_t* next) {
    return states->part_count == 0 && image_states_is_there(&states->whole, next) &&
           !image_states_is_part(count, range);
}

uint32_t image_states_most(const image_states_t* states, const image_shape_parts_t* count,
                           const view_shape_range_t* range) {
    if (image_states_is_part(count, range)) {
        const uint32_t levels =
            range->extent.levels < count->levels ? range->extent.levels : count->levels;
        const uint32_t layers =
            range->extent.layers < count->layers ? range->extent.layers : count->layers;
        return levels * layers + 1u;
    }
    return states->part_count + 1u;
}

uint32_t image_states_next(image_states_t* states, const image_shape_parts_t* count,
                           const view_shape_range_t* range, const image_state_t* next,
                           VkImageMemoryBarrier2* barriers, int* is_cut) {
    const uint32_t layers = count->layers;
    int is_part = image_states_is_part(count, range);
    uint32_t first_level = 0;
    uint32_t end_level = count->levels;
    uint32_t first_layer = 0;
    uint32_t end_layer = layers;
    uint32_t made = 0;
    uint32_t level;
    *is_cut = 0;
    if (is_part && states->part_count == 0 &&
        !image_states_split(states, (uint32_t)count->levels * layers)) {
        is_part = 0;
    }
    if (states->part_count == 0) {
        if (!image_states_is_there(&states->whole, next)) {
            image_states_put(&barriers[made++], &states->whole, next, 0, VK_REMAINING_MIP_LEVELS, 0,
                             VK_REMAINING_ARRAY_LAYERS);
            image_states_enter(&states->whole, next);
        }
        return made;
    }
    if (is_part) {
        first_level = range->base.level;
        first_layer = range->base.layer;
        end_level = first_level + range->extent.levels;
        end_layer = first_layer + range->extent.layers;
        if (end_level > count->levels || end_layer > layers) {
            *is_cut = 1;
            end_level = end_level < count->levels ? end_level : count->levels;
            end_layer = end_layer < layers ? end_layer : layers;
        }
    }
    for (level = first_level; level < end_level; level++) {
        image_state_t* const parts = states->parts + (size_t)level * layers;
        const uint32_t begun = made;
        uint32_t layer = first_layer;
        while (layer < end_layer) {
            const image_state_t from = parts[layer];
            uint32_t end = layer + 1u;
            while (end < end_layer && image_states_same(&parts[end], &from)) {
                end++;
            }
            if (!image_states_is_there(&from, next)) {
                uint32_t i;
                for (i = 0; i < begun; i++) {
                    if (image_states_goes_on(&barriers[i], &from, level, layer, end - layer)) {
                        break;
                    }
                }
                if (i < begun) {
                    barriers[i].subresourceRange.levelCount++;
                } else {
                    image_states_put(&barriers[made++], &from, next, level, 1, layer, end - layer);
                }
                for (i = layer; i < end; i++) {
                    image_states_enter(&parts[i], next);
                }
            }
            layer = end;
        }
    }
    states->whole = *next; /* (what the image is said to be in: Vulkan is told it with a view) */
    if (!is_part) {
        /* All in one again, unless some were ready for other stages than the rest */
        uint32_t i = 1;
        while (i < states->part_count && image_states_same(&states->parts[i], &states->parts[0])) {
            i++;
        }
        if (i >= states->part_count) {
            states->whole = states->parts[0];
            states->part_count = 0;
        }
    }
    return made;
}
