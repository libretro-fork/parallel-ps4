/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <string.h>

#include "video_core/texture_cache/image_asked.h"

/* Compared as bytes: none of them is left unsaid */
typedef char image_asked_is_all_said[sizeof(image_asked_question_t) == 48 ? 1 : -1];

void image_asked_init(image_asked_t* asked) {
    memset(asked, 0, sizeof(*asked));
}

void image_asked_question(image_asked_question_t* question, const image_shape_t* shape,
                          image_shape_use_t use, int is_same_format) {
    question->asked_address = shape->guest_address;
    question->asked_bytes = shape->guest_size;
    question->asked_format = (uint32_t)shape->pixel_format;
    question->asked_size = shape->size;
    question->asked_parts = shape->resources.levels | (uint32_t)shape->resources.layers << 16;
    question->asked_pitch = shape->pitch;
    question->asked_as =
        (shape->image_type & 0xFFu) | (uint32_t)use << 8 | (uint32_t)(is_same_format != 0) << 12 |
        shape->props.is_volume << 13 | shape->props.is_tiled << 14 | shape->props.is_pow2 << 15 |
        shape->props.is_block << 16 | shape->props.is_depth << 17 | shape->props.has_stencil << 18 |
        (uint32_t)(shape->alt_tile != 0) << 19 | (shape->num_samples & 0xFFu) << 20;
    question->asked_tiles = (shape->tile_mode & 0xFFu) | (shape->array_mode & 0xFFu) << 8 |
                            (shape->num_bits & 0xFFFFu) << 16;
}

static image_asked_entry_t* asked_set(image_asked_t* asked, const image_asked_question_t* q) {
    /* Addresses are of 256 bytes, and most of many more */
    uint32_t mixed = (uint32_t)(q->asked_address >> 8) ^ (uint32_t)(q->asked_address >> 20) ^
                     q->asked_bytes ^ q->asked_format << 7 ^ q->asked_as << 3;
    mixed *= 0x9E3779B1u;
    return asked->entries[mixed >> 24];
}

const image_asked_answer_t* image_asked_find(image_asked_t* asked,
                                             const image_asked_question_t* question,
                                             uint64_t generation) {
    const image_asked_entry_t* const set = asked_set(asked, question);
    uint32_t way;
    for (way = 0; way < IMAGE_ASKED_WAYS; way++) {
        if (set[way].generation == generation &&
            memcmp(&set[way].question, question, sizeof(*question)) == 0) {
            return &set[way].answer;
        }
    }
    return NULL;
}

void image_asked_keep(image_asked_t* asked, const image_asked_question_t* question,
                      uint64_t generation, const image_asked_answer_t* answer) {
    image_asked_entry_t* const set = asked_set(asked, question);
    image_asked_entry_t* entry = &set[0];
    /* In its own place, or in that of one that is no longer an answer; else the last kept is the
     * second now */
    if (memcmp(&set[0].question, question, sizeof(*question)) != 0 &&
        set[0].generation == generation) {
        if (memcmp(&set[1].question, question, sizeof(*question)) == 0) {
            entry = &set[1];
        } else {
            set[1] = set[0];
        }
    }
    entry->question = *question;
    entry->generation = generation;
    entry->answer = *answer;
}
