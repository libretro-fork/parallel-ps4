/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <string.h>

#include "video_core/amdgpu/pending_writes.h"

void pending_writes_init(pending_writes_t* w) {
    memset(w, 0, sizeof(*w));
}

/* Packet @seq done by @done (counts that wrap) */
static int pending_writes_reached(uint32_t seq, uint32_t done) {
    return (int32_t)(done - seq) >= 0;
}

static unsigned pending_writes_set(uint64_t granule) {
    return (unsigned)((granule * 0x9E3779B97F4A7C15ull) >> 54) & (PENDING_WRITES_SETS - 1);
}

static void pending_writes_overflow(pending_writes_t* w, uint32_t seq) {
    /* The latest of the writes not kept */
    if (!w->overflow || (int32_t)(seq - w->overflow_seq) > 0)
        w->overflow_seq = seq;
    w->overflow = 1;
}

static void pending_writes_note_granule(pending_writes_t* w, uint64_t granule, uint32_t seq,
                                        uint32_t done) {
    const unsigned set = pending_writes_set(granule);
    unsigned way, free_way = PENDING_WRITES_WAYS;
    for (way = 0; way < PENDING_WRITES_WAYS; way++) {
        if (w->granule_used[set][way] && w->granule[set][way] == granule) {
            w->granule_seq[set][way] = seq;
            return;
        }
        if (free_way == PENDING_WRITES_WAYS &&
            (!w->granule_used[set][way] ||
             pending_writes_reached(w->granule_seq[set][way], done)))
            free_way = way;
    }
    if (free_way == PENDING_WRITES_WAYS) {
        pending_writes_overflow(w, seq);
        return;
    }
    w->granule[set][free_way] = granule;
    w->granule_seq[set][free_way] = seq;
    w->granule_used[set][free_way] = 1;
}

static void pending_writes_prune_ranges(pending_writes_t* w, uint32_t done) {
    uint32_t i = 0;
    while (i < w->num_ranges) {
        if (pending_writes_reached(w->range_seq[i], done)) {
            w->num_ranges--;
            w->range_start[i] = w->range_start[w->num_ranges];
            w->range_end[i] = w->range_end[w->num_ranges];
            w->range_seq[i] = w->range_seq[w->num_ranges];
        } else {
            i++;
        }
    }
}

void pending_writes_note(pending_writes_t* w, uint64_t addr, uint64_t size, uint32_t seq,
                         uint32_t done) {
    uint64_t first, last, g;
    if (size == 0)
        return;
    first = addr >> PENDING_WRITES_GRANULE_SHIFT;
    last = (addr + size - 1) >> PENDING_WRITES_GRANULE_SHIFT;
    if (last - first < PENDING_WRITES_SMALL_GRANULES) {
        for (g = first; g <= last; g++)
            pending_writes_note_granule(w, g, seq, done);
        return;
    }
    if (w->num_ranges == PENDING_WRITES_RANGES)
        pending_writes_prune_ranges(w, done);
    if (w->num_ranges == PENDING_WRITES_RANGES) {
        pending_writes_overflow(w, seq);
        return;
    }
    w->range_start[w->num_ranges] = addr;
    w->range_end[w->num_ranges] = addr + size;
    w->range_seq[w->num_ranges] = seq;
    w->num_ranges++;
}

int pending_writes_overlap(pending_writes_t* w, uint64_t addr, uint64_t size, uint32_t done) {
    uint64_t first, last, g;
    uint32_t i;
    if (size == 0)
        return 0;
    if (w->overflow) {
        if (!pending_writes_reached(w->overflow_seq, done))
            return 1;
        w->overflow = 0;
    }
    for (i = 0; i < w->num_ranges; i++) {
        if (addr < w->range_end[i] && addr + size > w->range_start[i] &&
            !pending_writes_reached(w->range_seq[i], done))
            return 1;
    }
    first = addr >> PENDING_WRITES_GRANULE_SHIFT;
    last = (addr + size - 1) >> PENDING_WRITES_GRANULE_SHIFT;
    if (last - first >= PENDING_WRITES_MAX_READ_GRANULES)
        return 1; /* A read this large is not looked up granule by granule */
    for (g = first; g <= last; g++) {
        const unsigned set = pending_writes_set(g);
        unsigned way;
        for (way = 0; way < PENDING_WRITES_WAYS; way++) {
            if (w->granule_used[set][way] && w->granule[set][way] == g &&
                !pending_writes_reached(w->granule_seq[set][way], done))
                return 1;
        }
    }
    return 0;
}
