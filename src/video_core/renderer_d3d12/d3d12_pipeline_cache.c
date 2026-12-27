/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "video_core/renderer_d3d12/d3d12_pipeline_cache.h"

#include <stdlib.h>
#include <string.h>

#include <encodings/xxh3.h>

int d3d12_pipeline_cache_init(d3d12_pipeline_cache_t* cache) {
    memset(cache, 0, sizeof(*cache));
    /* Room for every entry there can be: the table itself never grows */
    if (!u64_map_init(&cache->by_hash, sizeof(uint32_t),
                      D3D12_PIPELINE_CACHE_BLOCK * D3D12_PIPELINE_CACHE_BLOCKS)) {
        return 0;
    }
    cache->blocks[0] = (d3d12_pipeline_cache_entry_t*)calloc(D3D12_PIPELINE_CACHE_BLOCK,
                                                            sizeof(*cache->blocks[0]));
    if (!cache->blocks[0]) {
        u64_map_free(&cache->by_hash);
        memset(cache, 0, sizeof(*cache));
        return 0;
    }
    return 1;
}

d3d12_pipeline_cache_entry_t* d3d12_pipeline_cache_at(const d3d12_pipeline_cache_t* cache,
                                                      uint32_t number) {
    if (number >= cache->entry_count) {
        return NULL;
    }
    return &cache->blocks[number / D3D12_PIPELINE_CACHE_BLOCK][number % D3D12_PIPELINE_CACHE_BLOCK];
}

void d3d12_pipeline_cache_destroy(d3d12_pipeline_cache_t* cache) {
    uint32_t i;
    for (i = 0; i < cache->entry_count; i++) {
        d3d12_pipeline_destroy(&d3d12_pipeline_cache_at(cache, i)->pipeline);
    }
    for (i = 0; i < D3D12_PIPELINE_CACHE_BLOCKS; i++) {
        free(cache->blocks[i]);
    }
    if (cache->by_hash.keys) {
        u64_map_free(&cache->by_hash);
    }
    memset(cache, 0, sizeof(*cache));
}

void d3d12_pipeline_key_compute(d3d12_pipeline_key_t* key, uint64_t shader_hash) {
    d3d12_pipeline_key_init(key);
    key->stage_hashes[0] = shader_hash;
}

uint64_t d3d12_pipeline_key_hash(const d3d12_pipeline_key_t* key, int is_compute) {
    if (is_compute) {
        /* Its shader's hash alone, mixed so that it is no graphics key's */
        return xxh3_64(&key->stage_hashes[0], sizeof(key->stage_hashes[0]), 1);
    }
    return xxh3_64(key, sizeof(*key), 0);
}

d3d12_pipeline_cache_entry_t* d3d12_pipeline_cache_find(const d3d12_pipeline_cache_t* cache,
                                                        const d3d12_pipeline_key_t* key,
                                                        uint64_t key_hash, int is_compute) {
    const uint32_t* const first = (const uint32_t*)u64_map_find(&cache->by_hash, key_hash);
    uint32_t number_plus_one = first ? *first : 0;
    while (number_plus_one) {
        d3d12_pipeline_cache_entry_t* const entry =
            d3d12_pipeline_cache_at(cache, number_plus_one - 1u);
        if (entry->is_compute == (is_compute != 0) &&
            (is_compute ? entry->key.stage_hashes[0] == key->stage_hashes[0]
                        : memcmp(&entry->key, key, sizeof(*key)) == 0)) {
            return entry;
        }
        number_plus_one = entry->next_entry;
    }
    return NULL;
}

d3d12_pipeline_cache_entry_t* d3d12_pipeline_cache_add(d3d12_pipeline_cache_t* cache,
                                                       const d3d12_pipeline_key_t* key,
                                                       uint64_t key_hash, int is_compute) {
    const uint32_t number = cache->entry_count;
    const uint32_t block = number / D3D12_PIPELINE_CACHE_BLOCK;
    d3d12_pipeline_cache_entry_t* entry;
    uint32_t* first;
    bool inserted = false;
    if (block >= D3D12_PIPELINE_CACHE_BLOCKS) {
        return NULL;
    }
    if (!cache->blocks[block]) {
        cache->blocks[block] = (d3d12_pipeline_cache_entry_t*)calloc(D3D12_PIPELINE_CACHE_BLOCK,
                                                                    sizeof(*cache->blocks[0]));
        if (!cache->blocks[block]) {
            return NULL;
        }
    }
    first = (uint32_t*)u64_map_insert(&cache->by_hash, key_hash, &inserted);
    if (!first) {
        return NULL;
    }
    entry = &cache->blocks[block][number % D3D12_PIPELINE_CACHE_BLOCK];
    memset(entry, 0, sizeof(*entry));
    entry->key = *key;
    entry->key_hash = key_hash;
    entry->is_compute = is_compute != 0;
    entry->entry_state = D3D12_PIPELINE_ENTRY_PENDING;
    /* Another key of the same hash, if there is one, is found after this one */
    entry->next_entry = inserted ? 0 : *first;
    *first = number + 1u;
    cache->entry_count = number + 1u;
    return entry;
}

void d3d12_pipeline_cache_ready(d3d12_pipeline_cache_entry_t* entry,
                                const d3d12_pipeline_t* made) {
    entry->pipeline = *made;
    entry->entry_state = D3D12_PIPELINE_ENTRY_READY;
}

void d3d12_pipeline_cache_failed(d3d12_pipeline_cache_entry_t* entry, int why) {
    entry->failure = (uint8_t)why;
    entry->entry_state = D3D12_PIPELINE_ENTRY_FAILED;
}

/* A record: its head, the key, zeros to the next 64-bit word, the driver's part.
 *
 *   u32 magic, u32 version, u32 the key's size, u32 1 for a compute pipeline,
 *   16 bytes of the adapter's identity, u64 the driver's part's size, u64 0 */
#define D3D12_PIPELINE_RECORD_MAGIC 0x50323144u /* "D12P" */
#define D3D12_PIPELINE_RECORD_VERSION 2u /* 2: blends that come to the same are */

static size_t d3d12_pipeline_record_key_end(void) {
    return (D3D12_PIPELINE_RECORD_HEAD + sizeof(d3d12_pipeline_key_t) + 7u) & ~(size_t)7u;
}

size_t d3d12_pipeline_record_size(size_t driver_bytes) {
    return d3d12_pipeline_record_key_end() + driver_bytes;
}

void d3d12_pipeline_record_write(void* out, const d3d12_pipeline_key_t* key, int is_compute,
                                 const uint8_t* adapter_identity, const void* driver,
                                 size_t driver_bytes) {
    uint8_t* const bytes = (uint8_t*)out;
    const size_t key_end = d3d12_pipeline_record_key_end();
    uint32_t words[4];
    uint64_t sizes[2];
    words[0] = D3D12_PIPELINE_RECORD_MAGIC;
    words[1] = D3D12_PIPELINE_RECORD_VERSION;
    words[2] = (uint32_t)sizeof(*key);
    words[3] = is_compute ? 1u : 0u;
    sizes[0] = driver ? (uint64_t)driver_bytes : 0;
    sizes[1] = 0;
    memset(bytes, 0, key_end);
    memcpy(bytes, words, 16);
    memcpy(bytes + 16, adapter_identity, 16);
    memcpy(bytes + 32, sizes, 16);
    memcpy(bytes + D3D12_PIPELINE_RECORD_HEAD, key, sizeof(*key));
    if (driver && driver_bytes) {
        memcpy(bytes + key_end, driver, driver_bytes);
    }
}

int d3d12_pipeline_record_read(const void* record, size_t record_bytes,
                               const uint8_t* adapter_identity,
                               const d3d12_pipeline_key_t** key, int* is_compute,
                               const void** driver, size_t* driver_bytes) {
    const uint8_t* const bytes = (const uint8_t*)record;
    const size_t key_end = d3d12_pipeline_record_key_end();
    uint32_t words[4];
    uint64_t sizes[2];
    *key = NULL;
    *driver = NULL;
    *driver_bytes = 0;
    *is_compute = 0;
    if (record_bytes < key_end || ((size_t)bytes & 7u) != 0) {
        return 0;
    }
    memcpy(words, bytes, 16);
    memcpy(sizes, bytes + 32, 16);
    if (words[0] != D3D12_PIPELINE_RECORD_MAGIC || words[1] != D3D12_PIPELINE_RECORD_VERSION ||
        words[2] != (uint32_t)sizeof(d3d12_pipeline_key_t) || words[3] > 1u ||
        sizes[0] > (uint64_t)(record_bytes - key_end)) {
        return 0;
    }
    *key = (const d3d12_pipeline_key_t*)(const void*)(bytes + D3D12_PIPELINE_RECORD_HEAD);
    *is_compute = (int)words[3];
    if (sizes[0] != 0 && memcmp(bytes + 16, adapter_identity, 16) == 0) {
        *driver = bytes + key_end;
        *driver_bytes = (size_t)sizes[0];
    }
    return 1;
}
