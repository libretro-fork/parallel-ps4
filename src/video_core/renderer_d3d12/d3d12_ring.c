/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "video_core/renderer_d3d12/d3d12_ring.h"

#include <string.h>

void d3d12_ring_init(d3d12_ring_t* ring, uint64_t ring_size) {
    memset(ring, 0, sizeof(*ring));
    ring->ring_size = ring_size;
}

static int d3d12_ring_overlaps(uint64_t begin, uint64_t end, uint64_t other_begin,
                               uint64_t other_end) {
    return begin < other_end && other_begin < end;
}

static d3d12_ring_watch_t* d3d12_ring_watch_at(d3d12_ring_t* ring, uint32_t number) {
    return &ring->watches[(ring->watch_first + number) % D3D12_RING_WATCHES];
}

int d3d12_ring_take(d3d12_ring_t* ring, uint64_t size, uint64_t alignment, uint64_t reached,
                    uint64_t* offset, uint64_t* wait_mark) {
    uint64_t begin;
    uint64_t end;
    uint64_t wait = 0;
    int wrapped = ring->batch_wrapped;
    uint32_t i;
    *wait_mark = 0;
    if (size == 0 || size > ring->ring_size) {
        return D3D12_RING_TOO_LARGE;
    }
    /* What the GPU is done with is nobody's */
    while (ring->watch_count != 0 && d3d12_ring_watch_at(ring, 0)->mark <= reached) {
        ring->watch_first = (ring->watch_first + 1u) % D3D12_RING_WATCHES;
        ring->watch_count--;
    }
    begin = (ring->head + alignment - 1u) & ~(alignment - 1u);
    if (begin + size > ring->ring_size) {
        /* Round the end: the rest of the circle is left, and belongs to no one */
        if (wrapped) {
            return D3D12_RING_SUBMIT;
        }
        begin = 0;
        wrapped = 1;
    }
    end = begin + size;
    /* The batch being recorded, where it has gone round: what it took before the end */
    if (wrapped && d3d12_ring_overlaps(begin, end, ring->batch_begin, ring->ring_size) &&
        (ring->batch_wrapped || ring->batch_begin != ring->head)) {
        return D3D12_RING_SUBMIT;
    }
    for (i = 0; i < ring->watch_count; i++) {
        const d3d12_ring_watch_t* const watch = d3d12_ring_watch_at(ring, i);
        if (d3d12_ring_overlaps(begin, end, watch->begin, watch->end) && watch->mark > wait) {
            wait = watch->mark;
        }
    }
    if (wait != 0) {
        *wait_mark = wait;
        return D3D12_RING_WAIT;
    }
    if (wrapped && !ring->batch_wrapped && ring->batch_begin == ring->head) {
        /* The batch had taken nothing before the end: it starts at the start */
        ring->batch_begin = 0;
        wrapped = 0;
    }
    ring->batch_wrapped = wrapped;
    ring->head = end;
    *offset = begin;
    return D3D12_RING_TAKEN;
}

static void d3d12_ring_watch(d3d12_ring_t* ring, uint64_t mark, uint64_t begin, uint64_t end) {
    d3d12_ring_watch_t* watch;
    if (begin == end) {
        return;
    }
    if (ring->watch_count == D3D12_RING_WATCHES) {
        /* No place to note it: the newest note is made to say the whole circle, until this
         * batch is done. More is held back than need be, nothing less. */
        watch = d3d12_ring_watch_at(ring, D3D12_RING_WATCHES - 1u);
        watch->mark = mark;
        watch->begin = 0;
        watch->end = ring->ring_size;
        return;
    }
    watch = d3d12_ring_watch_at(ring, ring->watch_count++);
    watch->mark = mark;
    watch->begin = begin;
    watch->end = end;
}

void d3d12_ring_commit(d3d12_ring_t* ring, uint64_t mark) {
    if (ring->batch_wrapped) {
        d3d12_ring_watch(ring, mark, ring->batch_begin, ring->ring_size);
        d3d12_ring_watch(ring, mark, 0, ring->head);
    } else {
        d3d12_ring_watch(ring, mark, ring->batch_begin, ring->head);
    }
    ring->batch_begin = ring->head;
    ring->batch_wrapped = 0;
}
