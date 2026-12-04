/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef SHADPS4_CORE_LIBRARIES_KERNEL_SPIN_PARK_H
#define SHADPS4_CORE_LIBRARIES_KERNEL_SPIN_PARK_H

/* A thread that waits for the GPU by sleeping for no time, over and over.
 *
 * A game may wait for something the GPU writes (the pixels of an occlusion
 * query, a label) in a loop of its own: look, sleep for nothing, look again.
 * Unreal Engine 4 on this console waits so for the queries of the frame
 * before, every frame. On the console that is a few turns. Here the GPU's
 * work is done by other threads some time after the game hands it over, and
 * the loop turns tens of thousands of times a frame: a host core kept busy
 * asking.
 *
 * What such a thread waits for comes with the GPU's progress, and that is an
 * event to wait on. But a sleep for nothing is also how a thread waits a
 * moment for another of the game's (a lock held briefly), and that one must
 * not be held up. So a thread is only parked once it has shown what it is:
 * - while the GPU has work in hand that needs nothing from the game (else it
 *   is never parked: nothing would wake it);
 * - after SPIN_PARK_AFTER sleeps in a row with no progress in between: then
 *   it is taken as waiting on the GPU, and from there on is parked at the
 *   first sleep that finds no progress since its last;
 * - until it stays away: SPIN_PARK_AWAY submissions with no sleep of its.
 *
 * Parked, it sleeps until the progress count moves or the GPU has no work
 * left. One state per thread; nothing shared. */

#include <stdint.h>

#include <retro_inline.h>

#define SPIN_PARK_AFTER 4096u
#define SPIN_PARK_AWAY 32u

typedef struct spin_park {
    uint32_t mark;      /* the progress count at the last sleep */
    uint32_t submitted; /* the submissions' count at the last sleep */
    uint32_t spins;     /* sleeps in a row with no progress */
    uint8_t waiting;    /* taken as waiting on the GPU */
} spin_park_t;

/* A sleep for nothing. @busy: the GPU has work in hand that needs nothing
 * from the game; @progress: a count that moves as that work gets done;
 * @submitted: the submissions made so far (both wrap). Returns nonzero when
 * the thread is to wait for @progress to move from s->mark. */
static INLINE int spin_park_sleep(spin_park_t* s, int busy, uint32_t progress,
                                  uint32_t submitted) {
    const uint32_t away = submitted - s->submitted;
    s->submitted = submitted;
    if (!busy) {
        s->mark = progress;
        s->spins = 0;
        return 0;
    }
    if (away >= SPIN_PARK_AWAY) {
        s->waiting = 0;
        s->spins = 0;
    }
    if (progress != s->mark) {
        s->mark = progress;
        s->spins = 0;
        return 0;
    }
    if (s->waiting) {
        return 1;
    }
    if (++s->spins < SPIN_PARK_AFTER) {
        return 0;
    }
    s->waiting = 1;
    return 1;
}

#endif
