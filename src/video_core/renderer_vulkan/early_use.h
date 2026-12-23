/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project */
/* SPDX-License-Identifier: GPL-2.0-or-later */

/* What the commands recorded for the next submission have used of the game's memory. An upload
 * into memory none of them used can go in the list that runs before them all, and so does not
 * break into the render pass that is open; one into memory they did use has to stay in its place.
 *
 * Asking may say "used" of what was not (two pages can share a mark), never the other way round.
 * Everything is forgotten by itself when the tick, the number of the submission, changes.
 *
 * Plain C89. One thread, the one that records. Nothing is allocated. */

#ifndef RENDERER_VULKAN_EARLY_USE_H
#define RENDERER_VULKAN_EARLY_USE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define EARLY_USE_PAGE_BITS 12
#define EARLY_USE_MARKS 32768
/* Uses larger than this are kept as ranges, not page by page */
#define EARLY_USE_LARGE (256u << 10)
#define EARLY_USE_RANGES 64

typedef struct early_use {
    uint64_t early_use_tick; /* what the ranges and is_all are of */
    int is_all;              /* anything may have been used */
    unsigned num_ranges;
    uint64_t range_begin[EARLY_USE_RANGES];
    uint64_t range_end[EARLY_USE_RANGES];
    uint32_t marks[EARLY_USE_MARKS]; /* the last tick each was used in, its low half */
} early_use_t;

void early_use_init(early_use_t* use);

/* Commands of submission @tick (never nought) use [@addr, @addr + @size) */
void early_use_mark(early_use_t* use, uint64_t tick, uint64_t addr, uint64_t size);

/* They may use anything: a shader that reads memory by address */
void early_use_mark_all(early_use_t* use, uint64_t tick);

/* Whether they may have used any of [@addr, @addr + @size) */
int early_use_any(const early_use_t* use, uint64_t tick, uint64_t addr, uint64_t size);

#ifdef __cplusplus
}
#endif

#endif /* RENDERER_VULKAN_EARLY_USE_H */
