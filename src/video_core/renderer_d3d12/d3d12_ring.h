/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Room handed out in a circle: the bookkeeping of the Direct3D 12 renderer's upload buffer
 * and of its heap of descriptors, where what a batch of commands was given is free again
 * once the GPU is done with that batch. Numbers only, no device: the caller says how far
 * the GPU has got (the fence's value) and is told when to give its batch to the GPU or
 * which mark to wait for, and does that itself.
 *
 * Room is taken from where the last piece ended, and from the start again when the end is
 * reached. A piece is free to take when no batch the GPU is not yet done with was given any
 * of it. Nothing is allocated and nothing waits here. One thread's. */

#ifndef SHADPS4_VIDEO_CORE_RENDERER_D3D12_RING_H
#define SHADPS4_VIDEO_CORE_RENDERER_D3D12_RING_H

#include <stdint.h>

#include <retro_common_api.h>

RETRO_BEGIN_DECLS

#define D3D12_RING_WATCHES 64u

typedef struct d3d12_ring_watch {
    uint64_t mark; /* the GPU is done with the piece once it has reached this */
    uint64_t begin;
    uint64_t end;
} d3d12_ring_watch_t;

typedef struct d3d12_ring {
    uint64_t ring_size;
    uint64_t head; /* where the next piece is taken from */
    /* What the batch being recorded has been given so far: from batch_begin to head, and
     * when it went round the end, from batch_begin to the end and from the start to head */
    uint64_t batch_begin;
    int batch_wrapped;
    /* What batches given to the GPU were given, oldest first */
    d3d12_ring_watch_t watches[D3D12_RING_WATCHES];
    uint32_t watch_first;
    uint32_t watch_count;
} d3d12_ring_t;

void d3d12_ring_init(d3d12_ring_t* ring, uint64_t ring_size);

#define D3D12_RING_TAKEN 1
/* The piece is in use by a batch the GPU has: once it has reached *@wait_mark it is free */
#define D3D12_RING_WAIT 0
/* The batch being recorded has itself been given the whole circle's worth: it has to be
 * given to the GPU (d3d12_ring_commit) before more can be taken */
#define D3D12_RING_SUBMIT -1
/* More is asked for than the circle holds */
#define D3D12_RING_TOO_LARGE -2

/* Takes @size (not 0) at a multiple of @alignment (a power of two). @reached: the mark the
 * GPU has got to. D3D12_RING_TAKEN with the piece's place in *@offset, or why not. */
int d3d12_ring_take(d3d12_ring_t* ring, uint64_t size, uint64_t alignment, uint64_t reached,
                    uint64_t* offset, uint64_t* wait_mark);

/* The batch being recorded is given to the GPU, which is done with it at @mark: what the
 * batch was given is free again then. */
void d3d12_ring_commit(d3d12_ring_t* ring, uint64_t mark);

RETRO_END_DECLS

#endif
