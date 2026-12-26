/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Draws made anew on the GPU, for the Direct3D 12 renderer: what the CPU does to a draw
 * Direct3D 12 has no way to make as it is, done by a shader where only the GPU knows the draw.
 *
 * Quads, fans and closed lines are drawn as triangles and lines, with indices made of the
 * game's (liverpool_to_d3d12.h): of arguments a shader wrote, the counts in them have to be
 * those of the new indices, and of indices a shader wrote the new ones are made there. Of
 * several draws made one by one, those past the number a shader wrote are made to draw nothing.
 *
 * What is made goes into the scratch buffer (d3d12_buffers.h), and is the batch's. The drawing
 * thread's. The pipelines are made at the start. */

#ifndef SHADPS4_VIDEO_CORE_RENDERER_D3D12_REMAKE_H
#define SHADPS4_VIDEO_CORE_RENDERER_D3D12_REMAKE_H

#include "video_core/renderer_d3d12/d3d12_kernel.h"

RETRO_BEGIN_DECLS

/* Bytes from one draw's arguments made to the next's, with indices or without */
#define D3D12_REMAKE_STRIDE 20u
#define D3D12_REMAKE_DRAWS_MAX 4096u
/* The vertices an indirect draw without indices is given of, when it is made anew: how many it
 * has is not known where room for the indices is taken. Quads' indices are the same for each
 * draw, and are made once. */
#define D3D12_REMAKE_QUAD_VERTICES (1024u * 1024u)
#define D3D12_REMAKE_VERTICES 65536u
/* The most indices made */
#define D3D12_REMAKE_INDICES_MAX (3u * 1024u * 1024u)

typedef struct d3d12_remake {
    d3d12_kernel_t arguments;
    d3d12_kernel_t indices[3]; /* of no indices, of 16 bits, of 32 */
    ID3D12Resource* quads;     /* made when first asked for */
    D3D12_GPU_VIRTUAL_ADDRESS quads_address;
} d3d12_remake_t;

/* Returns 0 if a shader or its pipeline could not be made */
int d3d12_remake_create(d3d12_remake_t* remake, d3d12_device_t* device);
/* The GPU is done with everything */
void d3d12_remake_destroy(d3d12_remake_t* remake);

/* Arguments: @count of them, @stride bytes apart (a multiple of 4) from byte @at of @buffer on.
 * No more than what is at @counts_at of @counts draw anything, if that is not NULL. @limit is
 * how many indices there are, or may be (D3D12_REMAKE_*). */
typedef struct d3d12_remake_draws {
    d3d12_buffer_t* buffer;
    uint64_t at;
    d3d12_buffer_t* counts;
    uint64_t counts_at;
    uint32_t stride;
    uint32_t count;
    uint32_t limit;
    uint32_t index_size; /* 0: draws without */
    int rewrite;         /* LIVERPOOL_D3D12_REWRITE_*: then they are indexed after */
} d3d12_remake_draws_t;

/* Records them made, at *@to of the scratch buffer. Of a draw whose indices are made anew the
 * first index is the first made. Returns 0 without room, or with *@needs_submit. */
int d3d12_remake_arguments(d3d12_remake_t* remake, const d3d12_kernel_batch_t* batch,
                           const d3d12_remake_draws_t* draws, uint64_t* to, int* needs_submit);

/* One draw's indices */
typedef struct d3d12_remake_indices {
    d3d12_buffer_t* buffer; /* NULL: a draw without */
    uint64_t at;
    uint32_t index_size; /* 0, 2 or 4 */
    int cuts;            /* the highest there is ends a strip */
    uint32_t add;        /* to each that does not */
    int rewrite;         /* LIVERPOOL_D3D12_REWRITE_* */
    uint32_t limit;      /* there are */
    /* The draw's arguments, which say how many of them it is of and from where. NULL: all. */
    d3d12_buffer_t* arguments;
    uint64_t arguments_at;
} d3d12_remake_indices_t;

/* Records them made, 32 bits each, at *@to of the scratch buffer: as many as
 * liverpool_d3d12_rewrite_count says of @limit, which is no more than D3D12_REMAKE_INDICES_MAX.
 * The same results. */
int d3d12_remake_indices(d3d12_remake_t* remake, const d3d12_kernel_batch_t* batch,
                         const d3d12_remake_indices_t* indices, uint64_t* to, int* needs_submit);

/* The indices of D3D12_REMAKE_QUAD_VERTICES vertices' quads, to be read in the state of an
 * index buffer: recorded being made the first time. The same results. */
int d3d12_remake_quads(d3d12_remake_t* remake, const d3d12_kernel_batch_t* batch,
                       int* needs_submit);

RETRO_END_DECLS

#endif
