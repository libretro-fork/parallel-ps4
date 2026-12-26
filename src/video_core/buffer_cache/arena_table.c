/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <stdlib.h>
#include <string.h>

#include "video_core/buffer_cache/arena_table.h"

bool arena_table_init(arena_table_t* table, uint32_t page_count) {
    table->places = (arena_table_place_t*)calloc(page_count, sizeof(arena_table_place_t));
    table->table_pages = table->places ? page_count : 0u;
    return table->places != NULL;
}

void arena_table_free(arena_table_t* table) {
    free(table->places);
    memset(table, 0, sizeof(*table));
}

arena_table_place_t arena_table_at(const arena_table_t* table, uint64_t page) {
    static const arena_table_place_t none;
    return page < table->table_pages ? table->places[page] : none;
}

const void* arena_table_find(const arena_table_t* table, uint64_t first, uint64_t last,
                             arena_table_place_t* needed) {
    const arena_table_place_t at_first = arena_table_at(table, first);
    uint32_t end;
    if (at_first.arena && last < (uint64_t)at_first.first_page + at_first.page_count) {
        *needed = at_first;
        return at_first.arena;
    }
    memset(needed, 0, sizeof(*needed));
    if (first > last || last >= table->table_pages) {
        return NULL;
    }
    /* Those in between lie inside; the ones at the ends can go on past them */
    needed->first_page = at_first.arena ? at_first.first_page : (uint32_t)first;
    end = (uint32_t)last + 1u;
    if (table->places[last].arena) {
        end = table->places[last].first_page + table->places[last].page_count;
    }
    needed->page_count = end - needed->first_page;
    return NULL;
}

void arena_table_put(arena_table_t* table, const arena_table_place_t* place) {
    uint32_t i;
    for (i = 0; i < place->page_count; i++) {
        table->places[place->first_page + i] = *place;
    }
}
