/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* What the motion vectors for the frontend's temporal upscaler are made of, with Direct3D 12
 * (docs/temporal_upscaler.md): vk_motion.h's part of it.
 *
 * The game's draws into the frame's depth target store where their vertices landed
 * (dxil_ir_program_t's position_run) and are noted here, with the indices and the viewport they
 * were made with. When the frame is done d3d12_draws.c draws them once more, by two shaders of
 * the core's own (d3d12_passes.h), from the positions stored this frame and those the matching
 * draws stored the frame before (draw_match.h), where the depth is equal.
 *
 * Indices that are put into the upload buffer for such a draw go into one of this pass's own,
 * which holds them until the frame's pass is done: the draws' own is used again as soon as the
 * GPU is done with a batch. Nothing is copied twice for it.
 *
 * All of it is made when an upscaler first takes the frames, at full size; nothing is allocated
 * as frames are drawn. The drawing thread's. */

#ifndef SHADPS4_VIDEO_CORE_RENDERER_D3D12_MOTION_H
#define SHADPS4_VIDEO_CORE_RENDERER_D3D12_MOTION_H

#include "video_core/amdgpu/depth_pick.h"
#include "video_core/amdgpu/draw_match.h"
#include "video_core/renderer_d3d12/d3d12_pipeline_cache.h"
#include "video_core/renderer_d3d12/d3d12_stream_buffer.h"

RETRO_BEGIN_DECLS

#define D3D12_MOTION_FORMAT DXGI_FORMAT_R16G16_FLOAT
#define D3D12_MOTION_DRAWS 8192u
#define D3D12_MOTION_POSITIONS ((uint32_t)2 * 1024 * 1024) /* a frame: 32 MiB */
#define D3D12_MOTION_INDEX_BYTES ((uint64_t)16 * 1024 * 1024)
#define D3D12_MOTION_PLACE_BYTES 16u

/* What the list being recorded has done with the positions */
#define D3D12_MOTION_LIST_NOTHING 0
#define D3D12_MOTION_LIST_WRITTEN 1
#define D3D12_MOTION_LIST_READ 2

/* A draw as it was made */
typedef struct d3d12_motion_draw {
    const d3d12_pipeline_cache_entry_t* entry; /* the pass's pipeline for it */
    D3D12_INDEX_BUFFER_VIEW indices;           /* no bytes: a draw without */
    D3D12_PRIMITIVE_TOPOLOGY topology;
    D3D12_VIEWPORT viewport;
    D3D12_RECT scissor;
    uint32_t lowest; /* the vertex number whose position is an instance's first */
    uint32_t count;  /* positions an instance */
    uint32_t now;    /* the places in the buffer of its run, and of the one before */
    uint32_t before;
    uint32_t places; /* of each */
    uint32_t vertex_count;
    uint32_t instance_count;
} d3d12_motion_draw_t;

typedef struct d3d12_motion {
    int is_on;
    ID3D12Resource* positions; /* NULL: not made */
    d3d12_stream_buffer_t indices;
    d3d12_motion_draw_t* draws;
    uint32_t draw_count;
    draw_match_t match;
    int list_state; /* D3D12_MOTION_LIST_* */
    uint32_t draws_without; /* that would be here, but for what stores their positions being made */
    depth_pick_t pick;
    uint64_t depth_address; /* the frame's depth target: its draws' positions are stored */
    uint32_t frame_width;   /* the frame's size to the game, when it was last picked */
    uint32_t frame_height;
    int is_usable; /* the frame's draws were stored for the target it turned out to have */
    int is_picked; /* for this frame */
} d3d12_motion_t;

/* Returns 0, with nothing made, when the device or the system has no room for it */
int d3d12_motion_create(d3d12_motion_t* motion, d3d12_device_t* device);
/* The GPU is done with it */
void d3d12_motion_destroy(d3d12_motion_t* motion);

/* Frames begin, or are no longer, made for an upscaler: nothing is known of those before */
void d3d12_motion_turn(d3d12_motion_t* motion, int on);

/* A draw that writes depth, @control the registers' DepthControl */
void d3d12_motion_depth_draw(d3d12_motion_t* motion, uint64_t address, uint32_t width,
                             uint32_t height, uint32_t control);

/* A draw noted, which stores @count positions for each of @instances: with its runs and nothing
 * else but what is given. NULL when the frame has no room for it. */
d3d12_motion_draw_t* d3d12_motion_note(d3d12_motion_t* motion, uint64_t signature, uint32_t lowest,
                                       uint32_t count, uint32_t vertex_count, uint32_t instances);
/* It turned out not to be drawn: the last one noted, taken back. Its run stays taken. */
void d3d12_motion_forget(d3d12_motion_t* motion, const d3d12_motion_draw_t* draw);

/* Room for @bytes of indices until the frame's pass is done, and the GPU's address of it. NULL
 * when there is none: nothing is waited for. */
void* d3d12_motion_indices(d3d12_motion_t* motion, d3d12_device_t* device, uint64_t bytes,
                           D3D12_GPU_VIRTUAL_ADDRESS* address);

/* The positions are to be written by a draw of the list, or read by the pass: what has to come
 * between is recorded */
void d3d12_motion_use(d3d12_motion_t* motion, ID3D12GraphicsCommandList* list, int state);

/* The frame is done, its picture @width by @height to the game: the address of its depth target,
 * 0 for none */
uint64_t d3d12_motion_pick(d3d12_motion_t* motion, uint32_t width, uint32_t height);
/* The next frame's draws. All that was recorded was given to the GPU, which is done with it at
 * @mark. */
void d3d12_motion_frame(d3d12_motion_t* motion, uint64_t mark);

RETRO_END_DECLS

#endif
