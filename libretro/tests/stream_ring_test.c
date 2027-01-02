/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Where the next bytes go in a stream buffer, and what of it the GPU may
 * still be reading (stream_ring.h): stretches front to back, aligned; the
 * buffer begun again when full; nothing written over before the GPU has
 * reached the tick of what lay there; and a long run against a model of the
 * GPU, in which no stretch ever overlaps one still being read. */

#include <stdio.h>
#include <string.h>

#include "video_core/buffer_cache/stream_ring.h"

static int failures;

#define CHECK(what)                                                                                \
    do {                                                                                           \
        if (!(what)) {                                                                             \
            printf("stream_ring_test: line %d: %s\n", __LINE__, #what);                            \
            failures++;                                                                            \
        }                                                                                          \
    } while (0)

/* Takes a stretch, waiting for nothing: 1 and its offset, or 0 with the tick in the way */
static int take(stream_ring_t* ring, uint64_t size, uint64_t alignment, uint64_t* offset,
                uint64_t* tick) {
    if (!stream_ring_begin(ring, size, alignment)) {
        *tick = ~(uint64_t)0;
        return 0;
    }
    if (stream_ring_blocked(ring, tick)) {
        return 0;
    }
    *offset = ring->offset;
    return 1;
}

static void test_front_to_back(void) {
    stream_ring_t ring;
    uint64_t offset = 99;
    uint64_t tick = 0;

    CHECK(stream_ring_init(&ring, 1000, 0));
    CHECK(ring.last_tick == 0);

    /* Stretches follow one another, each aligned as asked */
    CHECK(take(&ring, 100, 0, &offset, &tick) && offset == 0);
    CHECK(ring.mapped_size == 100);
    CHECK(stream_ring_advance(&ring, 1));
    CHECK(take(&ring, 10, 64, &offset, &tick) && offset == 128);
    CHECK(stream_ring_advance(&ring, 1));
    /* (an alignment that is not a power of two) */
    CHECK(take(&ring, 10, 12, &offset, &tick) && offset == 144);
    CHECK(stream_ring_advance(&ring, 2));
    CHECK(ring.last_tick == 2);
    /* The two of tick 1 are one watch; tick 2 has its own */
    CHECK(ring.current_count == 2);
    CHECK(ring.current[0].tick == 1 && ring.current[0].upper_bound == 138);
    CHECK(ring.current[1].tick == 2 && ring.current[1].upper_bound == 154);

    /* More than the buffer holds is refused, and changes nothing */
    CHECK(!take(&ring, 1001, 0, &offset, &tick));
    CHECK(ring.offset == 154);
    /* A stretch begun and given up leaves the next one where it was */
    CHECK(stream_ring_begin(&ring, 50, 0));
    CHECK(take(&ring, 20, 0, &offset, &tick) && offset == 154);

    stream_ring_free(&ring);
    stream_ring_free(&ring);
}

static void test_begins_again(void) {
    stream_ring_t ring;
    uint64_t offset = 99;
    uint64_t tick = 0;

    CHECK(stream_ring_init(&ring, 1000, 0));
    CHECK(take(&ring, 400, 0, &offset, &tick) && offset == 0);
    CHECK(stream_ring_advance(&ring, 5));
    CHECK(take(&ring, 400, 0, &offset, &tick) && offset == 400);
    CHECK(stream_ring_advance(&ring, 6));

    /* 300 more do not fit behind 800: from the front, where tick 5's stretch lies */
    CHECK(!take(&ring, 300, 0, &offset, &tick));
    CHECK(tick == 5 && ring.offset == 0);
    /* Asked again, the same is in the way: nothing moved */
    CHECK(stream_ring_blocked(&ring, &tick) && tick == 5);
    /* The GPU reaches 5: the first 400 bytes are free, which is enough */
    stream_ring_passed(&ring);
    CHECK(!stream_ring_blocked(&ring, &tick));
    CHECK(ring.offset == 0 && ring.mapped_size == 300);
    CHECK(stream_ring_advance(&ring, 7));

    /* 100 more fit in what is free (300..400) without asking anything */
    CHECK(take(&ring, 100, 0, &offset, &tick) && offset == 300);
    CHECK(stream_ring_advance(&ring, 7));
    /* One byte more runs into tick 6's stretch */
    CHECK(!take(&ring, 1, 0, &offset, &tick) && tick == 6);
    stream_ring_passed(&ring);
    CHECK(take(&ring, 1, 0, &offset, &tick) && offset == 400);
    CHECK(stream_ring_advance(&ring, 8));
    /* Behind what was ever written nothing is in the way */
    CHECK(take(&ring, 500, 0, &offset, &tick) && offset == 401);
    CHECK(stream_ring_advance(&ring, 8));

    /* A stretch the whole size of the buffer has everything in its way, oldest first */
    CHECK(!take(&ring, 1000, 0, &offset, &tick) && tick == 7);
    stream_ring_passed(&ring);
    CHECK(stream_ring_blocked(&ring, &tick) && tick == 8);
    stream_ring_passed(&ring);
    CHECK(!stream_ring_blocked(&ring, &tick) && ring.offset == 0);
    /* (passing with nothing in the way does nothing) */
    stream_ring_passed(&ring);
    CHECK(ring.offset == 0 && ring.mapped_size == 1000);
    stream_ring_free(&ring);
}

static void test_atoms(void) {
    stream_ring_t ring;
    uint64_t offset = 99;
    uint64_t tick = 0;

    /* Memory flushed by atoms of 64: a stretch is whole atoms, on an atom */
    CHECK(stream_ring_init(&ring, 4096, 64));
    CHECK(take(&ring, 10, 0, &offset, &tick) && offset == 0 && ring.mapped_size == 64);
    CHECK(stream_ring_advance(&ring, 1));
    CHECK(take(&ring, 65, 0, &offset, &tick) && offset == 64 && ring.mapped_size == 128);
    CHECK(stream_ring_advance(&ring, 1));
    /* With an alignment of its own: the least common multiple, 192 */
    CHECK(take(&ring, 1, 48, &offset, &tick) && offset == 192);
    CHECK(stream_ring_advance(&ring, 1));
    CHECK(take(&ring, 1, 48, &offset, &tick) && offset == 384);
    /* What fills the buffer only once rounded still fits; one atom more does not */
    CHECK(stream_ring_begin(&ring, 4090, 0));
    CHECK(!stream_ring_begin(&ring, 4097, 0));
    stream_ring_free(&ring);
}

static void test_many_watches(void) {
    stream_ring_t ring;
    uint64_t offset = 99;
    uint64_t tick = 0;
    uint64_t i;

    /* More stretches of their own tick than there is room for at the start */
    CHECK(stream_ring_init(&ring, 100000, 0));
    for (i = 0; i < 1000; i++) {
        CHECK(take(&ring, 10, 0, &offset, &tick) && offset == i * 10);
        CHECK(stream_ring_advance(&ring, i + 1));
    }
    CHECK(ring.current_count == 1000 && ring.current_room >= 1000);
    CHECK(ring.current[999].tick == 1000 && ring.current[999].upper_bound == 10000);
    /* Begun again: each is in the way in turn */
    CHECK(!take(&ring, 95000, 0, &offset, &tick) && tick == 1);
    for (i = 0; i < 1000; i++) {
        CHECK(stream_ring_blocked(&ring, &tick) && tick == i + 1);
        stream_ring_passed(&ring);
    }
    CHECK(!stream_ring_blocked(&ring, &tick));
    stream_ring_free(&ring);
}

/* --- Against a model of the GPU --- */

#define MODEL_SIZE 4096u
#define MODEL_STRETCHES 512

typedef struct model_stretch {
    uint64_t begin, end, tick;
} model_stretch;

static void test_model(void) {
    static model_stretch live[MODEL_STRETCHES];
    stream_ring_t ring;
    size_t live_count = 0;
    uint64_t gpu_tick = 0;     /* what the GPU has reached */
    uint64_t current_tick = 1; /* what work is handed in with */
    unsigned seed = 2026;
    unsigned round;
    int overlaps = 0;
    int waits = 0;

    CHECK(stream_ring_init(&ring, MODEL_SIZE, 0));
    for (round = 0; round < 200000; round++) {
        uint64_t size, alignment, tick;
        size_t i, kept;

        seed = seed * 1103515245u + 12345u;
        size = 1 + (seed >> 16) % 700;
        alignment = ((seed >> 8) & 3) == 0 ? 0 : (uint64_t)1 << ((seed >> 10) & 7);
        if (((seed >> 26) & 7) == 0) {
            current_tick++; /* the work is handed in */
        }
        if (((seed >> 29) & 3) == 0 && gpu_tick + 1 < current_tick) {
            gpu_tick++; /* the GPU gets on by itself */
        }

        CHECK(stream_ring_begin(&ring, size, alignment));
        while (stream_ring_blocked(&ring, &tick)) {
            /* Waiting for the work at hand hands it in first, as the scheduler does */
            if (tick >= current_tick) {
                current_tick = tick + 1;
            }
            if (gpu_tick < tick) {
                gpu_tick = tick;
                waits++;
            }
            stream_ring_passed(&ring);
        }
        CHECK(ring.offset + ring.mapped_size <= MODEL_SIZE);
        CHECK(alignment == 0 || ring.offset % alignment == 0);

        /* What the GPU is done with is forgotten; the rest must lie clear of the stretch */
        kept = 0;
        for (i = 0; i < live_count; i++) {
            if (live[i].tick > gpu_tick) {
                if (live[i].begin < ring.offset + ring.mapped_size && ring.offset < live[i].end) {
                    overlaps++;
                }
                live[kept++] = live[i];
            }
        }
        live_count = kept;
        CHECK(live_count < MODEL_STRETCHES);
        if (live_count < MODEL_STRETCHES) {
            live[live_count].begin = ring.offset;
            live[live_count].end = ring.offset + ring.mapped_size;
            live[live_count].tick = current_tick;
            live_count++;
        }
        CHECK(stream_ring_advance(&ring, current_tick));
    }
    CHECK(overlaps == 0);
    /* (the model did have to wait: the run means something) */
    CHECK(waits > 1000);
    stream_ring_free(&ring);
}

int main(void) {
    test_front_to_back();
    test_begins_again();
    test_atoms();
    test_many_watches();
    test_model();
    if (failures) {
        printf("stream_ring_test: %d failed\n", failures);
        return 1;
    }
    printf("stream_ring_test: all passed\n");
    return 0;
}
