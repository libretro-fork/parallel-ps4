/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* When an image that is not used is let go. While there is memory it stays, as making it again
 * costs an upload and an untiling in the middle of the game. The less memory is left, the sooner it
 * goes: those unused longest first, and never more at once than a frame can bear.
 *
 * The same for samplers, of which a device has so many. */

#ifndef SHADPS4_VIDEO_CORE_TEXTURE_CACHE_IMAGE_BUDGET_H
#define SHADPS4_VIDEO_CORE_TEXTURE_CACHE_IMAGE_BUDGET_H

#include <retro_common_api.h>
#include <stdint.h>

RETRO_BEGIN_DECLS

/* In use from which the next of four rules holds */
typedef struct image_budget {
    uint64_t begins[3];
} image_budget_t;

/* @total: the bytes there are for all of it */
void image_budget_of_memory(image_budget_t* budget, uint64_t total);
/* @total: as many as there can be */
void image_budget_of_count(image_budget_t* budget, uint32_t total);

/* What is in it that the game's memory has not */
typedef enum image_budget_content {
    IMAGE_BUDGET_NOTHING = 0, /* it can be made again */
    IMAGE_BUDGET_READABLE,    /* what the GPU drew, that can be read back first */
    IMAGE_BUDGET_LOST         /* what the GPU drew, that can not */
} image_budget_content_t;

typedef enum image_budget_step {
    IMAGE_BUDGET_STOP = 0, /* no more now: neither this one nor any used later */
    IMAGE_BUDGET_KEEP,
    IMAGE_BUDGET_LET_GO,
    IMAGE_BUDGET_READ_BACK
} image_budget_step_t;

/* The rule that holds with @used in use, once all that was let go is gone: 0 for plenty left to 3
 */
uint32_t image_budget_rule(const image_budget_t* budget, uint64_t used);

/* About one of them, asked of those unused longest first, by the rule that holds now. @age: the
 * frames since it was used. @gone: how many went in this pass. */
image_budget_step_t image_budget_next(uint32_t rule, uint64_t age, uint32_t gone,
                                      image_budget_content_t content);

/* What of @reported, the bytes the driver says are taken, is in use: not @slack, that is free in
 * blocks taken from it, nor @leaving, that goes when the GPU is done with it */
uint64_t image_budget_used(uint64_t reported, uint64_t slack, uint64_t leaving);

RETRO_END_DECLS

#endif
