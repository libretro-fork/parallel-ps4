/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Pictures the GPU drew that the game reads with the CPU, brought back to its memory, for the
 * Direct3D 12 renderer.
 *
 * Which those are is d3d12_draws.c's to say. They are copied out on the GPU at the end of a batch,
 * the drawing thread waits for that, as the game is told next that the GPU is done, and each
 * texel is written where the game's memory has it, in rows or in tiles (detile.h). What lies
 * between the texels there stays.
 *
 * The drawing thread's. All room is made at the start. */

#ifndef SHADPS4_VIDEO_CORE_RENDERER_D3D12_RESULTS_H
#define SHADPS4_VIDEO_CORE_RENDERER_D3D12_RESULTS_H

#include "video_core/renderer_d3d12/d3d12_textures.h"

RETRO_BEGIN_DECLS

#define D3D12_RESULTS_MAX 64u /* copied out at once */

/* Writes @size bytes of the game's memory at @address, whatever watches it */
typedef void (*d3d12_results_write_t)(uint64_t address, const void* from, uint64_t size);

typedef struct d3d12_result {
    d3d12_texture_desc_t desc; /* how memory has it: its first level's first layer */
    uint64_t at;               /* in the buffer */
    uint32_t row_pitch;
} d3d12_result_t;

typedef struct d3d12_results {
    ID3D12Resource* resource;
    const uint8_t* mapped;
    uint64_t bytes;
    uint64_t used;
    d3d12_result_t results[D3D12_RESULTS_MAX];
    uint32_t count;
    d3d12_results_write_t write;
} d3d12_results_t;

/* @bytes: of all that is copied out at once. Returns 0 if the device gives no such buffer. */
int d3d12_results_create(d3d12_results_t* results, d3d12_device_t* device, uint64_t bytes,
                         d3d12_results_write_t write);
/* The GPU is done with everything */
void d3d12_results_destroy(d3d12_results_t* results);

/* Whether a picture @desc describes can be brought back at all */
int d3d12_results_fits(const d3d12_results_t* results, const d3d12_texture_desc_t* desc);

/* Records @image, which memory has as @desc says, being copied out. Returns 0 when there is no
 * room beside those that were already: they have to be written first. */
int d3d12_results_take(d3d12_results_t* results, d3d12_device_t* device,
                       ID3D12GraphicsCommandList* list, d3d12_image_t* image,
                       const d3d12_texture_desc_t* desc);
/* The GPU is done with all that were taken: they are written, and forgotten */
void d3d12_results_write(d3d12_results_t* results);

RETRO_END_DECLS

#endif
