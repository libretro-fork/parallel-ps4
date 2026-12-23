/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project */
/* SPDX-License-Identifier: GPL-2.0-or-later */

#include "video_core/texture_cache/evictions.h"

#include <stddef.h>

static eviction_t* evictions_find(evictions_t* evictions, uint64_t uid) {
    int i;
    if (evictions->num_live == 0) {
        return NULL;
    }
    for (i = 0; i < EVICTIONS_MAX; i++) {
        eviction_t* const entry = &evictions->entries[i];
        if (entry->stage != EVICTION_FREE && entry->eviction_uid == uid) {
            return entry;
        }
    }
    return NULL;
}

int evictions_has(const evictions_t* evictions, uint64_t uid) {
    return evictions_find((evictions_t*)evictions, uid) != NULL;
}

int evictions_begin(evictions_t* evictions, uint32_t image_index, uint64_t uid, uint64_t used_at,
                    uint64_t memory_size, eviction_stage_t stage) {
    int i;
    if (evictions->num_live == EVICTIONS_MAX || evictions_has(evictions, uid)) {
        return 0;
    }
    for (i = 0; i < EVICTIONS_MAX; i++) {
        eviction_t* const entry = &evictions->entries[i];
        if (entry->stage == EVICTION_FREE) {
            entry->eviction_uid = uid;
            entry->used_at = used_at;
            entry->memory_size = memory_size;
            entry->image_index = image_index;
            entry->stage = stage;
            entry->is_landed = 0;
            evictions->memory_size += memory_size;
            evictions->num_live++;
            return 1;
        }
    }
    return 0;
}

void evictions_landed(evictions_t* evictions, uint64_t uid) {
    eviction_t* const entry = evictions_find(evictions, uid);
    if (entry) {
        entry->is_landed = 1;
    }
}

eviction_step_t evictions_step(const eviction_t* entry, const eviction_look_t* look) {
    if (!entry->is_landed) {
        return EVICTION_STEP_WAIT;
    }
    if (!look->is_there || look->used_at != entry->used_at || look->has_newer_buffer) {
        return EVICTION_STEP_KEEP;
    }
    return entry->stage == EVICTION_COMPARE ? EVICTION_STEP_COMPARE : EVICTION_STEP_LET_GO;
}

void evictions_next(eviction_t* entry) {
    entry->stage = EVICTION_READ_BACK;
    entry->is_landed = 0;
}

void evictions_end(evictions_t* evictions, uint64_t uid) {
    eviction_t* const entry = evictions_find(evictions, uid);
    if (entry) {
        evictions->memory_size -= entry->memory_size;
        evictions->num_live--;
        entry->stage = EVICTION_FREE;
    }
}

uint64_t evictions_memory_after(const evictions_t* evictions, uint64_t total_size) {
    return total_size > evictions->memory_size ? total_size - evictions->memory_size : 0;
}
