/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* When a set of shared images is let go of (libretro/set_retire.c), against a model of a
 * frontend: it draws some of the pictures it is given and leaves out the others, as a
 * fast-forwarding one does, and its GPU finishes a frame only when its place in the ring comes
 * round again. The old set must never go while a frame that draws from it is unfinished, and
 * must go in the end. */

#include <stdio.h>
#include <string.h>

#include "set_retire.h"

static int failures = 0;
#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            printf("FAIL line %d: %s\n", __LINE__, #cond);                                         \
            ++failures;                                                                            \
        }                                                                                          \
    } while (0)

static uint32_t seed = 99;
static uint32_t rnd(void) {
    seed = seed * 1664525u + 1013904223u;
    return seed >> 8;
}

#define MAX_FLIGHT 8

/* Returns after how many pictures the old set went; 0 if never */
static unsigned run(uint32_t in_flight, unsigned skip, int late_old) {
    int drawn_from[MAX_FLIGHT]; /* the set each frame in the ring draws from */
    uint32_t index = rnd() % in_flight;
    set_retire_t retire;
    unsigned picture, i;
    int current = SET_RETIRE_SHOWN_OLD;
    for (i = 0; i < MAX_FLIGHT; i++)
        drawn_from[i] = i < in_flight ? SET_RETIRE_SHOWN_OLD : SET_RETIRE_SHOWN_NONE;
    set_retire_begin(&retire);
    for (picture = 1; picture < 20000; picture++) {
        const uint32_t pick = rnd() % 4;
        int shown = pick == 0 ? SET_RETIRE_SHOWN_NONE : SET_RETIRE_SHOWN_NEW;
        /* The frames of the old set the emulator had begun come first, or among the new */
        if (picture < 20 && (picture < 5 || (late_old && pick == 1)))
            shown = pick == 0 ? SET_RETIRE_SHOWN_NONE : SET_RETIRE_SHOWN_OLD;
        if (shown != SET_RETIRE_SHOWN_NONE)
            current = shown;
        if (skip == 0 || rnd() % (skip + 1) == 0) {
            drawn_from[index] = current;
            index = (index + 1) % in_flight;
            /* The frontend waits for the frame that had this place */
            drawn_from[index] = SET_RETIRE_SHOWN_NONE;
        }
        if (set_retire_shown(&retire, shown, index, in_flight)) {
            for (i = 0; i < in_flight; i++)
                CHECK(drawn_from[i] != SET_RETIRE_SHOWN_OLD);
            CHECK(current == SET_RETIRE_SHOWN_NEW);
            return picture;
        }
    }
    return 0;
}

int main(void) {
    static const unsigned skips[] = {0, 1, 3, 9, 40};
    set_retire_t retire;
    uint32_t in_flight;
    unsigned s, round, i;
    for (in_flight = 1; in_flight <= MAX_FLIGHT; in_flight++)
        for (s = 0; s < sizeof(skips) / sizeof(skips[0]); s++)
            for (round = 0; round < 200; round++)
                /* With one frame in flight a picture left out cannot be told from one drawn */
                if (in_flight > 1 || skips[s] == 0)
                    CHECK(run(in_flight, skips[s], (int)(round & 1)) != 0);
    /* Nothing is drawn: nothing goes, however many pictures come */
    set_retire_begin(&retire);
    for (i = 0; i < 1000; i++)
        CHECK(!set_retire_shown(&retire, SET_RETIRE_SHOWN_NEW, 1, 3));
    /* None of the new set was shown: the frontend still draws from the old */
    set_retire_begin(&retire);
    for (i = 0; i < 1000; i++)
        CHECK(!set_retire_shown(&retire, SET_RETIRE_SHOWN_NONE, i % 3, 3));
    if (failures) {
        printf("set_retire_test: %d failed\n", failures);
        return 1;
    }
    printf("set_retire_test: ok\n");
    return 0;
}
