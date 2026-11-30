/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <retro_atomic.h>

#include "common/io_stats.h"

static retro_atomic_int_t frame_no;
static retro_atomic_int_t reads_now, asked_now, kb_now, longest_now, open_reads;

void io_stats_read(uint64_t bytes) {
    retro_atomic_fetch_add_int(&reads_now, 1);
    retro_atomic_fetch_add_int(&kb_now, (int)((bytes + 1023u) >> 10));
}

unsigned io_stats_asked(unsigned count) {
    retro_atomic_fetch_add_int(&asked_now, (int)count);
    retro_atomic_fetch_add_int(&open_reads, (int)count);
    return (unsigned)retro_atomic_load_acquire_int(&frame_no);
}

void io_stats_done(unsigned asked, unsigned count) {
    const int waited = (int)((unsigned)retro_atomic_load_acquire_int(&frame_no) - asked);
    int longest = retro_atomic_load_acquire_int(&longest_now);
    retro_atomic_fetch_add_int(&open_reads, -(int)count);
    /* The longest: raised, unless another thread raised it further meanwhile */
    while (waited > longest && !retro_atomic_cas_int(&longest_now, longest, waited))
        longest = retro_atomic_load_acquire_int(&longest_now);
}

void io_stats_flip(uint64_t out[3]) {
    /* Each taken and started again at once: a count added meanwhile is in this frame's or
     * the next's, never lost */
    const int reads = retro_atomic_exchange_int(&reads_now, 0);
    const int asked = retro_atomic_exchange_int(&asked_now, 0);
    const int kb = retro_atomic_exchange_int(&kb_now, 0);
    const int longest = retro_atomic_exchange_int(&longest_now, 0);
    retro_atomic_fetch_add_int(&frame_no, 1);
    out[0] = (uint64_t)(unsigned)reads | (uint64_t)(unsigned)asked << 32;
    out[1] = (uint64_t)(unsigned)kb;
    out[2] = (uint64_t)(unsigned)longest |
             (uint64_t)(unsigned)retro_atomic_load_acquire_int(&open_reads) << 32;
}
