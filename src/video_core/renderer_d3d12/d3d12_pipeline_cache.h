/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The pipelines the Direct3D 12 renderer has made or is making, by their keys, and the form
 * one is kept in between runs.
 *
 * The table is the drawing thread's alone, as the Vulkan renderer's are: a draw looks its
 * pipeline up and, when there is none, adds it as one being made and hands the making to
 * the compiler thread, which never touches the table; what that thread made comes back to
 * the drawing thread, which files it. So nothing here is locked or atomic.
 *
 * An entry stays where it is for as long as the cache lives: a draw may keep the pointer.
 * Entries are made a block at a time; a block is allocated when a pipeline is added that
 * the blocks so far have no room for, which is a moment the game waits on a pipeline
 * anyway, and never as pipelines are looked up. */

#ifndef SHADPS4_VIDEO_CORE_RENDERER_D3D12_PIPELINE_CACHE_H
#define SHADPS4_VIDEO_CORE_RENDERER_D3D12_PIPELINE_CACHE_H

#include <stddef.h>
#include <stdint.h>

#include <retro_common_api.h>

#include "common/u64_map.h"
#include "video_core/renderer_d3d12/d3d12_pipeline.h"

RETRO_BEGIN_DECLS

#define D3D12_PIPELINE_ENTRY_PENDING 1u /* being made */
#define D3D12_PIPELINE_ENTRY_READY 2u
#define D3D12_PIPELINE_ENTRY_FAILED 3u /* it cannot be made: its draws are left out */

typedef struct d3d12_pipeline_cache_entry {
    d3d12_pipeline_key_t key;
    uint64_t key_hash;
    uint32_t next_entry; /* the next with the same hash, its number plus one; 0: none */
    uint8_t entry_state;
    uint8_t is_compute;
    uint8_t failure; /* D3D12_PIPELINE_*, for a failed one */
    uint8_t refusals; /* of the draws made with it that had a batch of their own, those the
                       * device refused */
    d3d12_pipeline_t pipeline;
    /* The motion pass's for its draws (d3d12_motion.h), once there was one to be made */
    struct d3d12_pipeline_cache_entry* motion_entry;
} d3d12_pipeline_cache_entry_t;

#define D3D12_PIPELINE_CACHE_BLOCK 256u
#define D3D12_PIPELINE_CACHE_BLOCKS 128u

typedef struct d3d12_pipeline_cache {
    u64_map_t by_hash; /* a key's hash to its first entry's number plus one */
    d3d12_pipeline_cache_entry_t* blocks[D3D12_PIPELINE_CACHE_BLOCKS];
    uint32_t entry_count;
} d3d12_pipeline_cache_t;

/* Returns 0 when there is no memory for it. */
int d3d12_pipeline_cache_init(d3d12_pipeline_cache_t* cache);

/* Lets every pipeline go: once the GPU is done with all of them, which is the caller's to
 * have waited for. */
void d3d12_pipeline_cache_destroy(d3d12_pipeline_cache_t* cache);

/* A key's hash: of a graphics pipeline's key, and of a compute pipeline's, which is its
 * shader's hash (in a key of nothing else) */
uint64_t d3d12_pipeline_key_hash(const d3d12_pipeline_key_t* key, int is_compute);
void d3d12_pipeline_key_compute(d3d12_pipeline_key_t* key, uint64_t shader_hash);

/* The entry of @key (hashed @key_hash); NULL when there is none. */
d3d12_pipeline_cache_entry_t* d3d12_pipeline_cache_find(const d3d12_pipeline_cache_t* cache,
                                                        const d3d12_pipeline_key_t* key,
                                                        uint64_t key_hash, int is_compute);

/* Adds @key, which is not there, as a pipeline being made. NULL when the cache is full or
 * out of memory. */
d3d12_pipeline_cache_entry_t* d3d12_pipeline_cache_add(d3d12_pipeline_cache_t* cache,
                                                       const d3d12_pipeline_key_t* key,
                                                       uint64_t key_hash, int is_compute);

/* Files what was made for an entry being made: the pipeline (taken over), or why not. */
void d3d12_pipeline_cache_ready(d3d12_pipeline_cache_entry_t* entry,
                                const d3d12_pipeline_t* made);
void d3d12_pipeline_cache_failed(d3d12_pipeline_cache_entry_t* entry, int why);

/* The entries by number, 0 to entry_count - 1, in the order they were added */
d3d12_pipeline_cache_entry_t* d3d12_pipeline_cache_at(const d3d12_pipeline_cache_t* cache,
                                                      uint32_t number);

/* A pipeline as it is kept between runs: its key, so that it is made again before the game
 * draws with it, and what the driver made of its shaders, so that the driver compiles
 * nothing then. One record a pipeline, in the cache's one file (video_core/blob_pack.h).
 *
 * The driver's part is good for one adapter and one driver: the record says which
 * (@adapter_identity, 16 bytes the caller makes of the adapter's vendor, device, revision
 * and driver version), and on another the key is still read and the driver's part left
 * aside. A record of another layout of key (another build of the core) is not read. */
#define D3D12_PIPELINE_RECORD_HEAD 48u

/* The bytes a record of a driver's part of @driver_bytes takes */
size_t d3d12_pipeline_record_size(size_t driver_bytes);

/* Writes the record at @out (d3d12_pipeline_record_size bytes). @driver may be NULL with
 * @driver_bytes 0. */
void d3d12_pipeline_record_write(void* out, const d3d12_pipeline_key_t* key, int is_compute,
                                 const uint8_t* adapter_identity, const void* driver,
                                 size_t driver_bytes);

/* Reads the record at @record, which starts where a 64-bit word may (the cache's file has
 * it so): the key and the driver's part are lent where they lie. *@driver is NULL, with
 * *@driver_bytes 0, when the record has none or it is another adapter's. Returns 0 for
 * what is not a record of this build. */
int d3d12_pipeline_record_read(const void* record, size_t record_bytes,
                               const uint8_t* adapter_identity,
                               const d3d12_pipeline_key_t** key, int* is_compute,
                               const void** driver, size_t* driver_bytes);

RETRO_END_DECLS

#endif
