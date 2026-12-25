/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The commands the renderer records and gives the queue, a batch at a time.
 *
 * A batch is recorded into memory of its own (an allocator), which can be used again only
 * when the GPU is done with the batch. There are a few, taken in turn: by the time one comes
 * round again the GPU is nearly always done with it, and where it is not, the one wait is
 * for that batch, on the fence's event. All made once; nothing is made as frames go by. */

#ifndef SHADPS4_VIDEO_CORE_RENDERER_D3D12_COMMANDS_H
#define SHADPS4_VIDEO_CORE_RENDERER_D3D12_COMMANDS_H

#include "video_core/renderer_d3d12/d3d12_device.h"

RETRO_BEGIN_DECLS

#define D3D12_COMMANDS_BATCHES 4u

typedef struct d3d12_commands {
    ID3D12CommandAllocator* allocators[D3D12_COMMANDS_BATCHES];
    /* The mark the GPU has to reach before allocators[i] is used again */
    uint64_t batch_marks[D3D12_COMMANDS_BATCHES];
    ID3D12GraphicsCommandList* list;
    /* What the GPU is to have done before the batch (d3d12_commands_before) */
    ID3D12CommandAllocator* before_allocators[D3D12_COMMANDS_BATCHES];
    ID3D12GraphicsCommandList* before;
    int before_recording;
    unsigned batch; /* the one being recorded, or to be taken next */
    int recording;
    /* Lists that could not be closed, for something in them the device does not take, and what
     * the last such said. They are not given to the queue: that would lose the device. */
    uint32_t refused_lists;
    HRESULT refused_result;
} d3d12_commands_t;

/* Returns 0 if the device gives none. */
int d3d12_commands_create(d3d12_commands_t* commands, d3d12_device_t* device);
void d3d12_commands_destroy(d3d12_commands_t* commands);

/* The list to record the next batch into; the same one until d3d12_commands_submit. NULL if
 * the device has been lost. */
ID3D12GraphicsCommandList* d3d12_commands_begin(d3d12_commands_t* commands, d3d12_device_t* device);

/* A list the GPU goes through before the batch being recorded, with which it is given to the
 * queue: for copies the batch reads, found out about while it is recorded. NULL if no batch is
 * being recorded, or the device has been lost. */
ID3D12GraphicsCommandList* d3d12_commands_before(d3d12_commands_t* commands);

/* Gives the batch to the queue, but for a list of it the device refuses (refused_lists). The
 * mark the GPU reaches when it is done with it. */
uint64_t d3d12_commands_submit(d3d12_commands_t* commands, d3d12_device_t* device);

RETRO_END_DECLS

#endif
