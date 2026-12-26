/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* What the Direct3D 12 renderer has at an address of the game's memory, without looking at each
 * thing it has: every texture and buffer of every draw asks, some of them several times, and what
 * they ask through is large structs that no cache holds all of.
 *
 * d3d12_spans_t: buffers, no two of which have a byte in common: in the order of their addresses,
 * and found by halving. d3d12_places_t: what was drawn into, of which there can be several at one
 * address: a filter says for most addresses that there is none, and the rest is looked for in
 * arrays that hold addresses alone. Both know things by their number in the owner's array. No
 * allocation but at creation; one thread uses them. */

#ifndef SHADPS4_VIDEO_CORE_RENDERER_D3D12_LOOKUP_H
#define SHADPS4_VIDEO_CORE_RENDERER_D3D12_LOOKUP_H

#include <retro_common_api.h>
#include <stdint.h>

RETRO_BEGIN_DECLS

/* The first from @from on of @count that have a byte of @first to @last (that one too); @count for
 * none. One whose end is not after its beginning has none. */
uint32_t d3d12_lookup_next(const uint64_t* begins, const uint64_t* ends, uint32_t count,
                           uint64_t first, uint64_t last, uint32_t from);

typedef struct d3d12_spans {
    uint64_t* begins;
    uint64_t* ends;
    uint32_t* numbers;
    uint32_t count;
    uint32_t most;
} d3d12_spans_t;

/* Returns 0 if out of memory */
int d3d12_spans_create(d3d12_spans_t* spans, uint32_t most);
void d3d12_spans_destroy(d3d12_spans_t* spans);
/* There is room, and none that touches it */
void d3d12_spans_put(d3d12_spans_t* spans, uint64_t begin, uint64_t end, uint32_t number);
/* The one that begins there is no more; or has another number */
void d3d12_spans_take(d3d12_spans_t* spans, uint64_t begin);
void d3d12_spans_renumber(d3d12_spans_t* spans, uint64_t begin, uint32_t number);
/* The place in the arrays above of the first with a byte of @begin to @end (not that one), where
 * the next of them follow; count for none */
uint32_t d3d12_spans_find(const d3d12_spans_t* spans, uint64_t begin, uint64_t end);

#define D3D12_PLACES_MAX 256u
#define D3D12_PLACES_FILTER_WORDS 128u /* a power of two */

typedef struct d3d12_places {
    uint64_t begins[D3D12_PLACES_MAX];
    uint64_t ends[D3D12_PLACES_MAX];     /* behind the start of the last layer */
    uint64_t stencils[D3D12_PLACES_MAX]; /* 0: none */
    uint32_t apart[D3D12_PLACES_MAX];    /* from a layer to the next; 0: one layer */
    /* What is known of the game's memory under it; an end of 0: nothing */
    uint64_t memory_begins[D3D12_PLACES_MAX];
    uint64_t memory_ends[D3D12_PLACES_MAX];
    uint32_t filter[D3D12_PLACES_FILTER_WORDS];
    uint8_t is_stale; /* the filter has what is no more */
} d3d12_places_t;

/* What is at @number: @layers of them, @apart bytes from each other */
void d3d12_places_set(d3d12_places_t* places, uint32_t number, uint64_t address, uint32_t layers,
                      uint32_t apart, uint64_t stencil);
void d3d12_places_set_memory(d3d12_places_t* places, uint32_t number, uint64_t begin,
                             uint64_t bytes);
/* @number is gone, and the last of what were @count has its place */
void d3d12_places_drop(d3d12_places_t* places, uint32_t number, uint32_t count);
/* The first from @from on, of @count, with a layer that begins at @address or whose stencil does;
 * @count for none */
uint32_t d3d12_places_next(d3d12_places_t* places, uint32_t count, uint64_t address, uint32_t from);

RETRO_END_DECLS

#endif
