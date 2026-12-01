/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The writes into the game's memory the draw pipe's first thread (docs/draw_pipe.md) has
 * sent to the second and which it may not have done yet, by the packet they are in: before
 * the first thread reads memory for a draw itself, it asks whether a write still to be done
 * lands there.
 *
 * Packets are numbered by a 32-bit count that wraps; a write is done once the second
 * thread's count (passed in as @done) has reached its packet. Small writes are kept by the
 * 4 KiB granules they touch (PENDING_WRITES_SETS sets of PENDING_WRITES_WAYS); larger ones
 * as ranges (PENDING_WRITES_RANGES). With no room left for one, every read is taken as
 * overlapping until that write is done. A fixed table, no allocation. One thread uses it. */

#ifndef SHADPS4_AMDGPU_PENDING_WRITES_H
#define SHADPS4_AMDGPU_PENDING_WRITES_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PENDING_WRITES_GRANULE_SHIFT 12u
#define PENDING_WRITES_SMALL_GRANULES 4u
#define PENDING_WRITES_SETS 1024u
#define PENDING_WRITES_WAYS 4u
#define PENDING_WRITES_RANGES 64u
/* A read of more granules than this is taken as overlapping */
#define PENDING_WRITES_MAX_READ_GRANULES 64u

typedef struct pending_writes {
    uint64_t granule[PENDING_WRITES_SETS][PENDING_WRITES_WAYS];
    uint32_t granule_seq[PENDING_WRITES_SETS][PENDING_WRITES_WAYS];
    uint8_t granule_used[PENDING_WRITES_SETS][PENDING_WRITES_WAYS];
    uint64_t range_start[PENDING_WRITES_RANGES];
    uint64_t range_end[PENDING_WRITES_RANGES];
    uint32_t range_seq[PENDING_WRITES_RANGES];
    uint32_t num_ranges;
    /* A write there was no room for: everything overlaps until it is done */
    uint32_t overflow_seq;
    uint8_t overflow;
} pending_writes_t;

/* None */
void pending_writes_init(pending_writes_t* w);

/* [@addr, @addr + @size) is written by packet @seq; @done the second thread's count now */
void pending_writes_note(pending_writes_t* w, uint64_t addr, uint64_t size, uint32_t seq,
                         uint32_t done);

/* Whether a write not done by @done may land in [@addr, @addr + @size) */
int pending_writes_overlap(pending_writes_t* w, uint64_t addr, uint64_t size, uint32_t done);

#ifdef __cplusplus
}
#endif

#endif
