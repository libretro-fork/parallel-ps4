/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* What the Direct3D 12 renderer has at an address (d3d12_lookup.h), beside looking at every one of
 * them: random ones come, change and go, and every question has the same answer. */

#include <stdio.h>
#include <string.h>

#include "video_core/renderer_d3d12/d3d12_lookup.h"

#define SPANS_MOST 64u

typedef struct plain {
    uint64_t begin, end, stencil;
    uint32_t layers, apart;
} plain_t;

static int failures;
static uint32_t seed = 1;

static void check(int ok, const char* what) {
    if (!ok && failures++ < 20) {
        printf("d3d12_lookup_test: FAILED: %s\n", what);
    }
}

static uint32_t pick(uint32_t below) {
    seed = seed * 1664525u + 1013904223u;
    return (seed >> 8) % below;
}

static void test_spans(void) {
    static d3d12_spans_t spans;
    static plain_t have[SPANS_MOST];
    uint32_t count = 0;
    uint32_t round;
    check(d3d12_spans_create(&spans, SPANS_MOST), "memory");
    for (round = 0; round < 200000; round++) {
        uint64_t begin = 0x1000u * pick(1000);
        uint64_t end = begin + 0x1000u * (1u + pick(20));
        uint32_t touching = 0;
        uint32_t first = ~0u;
        uint32_t at;
        uint32_t i;
        /* As its owner has them: by number, the last taking the place of one that goes */
        for (i = 0; i < count; i++) {
            if (have[i].begin < end && have[i].end > begin) {
                touching++;
                if (first == ~0u || have[i].begin < have[first].begin) {
                    first = i;
                }
            }
        }
        at = d3d12_spans_find(&spans, begin, end);
        check(first == ~0u ? at == spans.count : spans.numbers[at] == first, "the first there");
        for (i = at; i < spans.count && spans.begins[i] < end; i++) {
            check(have[spans.numbers[i]].begin == spans.begins[i] &&
                      have[spans.numbers[i]].end == spans.ends[i],
                  "is where it is");
            touching--;
        }
        check(touching == 0, "and all the others");
        if (first == ~0u && count < SPANS_MOST && pick(2)) {
            have[count].begin = begin;
            have[count].end = end;
            d3d12_spans_put(&spans, begin, end, count);
            count++;
        } else if (count != 0 && pick(count < SPANS_MOST / 2u ? 8u : 2u) == 0) {
            i = pick(count);
            d3d12_spans_take(&spans, have[i].begin);
            count--;
            if (i != count) {
                have[i] = have[count];
                d3d12_spans_renumber(&spans, have[i].begin, i);
            }
        }
        check(spans.count == count, "as many");
    }
    d3d12_spans_destroy(&spans);
}

static int is_at(const plain_t* it, uint64_t address) {
    const uint64_t on = address - it->begin;
    if (on == 0 || (address != 0 && it->stencil == address)) {
        return 1;
    }
    return it->layers > 1u && address > it->begin && it->apart != 0 && on % it->apart == 0 &&
           on / it->apart < it->layers;
}

static void test_places(void) {
    static d3d12_places_t places;
    static plain_t have[D3D12_PLACES_MAX];
    static uint64_t memory[D3D12_PLACES_MAX][2];
    uint32_t count = 0;
    uint32_t round;
    uint32_t found = 0;
    for (round = 0; round < 60000; round++) {
        const uint64_t base = pick(4) ? (uint64_t)0x1000000000u : (uint64_t)0;
        const uint64_t address = base + (uint64_t)0x100u * pick(600) + (pick(4) ? 0u : pick(5));
        const uint32_t what = pick(8);
        uint32_t i;
        uint32_t next;
        if (what == 0 && count < D3D12_PLACES_MAX) {
            plain_t* const it = &have[count];
            it->begin = address;
            it->layers = pick(2) ? 1u : 1u + pick(12);
            it->apart = pick(8) == 0 ? 0u : pick(2) ? 1u : 0x300u;
            it->stencil = pick(3) ? 0u : base + (uint64_t)0x100u * pick(600);
            memory[count][0] = memory[count][1] = 0;
            d3d12_places_set(&places, count, it->begin, it->layers, it->apart, it->stencil);
            d3d12_places_set_memory(&places, count, 0, 0);
            count++;
        } else if (what == 1 && count != 0) {
            i = pick(count);
            have[i].stencil = address;
            d3d12_places_set(&places, i, have[i].begin, have[i].layers, have[i].apart, address);
        } else if (what == 2 && count != 0) {
            i = pick(count);
            memory[i][0] = have[i].begin;
            memory[i][1] = memory[i][0] + 1u + pick(0x4000);
            d3d12_places_set_memory(&places, i, memory[i][0], memory[i][1] - memory[i][0]);
        } else if (what == 3 && count != 0 && pick(count > 200u ? 1u : 2u) == 0) {
            i = pick(count);
            d3d12_places_drop(&places, i, count);
            count--;
            have[i] = have[count];
            memory[i][0] = memory[count][0];
            memory[i][1] = memory[count][1];
        }
        next = d3d12_places_next(&places, count, address, 0);
        for (i = 0; i < count; i++) {
            if (is_at(&have[i], address)) {
                check(next == i, "the next at an address");
                next = d3d12_places_next(&places, count, address, i + 1u);
                found++;
            }
        }
        check(next == count, "and no more");
        next = d3d12_lookup_next(places.memory_begins, places.memory_ends, count, address,
                                 address + 0xfffu, 0);
        for (i = 0; i < count; i++) {
            if (memory[i][1] != 0 && memory[i][0] <= address + 0xfffu && memory[i][1] > address) {
                check(next == i, "the next whose memory is touched");
                next = d3d12_lookup_next(places.memory_begins, places.memory_ends, count, address,
                                         address + 0xfffu, i + 1u);
            }
        }
        check(next == count, "and no more memory");
    }
    check(found > 10000u, "enough of them were there");
}

int main(void) {
    test_spans();
    test_places();
    if (!failures) {
        printf("d3d12_lookup_test: ok\n");
    }
    return failures != 0;
}
