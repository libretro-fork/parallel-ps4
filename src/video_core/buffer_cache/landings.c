/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <string.h>

#include "video_core/buffer_cache/landings.h"

/* What most have, at the start */
#define LANDINGS_COPIES_ROOM 64u

bool landings_init(landings_t* landings) {
    int i;
    bool is_made = true;
    memset(landings, 0, sizeof(*landings));
    retro_atomic_int_init(&landings->live_count, 0);
    for (i = 0; i < LANDINGS_ROOM; i++) {
        landing_t* const slot = &landings->slots[i];
        retro_atomic_int_init(&slot->is_live, 0);
        retro_atomic_size_init(&slot->first_address, 0);
        retro_atomic_size_init(&slot->end_address, 0);
        is_made = copy_list_init(&slot->copies, LANDINGS_COPIES_ROOM) && is_made;
    }
    retro_eventcount_init(&landings->ended);
    return is_made;
}

void landings_free(landings_t* landings) {
    int i;
    for (i = 0; i < LANDINGS_ROOM; i++) {
        copy_list_free(&landings->slots[i].copies);
    }
    retro_eventcount_free(&landings->ended);
}

int landings_begin(landings_t* landings, uint64_t address, uint64_t size, uint64_t gpu_tick) {
    int i;
    for (i = 0; i < LANDINGS_ROOM; i++) {
        landing_t* const slot = &landings->slots[i];
        if (retro_atomic_load_acquire_int(&slot->is_live)) {
            continue;
        }
        retro_atomic_store_relaxed_size(&slot->first_address, (size_t)address);
        retro_atomic_store_relaxed_size(&slot->end_address, (size_t)(address + size));
        slot->gpu_tick = gpu_tick;
        copy_list_clear(&slot->copies);
        retro_atomic_fetch_add_int(&landings->live_count, 1);
        retro_atomic_store_release_int(&slot->is_live, 1);
        return i;
    }
    return -1;
}

void landings_end(landings_t* landings, int slot) {
    if (slot < 0) {
        return;
    }
    retro_atomic_store_release_int(&landings->slots[slot].is_live, 0);
    retro_atomic_fetch_add_int(&landings->live_count, -1);
    retro_eventcount_notify(&landings->ended);
}

int landings_live(const landings_t* landings) {
    return retro_atomic_load_acquire_int((retro_atomic_int_t*)&landings->live_count);
}

int landings_is_live(const landings_t* landings, int slot) {
    return retro_atomic_load_acquire_int((retro_atomic_int_t*)&landings->slots[slot].is_live);
}

int landings_find(const landings_t* landings, uint64_t address, uint64_t size, int from) {
    const uint64_t end = size > ~(uint64_t)0 - address ? ~(uint64_t)0 : address + size;
    if (landings_live(landings) == 0) {
        return -1;
    }
    for (; from < LANDINGS_ROOM; from++) {
        landing_t* const slot = (landing_t*)&landings->slots[from];
        if (landings_is_live(landings, from) &&
            retro_atomic_load_relaxed_size(&slot->first_address) < end &&
            retro_atomic_load_relaxed_size(&slot->end_address) > address) {
            return from;
        }
    }
    return -1;
}

void landings_wait(landings_t* landings, int slot) {
    while (landings_is_live(landings, slot)) {
        const int key = retro_eventcount_prepare_wait(&landings->ended);
        if (!landings_is_live(landings, slot)) {
            retro_eventcount_cancel_wait(&landings->ended);
            return;
        }
        retro_eventcount_commit_wait(&landings->ended, key);
    }
}
