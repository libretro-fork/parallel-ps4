/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The Direct3D 12 renderer's upload buffer: one buffer the CPU writes and the GPU reads,
 * made and mapped once, handed out in a circle (d3d12_ring.h). What a draw's vertices,
 * indices and constants are written into when they are not read from where the game has
 * them, and what textures are uploaded from. Written straight into: no copy but the one
 * that puts the data there. The drawing thread's.
 *
 * Nothing is allocated after it is made. It is sized so that the GPU is done with a piece
 * long before the circle comes round to it; if it is not, the piece is waited for on the
 * fence's event, which is the one wait here and is not met in ordinary use. */

#ifndef SHADPS4_VIDEO_CORE_RENDERER_D3D12_STREAM_BUFFER_H
#define SHADPS4_VIDEO_CORE_RENDERER_D3D12_STREAM_BUFFER_H

#include "video_core/renderer_d3d12/d3d12_device.h"
#include "video_core/renderer_d3d12/d3d12_ring.h"

RETRO_BEGIN_DECLS

typedef struct d3d12_stream_buffer {
    ID3D12Resource* resource;
    uint8_t* mapped;
    D3D12_GPU_VIRTUAL_ADDRESS gpu_address;
    d3d12_ring_t ring;
} d3d12_stream_buffer_t;

/* Returns 0 if the device gives no buffer of @size bytes. */
int d3d12_stream_buffer_create(d3d12_stream_buffer_t* stream, d3d12_device_t* device,
                               uint64_t size);
void d3d12_stream_buffer_destroy(d3d12_stream_buffer_t* stream);

/* @size bytes to write, at a multiple of @alignment (a power of two): where to write them,
 * with their place in the buffer in *@offset (the GPU's address of it is gpu_address plus
 * that). NULL with *@needs_submit set when the batch being recorded has to be given to the
 * GPU first (it has been given the whole buffer's worth already), and with it clear when
 * more is asked for than the buffer holds. */
void* d3d12_stream_buffer_take(d3d12_stream_buffer_t* stream, d3d12_device_t* device,
                               uint64_t size, uint64_t alignment, uint64_t* offset,
                               int* needs_submit);

/* The batch being recorded was given to the GPU, which is done with it at @mark. */
void d3d12_stream_buffer_commit(d3d12_stream_buffer_t* stream, uint64_t mark);

RETRO_END_DECLS

#endif
