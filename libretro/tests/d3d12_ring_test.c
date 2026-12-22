/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Room handed out in a circle (d3d12_ring.c): first by hand, then at random against a
 * plain record of who holds every unit of the circle. What is checked is the one thing
 * that matters: no piece is ever handed out while a batch the GPU is not done with, or the
 * batch being recorded, holds any of it; and that the circle is not held back for nothing
 * (once the mark it says to wait for is reached, the piece is given). */

#include <stdio.h>
#include <string.h>

#include "video_core/renderer_d3d12/d3d12_ring.h"

static int failures;

static void check(int ok, const char* what) {
    if (!ok) {
        printf("d3d12_ring_test: %s\n", what);
        failures++;
    }
}

static void test_by_hand(void) {
    d3d12_ring_t ring;
    uint64_t offset = 99;
    uint64_t wait = 99;
    d3d12_ring_init(&ring, 100);
    check(d3d12_ring_take(&ring, 30, 1, 0, &offset, &wait) == D3D12_RING_TAKEN && offset == 0,
          "the first piece is at the start");
    check(d3d12_ring_take(&ring, 10, 16, 0, &offset, &wait) == D3D12_RING_TAKEN && offset == 32,
          "a piece at a multiple of its alignment");
    check(d3d12_ring_take(&ring, 101, 1, 0, &offset, &wait) == D3D12_RING_TOO_LARGE &&
              d3d12_ring_take(&ring, 0, 1, 0, &offset, &wait) == D3D12_RING_TOO_LARGE,
          "more than the circle holds, and nothing, are not taken");
    /* 42 taken; the batch goes to the GPU, done at mark 1 */
    d3d12_ring_commit(&ring, 1);
    check(d3d12_ring_take(&ring, 50, 1, 0, &offset, &wait) == D3D12_RING_TAKEN && offset == 42,
          "the next batch goes on from there");
    /* 92 taken. 20 more go round the end, into what batch 1 holds */
    check(d3d12_ring_take(&ring, 20, 1, 0, &offset, &wait) == D3D12_RING_WAIT && wait == 1,
          "round the end into a piece the GPU still has: the mark to wait for");
    check(d3d12_ring_take(&ring, 20, 1, 1, &offset, &wait) == D3D12_RING_TAKEN && offset == 0,
          "and once the GPU is there, the piece");
    /* The batch now holds 42..92 and 0..20: 30 more would run into its own 42 */
    check(d3d12_ring_take(&ring, 30, 1, 1, &offset, &wait) == D3D12_RING_SUBMIT,
          "a batch that has gone round and met itself has to be given to the GPU");
    check(d3d12_ring_take(&ring, 22, 1, 1, &offset, &wait) == D3D12_RING_TAKEN && offset == 20,
          "up to itself it may take");
    d3d12_ring_commit(&ring, 2);
    check(d3d12_ring_take(&ring, 10, 1, 1, &offset, &wait) == D3D12_RING_WAIT && wait == 2,
          "the batch given, its pieces are the GPU's");
    check(d3d12_ring_take(&ring, 10, 1, 2, &offset, &wait) == D3D12_RING_TAKEN && offset == 42,
          "until it is done with them");

    /* A batch that has taken nothing starts at the start when it goes round */
    d3d12_ring_init(&ring, 100);
    d3d12_ring_take(&ring, 90, 1, 0, &offset, &wait);
    d3d12_ring_commit(&ring, 1);
    check(d3d12_ring_take(&ring, 60, 1, 1, &offset, &wait) == D3D12_RING_TAKEN && offset == 0 &&
              d3d12_ring_take(&ring, 40, 1, 1, &offset, &wait) == D3D12_RING_TAKEN &&
              offset == 60,
          "a batch that starts by going round has the whole circle before it");
    check(d3d12_ring_take(&ring, 1, 1, 1, &offset, &wait) == D3D12_RING_SUBMIT,
          "and no more than the whole circle");
}

#define MODEL_SIZE 257u
#define MODEL_FREE 0u
#define MODEL_BATCH 0xffffffffu

/* Who holds each unit: nobody, the batch being recorded, or the mark of a batch given */
static uint32_t model[MODEL_SIZE];
static uint32_t random_state = 12345;

static uint32_t random_next(void) {
    random_state = random_state * 1664525u + 1013904223u;
    return random_state >> 8;
}

static void model_reach(uint32_t reached) {
    uint32_t i;
    for (i = 0; i < MODEL_SIZE; i++) {
        if (model[i] != MODEL_BATCH && model[i] != MODEL_FREE && model[i] <= reached) {
            model[i] = MODEL_FREE;
        }
    }
}

static void test_at_random(void) {
    d3d12_ring_t ring;
    uint32_t reached = 0;
    uint32_t mark = 0;
    uint32_t step;
    uint32_t taken_count = 0;
    uint32_t waits = 0;
    uint32_t submits = 0;
    d3d12_ring_init(&ring, MODEL_SIZE);
    memset(model, 0, sizeof(model));
    for (step = 0; step < 200000; step++) {
        const uint32_t what = random_next() % 16u;
        if (what < 11) {
            const uint64_t size = 1u + random_next() % 40u;
            const uint64_t alignment = (uint64_t)1 << (random_next() % 4u);
            uint64_t offset = 0;
            uint64_t wait = 0;
            int result = d3d12_ring_take(&ring, size, alignment, reached, &offset, &wait);
            if (result == D3D12_RING_WAIT) {
                /* The GPU gets as far as asked: the piece has to be there then */
                waits++;
                check(wait > reached && wait <= mark, "a mark to wait for is one that was given");
                reached = (uint32_t)wait;
                model_reach(reached);
                result = d3d12_ring_take(&ring, size, alignment, reached, &offset, &wait);
                check(result != D3D12_RING_WAIT, "the mark waited for is enough");
            }
            if (result == D3D12_RING_SUBMIT) {
                uint32_t i;
                submits++;
                mark++;
                d3d12_ring_commit(&ring, mark);
                for (i = 0; i < MODEL_SIZE; i++) {
                    if (model[i] == MODEL_BATCH) {
                        model[i] = mark;
                    }
                }
                continue;
            }
            if (result == D3D12_RING_TAKEN) {
                uint64_t i;
                taken_count++;
                check(offset % alignment == 0 && offset + size <= MODEL_SIZE,
                      "a piece inside the circle, at its alignment");
                for (i = offset; i < offset + size && i < MODEL_SIZE; i++) {
                    if (model[i] != MODEL_FREE) {
                        check(0, "a piece handed out that is held");
                        return;
                    }
                    model[i] = MODEL_BATCH;
                }
            }
        } else if (what < 14) {
            uint32_t i;
            mark++;
            d3d12_ring_commit(&ring, mark);
            for (i = 0; i < MODEL_SIZE; i++) {
                if (model[i] == MODEL_BATCH) {
                    model[i] = mark;
                }
            }
        } else if (reached < mark) {
            /* The GPU gets on */
            reached += 1u + random_next() % (mark - reached);
            model_reach(reached);
        }
    }
    check(taken_count > 50000 && waits > 100 && submits > 100,
          "pieces were taken, waited for and held back for a submit");
}

/* More batches given than there are places to note them in: more is held back, never less */
static void test_many_batches(void) {
    d3d12_ring_t ring;
    uint64_t offset = 0;
    uint64_t wait = 0;
    uint32_t i;
    d3d12_ring_init(&ring, 100000);
    for (i = 1; i <= D3D12_RING_WATCHES + 1u; i++) {
        check(d3d12_ring_take(&ring, 10, 1, 0, &offset, &wait) == D3D12_RING_TAKEN &&
                  offset == (uint64_t)(i - 1u) * 10u,
              "a small piece of a large circle");
        d3d12_ring_commit(&ring, i);
    }
    /* One batch more than there are places: the newest note now says the whole circle */
    check(d3d12_ring_take(&ring, 5, 1, 0, &offset, &wait) == D3D12_RING_WAIT &&
              wait == D3D12_RING_WATCHES + 1u,
          "with no place left to note a batch in, the newest holds the whole circle");
    check(d3d12_ring_take(&ring, 5, 1, D3D12_RING_WATCHES, &offset, &wait) == D3D12_RING_WAIT &&
              wait == D3D12_RING_WATCHES + 1u,
          "whatever the older ones have let go");
    check(d3d12_ring_take(&ring, 5, 1, D3D12_RING_WATCHES + 1u, &offset, &wait) ==
              D3D12_RING_TAKEN,
          "until it is done");
}

int main(void) {
    test_by_hand();
    test_at_random();
    test_many_batches();
    if (failures) {
        return 1;
    }
    printf("d3d12_ring_test: ok\n");
    return 0;
}
