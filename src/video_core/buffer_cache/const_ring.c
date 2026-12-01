/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <stdlib.h>

#include <retro_atomic.h>

#include "video_core/buffer_cache/const_ring.h"

typedef struct const_ring_tick {
    uint64_t tick;
    size_t end;
} const_ring_tick_t;

struct const_ring {
    size_t capacity;
    /* First thread's: the position of the next byte */
    size_t head;
    /* The position up to which the GPU is done: the second thread's, read by the first */
    retro_atomic_size_t freed;
    /* Second thread's: the ticks still to retire, oldest at first */
    const_ring_tick_t ticks[CONST_RING_TICKS];
    unsigned first;
    unsigned count;
};

const_ring_t* const_ring_new(size_t capacity) {
    const_ring_t* r;
    if (capacity == 0 || (capacity & (capacity - 1)) != 0)
        return NULL;
    r = (const_ring_t*)calloc(1, sizeof(*r));
    if (!r)
        return NULL;
    r->capacity = capacity;
    retro_atomic_size_init(&r->freed, 0);
    return r;
}

void const_ring_free(const_ring_t* r) {
    free(r);
}

int const_ring_alloc(const_ring_t* r, size_t size, size_t align, size_t* offset) {
    const size_t freed = retro_atomic_load_acquire_size(&r->freed);
    size_t start = r->head;
    size_t at = start & (r->capacity - 1);
    if (size == 0 || size > r->capacity || align == 0 || align > r->capacity)
        return 0;
    at = (at + align - 1) & ~(align - 1);
    if (at + size > r->capacity) {
        /* Not in one piece before the end: from the start of the room, the rest skipped */
        start += r->capacity - (start & (r->capacity - 1));
        at = 0;
    } else {
        start += at - (start & (r->capacity - 1));
    }
    if (start + size - freed > r->capacity)
        return 0;
    r->head = start + size;
    *offset = at;
    return 1;
}

size_t const_ring_head(const const_ring_t* r) {
    return r->head;
}

void const_ring_used(const_ring_t* r, uint64_t tick, size_t end) {
    const_ring_tick_t* last;
    if (r->count != 0) {
        last = &r->ticks[(r->first + r->count - 1) % CONST_RING_TICKS];
        if (last->tick == tick || r->count == CONST_RING_TICKS) {
            /* The same tick, or no room for another: given back with the last, later */
            if (tick > last->tick)
                last->tick = tick;
            last->end = end;
            return;
        }
    }
    last = &r->ticks[(r->first + r->count) % CONST_RING_TICKS];
    last->tick = tick;
    last->end = end;
    r->count++;
}

void const_ring_retire(const_ring_t* r, int (*is_free)(void* ctx, uint64_t tick), void* ctx) {
    size_t freed = 0;
    int any = 0;
    while (r->count != 0 && is_free(ctx, r->ticks[r->first].tick)) {
        freed = r->ticks[r->first].end;
        any = 1;
        r->first = (r->first + 1) % CONST_RING_TICKS;
        r->count--;
    }
    if (any)
        retro_atomic_store_release_size(&r->freed, freed);
}
