/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* vertex_ranges.h over random attributes: each is wholly in the range it is said to be in, no
 * range touches another, and none has a byte that is no attribute's */

#include <stdio.h>
#include <string.h>

#include "video_core/amdgpu/vertex_ranges.h"

#define BYTES 400u
#define BASE ((uint64_t)9 << 32)

static uint32_t test_state = 2463534242u;

static uint32_t pick(uint32_t below) {
    test_state ^= test_state << 13;
    test_state ^= test_state >> 17;
    test_state ^= test_state << 5;
    return test_state % below;
}

int main(void) {
    uint32_t round;
    uint32_t wrong = 0;
    for (round = 0; round < 200000u; round++) {
        uint64_t addresses[VERTEX_RANGES_MAX];
        uint32_t sizes[VERTEX_RANGES_MAX];
        unsigned char used[BYTES + 2u];
        vertex_ranges_t made;
        const uint32_t count = pick(pick(8) ? 6u : VERTEX_RANGES_MAX + 1u);
        uint32_t i, j;
        uint32_t ranges = 0;
        memset(used, 0, sizeof(used));
        for (i = 0; i < count; i++) {
            const uint32_t at = 1u + pick(BYTES - 60u);
            sizes[i] = pick(9) ? 1u + pick(59) : 0u;
            addresses[i] = pick(9) ? BASE + at : 0u;
            for (j = 0; addresses[i] && j < sizes[i]; j++) {
                used[at + j] = 1;
            }
        }
        vertex_ranges_make(&made, addresses, sizes, count);
        for (i = 1; i < BYTES; i++) {
            if (used[i] && !used[i - 1u]) {
                wrong += ranges >= made.range_count || made.ranges[ranges].begin != BASE + i;
            }
            if (!used[i] && used[i - 1u]) {
                wrong += ranges >= made.range_count || made.ranges[ranges].end != BASE + i;
                ranges++;
            }
        }
        wrong += ranges != made.range_count;
        for (i = 0; i < count; i++) {
            const uint32_t in = made.range_of[i];
            if (addresses[i] == 0 || sizes[i] == 0) {
                wrong += in != VERTEX_RANGES_NONE;
            } else {
                wrong += in >= made.range_count || addresses[i] < made.ranges[in].begin ||
                         addresses[i] + sizes[i] > made.ranges[in].end;
            }
        }
        if (wrong) {
            printf("vertex_ranges_test: FAILED in round %u\n", round);
            return 1;
        }
    }
    printf("vertex_ranges_test: all passed\n");
    return 0;
}
