/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* An image is asked for, and others are in the same memory, none of them quite what is asked for.
 * What is done about each of those, one after another: nothing here does it. */

#ifndef SHADPS4_VIDEO_CORE_TEXTURE_CACHE_IMAGE_FIND_H
#define SHADPS4_VIDEO_CORE_TEXTURE_CACHE_IMAGE_FIND_H

#include <retro_common_api.h>
#include <stdint.h>

#include "video_core/texture_cache/image_shape.h"

RETRO_BEGIN_DECLS

/* One that is not used for more frames than this is let go of when something else takes its
 * memory. Frames are counted at the flips: of submissions one has as many as it has read backs. */
#define IMAGE_FIND_FRAMES_STALE 32u
/* One the GPU drew and the CPU wrote over is another picture once it has not been used for more
 * than this: in use it is a target, and the write is not a new texture. Read from the memory, which
 * has none of what the GPU drew there, it came out as blocks of other data for a frame (Dead or
 * Alive Xtreme 3). */
#define IMAGE_FIND_FRAMES_UNUSED 2u

typedef struct image_find_kept {
    const image_shape_t* shape;
    uint32_t idle_frames;
    int is_drawn;       /* the GPU has */
    int is_written;     /* the CPU has its memory, since it was uploaded or drawn */
    int is_under_newer; /* the GPU has a buffer over it, since */
} image_find_kept_t;

typedef enum image_find_step {
    IMAGE_FIND_LEAVE = 0, /* it has nothing to do with what is asked for */
    IMAGE_FIND_DROP,      /* nor has it, and it is of no use any more */
    IMAGE_FIND_TAKE,      /* it is what is asked for, or its level and layer are */
    IMAGE_FIND_REMAKE,    /* it is, made again as depth, or as what is not depth */
    IMAGE_FIND_ENLARGE,   /* it is, made again with more to it */
    IMAGE_FIND_COPY_IN, /* it is one level and layer of what is asked for: copied in, and dropped */
    IMAGE_FIND_ABSORB   /* the same, but its memory has all that it has: only dropped */
} image_find_step_t;

typedef struct image_find_result {
    image_find_step_t step;
    /* For TAKE those of it that are asked for, for COPY_IN those of what is asked for that it is */
    uint32_t level;
    uint32_t layer;
    image_shape_overlap_t overlap; /* why, when both are at one address */
    int is_rewritten;
} image_find_result_t;

/* @asked for as @use. @has_found: something stands for it already, and @asked is the shape of
 * that. */
void image_find_overlap(const image_find_kept_t* kept, const image_shape_t* asked,
                        image_shape_use_t use, int has_found, image_find_result_t* result);

/* Whether @found, once all of them have been gone through, can stand for @asked */
int image_find_will_do(const image_shape_t* found, const image_shape_t* asked,
                       image_shape_use_t use, int is_same_format);

RETRO_END_DECLS

#endif
