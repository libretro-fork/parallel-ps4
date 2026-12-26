/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* image_watch.h: what the CPU writes of an image is always seen, and what it writes beside it is
 * not taken for that. By one thread through many random steps, and with one that writes while
 * another uploads. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <rthreads/rthreads.h>

#include "video_core/texture_cache/image_watch.h"

#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            printf("image_watch_test: line %d, step %u: %s\n", __LINE__, test_step, #cond);        \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)

/* The game's memory, by cells of 256 bytes, each with one number in it */
#define CELL 256u
#define PAGE_CELLS (IMAGE_WATCH_PAGE / CELL)
#define PAGES 8u
#define CELLS (PAGES * PAGE_CELLS)
#define BASE ((uint64_t)5 << 33)

static unsigned test_step;
static retro_atomic_int_t memory[CELLS];
/* Pages are protected and written one at a time, as a processor has it */
static combiner_t mmu;
static int watched[PAGES];
static int is_unmapped;
static unsigned hashed_cells;

static uint32_t pick(uint32_t* state, uint32_t below) {
    *state ^= *state << 13;
    *state ^= *state >> 17;
    *state ^= *state << 5;
    return *state % below;
}

typedef struct mmu_change {
    uint32_t first;
    uint32_t last;
    int by;
    int is_done;
} mmu_change_t;

static void mmu_watch(void* ctx) {
    const mmu_change_t* const change = (const mmu_change_t*)ctx;
    uint32_t i;
    for (i = change->first; i <= change->last; i++) {
        watched[i] += change->by;
        CHECK(watched[i] == 0 || watched[i] == 1);
    }
}

static void watch_pages(void* ctx, uint64_t address, uint64_t size, int by) {
    mmu_change_t change;
    CHECK(ctx == (void*)memory && size != 0);
    change.first = (uint32_t)((address - BASE) / IMAGE_WATCH_PAGE);
    change.last = (uint32_t)((address + size - 1u - BASE) / IMAGE_WATCH_PAGE);
    change.by = by;
    change.is_done = 0;
    combiner_run(&mmu, mmu_watch, &change);
}

static uint64_t hash_pages(void* ctx, uint64_t address, uint64_t size) {
    const uint32_t first = (uint32_t)((address - BASE) / CELL);
    const uint32_t end = (uint32_t)((address + size - BASE) / CELL);
    uint64_t hash = 1469598103934665603ull;
    uint32_t i;
    CHECK(ctx == (void*)memory && size != 0 && size <= IMAGE_WATCH_PAGE);
    for (i = first; i < end; i++) {
        hash = (hash ^ (uint32_t)retro_atomic_load_relaxed_int(&memory[i])) * 1099511628211ull;
    }
    hashed_cells += end - first;
    return hash;
}

static int is_gone(void* ctx, uint64_t address, uint64_t size) {
    CHECK(ctx == (void*)memory && address >= BASE && size != 0);
    return is_unmapped;
}

static void mmu_write(void* ctx) {
    mmu_change_t* const change = (mmu_change_t*)ctx;
    change->is_done = watched[change->first / PAGE_CELLS] == 0;
    if (change->is_done) {
        retro_atomic_store_relaxed_int(&memory[change->first], change->by);
    }
}

/* A write of the game's: a fault first, where the page is watched. Returns how many. */
static uint32_t game_writes(image_watch_t* watch, const image_watch_host_t* host, uint32_t cell,
                            int value) {
    mmu_change_t change;
    uint32_t faults = 0;
    change.first = cell;
    change.last = cell;
    change.by = value;
    for (;;) {
        combiner_run(&mmu, mmu_write, &change);
        if (change.is_done) {
            return faults;
        }
        image_watch_cpu_writes(watch, host, BASE + (uint64_t)cell * CELL, 8);
        faults++;
    }
}

static void one_thread(const image_watch_host_t* host) {
    static int uploaded[CELLS];
    uint32_t state = 77;
    int value = 0;
    uint32_t round, i;
    uint32_t uploads = 0;
    uint32_t spared = 0;
    for (round = 0; round < 3000u; round++) {
        const uint32_t begin = pick(&state, CELLS - 1u);
        const uint32_t most = pick(&state, 2) ? 6u : CELLS;
        const uint32_t end_at = begin + 1u + pick(&state, most);
        const uint32_t end = end_at < CELLS ? end_at : CELLS;
        image_watch_t watch;
        int is_touched = 1;
        image_watch_init(&watch, BASE + (uint64_t)begin * CELL, (uint64_t)(end - begin) * CELL);
        CHECK(!image_watch_is_on(&watch) && image_watch_is_written(&watch));
        for (test_step = 0; test_step < 60u; test_step++) {
            const uint32_t kind = pick(&state, 10);
            if (kind < 6u) {
                /* Near its ends more often than not */
                const uint32_t near_to = pick(&state, 2) ? begin : end;
                uint32_t cell = pick(&state, 3) ? near_to + pick(&state, 20) : pick(&state, CELLS);
                cell = cell >= 10u && cell < CELLS + 10u ? cell - 10u : 0u;
                is_touched |= cell >= begin && cell < end;
                /* A page is let go of at once */
                CHECK(game_writes(&watch, host, cell, ++value) <= 1u);
                if (cell >= begin && cell < end) {
                    CHECK(!image_watch_is_on(&watch) || !image_watch_is_written(&watch));
                }
            } else if (kind == 6u && !is_touched) {
                /* The GPU's picture lands in it, with the game writing beside it meanwhile */
                image_watch_land(&watch, host, 1);
                for (i = begin; i < end; i++) {
                    uploaded[i] = ++value;
                    retro_atomic_store_relaxed_int(&memory[i], value);
                    if (pick(&state, 8) == 0 && begin > 0) {
                        game_writes(&watch, host, begin - 1u, ++value);
                    }
                    if (pick(&state, 16) == 0) {
                        image_watch_begin(&watch, host);
                    }
                }
                image_watch_land(&watch, host, -1);
            } else {
                int is_taken;
                image_watch_begin(&watch, host);
                CHECK(image_watch_is_on(&watch));
                for (i = 0; i < PAGES; i++) {
                    CHECK(watched[i] == (i >= begin / PAGE_CELLS && i <= (end - 1u) / PAGE_CELLS));
                }
                is_taken = image_watch_take_written(&watch, host);
                CHECK(is_taken == is_touched && !image_watch_is_written(&watch));
                uploads += (uint32_t)is_taken;
                spared += (uint32_t)!is_taken;
                for (i = begin; i < end; i++) {
                    if (is_taken) {
                        uploaded[i] = retro_atomic_load_relaxed_int(&memory[i]);
                    }
                    CHECK(uploaded[i] == retro_atomic_load_relaxed_int(&memory[i]));
                }
                is_touched = 0;
            }
        }
        image_watch_end(&watch, host);
        image_watch_end(&watch, host);
        is_unmapped = 1;
        image_watch_begin(&watch, host);
        is_unmapped = 0;
        CHECK(!image_watch_is_on(&watch));
        for (i = 0; i < PAGES; i++) {
            CHECK(watched[i] == 0);
        }
        image_watch_free(&watch);
    }
    CHECK(uploads > 10000u && spared > 10000u);
}

/* --- Two threads --- */

typedef struct pair {
    const image_watch_host_t* host;
    image_watch_t watch;
    retro_atomic_int_t round;   /* the writer is to do this one */
    retro_atomic_int_t written; /* and has done this one */
    uint32_t begin;
    uint32_t end;
} pair_t;

static void writer(void* ctx) {
    pair_t* const pair = (pair_t*)ctx;
    uint32_t state = 5;
    int value = 1 << 24;
    int round = 0;
    for (;;) {
        int next;
        while ((next = retro_atomic_load_acquire_int(&pair->round)) == round) {
        }
        round = next;
        if (round < 0) {
            return;
        }
        {
            uint32_t left = 1u + pick(&state, 6);
            while (left-- > 0) {
                const uint32_t first = pair->begin < 4u ? 0u : pair->begin - 4u;
                const uint32_t last = pair->end + 4u < CELLS ? pair->end + 4u : CELLS;
                game_writes(&pair->watch, pair->host, first + pick(&state, last - first), ++value);
            }
        }
        retro_atomic_store_release_int(&pair->written, round);
    }
}

static void two_threads(const image_watch_host_t* host) {
    static pair_t pair;
    static int uploaded[CELLS];
    uint32_t state = 9;
    sthread_t* thread;
    int round, i;
    uint32_t image;
    pair.host = host;
    retro_atomic_int_init(&pair.round, 0);
    retro_atomic_int_init(&pair.written, 0);
    thread = sthread_create(writer, &pair);
    CHECK(thread);
    round = 0;
    for (image = 0; image < 300u; image++) {
        pair.begin = pick(&state, CELLS - 40u);
        pair.end = pair.begin + 1u + pick(&state, 40);
        image_watch_init(&pair.watch, BASE + (uint64_t)pair.begin * CELL,
                         (uint64_t)(pair.end - pair.begin) * CELL);
        for (test_step = 0; test_step < 60u; test_step++) {
            int is_last;
            retro_atomic_store_release_int(&pair.round, ++round);
            do {
                is_last = retro_atomic_load_acquire_int(&pair.written) == round;
                image_watch_begin(&pair.watch, host);
                if (image_watch_take_written(&pair.watch, host)) {
                    for (i = (int)pair.begin; i < (int)pair.end; i++) {
                        uploaded[i] = retro_atomic_load_relaxed_int(&memory[i]);
                    }
                }
            } while (!is_last);
            for (i = (int)pair.begin; i < (int)pair.end; i++) {
                CHECK(uploaded[i] == retro_atomic_load_relaxed_int(&memory[i]));
            }
        }
        image_watch_end(&pair.watch, host);
        image_watch_free(&pair.watch);
    }
    retro_atomic_store_release_int(&pair.round, -1);
    sthread_join(thread);
}

int main(void) {
    image_watch_host_t host;
    uint32_t i;
    host.watch = watch_pages;
    host.hash = hash_pages;
    host.is_gone = is_gone;
    host.ctx = memory;
    combiner_init(&mmu);
    for (i = 0; i < CELLS; i++) {
        retro_atomic_int_init(&memory[i], 0);
    }
    one_thread(&host);
    CHECK(hashed_cells != 0);
    two_threads(&host);
    combiner_free(&mmu);
    printf("image_watch_test: all passed\n");
    return 0;
}
