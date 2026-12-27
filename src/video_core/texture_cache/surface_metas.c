/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <string.h>

#include "video_core/texture_cache/surface_metas.h"

#define METAS_ROOM 4096u

bool surface_metas_init(surface_metas_t* metas) {
    return u64_map_init(&metas->by_address, sizeof(surface_meta_t), METAS_ROOM);
}

void surface_metas_free(surface_metas_t* metas) {
    u64_map_free(&metas->by_address);
}

static surface_meta_t* metas_at(const surface_metas_t* metas, uint64_t address) {
    return (surface_meta_t*)u64_map_find(&metas->by_address, address);
}

bool surface_metas_put(surface_metas_t* metas, uint64_t address, surface_meta_kind_t kind,
                       uint32_t owner_image, uint64_t owner_uid, uint32_t sample_count,
                       bool is_cleared) {
    bool is_new = false;
    surface_meta_t* const meta =
        (surface_meta_t*)u64_map_insert(&metas->by_address, address, &is_new);
    if (!meta) {
        return false;
    }
    if (is_new || meta->meta_kind != (uint32_t)kind || meta->owner_uid != owner_uid) {
        memset(meta->cleared_layers, is_cleared ? 0xFF : 0, sizeof(meta->cleared_layers));
    }
    meta->owner_uid = owner_uid;
    meta->owner_image = owner_image;
    meta->meta_kind = (uint32_t)kind;
    meta->sample_count = sample_count;
    return true;
}

void surface_metas_remove(surface_metas_t* metas, uint64_t address, uint64_t owner_uid) {
    const surface_meta_t* const meta = metas_at(metas, address);
    if (meta && meta->owner_uid == owner_uid) {
        u64_map_erase(&metas->by_address, address);
    }
}

const surface_meta_t* surface_metas_find(const surface_metas_t* metas, uint64_t address) {
    return metas_at(metas, address);
}

bool surface_metas_is_cleared(const surface_metas_t* metas, uint64_t address, uint32_t layer) {
    const surface_meta_t* const meta = metas_at(metas, address);
    return meta && layer < SURFACE_METAS_LAYERS &&
           (meta->cleared_layers[layer / 32u] >> (layer % 32u) & 1u) != 0;
}

bool surface_metas_fill(surface_metas_t* metas, uint64_t address, bool is_clear) {
    surface_meta_t* const meta = metas_at(metas, address);
    if (!meta) {
        return false;
    }
    memset(meta->cleared_layers, is_clear ? 0xFF : 0, sizeof(meta->cleared_layers));
    return true;
}

void surface_metas_touch(surface_metas_t* metas, uint64_t address, uint32_t layer, bool is_clear) {
    surface_meta_t* const meta = metas_at(metas, address);
    if (!meta || layer >= SURFACE_METAS_LAYERS) {
        return;
    }
    if (is_clear) {
        meta->cleared_layers[layer / 32u] |= 1u << (layer % 32u);
    } else {
        meta->cleared_layers[layer / 32u] &= ~(1u << (layer % 32u));
    }
}
