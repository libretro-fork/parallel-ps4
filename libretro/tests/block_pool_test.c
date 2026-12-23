/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* block_pool: blocks taken and given back by any thread.
 *   - each is as large as asked and aligned, and one given back is the next of its size;
 *   - one thread making them and another ending them, as the game's and the GPU's do: what was
 *     written in one is there when it is ended, and no more are allocated than were ever in
 *     use at once. */

#include <stdio.h>
#include <string.h>

#include <retro_atomic.h>
#include <rthreads/rthreads.h>

#include "common/block_pool.h"
#include "common/mpsc_ring.h"

static int failures = 0;

#define CHECK(cond, what)                                                                          \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            printf("FAIL %s (line %d)\n", what, __LINE__);                                         \
            ++failures;                                                                            \
        }                                                                                          \
    } while (0)

#define ROUNDS 200000
#define ROOM 64u /* a power of two */

typedef struct made {
    unsigned char* block;
    unsigned size;
    unsigned value;
} made_t;

static block_pool_t pool;
static mpsc_ring_t ring;
static retro_atomic_int_t bad;

static void maker(void* arg) {
    unsigned i;
    (void)arg;
    for (i = 0; i < ROUNDS;) {
        static const unsigned sizes[4] = {100, 700, 3000, 256};
        made_t m;
        m.size = sizes[i & 3u];
        m.value = i & 0xffu;
        m.block = (unsigned char*)block_pool_take(&pool, m.size);
        memset(m.block, (int)m.value, m.size);
        while (!mpsc_ring_put(&ring, &m)) {
        }
        i++;
    }
}

static void ender(void* arg) {
    unsigned i;
    (void)arg;
    for (i = 0; i < ROUNDS;) {
        made_t m;
        if (!mpsc_ring_take(&ring, &m)) {
            continue;
        }
        if (m.block[0] != m.value || m.block[m.size - 1u] != m.value || m.value != (i & 0xffu)) {
            retro_atomic_fetch_add_int(&bad, 1);
        }
        block_pool_give(&pool, m.block);
        i++;
    }
}

int main(void) {
    static const size_t sizes[] = {1, 256, 257, 32768, 40000};
    void* blocks[5];
    sthread_t* threads[2];
    unsigned i;
    int before;
    block_pool_init(&pool);
    for (i = 0; i < 5; i++) {
        blocks[i] = block_pool_take(&pool, sizes[i]);
        CHECK(blocks[i] && ((size_t)blocks[i] & 15u) == 0, "a block, aligned");
        memset(blocks[i], 0x5a, sizes[i]);
    }
    for (i = 0; i < 5; i++) {
        block_pool_give(&pool, blocks[i]);
    }
    before = retro_atomic_load_acquire_int(&pool.made);
    CHECK(block_pool_take(&pool, 300) == blocks[2], "one given back is the next of its size");
    block_pool_give(&pool, blocks[2]);
    CHECK(retro_atomic_load_acquire_int(&pool.made) == before, "nothing allocated for it");
    CHECK(mpsc_ring_init(&ring, ROOM, sizeof(made_t)), "a ring");
    threads[0] = sthread_create(maker, NULL);
    threads[1] = sthread_create(ender, NULL);
    sthread_join(threads[0]);
    sthread_join(threads[1]);
    CHECK(retro_atomic_load_acquire_int(&bad) == 0, "what was written in a block is there");
    /* In the ring, and one at each end */
    CHECK(retro_atomic_load_acquire_int(&pool.made) - before <= (int)ROOM + 2,
          "no more allocated than were in use at once");
    mpsc_ring_free(&ring);
    if (failures) {
        printf("%d failure(s)\n", failures);
        return 1;
    }
    puts("block_pool: ok");
    return 0;
}
