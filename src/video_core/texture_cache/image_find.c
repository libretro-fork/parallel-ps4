/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <string.h>

#include "video_core/texture_cache/host_compatibility.h"
#include "video_core/texture_cache/image_find.h"

/* Both begin at one address */
static image_find_step_t find_at_one_place(const image_find_kept_t* kept,
                                           const image_shape_t* asked, image_shape_use_t use,
                                           int has_found, image_find_result_t* result) {
    const int is_stale = kept->idle_frames > IMAGE_FIND_FRAMES_STALE;
    result->is_rewritten =
        kept->is_drawn && kept->is_written && kept->idle_frames > IMAGE_FIND_FRAMES_UNUSED;
    result->overlap =
        image_shape_overlap(kept->shape, asked, use, kept->is_drawn, result->is_rewritten);
    switch (result->overlap) {
    case IMAGE_SHAPE_IT:
        return IMAGE_FIND_TAKE;
    case IMAGE_SHAPE_DEPTH_AGAIN:
        return IMAGE_FIND_REMAKE;
    case IMAGE_SHAPE_LARGER:
        return IMAGE_FIND_ENLARGE;
    case IMAGE_SHAPE_VIEW:
        /* (what was found before it has the same in it) */
        return !has_found && host_formats_compatible(kept->shape->pixel_format, asked->pixel_format)
                   ? IMAGE_FIND_TAKE
                   : IMAGE_FIND_LEAVE;
    case IMAGE_SHAPE_REUSED:
        /* What the GPU drew can still be asked for by a descriptor that is out of date */
        return is_stale && !result->is_rewritten ? IMAGE_FIND_DROP : IMAGE_FIND_LEAVE;
    default:
        break;
    }
    return is_stale ? IMAGE_FIND_DROP : IMAGE_FIND_LEAVE;
}

/* Whether @part is a level and layer of @whole */
static int find_part(const image_shape_t* part, const image_shape_t* whole,
                     image_find_result_t* result) {
    const int32_t level = image_shape_level_of(part, whole);
    const int32_t layer = level < 0 ? -1 : image_shape_layer_of(part, whole, (uint32_t)level);
    if (layer < 0) {
        return 0;
    }
    result->level = (uint32_t)level;
    result->layer = (uint32_t)layer;
    return 1;
}

void image_find_overlap(const image_find_kept_t* kept, const image_shape_t* asked,
                        image_shape_use_t use, int has_found, image_find_result_t* result) {
    const image_shape_t* const shape = kept->shape;
    memset(result, 0, sizeof(*result));
    result->overlap = IMAGE_SHAPE_OTHER;
    if (asked->guest_address == shape->guest_address) {
        result->step = find_at_one_place(kept, asked, use, has_found, result);
    } else if (asked->guest_address > shape->guest_address) {
        result->step = find_part(asked, shape, result)               ? IMAGE_FIND_TAKE
                       : kept->idle_frames > IMAGE_FIND_FRAMES_STALE ? IMAGE_FIND_DROP
                                                                     : IMAGE_FIND_LEAVE;
    } else if (find_part(shape, asked, result)) {
        /* What is asked for is uploaded from its memory: only what is not there is copied. An
         * image that was written over since has what is older than that. */
        const int is_newest = kept->is_drawn && !kept->is_under_newer &&
                              (!kept->is_written || kept->idle_frames <= IMAGE_FIND_FRAMES_UNUSED);
        result->step = is_newest ? IMAGE_FIND_COPY_IN : IMAGE_FIND_ABSORB;
    }
}

int image_find_will_do(const image_shape_t* found, const image_shape_t* asked,
                       image_shape_use_t use, int is_same_format) {
    if (is_same_format && asked->pixel_format != found->pixel_format) {
        return 0;
    }
    return !(found->resources.levels < asked->resources.levels ||
             (found->resources.levels == asked->resources.levels &&
              found->resources.layers < asked->resources.layers)) ||
           image_shape_is_volume_of_layers(found, asked, use);
}
