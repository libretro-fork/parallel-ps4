/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* When a thread that sleeps for nothing over and over is parked on the GPU's progress */

#include <stdio.h>
#include <string.h>

#include "core/libraries/kernel/spin_park.h"

static int failures;

static void check(int got, int want, const char* what) {
    if (got != want) {
        printf("spin_park_test: %s: got %d, want %d\n", what, got, want);
        failures++;
    }
}

int main(void) {
    spin_park_t s;
    unsigned i;
    int parked;

    /* The GPU with nothing in hand: never parked, however long it spins */
    memset(&s, 0, sizeof(s));
    parked = 0;
    for (i = 0; i < SPIN_PARK_AFTER * 4; i++) {
        parked |= spin_park_sleep(&s, 0, 7, 3);
    }
    check(parked, 0, "idle GPU");

    /* Busy, no progress: parked at the SPIN_PARK_AFTER-th sleep and not before */
    memset(&s, 0, sizeof(s));
    check(spin_park_sleep(&s, 1, 7, 3), 0, "first sleep takes the mark");
    parked = 0;
    for (i = 0; i < SPIN_PARK_AFTER - 1; i++) {
        parked |= spin_park_sleep(&s, 1, 7, 3);
    }
    check(parked, 0, "before the threshold");
    check(spin_park_sleep(&s, 1, 7, 3), 1, "at the threshold");
    /* Woken by progress: one look for nothing, then parked at once */
    check(spin_park_sleep(&s, 1, 8, 3), 0, "after progress");
    check(spin_park_sleep(&s, 1, 8, 3), 1, "no progress since: parked at once");
    check(spin_park_sleep(&s, 1, 9, 4), 0, "progress again");
    /* The GPU done: not parked, and still known as a waiter when it is busy again */
    check(spin_park_sleep(&s, 0, 9, 4), 0, "GPU done");
    check(spin_park_sleep(&s, 1, 9, 5), 1, "busy again, no progress");
    /* Away for long: has to show itself again */
    check(spin_park_sleep(&s, 1, 9, 5 + SPIN_PARK_AWAY), 0, "back after staying away");
    parked = 0;
    for (i = 0; i < SPIN_PARK_AFTER - 2; i++) {
        parked |= spin_park_sleep(&s, 1, 9, 5 + SPIN_PARK_AWAY);
    }
    check(parked, 0, "counted from the start again");
    check(spin_park_sleep(&s, 1, 9, 5 + SPIN_PARK_AWAY), 1, "and parked at the threshold");

    /* Progress in between keeps a brief spinner from ever being parked */
    memset(&s, 0, sizeof(s));
    parked = 0;
    for (i = 0; i < SPIN_PARK_AFTER * 4; i++) {
        parked |= spin_park_sleep(&s, 1, i / 100, 3);
    }
    check(parked, 0, "progress every hundred sleeps");

    /* The counts wrap */
    memset(&s, 0, sizeof(s));
    s.submitted = 0xfffffff0u;
    s.mark = 0xffffffffu;
    s.waiting = 1;
    check(spin_park_sleep(&s, 1, 0xffffffffu, 2), 1, "submissions wrapped, not away");
    check(spin_park_sleep(&s, 1, 0, 2), 0, "progress wrapped");

    if (failures) {
        return 1;
    }
    printf("spin_park_test: ok\n");
    return 0;
}
