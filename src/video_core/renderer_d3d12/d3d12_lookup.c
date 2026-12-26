/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <stdlib.h>
#include <string.h>

#include "video_core/renderer_d3d12/d3d12_lookup.h"

#define LOOKUP_AT_ONCE 8u

uint32_t d3d12_lookup_next(const uint64_t* begins, const uint64_t* ends, uint32_t count,
                           uint64_t first, uint64_t last, uint32_t from) {
    uint32_t i = from;
    while (count >= LOOKUP_AT_ONCE && i <= count - LOOKUP_AT_ONCE) {
        unsigned any = 0;
        uint32_t k;
        for (k = 0; k < LOOKUP_AT_ONCE; k++) {
            any |= (unsigned)(begins[i + k] <= last) & (unsigned)(ends[i + k] > first);
        }
        if (any) {
            break;
        }
        i += LOOKUP_AT_ONCE;
    }
    for (; i < count; i++) {
        if (begins[i] <= last && ends[i] > first && ends[i] > begins[i]) {
            return i;
        }
    }
    return count;
}

/* --- Those that have no byte in common --- */

int d3d12_spans_create(d3d12_spans_t* spans, uint32_t most) {
    memset(spans, 0, sizeof(*spans));
    spans->begins = (uint64_t*)malloc(most * sizeof(*spans->begins));
    spans->ends = (uint64_t*)malloc(most * sizeof(*spans->ends));
    spans->numbers = (uint32_t*)malloc(most * sizeof(*spans->numbers));
    spans->most = most;
    if (!spans->begins || !spans->ends || !spans->numbers) {
        d3d12_spans_destroy(spans);
        return 0;
    }
    return 1;
}

void d3d12_spans_destroy(d3d12_spans_t* spans) {
    free(spans->numbers);
    free(spans->ends);
    free(spans->begins);
    memset(spans, 0, sizeof(*spans));
}

/* The first that ends after @address */
static uint32_t spans_after(const d3d12_spans_t* spans, uint64_t address) {
    uint32_t low = 0;
    uint32_t high = spans->count;
    while (low < high) {
        const uint32_t middle = (low + high) / 2u;
        if (spans->ends[middle] > address) {
            high = middle;
        } else {
            low = middle + 1u;
        }
    }
    return low;
}

void d3d12_spans_put(d3d12_spans_t* spans, uint64_t begin, uint64_t end, uint32_t number) {
    const uint32_t at = spans_after(spans, begin);
    const size_t behind = spans->count - at;
    if (spans->count == spans->most) {
        return;
    }
    memmove(spans->begins + at + 1u, spans->begins + at, behind * sizeof(*spans->begins));
    memmove(spans->ends + at + 1u, spans->ends + at, behind * sizeof(*spans->ends));
    memmove(spans->numbers + at + 1u, spans->numbers + at, behind * sizeof(*spans->numbers));
    spans->begins[at] = begin;
    spans->ends[at] = end;
    spans->numbers[at] = number;
    spans->count++;
}

void d3d12_spans_take(d3d12_spans_t* spans, uint64_t begin) {
    const uint32_t at = spans_after(spans, begin);
    size_t behind;
    if (at == spans->count || spans->begins[at] != begin) {
        return;
    }
    behind = spans->count - at - 1u;
    memmove(spans->begins + at, spans->begins + at + 1u, behind * sizeof(*spans->begins));
    memmove(spans->ends + at, spans->ends + at + 1u, behind * sizeof(*spans->ends));
    memmove(spans->numbers + at, spans->numbers + at + 1u, behind * sizeof(*spans->numbers));
    spans->count--;
}

void d3d12_spans_renumber(d3d12_spans_t* spans, uint64_t begin, uint32_t number) {
    const uint32_t at = spans_after(spans, begin);
    if (at != spans->count && spans->begins[at] == begin) {
        spans->numbers[at] = number;
    }
}

uint32_t d3d12_spans_find(const d3d12_spans_t* spans, uint64_t begin, uint64_t end) {
    const uint32_t at = spans_after(spans, begin);
    return at != spans->count && spans->begins[at] < end ? at : spans->count;
}

/* --- Those that can be several at one address --- */

static uint32_t places_hash(uint64_t address) {
    const uint32_t mixed =
        ((uint32_t)(address >> 32) * 2246822519u ^ (uint32_t)address) * 2654435761u;
    return (mixed ^ mixed >> 15) >> 4;
}

static void places_note(d3d12_places_t* places, uint64_t address) {
    const uint32_t hash = places_hash(address);
    places->filter[hash / 32u & (D3D12_PLACES_FILTER_WORDS - 1u)] |= 1u << (hash & 31u);
}

static void places_note_all(d3d12_places_t* places, uint32_t number) {
    const uint32_t apart = places->apart[number];
    uint64_t address = places->begins[number];
    do {
        places_note(places, address);
        address += apart;
    } while (apart != 0 && address < places->ends[number]);
    if (places->stencils[number] != 0) {
        places_note(places, places->stencils[number]);
    }
}

void d3d12_places_set(d3d12_places_t* places, uint32_t number, uint64_t address, uint32_t layers,
                      uint32_t apart, uint64_t stencil) {
    places->begins[number] = address;
    places->apart[number] = layers > 1u ? apart : 0;
    places->ends[number] =
        address + (layers > 1u ? (uint64_t)(layers - 1u) * apart : (uint64_t)0) + 1u;
    places->stencils[number] = stencil;
    places_note_all(places, number);
}

void d3d12_places_set_memory(d3d12_places_t* places, uint32_t number, uint64_t begin,
                             uint64_t bytes) {
    places->memory_begins[number] = begin;
    places->memory_ends[number] = bytes != 0 ? begin + bytes : 0;
}

void d3d12_places_drop(d3d12_places_t* places, uint32_t number, uint32_t count) {
    const uint32_t last = count - 1u;
    places->begins[number] = places->begins[last];
    places->ends[number] = places->ends[last];
    places->stencils[number] = places->stencils[last];
    places->apart[number] = places->apart[last];
    places->memory_begins[number] = places->memory_begins[last];
    places->memory_ends[number] = places->memory_ends[last];
    places->is_stale = 1;
}

uint32_t d3d12_places_next(d3d12_places_t* places, uint32_t count, uint64_t address,
                           uint32_t from) {
    const uint32_t hash = places_hash(address);
    uint32_t i = from;
    if (places->is_stale) {
        memset(places->filter, 0, sizeof(places->filter));
        for (i = 0; i < count; i++) {
            places_note_all(places, i);
        }
        places->is_stale = 0;
        i = from;
    }
    if (!(places->filter[hash / 32u & (D3D12_PLACES_FILTER_WORDS - 1u)] >> (hash & 31u) & 1u)) {
        return count;
    }
    while (i < count) {
        const uint64_t on = address - places->begins[i];
        if (count - i >= LOOKUP_AT_ONCE) {
            unsigned any = 0;
            uint32_t k;
            for (k = 0; k < LOOKUP_AT_ONCE; k++) {
                any |= (unsigned)(places->begins[i + k] <= address) &
                       (unsigned)(places->ends[i + k] > address);
                any |= (unsigned)(places->stencils[i + k] == address);
            }
            if (!any) {
                i += LOOKUP_AT_ONCE;
                continue;
            }
        }
        if (on == 0 || (address != 0 && places->stencils[i] == address) ||
            (address > places->begins[i] && address < places->ends[i] && places->apart[i] != 0 &&
             on % places->apart[i] == 0)) {
            return i;
        }
        i++;
    }
    return count;
}
