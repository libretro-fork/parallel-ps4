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

/* The game's memory, as the test has it: @split bytes at a time, none in [gone, gone_end) */
typedef struct {
    const uint8_t* memory;
    uint64_t base, split, gone, gone_end;
    unsigned calls;
} source_t;

static const void* read_from(void* ctx, uint64_t address, uint64_t size, uint64_t* run) {
    source_t* const s = (source_t*)ctx;
    const uint64_t at = address - s->base;
    uint64_t end = s->split ? (at / s->split + 1) * s->split : at + size;
    const int gone = at >= s->gone && at < s->gone_end;
    if (gone && end > s->gone_end)
        end = s->gone_end;
    if (!gone && at < s->gone && end > s->gone)
        end = s->gone;
    *run = end - at < size ? end - at : size;
    s->calls++;
    /* Memory that is gone is never pointed to: a read of it would be seen by the sanitizer */
    return gone ? NULL : s->memory + at;
}

static int range_of(index_range_t* ranges, uint64_t address, const void* indices, uint32_t count,
                    int is_32bit, uint32_t* low, uint32_t* vertices) {
    source_t s;
    memset(&s, 0, sizeof(s));
    s.memory = (const uint8_t*)indices;
    s.base = address;
    /* Whole, or in runs as long as a page of the test's */
    s.split = (address >> 12) & 1 ? 64 : 0;
    return index_range_of(ranges, read_from, &s, address, count, is_32bit, low, vertices);
}

/* A game that lets go of the memory its indices are in while the draw is on its way */
static void test_gone(void) {
    static uint32_t wide[256];
    static uint16_t narrow[256];
    index_range_t ranges;
    source_t s;
    uint32_t low, vertices, i;
    for (i = 0; i < 256; i++) {
        wide[i] = 1000 + i;
        narrow[i] = (uint16_t)(500 + i);
    }
    CHECK(index_range_create(&ranges, 64));
    memset(&s, 0, sizeof(s));
    s.memory = (const uint8_t*)wide;
    s.split = 128;
    /* All of it */
    s.base = 0x1000;
    s.gone_end = sizeof(wide);
    CHECK(index_range_of(&ranges, read_from, &s, s.base, 256, 1, &low, &vertices));
    CHECK(low == 0 && vertices == 1);
    CHECK(s.calls == sizeof(wide) / 128);
    /* The middle: nought there, the rest as it is */
    s.base = 0x2000;
    s.gone = 256;
    s.gone_end = 512;
    CHECK(index_range_of(&ranges, read_from, &s, s.base, 256, 1, &low, &vertices));
    CHECK(low == 0 && vertices == 1256);
    /* None of it, in runs */
    s.base = 0x3000;
    s.gone = s.gone_end = 0;
    CHECK(index_range_of(&ranges, read_from, &s, s.base, 256, 1, &low, &vertices));
    CHECK(low == 1000 && vertices == 256);
    /* Runs that cut an index in two end, and read nothing beside the memory */
    s.memory = (const uint8_t*)narrow;
    s.base = 0x4000;
    s.split = 33;
    CHECK(index_range_of(&ranges, read_from, &s, s.base, 256, 0, &low, &vertices));
    CHECK(low == 0 && vertices == 756);
    index_range_destroy(&ranges);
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
        found = range_of(&ranges, 0x10000u + round * 4096u,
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
    CHECK(range_of(&ranges, 0x100, narrow, 3, 0, &low, &vertices) && low == 10 &&
          vertices == 11);
    narrow[1] = 90;
    CHECK(range_of(&ranges, 0x100, narrow, 3, 0, &low, &vertices) && vertices == 11);
    CHECK(ranges.read == 1);
    CHECK(range_of(&ranges, 0x100, narrow, 2, 0, &low, &vertices) && vertices == 81);
    CHECK(ranges.read == 2);
    CHECK(range_of(&ranges, 0x100, narrow, 3, 0, &low, &vertices));
    ranges.read = 0;
    for (i = 0; i < INDEX_RANGE_FRAMES; i++)
        index_range_frame(&ranges);
    /* The game wrote others there since: read again now */
    CHECK(range_of(&ranges, 0x100, narrow, 3, 0, &low, &vertices) && low == 10 &&
          vertices == 81);
    CHECK(ranges.read == 1);
    /* No indices, or only the one that restarts */
    CHECK(!range_of(&ranges, 0x200, narrow, 0, 0, &low, &vertices));
    narrow[0] = 0xffff;
    CHECK(!range_of(&ranges, 0x300, narrow, 1, 0, &low, &vertices) && vertices == 0);
    CHECK(!range_of(&ranges, 0x300, narrow, 1, 0, &low, &vertices));
    index_range_destroy(&ranges);
    test_gone();
    if (failures) {
        printf("index_range_test: %d failed\n", failures);
        return 1;
    }
    printf("index_range_test: ok\n");
    return 0;
}
