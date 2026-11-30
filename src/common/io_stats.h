/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef SHADPS4_COMMON_IO_STATS_H
#define SHADPS4_COMMON_IO_STATS_H

/* What the game read from its files in a frame, for the frame notes: how
 * many reads were done and how much they read, and of its asynchronous reads
 * (sceKernelAio) how many frames the longest waited from being asked for to
 * being done, and how many are asked for and not yet done. Counted from any
 * thread with atomics; taken and started again once a frame by the thread
 * that records (io_stats_flip). No lock. */

#include <stdint.h>

#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* A read done, of @bytes, whatever asked for it */
void io_stats_read(uint64_t bytes);

/* @count asynchronous reads asked for: the frame they were asked in, for
 * io_stats_done */
unsigned io_stats_asked(unsigned count);

/* @count asynchronous reads asked for in frame @asked done (or failed) */
void io_stats_done(unsigned asked, unsigned count);

/* The frame's counts, started again for the next: reads done |
 * asynchronous reads asked << 32, kilobytes read, the longest wait in frames
 * of an asynchronous read done in the frame | asynchronous reads asked and not
 * yet done << 32 */
void io_stats_flip(uint64_t out[3]);

RETRO_END_DECLS

#endif
