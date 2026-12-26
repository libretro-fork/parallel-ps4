/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* What the GPU was told to write into the game's memory, and has not yet: where, and by which of
 * its ticks. Before the CPU goes on in such a place it has to wait for it, or what it writes there
 * would be landed on afterwards.
 *
 * The GPU's thread begins them. Any thread looks, and any thread ends one. */

#ifndef SHADPS4_VIDEO_CORE_BUFFER_CACHE_LANDINGS_H
#define SHADPS4_VIDEO_CORE_BUFFER_CACHE_LANDINGS_H

#include <boolean.h>
#include <retro_atomic.h>
#include <retro_common_api.h>
#include <rthreads/retro_eventcount.h>
#include <stdint.h>

#include "video_core/buffer_cache/copy_list.h"

RETRO_BEGIN_DECLS

#define LANDINGS_ROOM 64

typedef struct landing {
    retro_atomic_int_t is_live;
    /* Read by any thread while it is live, and possibly just after: atomic, so that a look at one
     * that is being used again is at worst a wait for nothing */
    retro_atomic_size_t first_address;
    retro_atomic_size_t end_address;
    uint64_t gpu_tick;
    /* What it copies, for the one that began it: its room is kept from landing to landing */
    copy_list_t copies;
} landing_t;

typedef struct landings {
    landing_t slots[LANDINGS_ROOM];
    retro_atomic_int_t live_count;
    retro_eventcount_t ended;
} landings_t;

bool landings_init(landings_t* landings);
void landings_free(landings_t* landings);

/* Returns the slot, -1 when all are taken */
int landings_begin(landings_t* landings, uint64_t address, uint64_t size, uint64_t gpu_tick);
/* It is in the game's memory. @slot may be -1, for none. */
void landings_end(landings_t* landings, int slot);

int landings_live(const landings_t* landings);
/* The first from slot @from on that lands in [@address, @address + @size), -1 for none */
int landings_find(const landings_t* landings, uint64_t address, uint64_t size, int from);
int landings_is_live(const landings_t* landings, int slot);
/* Waits until it has ended. For the GPU's thread, when what ends it is another's to do. */
void landings_wait(landings_t* landings, int slot);

RETRO_END_DECLS

#endif
