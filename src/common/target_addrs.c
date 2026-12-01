/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <string.h>

#include "common/target_addrs.h"

void target_addrs_init(target_addrs_t* t) {
    memset(t, 0, sizeof(*t));
}

static unsigned target_addrs_set(uint64_t addr) {
    /* Targets are 256-byte aligned at least */
    uint64_t h = (addr >> 8) * 0x9E3779B97F4A7C15ull;
    return (unsigned)(h >> 56) & (TARGET_ADDRS_SETS - 1);
}

/* The way holding @addr in its set, or the one to put it in (a free one, else the one
 * drawn into longest ago), *@found saying which */
static unsigned target_addrs_way(const target_addrs_t* t, unsigned set, uint64_t addr,
                                 int* found) {
    unsigned way, pick = 0;
    for (way = 0; way < TARGET_ADDRS_WAYS; way++) {
        if (t->addr[set][way] == addr) {
            *found = 1;
            return way;
        }
    }
    *found = 0;
    for (way = 0; way < TARGET_ADDRS_WAYS; way++) {
        if (t->addr[set][way] == 0)
            return way;
        if (t->frames[set][way].drawn < t->frames[set][pick].drawn)
            pick = way;
    }
    return pick;
}

static target_frames_t* target_addrs_entry(target_addrs_t* t, uint64_t addr) {
    const unsigned set = target_addrs_set(addr);
    int found = 0;
    const unsigned way = target_addrs_way(t, set, addr, &found);
    if (!found) {
        t->addr[set][way] = addr;
        t->frames[set][way].drawn = 0;
        t->frames[set][way].before = 0;
    }
    return &t->frames[set][way];
}

void target_addrs_draw(target_addrs_t* t, uint64_t addr, uint32_t frame) {
    target_frames_draw(target_addrs_entry(t, addr), frame);
}

int target_addrs_recurring_draw(target_addrs_t* t, uint64_t addr, uint32_t frame) {
    target_frames_t* const f = target_addrs_entry(t, addr);
    const int recurring = target_frames_recurring(f, frame);
    target_frames_draw(f, frame);
    return recurring;
}
