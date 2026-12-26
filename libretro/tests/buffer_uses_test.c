/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* What was read and written since the last barrier (buffer_uses.c), against a byte for every place;
 * and what more ranges than there is room for come to. */

#include <stdio.h>
#include <string.h>

#include "video_core/renderer_vulkan/buffer_uses.h"

#define SPACES 3u
#define PLACES 400u

static buffer_uses_t uses;
static uint8_t was_read[SPACES][PLACES + 64];
static uint8_t was_written[SPACES][PLACES + 64];
static unsigned seed = 11;
static int failures = 0;

static uint32_t pick(uint32_t n) {
    seed = seed * 1103515245u + 12345u;
    return (seed >> 12) % n;
}

static void check(int is_right, const char* what) {
    if (!is_right) {
        printf("FAIL %s\n", what);
        ++failures;
    }
}

static int is_sorted(const buffer_uses_set_t* set) {
    uint32_t i;
    for (i = 0; i < set->range_count; i++) {
        const buffer_uses_range_t* const r = &set->ranges[i];
        if (r->begin >= r->end ||
            (i && (r[-1].space > r->space || (r[-1].space == r->space && r[-1].end >= r->begin)))) {
            return 0;
        }
    }
    return 1;
}

int main(void) {
    static const uint64_t spaces[SPACES] = {BUFFER_USES_GAME, 77, (uint64_t)1 << 47};
    /* Up to the last address, too */
    static const uint64_t bases[SPACES] = {(uint64_t)0xFF << 32, 0, UINT64_MAX - PLACES - 64};
    uint32_t round, step, i, wrong = 0;
    for (round = 0; round < 3000; round++) {
        const uint32_t steps = 1 + pick(60);
        buffer_uses_clear(&uses);
        memset(was_read, 0, sizeof(was_read));
        memset(was_written, 0, sizeof(was_written));
        for (step = 0; step < steps; step++) {
            const uint32_t space = pick(SPACES), place = pick(PLACES);
            const uint32_t size = pick(4) ? pick(9) : pick(64);
            const uint32_t how = 1 + pick(3), ask = pick(PLACES), asked = pick(20);
            const uint32_t in = pick(SPACES), is_write = pick(2);
            int want = 0;
            buffer_uses_add(&uses, spaces[space], bases[space] + place, size, how & 1u, how & 2u);
            for (i = 0; i < size; i++) {
                was_read[space][place + i] |= how & 1u;
                was_written[space][place + i] |= how >> 1;
            }
            for (i = 0; i < asked; i++) {
                want |= was_written[in][ask + i] || (is_write && was_read[in][ask + i]);
            }
            wrong +=
                want != buffer_uses_has(&uses, spaces[in], bases[in] + ask, asked, (int)is_write);
        }
        for (i = 0; i < SPACES * sizeof(was_written[0]) && !((const uint8_t*)was_written)[i]; i++) {
        }
        wrong += buffer_uses_any_written(&uses) != (i < SPACES * sizeof(was_written[0]));
        wrong += !is_sorted(&uses.read) || !is_sorted(&uses.written);
    }
    check(wrong == 0, "what was used is what was said to be");

    buffer_uses_clear(&uses);
    for (i = 0; i < BUFFER_USES_ROOM; i++) {
        buffer_uses_add(&uses, 0, (uint64_t)i * 16, 8, 1, 0);
    }
    check(!buffer_uses_has(&uses, 0, 8, 8, 1) && buffer_uses_has(&uses, 0, 16, 1, 1),
          "as many ranges as there is room for");
    buffer_uses_add(&uses, 0, 4, 20, 1, 0);
    check(uses.read.range_count == BUFFER_USES_ROOM - 1 && !uses.read.is_full, "two made one");
    buffer_uses_add(&uses, 5, 0, 8, 1, 0);
    buffer_uses_add(&uses, 6, 0, 8, 1, 0);
    check(buffer_uses_has(&uses, 9, 0, 1, 1) && !buffer_uses_has(&uses, 9, 0, 1, 0),
          "with more, all counts as read, and as written it does not");
    check(!buffer_uses_has(&uses, 9, 0, 0, 1), "nothing is not used");
    buffer_uses_clear(&uses);
    check(!buffer_uses_has(&uses, 0, 16, 1, 1), "and after a barrier nothing does");
    if (!failures) {
        printf("buffer_uses: all passed\n");
    }
    return failures != 0;
}
