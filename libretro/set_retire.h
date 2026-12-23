/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* When a set of shared images may be let go of, after the emulator has made another
 * (gpu_frames.cpp): once the frontend has shown one of the new set and has since gone round
 * all the frames it keeps in flight, so that its GPU is done with the last that drew from the
 * old. Told by the frontend's own count of them (its sync index) and not by the pictures it
 * was given: fast-forwarding it leaves out most of those, and a set counted out by them was
 * destroyed while the GPU still drew from it. One thread's. */

#ifndef SHADPS4_LIBRETRO_SET_RETIRE_H
#define SHADPS4_LIBRETRO_SET_RETIRE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Which set the picture just given to the frontend is of */
#define SET_RETIRE_SHOWN_NONE 0 /* none: it goes on with the one before */
#define SET_RETIRE_SHOWN_OLD 1
#define SET_RETIRE_SHOWN_NEW 2

typedef struct set_retire {
    int counting;        /* one of the new set is what the frontend draws from */
    uint32_t sync_index; /* as last seen */
    uint32_t rounds_left;
} set_retire_t;

/* A set is no longer the one in use */
void set_retire_begin(set_retire_t* retire);

/* A picture was given to a frontend at @sync_index, which keeps @in_flight frames in flight.
 * Returns 1 when the old set may go. */
int set_retire_shown(set_retire_t* retire, int shown, uint32_t sync_index, uint32_t in_flight);

#ifdef __cplusplus
}
#endif

#endif
