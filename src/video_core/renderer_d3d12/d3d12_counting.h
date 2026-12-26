/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The pixels a game's draws let through, counted for the Direct3D 12 renderer.
 *
 * A game asks how much of a thing is seen (an occlusion query) by having the depth block's
 * counters written out before and after its draws. Which draws lie between two such is kept by
 * occlusion_book.h, as for the Vulkan renderer; each of them is counted by the GPU in a query of
 * its own, and what a batch counted is copied out with it.
 *
 * The game waits for the result, and can do so before it gives the GPU anything more. So a thread
 * of its own waits for the GPU (on its fence's event), and writes each result into the game's
 * memory when its batch is done. It sleeps while there is none to come.
 *
 * The drawing thread's but for that. All room is made at the start. */

#ifndef SHADPS4_VIDEO_CORE_RENDERER_D3D12_COUNTING_H
#define SHADPS4_VIDEO_CORE_RENDERER_D3D12_COUNTING_H

#include <retro_atomic.h>
#include <rthreads/retro_eventcount.h>

#include "common/mpsc_ring.h"
#include "common/stop_thread.h"
#include "video_core/amdgpu/occlusion_book.h"
#include "video_core/renderer_d3d12/d3d12_device.h"

RETRO_BEGIN_DECLS

#define D3D12_COUNTING_SLOTS 16384u  /* draws counted and not yet read: a power of two */
#define D3D12_COUNTING_DUMPS 1024u   /* results that wait for one batch */
#define D3D12_COUNTING_RESULTS 4096u /* or for the GPU: a power of two */
/* A counter that holds a result: the top bit, as the game's library reads it. And the pixels of
 * a query that are not known: many, so that nothing is hidden for want of a count. */
#define D3D12_COUNTING_VALID ((uint64_t)1 << 63)
#define D3D12_COUNTING_UNKNOWN ((uint64_t)0x2ffffff)

/* The end of a query, to be written once the GPU is done with @mark */
typedef struct d3d12_counting_dump {
    uint64_t address;
    uint64_t mark;
    uint32_t pairs;
    uint32_t first; /* the slots its draws were counted in, up to @end (occ_book_dump) */
    uint32_t end;
    uint32_t bound;
    int is_unknown;
} d3d12_counting_dump_t;

typedef struct d3d12_counting {
    d3d12_device_t watch; /* the drawing thread's fence, with an event of the thread's own */
    ID3D12QueryHeap* heap;
    ID3D12Resource* resource; /* a count for each slot, 8 bytes */
    const uint64_t* mapped;
    occ_book_t book;
    uint32_t batch_first; /* the first slot of the batch being recorded */
    d3d12_counting_dump_t dumps[D3D12_COUNTING_DUMPS]; /* that wait for it */
    uint32_t dump_count;
    mpsc_ring_t results; /* the thread's: d3d12_counting_dump_t */
    retro_eventcount_t results_event;
    int is_event_ready;
    stop_thread_t thread;
    /* Told that a result is to come (@is_written 0), and that it is there (1): the first from the
     * drawing thread, the second from either. May be NULL; set before the first query. */
    void (*told)(void* ctx, int is_written);
    void* told_ctx;
} d3d12_counting_t;

/* @device is the drawing thread's: batches are marked by its fence. Returns 0 if the device or the
 * system does not give what it takes. */
int d3d12_counting_create(d3d12_counting_t* counting, const d3d12_device_t* device);
/* Results still to come are not written, and nobody is told of any after. The rest goes on. */
void d3d12_counting_stop(d3d12_counting_t* counting);
/* The GPU is done with everything */
void d3d12_counting_destroy(d3d12_counting_t* counting);

/* The game has its counters written out at @address, @pairs of them: a query begins, or ends.
 * @is_recording: a batch is being recorded; else all that was drawn was given to the GPU. */
void d3d12_counting_write(d3d12_counting_t* counting, uint64_t address, uint32_t pairs,
                          int is_recording, uint64_t submitted);

/* Before and after a draw is recorded: whether it is counted, which the second is given with its
 * *@slot */
int d3d12_counting_begin(d3d12_counting_t* counting, ID3D12GraphicsCommandList* list,
                         uint32_t* slot);
void d3d12_counting_end(d3d12_counting_t* counting, ID3D12GraphicsCommandList* list, uint32_t slot);
/* A draw was left out: what the queries it lies in would have counted is not known */
void d3d12_counting_missed(d3d12_counting_t* counting);

/* The batch being recorded is about to be given to the GPU: records its counts being copied out.
 * And it was, done at @mark; @is_refused: it was not, and what it drew is lost. */
void d3d12_counting_finish(d3d12_counting_t* counting, ID3D12GraphicsCommandList* list);
void d3d12_counting_commit(d3d12_counting_t* counting, uint64_t mark, int is_refused);

RETRO_END_DECLS

#endif
