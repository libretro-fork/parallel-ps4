/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <stdlib.h>
#include <string.h>

#include "video_core/buffer_cache/address_set.h"

bool address_set_init(address_set_t* set, size_t room) {
    set->stretch_count = 0;
    set->stretch_room = room;
    set->stretches = (address_stretch_t*)malloc(room * sizeof(address_stretch_t));
    return set->stretches != NULL;
}

void address_set_free(address_set_t* set) {
    free(set->stretches);
    memset(set, 0, sizeof(*set));
}

void address_set_clear(address_set_t* set) {
    set->stretch_count = 0;
}

size_t address_set_from(const address_set_t* set, uint64_t address) {
    size_t first = 0;
    size_t count = set->stretch_count;
    while (count > 0) {
        const size_t half = count / 2u;
        if (set->stretches[first + half].end <= address) {
            first += half + 1u;
            count -= half + 1u;
        } else {
            count = half;
        }
    }
    return first;
}

/* @put stretches in the place of those from @first up to @last */
static bool set_replace(address_set_t* set, size_t first, size_t last,
                        const address_stretch_t* stretches, size_t put) {
    const size_t count = set->stretch_count - (last - first) + put;
    if (count > set->stretch_room) {
        const size_t room = set->stretch_room * 2u + 2u;
        address_stretch_t* const grown =
            (address_stretch_t*)realloc(set->stretches, room * sizeof(address_stretch_t));
        if (!grown) {
            return false;
        }
        set->stretches = grown;
        set->stretch_room = room;
    }
    if (last - first != put) {
        memmove(&set->stretches[first + put], &set->stretches[last],
                (set->stretch_count - last) * sizeof(address_stretch_t));
    }
    if (put != 0) {
        memcpy(&set->stretches[first], stretches, put * sizeof(address_stretch_t));
    }
    set->stretch_count = count;
    return true;
}

bool address_set_add(address_set_t* set, uint64_t begin, uint64_t end) {
    address_stretch_t all;
    size_t first;
    size_t last;
    if (begin >= end) {
        return true;
    }
    first = address_set_from(set, begin);
    if (first > 0 && set->stretches[first - 1u].end == begin) {
        first--;
    }
    if (first < set->stretch_count && set->stretches[first].begin <= begin &&
        set->stretches[first].end >= end) {
        /* As it most often is: it is there */
        return true;
    }
    all.begin = begin;
    all.end = end;
    for (last = first; last < set->stretch_count && set->stretches[last].begin <= end; last++) {
        all.begin = set->stretches[last].begin < all.begin ? set->stretches[last].begin : all.begin;
        all.end = set->stretches[last].end > all.end ? set->stretches[last].end : all.end;
    }
    return set_replace(set, first, last, &all, 1);
}

bool address_set_remove(address_set_t* set, uint64_t begin, uint64_t end) {
    address_stretch_t left[2];
    size_t count = 0;
    size_t first;
    size_t last;
    if (begin >= end) {
        return true;
    }
    first = address_set_from(set, begin);
    for (last = first; last < set->stretch_count && set->stretches[last].begin < end; last++) {
    }
    if (first == last) {
        return true;
    }
    if (set->stretches[first].begin < begin) {
        left[count].begin = set->stretches[first].begin;
        left[count++].end = begin;
    }
    if (set->stretches[last - 1u].end > end) {
        left[count].begin = end;
        left[count++].end = set->stretches[last - 1u].end;
    }
    return set_replace(set, first, last, left, count);
}

bool address_set_has(const address_set_t* set, uint64_t begin, uint64_t end) {
    const size_t first = address_set_from(set, begin);
    return begin < end && first < set->stretch_count && set->stretches[first].begin < end;
}

bool address_set_next(const address_set_t* set, uint64_t* at, uint64_t end, size_t* number,
                      bool is_out, address_stretch_t* part) {
    while (*at < end) {
        const address_stretch_t* const next =
            *number < set->stretch_count && set->stretches[*number].begin < end
                ? &set->stretches[*number]
                : NULL;
        const uint64_t begins = !next ? end : next->begin > *at ? next->begin : *at;
        if (is_out && begins > *at) {
            part->begin = *at;
            part->end = begins;
            *at = begins;
            return true;
        }
        if (!next) {
            break;
        }
        ++*number;
        part->begin = begins;
        part->end = next->end < end ? next->end : end;
        *at = part->end;
        if (!is_out) {
            return true;
        }
    }
    *at = end;
    return false;
}
