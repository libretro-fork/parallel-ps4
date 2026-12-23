/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <stdlib.h>
#include <string.h>

#include "video_core/amdgpu/index_range.h"

#define INDEX_RANGE_32BIT 0x80000000u

int index_range_create(index_range_t* ranges, uint32_t entries) {
    memset(ranges, 0, sizeof(*ranges));
    if (entries == 0 || (entries & (entries - 1u)) != 0) {
        return 0;
    }
    ranges->entries = (index_range_entry_t*)calloc(entries, sizeof(index_range_entry_t));
    if (!ranges->entries) {
        return 0;
    }
    ranges->mask = entries - 1u;
    return 1;
}

void index_range_destroy(index_range_t* ranges) {
    free(ranges->entries);
    memset(ranges, 0, sizeof(*ranges));
}

void index_range_frame(index_range_t* ranges) {
    ranges->frame++;
}

/* The lowest, and one past the highest: the index that restarts a strip is the highest there
 * is, so it never is the lowest beside another, and one more than it is nought. No branch,
 * which a compiler makes vectors of. */
static void index_range_read16(const uint16_t* indices, uint32_t count, uint32_t* lowest,
                               uint32_t* end) {
    uint16_t low = 0xffffu;
    uint16_t past = 0;
    uint32_t i;
    for (i = 0; i < count; i++) {
        const uint16_t index = indices[i];
        const uint16_t next = (uint16_t)(index + 1u);
        low = index < low ? index : low;
        past = next > past ? next : past;
    }
    *lowest = low;
    *end = past;
}

static void index_range_read32(const uint32_t* indices, uint32_t count, uint32_t* lowest,
                               uint32_t* end) {
    uint32_t low = 0xffffffffu;
    uint32_t past = 0;
    uint32_t i;
    for (i = 0; i < count; i++) {
        const uint32_t index = indices[i];
        const uint32_t next = index + 1u;
        low = index < low ? index : low;
        past = next > past ? next : past;
    }
    *lowest = low;
    *end = past;
}

int index_range_read(const void* indices, uint32_t count, int is_32bit, uint32_t* lowest,
                     uint32_t* vertices) {
    uint32_t end = 0;
    if (is_32bit) {
        index_range_read32((const uint32_t*)indices, count, lowest, &end);
    } else {
        index_range_read16((const uint16_t*)indices, count, lowest, &end);
    }
    *vertices = end > *lowest ? end - *lowest : 0u;
    return *vertices != 0;
}

/* The range of all the indices, a run of memory at a time */
static void index_range_gather(index_range_source_t source, void* ctx, uint64_t address,
                               uint32_t count, int is_32bit, uint32_t* lowest, uint32_t* vertices) {
    const uint32_t index_size = is_32bit ? 4u : 2u;
    uint32_t low = 0xffffffffu;
    uint32_t end = 0;
    while (count != 0) {
        const uint64_t size = (uint64_t)count * index_size;
        uint64_t run = 0;
        const uint8_t* const from = (const uint8_t*)source(ctx, address, size, &run);
        uint32_t here = (uint32_t)((run < size ? run : size) / index_size);
        uint32_t run_low = 0;
        uint32_t run_end = 1;
        if (here == 0) {
            /* One that lies across two runs, which no game's do: taken for nought */
            here = 1;
        } else if (from && ((uintptr_t)from & (index_size - 1u)) == 0) {
            if (is_32bit) {
                index_range_read32((const uint32_t*)(const void*)from, here, &run_low, &run_end);
            } else {
                index_range_read16((const uint16_t*)(const void*)from, here, &run_low, &run_end);
            }
        }
        if (run_end != 0) {
            low = run_low < low ? run_low : low;
            end = run_end > end ? run_end : end;
        }
        address += (uint64_t)here * index_size;
        count -= here;
    }
    *lowest = low;
    *vertices = end > low ? end - low : 0u;
}

int index_range_of(index_range_t* ranges, index_range_source_t source, void* ctx, uint64_t address,
                   uint32_t count, int is_32bit, uint32_t* lowest, uint32_t* vertices) {
    const uint32_t key = count | (is_32bit ? INDEX_RANGE_32BIT : 0u);
    uint64_t hash = (address >> 1) ^ ((uint64_t)count << 40);
    index_range_entry_t* entry;
    *lowest = 0;
    *vertices = 0;
    if (count == 0 || (count & INDEX_RANGE_32BIT) != 0) {
        return 0;
    }
    hash *= (((uint64_t)0x9e3779b9u) << 32) | 0x7f4a7c15u;
    entry = &ranges->entries[(uint32_t)(hash >> 40) & ranges->mask];
    if (entry->address != address || entry->count != key ||
        ranges->frame - entry->frame >= INDEX_RANGE_FRAMES) {
        index_range_gather(source, ctx, address, count, is_32bit, lowest, vertices);
        entry->address = address;
        entry->count = key;
        entry->frame = ranges->frame;
        entry->lowest = *lowest;
        entry->vertices = *vertices;
        ranges->read++;
    }
    *lowest = entry->lowest;
    *vertices = entry->vertices;
    return entry->vertices != 0;
}
