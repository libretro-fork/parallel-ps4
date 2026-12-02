/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The heap in a caller's memory (mspace_heap.c), which is what sceLibcMspaceCreate hands a
 * game's library: 200000 allocations, aligned allocations, resizes and frees in an order a
 * fixed generator picks, every block filled with its own byte and read back before it goes,
 * the whole heap walked as it goes; then everything freed, which must leave one free block
 * that the largest request fits again. Pointers that are not blocks are refused. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/libraries/libc_internal/mspace_heap.h"

#define HEAP_BYTES (1024 * 1024)
#define LIVE 512
#define TURNS 200000

static unsigned char* live[LIVE];
static size_t live_size[LIVE];
static unsigned char live_fill[LIVE];
static unsigned long seed = 12345;

static unsigned long next_random(void) {
    seed = seed * 1103515245ul + 12345ul;
    return (seed >> 8) & 0xfffffful;
}

static int filled(const unsigned char* p, size_t n, unsigned char v) {
    size_t i;
    for (i = 0; i < n; i++) {
        if (p[i] != v) {
            return 0;
        }
    }
    return 1;
}

#define CHECK(cond)                                                                            \
    do {                                                                                       \
        if (!(cond)) {                                                                         \
            printf("mspace_heap_test: line %d: %s\n", __LINE__, #cond);                        \
            return 1;                                                                          \
        }                                                                                      \
    } while (0)

int main(void) {
    unsigned char* const memory = (unsigned char*)malloc(HEAP_BYTES + 64);
    mspace_heap_t* heap;
    mspace_heap_stats_t stats;
    void* whole;
    size_t biggest;
    long turn;
    int i;
    CHECK(memory != NULL);
    /* Too small for the book and one block */
    CHECK(mspace_heap_create(memory, 64, "small") == NULL);
    CHECK(mspace_heap_create(NULL, HEAP_BYTES, "none") == NULL);
    /* A base that is not aligned is taken from its next 16 bytes on */
    heap = mspace_heap_create(memory + 3, HEAP_BYTES, "a name longer than the thirty-one kept");
    CHECK(heap != NULL && mspace_heap_valid(heap));
    CHECK(((size_t)heap & 15) == 0);
    CHECK(strlen(mspace_heap_name(heap)) == 31);
    CHECK((unsigned char*)heap >= memory + 3);
    mspace_heap_get_stats(heap, &stats);
    CHECK(stats.in_use == 0 && stats.capacity <= HEAP_BYTES && stats.capacity > HEAP_BYTES - 1024);
    CHECK(mspace_heap_check(heap));
    biggest = (size_t)stats.capacity - 16;
    whole = mspace_heap_alloc(heap, biggest, 0);
    CHECK(whole != NULL && mspace_heap_usable(heap, whole) == biggest);
    CHECK(mspace_heap_usable_any(whole) == biggest && mspace_heap_usable_any(NULL) == 0);
    CHECK(mspace_heap_alloc(heap, 1, 0) == NULL);
    CHECK(mspace_heap_free(heap, whole));
    CHECK(mspace_heap_alloc(heap, biggest + 1, 0) == NULL);
    CHECK(mspace_heap_alloc(heap, 16, 24) == NULL); /* not a power of two */

    for (turn = 0; turn < TURNS; turn++) {
        const int slot = (int)(next_random() % LIVE);
        const unsigned long what = next_random() % 8;
        if (live[slot] != NULL) {
            CHECK(filled(live[slot], live_size[slot], live_fill[slot]));
            CHECK(mspace_heap_usable(heap, live[slot]) >= live_size[slot]);
            if (what < 3) {
                const size_t size = (size_t)(next_random() % 6000);
                const size_t kept = size < live_size[slot] ? size : live_size[slot];
                unsigned char* const p =
                    (unsigned char*)mspace_heap_realloc(heap, live[slot], size, 0);
                if (p != NULL) {
                    CHECK(filled(p, kept, live_fill[slot]));
                    memset(p, live_fill[slot], size);
                    live[slot] = p;
                    live_size[slot] = size;
                }
            } else {
                CHECK(mspace_heap_free(heap, live[slot]));
                /* Twice is refused, and so is the middle of a block */
                CHECK(!mspace_heap_free(heap, live[slot]) || live_size[slot] == 0);
                live[slot] = NULL;
            }
        } else {
            const size_t size = (size_t)(next_random() % (what == 7 ? 40000 : 3000));
            const size_t align = what < 5 ? 0 : (size_t)16 << (next_random() % 9);
            unsigned char* const p = (unsigned char*)mspace_heap_alloc(heap, size, align);
            if (p != NULL) {
                CHECK(((size_t)p & (align ? align - 1 : 15)) == 0);
                CHECK(!mspace_heap_free(heap, p + 16) || size < 32);
                live[slot] = p;
                live_size[slot] = size;
                live_fill[slot] = (unsigned char)(turn | 1);
                memset(p, live_fill[slot], size);
            }
        }
        if ((turn & 1023) == 0) {
            CHECK(mspace_heap_check(heap));
        }
    }
    CHECK(mspace_heap_check(heap));
    mspace_heap_get_stats(heap, &stats);
    CHECK(stats.in_use != 0 && stats.max_in_use >= stats.in_use);
    for (i = 0; i < LIVE; i++) {
        if (live[i] != NULL) {
            CHECK(filled(live[i], live_size[i], live_fill[i]));
            CHECK(mspace_heap_free(heap, live[i]));
        }
    }
    CHECK(mspace_heap_check(heap));
    mspace_heap_get_stats(heap, &stats);
    CHECK(stats.in_use == 0);
    /* All of it is one block again */
    whole = mspace_heap_alloc(heap, biggest, 0);
    CHECK(whole != NULL);
    CHECK(mspace_heap_realloc(heap, whole, 100, 0) == whole);
    CHECK(mspace_heap_realloc(heap, whole, biggest, 0) == whole);
    CHECK(mspace_heap_free(heap, whole));
    /* Not blocks of this heap */
    CHECK(!mspace_heap_free(heap, memory));
    CHECK(!mspace_heap_free(heap, memory + HEAP_BYTES + 32));
    CHECK(mspace_heap_free(heap, NULL));
    CHECK(mspace_heap_usable(heap, memory) == 0);
    mspace_heap_end(heap);
    CHECK(!mspace_heap_valid(heap));
    free(memory);
    printf("mspace_heap_test: ok\n");
    return 0;
}
