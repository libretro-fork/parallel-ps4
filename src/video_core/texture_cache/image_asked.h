/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The images that were found, by what they were asked for as: the same question has the same answer
 * for as long as no image is made or dropped, and a game asks the same ones at every draw. */

#ifndef SHADPS4_VIDEO_CORE_TEXTURE_CACHE_IMAGE_ASKED_H
#define SHADPS4_VIDEO_CORE_TEXTURE_CACHE_IMAGE_ASKED_H

#include <retro_common_api.h>
#include <stdint.h>

#include "video_core/texture_cache/image_shape.h"
#include "video_core/texture_cache/view_shape.h"

RETRO_BEGIN_DECLS

/* All that the answer depends on: compared as bytes */
typedef struct image_asked_question {
    uint64_t asked_address;
    uint32_t asked_bytes;
    uint32_t asked_format;
    image_shape_extent_t asked_size;
    uint32_t asked_parts; /* levels, and layers above */
    uint32_t asked_pitch;
    uint32_t asked_as; /* its type, use and what else is few bits */
    uint32_t asked_tiles;
} image_asked_question_t;

typedef struct image_asked_answer {
    uint32_t image;
    view_shape_base_t found_at; /* the level and layer of it that was asked for */
    /* It is as it was asked for: whatever is done with it, it is the answer. If not, it is while it
     * is drawn or not as it was, and the CPU has not written it since. */
    uint8_t is_exact;
    uint8_t was_drawn;
} image_asked_answer_t;

#define IMAGE_ASKED_SETS 256u
#define IMAGE_ASKED_WAYS 2u

typedef struct image_asked_entry {
    image_asked_question_t question;
    uint64_t generation; /* 0: empty */
    image_asked_answer_t answer;
} image_asked_entry_t;

typedef struct image_asked {
    image_asked_entry_t entries[IMAGE_ASKED_SETS][IMAGE_ASKED_WAYS];
} image_asked_t;

void image_asked_init(image_asked_t* asked);

void image_asked_question(image_asked_question_t* question, const image_shape_t* shape,
                          image_shape_use_t use, int is_same_format);
/* @generation: a number that is another after an image is made or dropped, never 0. NULL when it
 * was not asked in this one. */
const image_asked_answer_t* image_asked_find(image_asked_t* asked,
                                             const image_asked_question_t* question,
                                             uint64_t generation);
void image_asked_keep(image_asked_t* asked, const image_asked_question_t* question,
                      uint64_t generation, const image_asked_answer_t* answer);

RETRO_END_DECLS

#endif
