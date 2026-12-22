/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The vertices a draw's indices reach (video_core/amdgpu/index_range.c): against a plain loop
 * over random indices of both sizes with strips' restarts among them, what is kept, for how
 * long, and what is never taken for another draw's. */

#include <stdio.h>
#include <string.h>

#include "video_core/amdgpu/index_range.h"

static int failures = 0;
#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            printf("FAIL line %d: %s\n", __LINE__, #cond);                                         \
            ++failures;                                                                            \
        }                                                                                          \
    } while (0)

static uint32_t seed = 12345;
static uint32_t rnd(void) {
    seed = seed * 1664525u + 1013904223u;
    return seed >> 8;
}

int main(void) {
    static uint16_t narrow[1000];
    static uint32_t wide[1000];
    index_range_t ranges;
    uint32_t low, vertices, round, i;

    CHECK(!index_range_create(&ranges, 3));
    CHECK(index_range_create(&ranges, 64));
    for (round = 0; round < 2000; round++) {
        const uint32_t count = 1 + rnd() % 1000;
        const uint32_t from = rnd() % 60000, span = 1 + rnd() % 5000;
        const int is_32bit = (int)(rnd() & 1);
        const int restarts = (int)(rnd() & 1);
        uint32_t lowest = 0xffffffffu, highest = 0;
        int any = 0, found;
        for (i = 0; i < count; i++) {
            uint32_t index = is_32bit ? from * 100 + rnd() % span : (from + rnd() % span) % 65535u;
            if (restarts && rnd() % 7 == 0)
                index = is_32bit ? 0xffffffffu : 0xffffu;
            else {
                any = 1;
                lowest = index < lowest ? index : lowest;
                highest = index > highest ? index : highest;
            }
            narrow[i] = (uint16_t)index;
            wide[i] = index;
        }
        /* Every round at a place of its own: nothing kept is another's */
        found = index_range_of(&ranges, 0x10000u + round * 4096u,
                               is_32bit ? (const void*)wide : (const void*)narrow, count, is_32bit,
                               &low, &vertices);
        CHECK(found == any);
        if (any)
            CHECK(low == lowest && vertices == highest - lowest + 1);
        else
            CHECK(vertices == 0);
    }

    /* Kept while it is young, by its place, its length and its indices' size */
    narrow[0] = 10;
    narrow[1] = 20;
    narrow[2] = 12;
    ranges.read = 0;
    CHECK(index_range_of(&ranges, 0x100, narrow, 3, 0, &low, &vertices) && low == 10 &&
          vertices == 11);
    narrow[1] = 90;
    CHECK(index_range_of(&ranges, 0x100, narrow, 3, 0, &low, &vertices) && vertices == 11);
    CHECK(ranges.read == 1);
    CHECK(index_range_of(&ranges, 0x100, narrow, 2, 0, &low, &vertices) && vertices == 81);
    CHECK(ranges.read == 2);
    CHECK(index_range_of(&ranges, 0x100, narrow, 3, 0, &low, &vertices));
    ranges.read = 0;
    for (i = 0; i < INDEX_RANGE_FRAMES; i++)
        index_range_frame(&ranges);
    /* The game wrote others there since: read again now */
    CHECK(index_range_of(&ranges, 0x100, narrow, 3, 0, &low, &vertices) && low == 10 &&
          vertices == 81);
    CHECK(ranges.read == 1);
    /* No indices, or only the one that restarts */
    CHECK(!index_range_of(&ranges, 0x200, narrow, 0, 0, &low, &vertices));
    narrow[0] = 0xffff;
    CHECK(!index_range_of(&ranges, 0x300, narrow, 1, 0, &low, &vertices) && vertices == 0);
    CHECK(!index_range_of(&ranges, 0x300, narrow, 1, 0, &low, &vertices));
    index_range_destroy(&ranges);
    if (failures) {
        printf("index_range_test: %d failed\n", failures);
        return 1;
    }
    printf("index_range_test: ok\n");
    return 0;
}
