/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* What draws read that stands still, for the Direct3D 12 renderer: the meshes and tables a game
 * puts in its memory once and draws with for minutes.
 *
 * What a draw reads is copied into the upload buffer, each time. A stretch of memory that is
 * read in one frame after another is given a place in the GPU's own memory instead, its pages
 * are watched (d3d12_textures.h), and it is copied there once: as long as the game does not
 * write to it, draws read it from there, with nothing copied and nothing looked at. One that
 * the game does write is copied each time again, and is not given a place for a while; twice as
 * long each time it happens. So what changes with every frame costs a fault or two and no more.
 *
 * All of it is one buffer, made once. A place goes to another stretch when what has it was not
 * drawn with for some frames and the GPU is done with it; where there is none to be had, the
 * draw copies as before. Nothing waits, and nothing is allocated.
 *
 * The copies are recorded in a list that runs before the batch being recorded
 * (d3d12_commands_before): the draws are not broken into, and the buffer is in one state for all
 * of them. The drawing thread's. */

#ifndef SHADPS4_VIDEO_CORE_RENDERER_D3D12_STILL_H
#define SHADPS4_VIDEO_CORE_RENDERER_D3D12_STILL_H

#include "video_core/renderer_d3d12/d3d12_commands.h"
#include "video_core/renderer_d3d12/d3d12_stream_buffer.h"
#include "video_core/renderer_d3d12/d3d12_textures.h"

RETRO_BEGIN_DECLS

#define D3D12_STILL_RANGES 16384u
#define D3D12_STILL_HASHES 32768u /* powers of two, these two */
#define D3D12_STILL_WINDOWS 4096u
/* What is worth a place: under the first, copying is as quick as looking it up */
#define D3D12_STILL_LEAST ((uint64_t)2048)
#define D3D12_STILL_MOST ((uint64_t)4 * 1024 * 1024)

/* A stretch of the game's memory that was read */
typedef struct d3d12_still_range {
    uint64_t address;
    uint64_t bytes;
    uint64_t at;             /* its place in the buffer, when it has one */
    uint32_t next_hash;      /* numbers of ranges, from 1; 0: none */
    uint32_t next_window[2]; /* the lists of the windows it lies in, while it is watched */
    uint32_t place_below;    /* those with the places beside it */
    uint32_t place_above;
    uint32_t seen_frame;
    uint32_t used_frame; /* last read from its place, and by which batch */
    uint32_t used_batch;
    uint32_t not_before; /* the frame from which on it may be given a place */
    /* What was worked out of its indices (index_range.h), when it is some: the size of one, 0
     * for not yet */
    uint32_t index_size;
    uint32_t index_lowest;
    uint32_t index_vertices;
    uint8_t seen_count; /* frames in a row, or nearly */
    uint8_t written_count;
    uint8_t is_placed;
    uint8_t is_current; /* the place holds what the game's memory does */
} d3d12_still_range_t;

typedef struct d3d12_still {
    const d3d12_textures_host_t* host; /* NULL: nothing is given a place */
    ID3D12Resource* resource;
    D3D12_GPU_VIRTUAL_ADDRESS gpu_address;
    uint64_t size;
    d3d12_still_range_t* ranges; /* from number 1 */
    uint32_t* hashes;
    uint32_t* windows;
    uint32_t range_count;
    uint32_t range_hand; /* where the next range to give up is looked for */
    uint64_t place_hand; /* and the next place: from there on, below place_next's */
    uint32_t place_next;
    uint32_t place_lowest;
    uint32_t place_highest;
    uint32_t frame;
    uint32_t batch;
    uint64_t batch_marks[D3D12_COMMANDS_BATCHES + 1u];
    int is_written;       /* by the list before this batch */
    uint32_t copies_left; /* in this frame */
    uint64_t bytes_left;
    uint32_t copies; /* since the start */
    uint32_t reads;
} d3d12_still_t;

/* The buffer of @size bytes. Returns 0 if there is no memory for it: nothing is kept then. */
int d3d12_still_create(d3d12_still_t* still, d3d12_device_t* device,
                       const d3d12_textures_host_t* host, uint64_t size);
/* The GPU is done with everything */
void d3d12_still_destroy(d3d12_still_t* still);

/* The range of @address, @bytes, when what is in its place is what the game has there: it is
 * read from there by the batch being recorded, at @still's gpu_address + the range's at (a
 * multiple of 256). NULL when it has to be copied, or with *@needs_submit
 * (d3d12_stream_buffer_take). @copy: how the game's memory is read (NULL: where it is).
 * @commands is recording. */
const d3d12_still_range_t* d3d12_still_get(d3d12_still_t* still, d3d12_device_t* device,
                                           d3d12_commands_t* commands,
                                           d3d12_stream_buffer_t* stream,
                                           void (*copy)(void* to, uint64_t address, uint64_t size),
                                           uint64_t address, uint64_t bytes, int* needs_submit);

/* The same range if it is there now, and nothing done for it: for what is remembered of it */
d3d12_still_range_t* d3d12_still_find(d3d12_still_t* still, uint64_t address, uint64_t bytes);

/* The game wrote there, or its pages are watched no more */
void d3d12_still_written(d3d12_still_t* still, uint64_t address, uint64_t size);

/* Before the batch is given to the GPU, and after, with the mark it is done at */
void d3d12_still_finish(d3d12_still_t* still, d3d12_commands_t* commands);
void d3d12_still_commit(d3d12_still_t* still, uint64_t mark);
/* Another frame */
void d3d12_still_frame(d3d12_still_t* still);

RETRO_END_DECLS

#endif
