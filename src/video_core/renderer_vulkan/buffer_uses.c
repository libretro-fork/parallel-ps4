/* SPDX-FileCopyrightText: Copyright 2025-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <string.h>

#include "video_core/renderer_vulkan/buffer_uses.h"

/* The first range that ends at @place of @space or after it */
static uint32_t uses_from(const buffer_uses_set_t* set, uint64_t space, uint64_t place) {
    uint32_t first = 0;
    uint32_t count = set->range_count;
    while (count > 0) {
        const uint32_t half = count / 2u;
        const buffer_uses_range_t* const range = &set->ranges[first + half];
        if (range->space < space || (range->space == space && range->end < place)) {
            first += half + 1u;
            count -= half + 1u;
        } else {
            count = half;
        }
    }
    return first;
}

static void uses_add(buffer_uses_set_t* set, uint64_t space, uint64_t begin, uint64_t end) {
    const uint32_t first = uses_from(set, space, begin);
    buffer_uses_range_t* const at = &set->ranges[first];
    uint32_t last = first;
    if (set->is_full) {
        return;
    }
    while (last < set->range_count && set->ranges[last].space == space &&
           set->ranges[last].begin <= end) {
        last++;
    }
    if (last == first) {
        if (set->range_count == BUFFER_USES_ROOM) {
            set->is_full = 1;
            return;
        }
        memmove(at + 1, at, (set->range_count - first) * sizeof(*at));
        set->range_count++;
        at->space = space;
        at->begin = begin;
        at->end = end;
        return;
    }
    /* All of those are one now */
    at->begin = at->begin < begin ? at->begin : begin;
    at->end = set->ranges[last - 1u].end > end ? set->ranges[last - 1u].end : end;
    if (last - first > 1u) {
        memmove(at + 1, &set->ranges[last], (set->range_count - last) * sizeof(*at));
        set->range_count -= last - first - 1u;
    }
}

static int uses_has(const buffer_uses_set_t* set, uint64_t space, uint64_t begin, uint64_t end) {
    uint32_t first;
    if (set->is_full) {
        return 1;
    }
    /* One that ends where this begins is not in it */
    first = uses_from(set, space, begin + 1u);
    return first < set->range_count && set->ranges[first].space == space &&
           set->ranges[first].begin < end;
}

void buffer_uses_clear(buffer_uses_t* uses) {
    uses->read.range_count = 0;
    uses->read.is_full = 0;
    uses->written.range_count = 0;
    uses->written.is_full = 0;
}

void buffer_uses_add(buffer_uses_t* uses, uint64_t space, uint64_t begin, uint64_t size,
                     int is_read, int is_written) {
    if (size == 0) {
        return;
    }
    if (is_read) {
        uses_add(&uses->read, space, begin, begin + size);
    }
    if (is_written) {
        uses_add(&uses->written, space, begin, begin + size);
    }
}

int buffer_uses_has(const buffer_uses_t* uses, uint64_t space, uint64_t begin, uint64_t size,
                    int is_write) {
    return size != 0 && (uses_has(&uses->written, space, begin, begin + size) ||
                         (is_write && uses_has(&uses->read, space, begin, begin + size)));
}

int buffer_uses_any_written(const buffer_uses_t* uses) {
    return uses->written.is_full || uses->written.range_count != 0;
}
