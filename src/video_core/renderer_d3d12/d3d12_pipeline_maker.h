/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The thread that makes the Direct3D 12 renderer's pipelines. Making one is where the driver
 * compiles its shaders, which takes as long as it takes: never the drawing thread's to do.
 *
 * The drawing thread asks for a pipeline and goes on; what was made comes back to it, and it
 * files it (d3d12_pipeline_cache.h). Both ways are lists only pushed to and taken whole
 * (queues/mpsc_stack.h): no lock. The thread sleeps on an event count while there is nothing
 * to make. */

#ifndef SHADPS4_VIDEO_CORE_RENDERER_D3D12_PIPELINE_MAKER_H
#define SHADPS4_VIDEO_CORE_RENDERER_D3D12_PIPELINE_MAKER_H

#include <queues/mpsc_stack.h>
#include <rthreads/retro_eventcount.h>

#include "common/stop_thread.h"
#include "video_core/renderer_d3d12/d3d12_kept.h"
#include "video_core/renderer_d3d12/d3d12_pipeline_cache.h"
#include "video_core/renderer_d3d12/d3d12_shader.h"

RETRO_BEGIN_DECLS

typedef struct d3d12_pipeline_maker {
    d3d12_device_t* device;
    stop_thread_t thread;
    mpsc_stack_t asked;
    mpsc_stack_t made;
    retro_eventcount_t asked_event;
    retro_eventcount_t made_event;
    uint32_t outstanding; /* asked for and not yet filed: the drawing thread's */
    int events_ready;
    const d3d12_kept_host_t* kept;           /* where what is made is kept; NULL: nowhere */
    d3d12_pipeline_layout_scratch_t scratch; /* the thread's */
} d3d12_pipeline_maker_t;

/* @device stays the caller's: only its device is used, from the thread. Returns 0 if no
 * thread could be started. */
int d3d12_pipeline_maker_start(d3d12_pipeline_maker_t* maker, d3d12_device_t* device);
/* Before anything is asked for: what is made is handed to @kept too, unless the driver had
 * made it before */
void d3d12_pipeline_maker_keep(d3d12_pipeline_maker_t* maker, const d3d12_kept_host_t* kept);
/* What was asked for and not made is not made; what was made and not filed is let go */
void d3d12_pipeline_maker_stop(d3d12_pipeline_maker_t* maker);

/* Asks for the pipeline of @entry, one being made. The @shaders (D3D12_PIPELINE_STAGES, NULL
 * for a stage it has none of) stay where they are until it is filed, and so does what
 * @driver_blob (may be NULL) names. Returns 0 if there is no memory: the entry is then filed
 * as failed. */
int d3d12_pipeline_maker_ask(d3d12_pipeline_maker_t* maker, d3d12_pipeline_cache_entry_t* entry,
                             const d3d12_shader_t* const* shaders,
                             const d3d12_pipeline_driver_blob_t* driver_blob);

/* Files what has been made since. Never waits. Returns how many. */
unsigned d3d12_pipeline_maker_file(d3d12_pipeline_maker_t* maker);

/* Waits until everything asked for is made, and files it: for a test, and before the
 * shaders go */
void d3d12_pipeline_maker_finish(d3d12_pipeline_maker_t* maker);

RETRO_END_DECLS

#endif
