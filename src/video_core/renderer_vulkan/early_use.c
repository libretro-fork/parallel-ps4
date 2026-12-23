/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project */
/* SPDX-License-Identifier: GPL-2.0-or-later */

#include <string.h>

#include "video_core/renderer_vulkan/early_use.h"

/* Neighbouring pages have neighbouring marks, as uses are runs of pages; the higher bits are
 * mixed in so that two buffers a round number apart do not share theirs */
static uint32_t early_use_slot(uint64_t page) {
    return (uint32_t)(page ^ (page >> 15) * 0x9E5u) & (EARLY_USE_MARKS - 1);
}

static void early_use_begin(early_use_t* use, uint64_t tick) {
    if (use->early_use_tick != tick) {
        use->early_use_tick = tick;
        use->is_all = 0;
        use->num_ranges = 0;
    }
}

void early_use_init(early_use_t* use) {
    memset(use, 0, sizeof(*use));
}

static void early_use_mark_range(early_use_t* use, uint64_t begin, uint64_t end) {
    unsigned i;
    /* The same few buffers are bound by draw after draw: nearly always one that is there */
    for (i = use->num_ranges; i-- > 0;) {
        if (begin <= use->range_end[i] && end >= use->range_begin[i]) {
            if (begin < use->range_begin[i]) {
                use->range_begin[i] = begin;
            }
            if (end > use->range_end[i]) {
                use->range_end[i] = end;
            }
            return;
        }
    }
    if (use->num_ranges == EARLY_USE_RANGES) {
        use->is_all = 1;
        return;
    }
    use->range_begin[use->num_ranges] = begin;
    use->range_end[use->num_ranges] = end;
    ++use->num_ranges;
}

void early_use_mark(early_use_t* use, uint64_t tick, uint64_t addr, uint64_t size) {
    uint64_t page, last;
    if (size == 0) {
        return;
    }
    early_use_begin(use, tick);
    if (use->is_all) {
        return;
    }
    if (size > EARLY_USE_LARGE) {
        early_use_mark_range(use, addr, addr + size);
        return;
    }
    last = (addr + size - 1) >> EARLY_USE_PAGE_BITS;
    for (page = addr >> EARLY_USE_PAGE_BITS; page <= last; ++page) {
        use->marks[early_use_slot(page)] = (uint32_t)tick;
    }
}

void early_use_mark_all(early_use_t* use, uint64_t tick) {
    early_use_begin(use, tick);
    use->is_all = 1;
}

int early_use_any(const early_use_t* use, uint64_t tick, uint64_t addr, uint64_t size) {
    uint64_t page, last;
    unsigned i;
    if (size == 0) {
        return 0;
    }
    if (use->early_use_tick != tick) {
        return 0; /* nothing marked for it yet */
    }
    if (use->is_all) {
        return 1;
    }
    for (i = 0; i < use->num_ranges; ++i) {
        if (addr < use->range_end[i] && addr + size > use->range_begin[i]) {
            return 1;
        }
    }
    last = (addr + size - 1) >> EARLY_USE_PAGE_BITS;
    page = addr >> EARLY_USE_PAGE_BITS;
    if (last - page >= EARLY_USE_MARKS) {
        return 1; /* every mark would be looked at */
    }
    for (; page <= last; ++page) {
        if (use->marks[early_use_slot(page)] == (uint32_t)tick) {
            return 1;
        }
    }
    return 0;
}
