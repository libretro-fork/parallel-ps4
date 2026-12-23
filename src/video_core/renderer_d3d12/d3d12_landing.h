/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* What shaders wrote, brought back to the game's memory, for the Direct3D 12 renderer: where the
 * GPU Readbacks option asks for it.
 *
 * A page of the game's memory the GPU has written is marked (d3d12_buffers.h) until what was
 * written has landed there. The game's threads are stopped where they touch such a page: at a
 * write, and with precise readbacks at a read too. The drawing thread then has the GPU copy the
 * page out, with what is around it, waits for that, and writes the words the GPU changed: those
 * alone, so what the game has written beside them stays.
 *
 * A game reads the same few places every frame. Those are remembered (hot_windows.h) and copied
 * out with every batch that wrote them, before they are asked for. Whenever a batch is given to
 * the GPU, what earlier ones have copied by then lands: a game that comes for it later finds it
 * there, and waits for nothing; one that comes too soon waits for that batch alone.
 *
 * The drawing thread's, but for d3d12_landing_is_wanted. Nothing is allocated after the start. */

#ifndef SHADPS4_VIDEO_CORE_RENDERER_D3D12_LANDING_H
#define SHADPS4_VIDEO_CORE_RENDERER_D3D12_LANDING_H

#include <retro_atomic.h>

#include "video_core/buffer_cache/hot_windows.h"
#include "video_core/renderer_d3d12/d3d12_buffers.h"

RETRO_BEGIN_DECLS

#define D3D12_LANDING_WINDOW ((uint64_t)64 * 1024) /* copied out at once */
#define D3D12_LANDING_SLOTS 64u
#define D3D12_LANDING_AHEAD 32u     /* copied out with a batch, unasked, at most */
#define D3D12_LANDING_COUNTS 65536u /* a power of two */

typedef struct d3d12_landing_host {
    /* Writes @size bytes of the game's memory at @address, whatever watches it */
    void (*write)(uint64_t address, const void* from, uint64_t size);
    /* The game's reads of the pages of @address, @size are stopped at from now on (@on), or no
     * more. NULL: they never are, only its writes. */
    void (*watch_reads)(uint64_t address, uint64_t size, int on);
} d3d12_landing_host_t;

/* A piece of one buffer, copied out */
typedef struct d3d12_landing_slot {
    uint64_t begin;    /* the game's address */
    uint32_t bytes;    /* 0: free */
    uint32_t taken_at; /* d3d12_buffers_t's now: it holds all that was written before */
    uint64_t mark;     /* 0: in the batch being recorded */
} d3d12_landing_slot_t;

typedef struct d3d12_landing {
    d3d12_buffers_t* buffers;
    const d3d12_landing_host_t* host; /* NULL: nothing is brought back */
    ID3D12Resource* resource;
    uint8_t* mapped;
    d3d12_landing_slot_t slots[D3D12_LANDING_SLOTS];
    hot_windows_t hot;
    /* How many pages are marked, by their window's number: read by any thread */
    retro_atomic_int_t* counts;
    uint32_t landed_pages; /* since the start */
    uint32_t waits;
} d3d12_landing_t;

/* @buffers' pages are marked from here on, if there is a @host. Returns 0 if out of memory. */
int d3d12_landing_create(d3d12_landing_t* landing, d3d12_device_t* device, d3d12_buffers_t* buffers,
                         const d3d12_landing_host_t* host);
/* The GPU is done with everything, and @buffers is still there: nothing is watched after */
void d3d12_landing_destroy(d3d12_landing_t* landing);

/* From any thread: whether any page of @address, @size may be marked. It can say so of one that
 * is not. */
int d3d12_landing_is_wanted(const d3d12_landing_t* landing, uint64_t address, uint64_t size);

/* What of the window at @window (a multiple of D3D12_LANDING_WINDOW) is marked is copied out, if
 * it has not been since it was written. *@mark is what the GPU has to reach for all of it to
 * be there: 0 for the end of the batch being recorded, and left as it is when nothing is
 * marked. Returns 0 when there is no slot: some have to land first. */
int d3d12_landing_take(d3d12_landing_t* landing, ID3D12GraphicsCommandList* list, uint64_t window,
                       uint64_t* mark);
/* The window is one the game wants */
void d3d12_landing_note(d3d12_landing_t* landing, uint64_t window);
/* The windows it lately wanted, the same, as far as there are slots. Returns whether any was. */
int d3d12_landing_ahead(d3d12_landing_t* landing, ID3D12GraphicsCommandList* list);

/* @size bytes (a window's at most) of @buffer from @offset on, whatever they are, copied out to a
 * slot of their own: its number, ~0 for none. Read at d3d12_landing_read once the GPU is done,
 * which also frees it. */
uint32_t d3d12_landing_copy(d3d12_landing_t* landing, ID3D12GraphicsCommandList* list,
                            d3d12_buffer_t* buffer, uint64_t offset, uint32_t size);
void d3d12_landing_read(d3d12_landing_t* landing, uint32_t slot, void* to, uint32_t size);

/* The batch being recorded was given to the GPU, which is done with it at @mark */
void d3d12_landing_commit(d3d12_landing_t* landing, uint64_t mark);
/* What the GPU has copied by now lands. Waits for nothing. */
void d3d12_landing_land(d3d12_landing_t* landing, d3d12_device_t* device);

RETRO_END_DECLS

#endif
