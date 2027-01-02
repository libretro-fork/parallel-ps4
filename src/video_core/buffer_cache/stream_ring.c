/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <stdlib.h>
#include <string.h>

#include "video_core/buffer_cache/stream_ring.h"

/* Watches there is room for from the start, and how many more at a time */
#define STREAM_RING_WATCHES 0x100u

static int stream_ring_more_watches(stream_ring_watch_t** watches, size_t* room) {
    stream_ring_watch_t* const grown = (stream_ring_watch_t*)realloc(
        *watches, (*room + STREAM_RING_WATCHES) * sizeof(stream_ring_watch_t));

    if (!grown) {
        return 0;
    }
    memset(grown + *room, 0, STREAM_RING_WATCHES * sizeof(stream_ring_watch_t));
    *watches = grown;
    *room += STREAM_RING_WATCHES;
    return 1;
}

int stream_ring_init(stream_ring_t* ring, uint64_t size, uint64_t atom) {
    memset(ring, 0, sizeof(*ring));
    ring->size = size;
    ring->atom = atom;
    if (!stream_ring_more_watches(&ring->current, &ring->current_room) ||
        !stream_ring_more_watches(&ring->previous, &ring->previous_room)) {
        stream_ring_free(ring);
        return 0;
    }
    return 1;
}

void stream_ring_free(stream_ring_t* ring) {
    free(ring->current);
    free(ring->previous);
    ring->current = 0;
    ring->previous = 0;
    ring->current_room = 0;
    ring->previous_room = 0;
    ring->current_count = 0;
    ring->previous_count = 0;
}

static uint64_t stream_ring_gcd(uint64_t a, uint64_t b) {
    while (b != 0) {
        const uint64_t rest = a % b;

        a = b;
        b = rest;
    }
    return a;
}

/* @value rounded up to a multiple of @step, which need not be a power of two */
static uint64_t stream_ring_align_up(uint64_t value, uint64_t step) {
    const uint64_t rest = value % step;

    return rest ? value + (step - rest) : value;
}

int stream_ring_begin(stream_ring_t* ring, uint64_t size, uint64_t alignment) {
    if (ring->atom) {
        size = stream_ring_align_up(size, ring->atom);
        /* The least common multiple of the two */
        alignment = alignment > 0 ? alignment / stream_ring_gcd(alignment, ring->atom) * ring->atom
                                  : ring->atom;
    }
    if (size > ring->size) {
        return 0;
    }
    if (alignment > 0) {
        ring->offset = stream_ring_align_up(ring->offset, alignment);
    }
    if (ring->offset + size > ring->size) {
        /* It would run past the end: from the front again, with what was written so far
         * still to be passed */
        stream_ring_watch_t* const watches = ring->previous;
        const size_t room = ring->previous_room;

        ring->previous = ring->current;
        ring->previous_room = ring->current_room;
        ring->previous_count = ring->current_count;
        ring->current = watches;
        ring->current_room = room;
        ring->current_count = 0;
        ring->offset = 0;
        ring->passed = 0;
        ring->free_bound = 0;
    }
    ring->asked_size = size;
    return 1;
}

int stream_ring_blocked(stream_ring_t* ring, uint64_t* tick) {
    if (ring->offset + ring->asked_size > ring->free_bound && ring->passed < ring->previous_count) {
        *tick = ring->previous[ring->passed].tick;
        return 1;
    }
    ring->mapped_size = ring->asked_size;
    return 0;
}

void stream_ring_passed(stream_ring_t* ring) {
    if (ring->passed < ring->previous_count) {
        ring->free_bound = ring->previous[ring->passed].upper_bound;
        ring->passed++;
    }
}

int stream_ring_advance(stream_ring_t* ring, uint64_t tick) {
    stream_ring_watch_t* watch;

    ring->offset += ring->mapped_size;
    ring->last_tick = tick;
    /* The last watch is made longer where it is of the same tick */
    if (ring->current_count != 0 && ring->current[ring->current_count - 1].tick == tick) {
        ring->current[ring->current_count - 1].upper_bound = ring->offset;
        return 1;
    }
    if (ring->current_count + 1 >= ring->current_room &&
        !stream_ring_more_watches(&ring->current, &ring->current_room)) {
        /* Kept safe without the watch: the last one stands for this stretch too, with the
         * later of the two ticks, so that nothing is written over early */
        ring->current[ring->current_count - 1].upper_bound = ring->offset;
        ring->current[ring->current_count - 1].tick = tick;
        return 0;
    }
    watch = &ring->current[ring->current_count++];
    watch->upper_bound = ring->offset;
    watch->tick = tick;
    return 1;
}
