/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef STREAM_RING_H
#define STREAM_RING_H

/* Where the next bytes go in a buffer that is written front to back and
 * begun again at the front when full (StreamBuffer), and what of it the GPU
 * may still be reading. Each stretch written is watched with the tick of the
 * work that reads it (vk_timeline.h); after the buffer has begun again, a
 * stretch is written over only once the GPU has reached the ticks of what
 * lay there before.
 *
 * The ring knows no Vulkan and waits for nothing itself: it says which tick
 * is in the way, and the caller waits for it or gives up. One thread's. */

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* What was written up to @upper_bound is read by the work of @tick */
typedef struct stream_ring_watch {
    uint64_t tick;
    uint64_t upper_bound;
} stream_ring_watch_t;

typedef struct stream_ring {
    uint64_t size;
    /* What a stretch is rounded to and aligned by, for mapped memory that is
     * not coherent (its flushes are by whole atoms); 0 otherwise */
    uint64_t atom;
    /* Where the next stretch begins, and the size of the one being written */
    uint64_t offset;
    uint64_t mapped_size;
    uint64_t asked_size;
    /* The tick of the last stretch written, 0 if none was */
    uint64_t last_tick;
    /* The stretches written since the buffer last began again */
    stream_ring_watch_t* current;
    size_t current_room;
    size_t current_count;
    /* Those written before that: the first @previous_count are still to be
     * passed, @passed of them are, and the buffer is free up to @free_bound */
    stream_ring_watch_t* previous;
    size_t previous_room;
    size_t previous_count;
    size_t passed;
    uint64_t free_bound;
} stream_ring_t;

/* A ring over @size bytes. Returns 0 without memory for its watches. */
int stream_ring_init(stream_ring_t* ring, uint64_t size, uint64_t atom);
void stream_ring_free(stream_ring_t* ring);

/* Begins a stretch of @size bytes aligned to @alignment (0 for none): rounds
 * and aligns it, and begins the buffer again where it does not fit behind
 * what is written. Returns 0 where the buffer cannot hold it at all. */
int stream_ring_begin(stream_ring_t* ring, uint64_t size, uint64_t alignment);
/* Whether something the GPU may still read lies where the stretch begun is to
 * go: its tick in *@tick. The caller waits for that tick and calls
 * stream_ring_passed, then asks again; or gives the stretch up. Once nothing
 * is in the way the stretch is at ring->offset, ring->mapped_size long. */
int stream_ring_blocked(stream_ring_t* ring, uint64_t* tick);
/* The GPU has reached the tick stream_ring_blocked gave */
void stream_ring_passed(stream_ring_t* ring);
/* The stretch is written, and read by the work of @tick: the next begins
 * behind it. Returns 0 without memory for another watch (the stretch still
 * counts as written). */
int stream_ring_advance(stream_ring_t* ring, uint64_t tick);

#ifdef __cplusplus
}
#endif

#endif /* STREAM_RING_H */
