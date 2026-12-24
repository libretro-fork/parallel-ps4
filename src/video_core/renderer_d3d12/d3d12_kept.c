/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "video_core/renderer_d3d12/d3d12_kept.h"

#include <stdlib.h>
#include <string.h>

#include "video_core/renderer_d3d12/d3d12_passes.h"
#include "video_core/renderer_d3d12/d3d12_pipeline_maker.h"

typedef struct d3d12_kept_walk {
    d3d12_pipeline_cache_t* cache;
    d3d12_pipeline_maker_t* maker;
    const d3d12_kept_host_t* host;
    const d3d12_passes_t* passes;
    uint32_t records;
} d3d12_kept_walk_t;

static void d3d12_kept_ask(void* ctx, const void* record, size_t size) {
    d3d12_kept_walk_t* const walk = (d3d12_kept_walk_t*)ctx;
    const d3d12_shader_t* shaders[D3D12_PIPELINE_STAGES];
    d3d12_pipeline_driver_blob_t blob;
    const d3d12_pipeline_key_t* key;
    d3d12_pipeline_cache_entry_t* entry;
    uint64_t hash;
    int is_compute;
    unsigned i;
    walk->records++;
    if (!d3d12_pipeline_record_read(record, size, walk->maker->device->adapter_identity, &key,
                                    &is_compute, &blob.bytes, &blob.size)) {
        return;
    }
    hash = d3d12_pipeline_key_hash(key, is_compute);
    if (d3d12_pipeline_cache_find(walk->cache, key, hash, is_compute)) {
        return;
    }
    for (i = 0; i < D3D12_PIPELINE_STAGES; i++) {
        shaders[i] = NULL;
        if (key->stage_hashes[i] != 0) {
            shaders[i] = d3d12_passes_kept(walk->passes, key->stage_hashes[i]);
            if (!shaders[i]) {
                shaders[i] = walk->host->kept_shader(key->stage_hashes[i]);
            }
            if (!shaders[i]) {
                return;
            }
        }
    }
    entry = d3d12_pipeline_cache_add(walk->cache, key, hash, is_compute);
    if (entry) {
        d3d12_pipeline_maker_ask(walk->maker, entry, shaders, &blob);
    }
}

void d3d12_kept_load(d3d12_pipeline_cache_t* cache, struct d3d12_pipeline_maker* maker,
                     const d3d12_kept_host_t* host, const d3d12_passes_t* passes,
                     d3d12_kept_counts_t* counts) {
    d3d12_kept_walk_t walk;
    uint32_t i;
    memset(counts, 0, sizeof(*counts));
    walk.cache = cache;
    walk.maker = maker;
    walk.host = host;
    walk.passes = passes;
    walk.records = 0;
    host->each_record(d3d12_kept_ask, &walk);
    d3d12_pipeline_maker_finish(maker);
    counts->records = walk.records;
    for (i = 0; i < cache->entry_count; i++) {
        const d3d12_pipeline_cache_entry_t* const entry = d3d12_pipeline_cache_at(cache, i);
        if (entry->entry_state == D3D12_PIPELINE_ENTRY_READY) {
            counts->made++;
            counts->from_driver += entry->pipeline.from_driver_blob ? 1u : 0u;
        }
    }
}

void d3d12_kept_save(const d3d12_kept_host_t* host, const uint8_t* adapter_identity,
                     const d3d12_pipeline_key_t* key, int is_compute,
                     const d3d12_pipeline_t* pipeline) {
    ID3DBlob* const blob = d3d12_pipeline_driver_blob(pipeline);
    const void* const driver = blob ? ID3D10Blob_GetBufferPointer(blob) : NULL;
    const size_t driver_bytes = driver ? (size_t)ID3D10Blob_GetBufferSize(blob) : 0;
    const size_t size = d3d12_pipeline_record_size(driver_bytes);
    void* const record = malloc(size);
    if (record) {
        d3d12_pipeline_record_write(record, key, is_compute, adapter_identity, driver,
                                    driver_bytes);
        host->keep_record(d3d12_pipeline_key_hash(key, is_compute), is_compute, record, size);
    }
    if (blob) {
        ID3D10Blob_Release(blob);
    }
}
