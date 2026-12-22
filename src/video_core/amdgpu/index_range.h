/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The vertices a draw's indices reach, for the room its positions take (draw_match.h,
 * docs/temporal_upscaler.md): a vertex buffer can hold a whole level, of which a draw's
 * indices name a few hundred.
 *
 * The lowest and highest are read off the indices once and kept by where they are. A game
 * may write others there without a word: what is kept is read again after some frames, and
 * until then a vertex outside it only goes without motion, as a run has a spare place for
 * those (spv_positions.h). One thread's. */

#ifndef SHADPS4_VIDEO_CORE_AMDGPU_INDEX_RANGE_H
#define SHADPS4_VIDEO_CORE_AMDGPU_INDEX_RANGE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Frames a range is kept for */
#define INDEX_RANGE_FRAMES 32u

typedef struct index_range_entry {
    uint64_t address;
    uint32_t count; /* of indices; its top bit for 32 bit ones. 0: nothing here */
    uint32_t frame; /* when it was read */
    uint32_t lowest;
    uint32_t vertices;
} index_range_entry_t;

typedef struct index_range {
    index_range_entry_t* entries;
    uint32_t mask;
    uint32_t frame;
    uint32_t read; /* how often indices were read, for the test */
} index_range_t;

/* Room for @entries ranges (a power of two). Returns 0 if there is no memory. */
int index_range_create(index_range_t* ranges, uint32_t entries);
void index_range_destroy(index_range_t* ranges);

/* A frame has gone by */
void index_range_frame(index_range_t* ranges);

/* The range of the @count indices at @indices, which are at @address in the game's memory:
 * *@lowest, and *@vertices from it to the highest. The highest index there is restarts a
 * strip and names no vertex. Returns 0 when there is no index that names one. */
int index_range_of(index_range_t* ranges, uint64_t address, const void* indices, uint32_t count,
                   int is_32bit, uint32_t* lowest, uint32_t* vertices);

/* The same read off the indices now, nothing kept: for a draw whose vertices are copied, where
 * one left out would be seen */
int index_range_read(const void* indices, uint32_t count, int is_32bit, uint32_t* lowest,
                     uint32_t* vertices);

#ifdef __cplusplus
}
#endif

#endif
