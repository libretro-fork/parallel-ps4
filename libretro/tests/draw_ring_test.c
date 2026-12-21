/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The draw pipe's ring (video_core/amdgpu/draw_ring.h): packets of every length, written
 * by one thread and read by another, come out whole and in order, through a ring mapped
 * twice and one mapped once (packets that would run over its end), with the writer often
 * finding it full; and cancelling releases a reader waiting on an empty ring and a writer
 * waiting on a full one. */

#include <stdio.h>
#include <string.h>

#include <rthreads/rthreads.h>

#include "video_core/amdgpu/draw_ring.h"

static int failures;

#define CHECK(c, what)                                                                             \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            printf("FAIL %s (line %d)\n", what, __LINE__);                                         \
            failures++;                                                                            \
        }                                                                                          \
    } while (0)

#define PACKETS 60000u

/* The same lengths on both sides */
static uint32_t packet_words(uint32_t n) {
    uint32_t h = n * 2654435761u;
    h ^= h >> 13;
    if (n % 97u == 0)
        return DRAW_RING_MAX_WORDS;
    if (n % 31u == 0)
        return 0;
    return h % 3000u + 1u;
}

static uint32_t word_of(uint32_t n, uint32_t i) {
    return n * 40503u + i * 2246822519u;
}

typedef struct {
    draw_ring_t* ring;
    unsigned bad;
    unsigned read;
} reader_t;

static void reader(void* arg) {
    reader_t* const rd = (reader_t*)arg;
    uint32_t n;
    for (n = 0; n < PACKETS; n++) {
        uint32_t kind = 0, words = 0, i;
        const uint32_t* const p = draw_ring_next(rd->ring, &kind, &words);
        if (!p) {
            rd->bad++;
            return;
        }
        if (kind != n % 5u + 1u || words != packet_words(n))
            rd->bad++;
        if (((uintptr_t)p & 7u) != 0)
            rd->bad++;
        for (i = 0; i < words; i++)
            if (p[i] != word_of(n, i)) {
                rd->bad++;
                break;
            }
        draw_ring_done(rd->ring);
        rd->read++;
    }
}

/* Every packet through the ring once, the writer here and the reader on its thread */
static void exchange(draw_ring_t* ring, const char* name) {
    reader_t rd;
    sthread_t* t;
    uint32_t n;
    memset(&rd, 0, sizeof(rd));
    rd.ring = ring;
    t = sthread_create(reader, &rd);
    CHECK(t != NULL, "a reader thread");
    for (n = 0; n < PACKETS; n++) {
        const uint32_t words = packet_words(n);
        uint32_t* const p = draw_ring_begin(ring, words);
        uint32_t i;
        if (!p) {
            CHECK(0, "room for every packet");
            break;
        }
        for (i = 0; i < words; i++)
            p[i] = word_of(n, i);
        draw_ring_end(ring, n % 5u + 1u);
    }
    sthread_join(t);
    printf("draw_ring %s: %u read, %u bad, the ring full %u times\n", name, rd.read, rd.bad,
           (unsigned)draw_ring_full_waits(ring));
    CHECK(rd.read == PACKETS && rd.bad == 0, "every packet whole and in order");
}

/* The writer has to have found the ring full and waited at least once, or that path was not
 * run. Whether it does in one exchange is the scheduler's doing: a reader that happens to
 * keep pace all the way leaves the ring never full (seen once in many runs, on two cores).
 * So the exchange is made again, a bounded number of times, until it has. */
static void run(draw_ring_t* ring, const char* name) {
    unsigned attempt;
    for (attempt = 0; attempt < 16; attempt++) {
        exchange(ring, name);
        if (draw_ring_full_waits(ring) > 0 || failures)
            break;
    }
    CHECK(draw_ring_full_waits(ring) > 0, "the writer found the ring full");
}

static void reader_until_cancelled(void* arg) {
    reader_t* const rd = (reader_t*)arg;
    uint32_t kind, words;
    while (draw_ring_next(rd->ring, &kind, &words)) {
        draw_ring_done(rd->ring);
        rd->read++;
    }
}

static void cancel_later(void* arg) {
    draw_ring_t* const ring = (draw_ring_t*)arg;
    draw_ring_cancel(ring);
}

int main(void) {
    draw_ring_t* ring;

    ring = draw_ring_new(0);
    CHECK(ring != NULL, "a ring mapped twice");
    if (ring) {
        run(ring, "mapped twice");
        draw_ring_free(ring);
    }
    ring = draw_ring_new_plain(0);
    CHECK(ring != NULL, "a ring mapped once");
    if (ring) {
        run(ring, "mapped once");
        draw_ring_free(ring);
    }

    /* A reader waiting on an empty ring: two packets, then cancelled */
    ring = draw_ring_new(0);
    if (ring) {
        reader_t rd;
        sthread_t* t;
        memset(&rd, 0, sizeof(rd));
        rd.ring = ring;
        t = sthread_create(reader_until_cancelled, &rd);
        draw_ring_begin(ring, 3);
        draw_ring_end(ring, 1);
        draw_ring_begin(ring, 0);
        draw_ring_end(ring, 2);
        draw_ring_cancel(ring);
        sthread_join(t);
        CHECK(rd.read == 2, "the reader got what was written, then was let go");
        CHECK(draw_ring_begin(ring, 1) == NULL, "no room once cancelled");
        CHECK(draw_ring_cancelled(ring), "says it was cancelled");
        draw_ring_free(ring);
    }

    /* A writer waiting on a full ring, nobody reading: let go by another thread */
    ring = draw_ring_new(0);
    if (ring) {
        unsigned written = 0;
        sthread_t* t = NULL;
        for (;;) {
            uint32_t* const p = draw_ring_begin(ring, DRAW_RING_MAX_WORDS);
            if (!p)
                break;
            draw_ring_end(ring, 1);
            written++;
            /* About to be full: someone to let it go */
            if (written == 15 && !t)
                t = sthread_create(cancel_later, ring);
        }
        if (t)
            sthread_join(t);
        CHECK(written >= 15 && written < 64, "the writer filled the ring, then was let go");
        draw_ring_free(ring);
    }

    if (failures) {
        printf("draw_ring: %d failed\n", failures);
        return 1;
    }
    printf("draw_ring: all passed\n");
    return 0;
}
