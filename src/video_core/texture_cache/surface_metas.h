/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* What the console keeps beside a target, by its address: which tiles of it are compressed, and
 * which are cleared. Nothing here has it for real; a game clears a target by filling this, and what
 * is kept is which layers that was done to. */

#ifndef SHADPS4_VIDEO_CORE_TEXTURE_CACHE_SURFACE_METAS_H
#define SHADPS4_VIDEO_CORE_TEXTURE_CACHE_SURFACE_METAS_H

#include <boolean.h>
#include <retro_common_api.h>
#include <stdint.h>

#include "common/u64_map.h"

RETRO_BEGIN_DECLS

/* A layer after these never counts as cleared */
#define SURFACE_METAS_LAYERS 256u

typedef enum surface_meta_kind {
    SURFACE_META_CMASK = 0,
    SURFACE_META_FMASK,
    SURFACE_META_HTILE
} surface_meta_kind_t;

typedef struct surface_meta {
    uint64_t owner_uid; /* the target's, never used twice */
    uint32_t owner_image;
    uint32_t meta_kind;
    uint32_t sample_count;
    uint32_t cleared_layers[SURFACE_METAS_LAYERS / 32u]; /* a bit each */
} surface_meta_t;

typedef struct surface_metas {
    u64_map_t by_address;
} surface_metas_t;

/* Returns false for no memory */
bool surface_metas_init(surface_metas_t* metas);
void surface_metas_free(surface_metas_t* metas);

/* It is at @address. All layers count as cleared or not as @is_cleared says, unless it was there
 * already: then that stays as it is. Returns false for no memory. */
bool surface_metas_put(surface_metas_t* metas, uint64_t address, surface_meta_kind_t kind,
                       uint32_t owner_image, uint64_t owner_uid, uint32_t sample_count,
                       bool is_cleared);
/* The target @owner_uid no longer has it there: another one that does keeps it */
void surface_metas_remove(surface_metas_t* metas, uint64_t address, uint64_t owner_uid);

/* NULL when there is none */
const surface_meta_t* surface_metas_find(const surface_metas_t* metas, uint64_t address);

bool surface_metas_is_cleared(const surface_metas_t* metas, uint64_t address, uint32_t layer);
/* All of it was filled: all layers are cleared by that, or none is. Returns false when there is
 * none. */
bool surface_metas_fill(surface_metas_t* metas, uint64_t address, bool is_clear);
/* One was cleared, or drawn into */
void surface_metas_touch(surface_metas_t* metas, uint64_t address, uint32_t layer, bool is_clear);

RETRO_END_DECLS

#endif
