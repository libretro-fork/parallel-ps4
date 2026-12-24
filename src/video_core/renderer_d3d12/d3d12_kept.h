/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The pipelines of the runs before, made as the game starts: a draw then finds its pipeline
 * there, where the first run had to leave it out or wait for it. Each is kept as its key and
 * what the driver made of its shaders (d3d12_pipeline_record_write); the shaders themselves are
 * the core's to keep and to give back. */

#ifndef SHADPS4_VIDEO_CORE_RENDERER_D3D12_KEPT_H
#define SHADPS4_VIDEO_CORE_RENDERER_D3D12_KEPT_H

#include "video_core/renderer_d3d12/d3d12_pipeline_cache.h"
#include "video_core/renderer_d3d12/d3d12_shader.h"

RETRO_BEGIN_DECLS

struct d3d12_pipeline_maker;
struct d3d12_passes;

typedef struct d3d12_kept_host {
    /* Takes over @record, made with malloc, to be kept under the key's hash. From the thread
     * that makes pipelines; does not wait. */
    void (*keep_record)(uint64_t key_hash, int is_compute, void* record, size_t size);
    /* Calls @fn(@ctx) with each record of the runs before, 8-aligned, which stays where it is
     * for as long as pipelines are made */
    void (*each_record)(void (*fn)(void* ctx, const void* record, size_t size), void* ctx);
    /* The shader kept under a stage's hash; NULL when there is none. It stays, as one the
     * game's draws are described with does. */
    const d3d12_shader_t* (*kept_shader)(uint64_t stage_hash);
} d3d12_kept_host_t;

typedef struct d3d12_kept_counts {
    uint32_t records;     /* there were */
    uint32_t made;        /* pipelines ready now */
    uint32_t from_driver; /* of those, the ones the driver compiled nothing for */
} d3d12_kept_counts_t;

/* Makes every pipeline kept, and returns once they are filed: before the first draw. What
 * cannot be read, has a shader that was not kept or is refused is left for the game to ask
 * for. @passes: the renderer's own shaders, which it has and @host does not. */
void d3d12_kept_load(d3d12_pipeline_cache_t* cache, struct d3d12_pipeline_maker* maker,
                     const d3d12_kept_host_t* host, const struct d3d12_passes* passes,
                     d3d12_kept_counts_t* counts);

/* Keeps the pipeline just made of @key */
void d3d12_kept_save(const d3d12_kept_host_t* host, const uint8_t* adapter_identity,
                     const d3d12_pipeline_key_t* key, int is_compute,
                     const d3d12_pipeline_t* pipeline);

RETRO_END_DECLS

#endif
