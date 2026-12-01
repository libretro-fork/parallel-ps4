/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The draw pipe's room for small read-only buffers (video_core/buffer_cache/const_ring.h)
 * and its table of the writes still to be done (video_core/amdgpu/pending_writes.h): room
 * is taken aligned and in one piece, none past what the GPU is done with, and given back
 * tick by tick; a read overlaps the writes not done, small and large, and no others. */

#include <stdio.h>

#include "video_core/amdgpu/pending_writes.h"
#include "video_core/buffer_cache/const_ring.h"

static int failures;

#define CHECK(c, what)                                                                             \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            printf("FAIL %s (line %d)\n", what, __LINE__);                                         \
            failures++;                                                                            \
        }                                                                                          \
    } while (0)

static uint64_t gpu_done_tick;

static int tick_free(void* ctx, uint64_t tick) {
    (void)ctx;
    return tick <= gpu_done_tick;
}

static pending_writes_t writes;

int main(void) {
    const_ring_t* r = const_ring_new(4096);
    size_t off = 0, end;
    unsigned i, taken = 0;
    uint64_t tick;

    CHECK(r != NULL, "a ring");
    CHECK(const_ring_new(3000) == NULL, "a room not a power of two refused");
    CHECK(const_ring_alloc(r, 100, 256, &off) && off == 0, "first at the start");
    CHECK(const_ring_alloc(r, 100, 256, &off) && off == 256, "aligned");
    CHECK(!const_ring_alloc(r, 5000, 16, &off), "more than the room");
    /* Fill it, ticks 1.. used in turn */
    tick = 1;
    const_ring_used(r, tick, const_ring_head(r));
    while (const_ring_alloc(r, 512, 256, &off)) {
        CHECK(off % 256 == 0 && off + 512 <= 4096, "in one piece, aligned");
        const_ring_used(r, ++tick, const_ring_head(r));
        taken++;
    }
    CHECK(taken >= 6 && taken <= 7, "the room filled");
    const_ring_retire(r, tick_free, NULL);
    CHECK(!const_ring_alloc(r, 512, 256, &off), "nothing given back before the GPU is done");
    gpu_done_tick = 3;
    const_ring_retire(r, tick_free, NULL);
    CHECK(const_ring_alloc(r, 512, 256, &off), "room once the GPU is done with the first ticks");
    gpu_done_tick = tick + 100;
    const_ring_used(r, tick + 1, const_ring_head(r));
    const_ring_retire(r, tick_free, NULL);
    /* Round and round: never past what was given back */
    for (i = 0; i < 10000; i++) {
        CHECK(const_ring_alloc(r, 300 + i % 700, 64, &off), "room all the time, all given back");
        end = const_ring_head(r);
        const_ring_used(r, gpu_done_tick, end);
        const_ring_retire(r, tick_free, NULL);
        gpu_done_tick++;
    }
    const_ring_free(r);

    pending_writes_init(&writes);
    pending_writes_note(&writes, 0x10000, 64, 5, 0);
    CHECK(pending_writes_overlap(&writes, 0x10020, 16, 4), "a small write not done");
    CHECK(!pending_writes_overlap(&writes, 0x10020, 16, 5), "done");
    CHECK(!pending_writes_overlap(&writes, 0x20000, 16, 4), "elsewhere");
    pending_writes_note(&writes, 0x100000, 0x100000, 9, 5);
    CHECK(pending_writes_overlap(&writes, 0x180000, 256, 8), "inside a large write not done");
    CHECK(!pending_writes_overlap(&writes, 0x200000, 256, 8), "just past it");
    CHECK(!pending_writes_overlap(&writes, 0x180000, 256, 9), "done");
    /* Counts that wrap */
    pending_writes_note(&writes, 0x30000, 8, 2u, 0xFFFFFFF0u);
    CHECK(pending_writes_overlap(&writes, 0x30000, 8, 0xFFFFFFFFu), "past the wrap, not done");
    CHECK(!pending_writes_overlap(&writes, 0x30000, 8, 2u), "done after the wrap");
    /* More large writes than room: everything overlaps until the last is done */
    for (i = 0; i < PENDING_WRITES_RANGES + 4; i++)
        pending_writes_note(&writes, 0x1000000 + (uint64_t)i * 0x100000, 0x80000, 100 + i, 50);
    CHECK(pending_writes_overlap(&writes, 0x40, 8, 50), "with no room, everything overlaps");
    CHECK(!pending_writes_overlap(&writes, 0x40, 8, 100 + PENDING_WRITES_RANGES + 4),
          "until all are done");

    if (failures) {
        printf("const_ring: %d failed\n", failures);
        return 1;
    }
    printf("const_ring: all passed\n");
    return 0;
}
