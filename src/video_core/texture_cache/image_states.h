/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* What an image was last used as, all of it or each level of each layer by itself, and the barriers
 * from that to what it is used as next. Nothing here touches a device. */

#ifndef SHADPS4_TEXTURE_CACHE_IMAGE_STATES_H
#define SHADPS4_TEXTURE_CACHE_IMAGE_STATES_H

#include <retro_common_api.h>
#include <stdint.h>
#include <vulkan/vulkan.h>

#include "video_core/texture_cache/view_shape.h"

RETRO_BEGIN_DECLS

typedef struct image_state {
    VkPipelineStageFlags2 pl_stage; /* all that used it so since the last barrier */
    VkAccessFlags2 access_mask;
    VkImageLayout layout;
} image_state_t;

typedef struct image_states {
    image_state_t whole; /* while part_count is 0: and what was asked for last */
    image_state_t* parts;
    uint32_t part_room;
    uint32_t part_count; /* not 0: levels times layers, a level's layers in a row */
} image_states_t;

/* A new image: nothing is in it */
void image_states_init(image_states_t* states);
void image_states_free(image_states_t* states);

/* The image is in one state and can be used as @next, which is to say as it was: nothing is needed,
 * and nothing is to be noted. What most uses are. */
int image_states_is_ready(const image_states_t* states, const image_shape_parts_t* count,
                          const view_shape_range_t* range, const image_state_t* next);

/* No more barriers than this for @range (NULL: all) */
uint32_t image_states_most(const image_states_t* states, const image_shape_parts_t* count,
                           const view_shape_range_t* range);

/* The image, of @count levels and layers, is used as @next from here on, or the part of it in
 * @range. What is needed for that goes to @barriers, with the levels and layers that were in one
 * state in one; the image and its aspect are the caller's to set. Returns how many. *@is_cut: the
 * range runs past the image, and is cut to it. */
uint32_t image_states_next(image_states_t* states, const image_shape_parts_t* count,
                           const view_shape_range_t* range, const image_state_t* next,
                           VkImageMemoryBarrier2* barriers, int* is_cut);

RETRO_END_DECLS

#endif
