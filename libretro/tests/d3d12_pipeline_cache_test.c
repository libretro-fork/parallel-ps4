/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The Direct3D 12 renderer's table of pipelines (d3d12_pipeline_cache.c) and the record a
 * pipeline is kept in between runs. No device: the pipelines filed here are empty ones. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "video_core/renderer_d3d12/d3d12_pipeline_cache.h"
#include "video_core/renderer_d3d12/liverpool_to_d3d12.h"

static int failures;

static void check(int ok, const char* what) {
    if (!ok) {
        printf("d3d12_pipeline_cache_test: %s\n", what);
        failures++;
    }
}

static void key_numbered(d3d12_pipeline_key_t* key, uint32_t number) {
    d3d12_pipeline_key_init(key);
    key->stage_hashes[D3D12_PIPELINE_STAGE_VERTEX] = 0x1000u + number;
    key->stage_hashes[D3D12_PIPELINE_STAGE_PIXEL] = 0x2000u;
    key->primitive_type = LIVERPOOL_PRIMITIVE_TRIANGLE_LIST;
    key->depth_control = number;
    key->target_count = 1;
}

static void test_table(void) {
    static d3d12_pipeline_cache_t cache;
    d3d12_pipeline_cache_entry_t* first_entry;
    d3d12_pipeline_cache_entry_t* entry;
    d3d12_pipeline_t made;
    d3d12_pipeline_key_t key;
    d3d12_pipeline_key_t other;
    uint64_t hash;
    uint32_t i;
    const uint32_t many = D3D12_PIPELINE_CACHE_BLOCK * 3u + 7u;
    check(d3d12_pipeline_cache_init(&cache), "a cache");
    key_numbered(&key, 0);
    hash = d3d12_pipeline_key_hash(&key, 0);
    check(d3d12_pipeline_cache_find(&cache, &key, hash, 0) == NULL, "nothing in a new cache");
    first_entry = d3d12_pipeline_cache_add(&cache, &key, hash, 0);
    check(first_entry && first_entry->entry_state == D3D12_PIPELINE_ENTRY_PENDING &&
              first_entry->key_hash == hash && !first_entry->pipeline.state,
          "a pipeline added is one being made");
    check(d3d12_pipeline_cache_find(&cache, &key, hash, 0) == first_entry, "and is found");
    memset(&made, 0, sizeof(made));
    made.info.rewrite = LIVERPOOL_D3D12_REWRITE_FAN;
    made.layout.parameter_count = 3;
    d3d12_pipeline_cache_ready(first_entry, &made);
    check(first_entry->entry_state == D3D12_PIPELINE_ENTRY_READY &&
              first_entry->pipeline.info.rewrite == LIVERPOOL_D3D12_REWRITE_FAN &&
              first_entry->pipeline.layout.parameter_count == 3,
          "what was made for it is filed");

    /* Many more: past one block and into others, every one found again and the first
     * still where it was */
    for (i = 1; i < many; i++) {
        key_numbered(&key, i);
        hash = d3d12_pipeline_key_hash(&key, 0);
        entry = d3d12_pipeline_cache_add(&cache, &key, hash, 0);
        check(entry != NULL, "room for a pipeline");
        if (entry && (i & 1u)) {
            d3d12_pipeline_cache_failed(entry, D3D12_PIPELINE_REFUSED);
        }
    }
    check(cache.entry_count == many, "as many entries as were added");
    for (i = 0; i < many; i++) {
        key_numbered(&key, i);
        hash = d3d12_pipeline_key_hash(&key, 0);
        entry = d3d12_pipeline_cache_find(&cache, &key, hash, 0);
        check(entry && entry == d3d12_pipeline_cache_at(&cache, i) &&
                  entry->key.depth_control == i,
              "every pipeline found, in the order added");
        if (entry && i != 0) {
            check((i & 1u) ? entry->entry_state == D3D12_PIPELINE_ENTRY_FAILED &&
                                 entry->failure == D3D12_PIPELINE_REFUSED
                           : entry->entry_state == D3D12_PIPELINE_ENTRY_PENDING,
                  "each as it was left");
        }
    }
    key_numbered(&key, 0);
    check(d3d12_pipeline_cache_find(&cache, &key, d3d12_pipeline_key_hash(&key, 0), 0) ==
              first_entry,
          "an entry stays where it is as others are added");
    check(d3d12_pipeline_cache_at(&cache, many) == NULL, "no entry past the last");

    /* Two keys under one hash (a collision, forced): each its own entry */
    key_numbered(&key, 50000);
    key_numbered(&other, 50001);
    entry = d3d12_pipeline_cache_add(&cache, &key, 42, 0);
    check(d3d12_pipeline_cache_find(&cache, &other, 42, 0) == NULL,
          "another key of the same hash is not that key");
    check(d3d12_pipeline_cache_add(&cache, &other, 42, 0) != entry &&
              d3d12_pipeline_cache_find(&cache, &key, 42, 0) == entry &&
              d3d12_pipeline_cache_find(&cache, &other, 42, 0) != NULL &&
              d3d12_pipeline_cache_find(&cache, &other, 42, 0) != entry,
          "two keys of one hash, each found");

    /* A compute pipeline is its shader's hash, and no graphics pipeline's key */
    d3d12_pipeline_key_compute(&key, 0xabcdef);
    hash = d3d12_pipeline_key_hash(&key, 1);
    check(hash != d3d12_pipeline_key_hash(&key, 0), "a compute key's hash is its own");
    check(d3d12_pipeline_cache_find(&cache, &key, hash, 1) == NULL, "no such compute pipeline");
    entry = d3d12_pipeline_cache_add(&cache, &key, hash, 1);
    check(entry && entry->is_compute && d3d12_pipeline_cache_find(&cache, &key, hash, 1) == entry &&
              d3d12_pipeline_cache_find(&cache, &key, hash, 0) == NULL,
          "a compute pipeline, found as one and not as a graphics pipeline");
    d3d12_pipeline_cache_destroy(&cache);
    check(cache.entry_count == 0 && cache.blocks[0] == NULL, "a cache let go");
}

static void test_full(void) {
    static d3d12_pipeline_cache_t cache;
    d3d12_pipeline_key_t key;
    const uint32_t capacity = D3D12_PIPELINE_CACHE_BLOCK * D3D12_PIPELINE_CACHE_BLOCKS;
    uint32_t i;
    int all = 1;
    if (!d3d12_pipeline_cache_init(&cache)) {
        return;
    }
    for (i = 0; i < capacity; i++) {
        key_numbered(&key, i);
        if (!d3d12_pipeline_cache_add(&cache, &key, d3d12_pipeline_key_hash(&key, 0), 0)) {
            all = 0;
            break;
        }
    }
    key_numbered(&key, capacity);
    check(all && d3d12_pipeline_cache_add(&cache, &key, d3d12_pipeline_key_hash(&key, 0), 0) ==
                     NULL,
          "a full cache takes no more, and says so");
    key_numbered(&key, capacity - 1u);
    check(d3d12_pipeline_cache_find(&cache, &key, d3d12_pipeline_key_hash(&key, 0), 0) ==
              d3d12_pipeline_cache_at(&cache, capacity - 1u),
          "its last entry is found");
    d3d12_pipeline_cache_destroy(&cache);
}

static void test_record(void) {
    static const uint8_t adapter[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
    static const uint8_t other_adapter[16] = {9, 9, 9};
    static const uint8_t driver[11] = {'d', 'r', 'i', 'v', 'e', 'r', ' ', 'b', 'l', 'o', 'b'};
    const d3d12_pipeline_key_t* read_key;
    const void* read_driver;
    size_t read_bytes;
    int read_compute;
    d3d12_pipeline_key_t key;
    const size_t size = d3d12_pipeline_record_size(sizeof(driver));
    /* Where a 64-bit word may start, as the cache's file has its records */
    uint64_t* const record = (uint64_t*)malloc(size + 16);
    if (!record) {
        return;
    }
    key_numbered(&key, 77);
    check(size % 8u == 3u && d3d12_pipeline_record_size(0) % 8u == 0,
          "a record: its head and key to a whole word, then the driver's part");
    memset(record, 0xee, size + 16);
    d3d12_pipeline_record_write(record, &key, 0, adapter, driver, sizeof(driver));
    check(((const uint8_t*)record)[size] == 0xee, "a record is written no further than its size");
    check(d3d12_pipeline_record_read(record, size, adapter, &read_key, &read_compute,
                                     &read_driver, &read_bytes) &&
              memcmp(read_key, &key, sizeof(key)) == 0 && !read_compute &&
              read_bytes == sizeof(driver) && memcmp(read_driver, driver, sizeof(driver)) == 0,
          "a record read back: the key and the driver's part");
    check((const uint8_t*)read_key >= (const uint8_t*)record &&
              (const uint8_t*)read_driver > (const uint8_t*)read_key &&
              (const uint8_t*)read_driver < (const uint8_t*)record + size,
          "both lent where they lie in the record");
    check(d3d12_pipeline_record_read(record, size, other_adapter, &read_key, &read_compute,
                                     &read_driver, &read_bytes) &&
              memcmp(read_key, &key, sizeof(key)) == 0 && read_driver == NULL && read_bytes == 0,
          "on another adapter the key is read and the driver's part left aside");
    check(!d3d12_pipeline_record_read(record, size - 1, adapter, &read_key, &read_compute,
                                      &read_driver, &read_bytes) &&
              read_key == NULL,
          "a record cut short is not read");
    check(!d3d12_pipeline_record_read((const uint8_t*)record + 4, size, adapter, &read_key,
                                      &read_compute, &read_driver, &read_bytes),
          "nor one that does not start where a word may");
    ((uint32_t*)(void*)record)[2]++;
    check(!d3d12_pipeline_record_read(record, size, adapter, &read_key, &read_compute,
                                      &read_driver, &read_bytes),
          "nor one of another build's key");
    ((uint32_t*)(void*)record)[2]--;
    ((uint32_t*)(void*)record)[0] ^= 1u;
    check(!d3d12_pipeline_record_read(record, size, adapter, &read_key, &read_compute,
                                      &read_driver, &read_bytes),
          "nor what is not a record");

    /* A compute pipeline with nothing of the driver's */
    d3d12_pipeline_key_compute(&key, 0x1234);
    d3d12_pipeline_record_write(record, &key, 1, adapter, NULL, 0);
    check(d3d12_pipeline_record_read(record, d3d12_pipeline_record_size(0), adapter, &read_key,
                                     &read_compute, &read_driver, &read_bytes) &&
              read_compute && read_key->stage_hashes[0] == 0x1234 && read_driver == NULL,
          "a compute pipeline's record, with nothing of the driver's");
    free(record);
}

int main(void) {
    test_table();
    test_full();
    test_record();
    if (failures) {
        return 1;
    }
    printf("d3d12_pipeline_cache_test: ok\n");
    return 0;
}
