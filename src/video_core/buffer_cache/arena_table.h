/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Which arena, a buffer of the GPU's over a stretch of the game's addresses, is over each page of
 * them. The pages are large: a game has a few arenas. What is used of the memory at once has to be
 * in one, so arenas that a use goes across are made one, over all that they were. */

#ifndef SHADPS4_VIDEO_CORE_BUFFER_CACHE_ARENA_TABLE_H
#define SHADPS4_VIDEO_CORE_BUFFER_CACHE_ARENA_TABLE_H

#include <boolean.h>
#include <retro_common_api.h>
#include <stdint.h>

RETRO_BEGIN_DECLS

typedef struct arena_table_place {
    const void* arena; /* NULL: none */
    uint32_t first_page;
    uint32_t page_count;
} arena_table_place_t;

typedef struct arena_table {
    arena_table_place_t* places; /* one a page, all of an arena's the same */
    uint32_t table_pages;
} arena_table_t;

/* Returns false for no memory */
bool arena_table_init(arena_table_t* table, uint32_t page_count);
void arena_table_free(arena_table_t* table);

/* The arena over @page; a place with none for a page that has none, or that there is not */
arena_table_place_t arena_table_at(const arena_table_t* table, uint64_t page);

/* The one arena over all pages from @first to @last; if there is none, *@needed is where one has to
 * be: over them, and over all of every arena that is over any of them. Its page_count is 0 when the
 * pages are not all there. */
const void* arena_table_find(const arena_table_t* table, uint64_t first, uint64_t last,
                             arena_table_place_t* needed);

/* It is over those pages now, and what was is not */
void arena_table_put(arena_table_t* table, const arena_table_place_t* place);

RETRO_END_DECLS

#endif
