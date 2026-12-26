/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "video_core/renderer_d3d12/d3d12_descriptors.h"

#include <stdlib.h>
#include <string.h>

#include <encodings/xxh3.h>

static ID3D12DescriptorHeap* d3d12_descriptors_heap(d3d12_device_t* device,
                                                    D3D12_DESCRIPTOR_HEAP_TYPE type,
                                                    uint32_t count, int shader_visible) {
    D3D12_DESCRIPTOR_HEAP_DESC desc;
    ID3D12DescriptorHeap* heap = NULL;
    memset(&desc, 0, sizeof(desc));
    desc.Type = type;
    desc.NumDescriptors = count;
    desc.Flags = shader_visible ? D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE
                                : D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
    if (count == 0 || FAILED(ID3D12Device_CreateDescriptorHeap(
                          device->device, &desc, &IID_ID3D12DescriptorHeap, (void**)&heap))) {
        return NULL;
    }
    return heap;
}

int d3d12_descriptor_ring_create(d3d12_descriptor_ring_t* descriptors, d3d12_device_t* device,
                                 uint32_t count) {
    memset(descriptors, 0, sizeof(*descriptors));
    descriptors->heap =
        d3d12_descriptors_heap(device, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, count, 1);
    if (!descriptors->heap) {
        return 0;
    }
    descriptors->cpu_start = d3d12_heap_cpu_start(descriptors->heap);
    descriptors->gpu_start = d3d12_heap_gpu_start(descriptors->heap);
    descriptors->stride = ID3D12Device_GetDescriptorHandleIncrementSize(
        device->device, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    d3d12_ring_init(&descriptors->ring, count);
    return 1;
}

void d3d12_descriptor_ring_destroy(d3d12_descriptor_ring_t* descriptors) {
    if (descriptors->heap) {
        ID3D12DescriptorHeap_Release(descriptors->heap);
    }
    memset(descriptors, 0, sizeof(*descriptors));
}

int d3d12_descriptor_ring_take(d3d12_descriptor_ring_t* descriptors, d3d12_device_t* device,
                               uint32_t count, D3D12_CPU_DESCRIPTOR_HANDLE* cpu,
                               D3D12_GPU_DESCRIPTOR_HANDLE* gpu, int* needs_submit) {
    *needs_submit = 0;
    for (;;) {
        uint64_t offset = 0;
        uint64_t wait_mark = 0;
        const int taken = d3d12_ring_take(&descriptors->ring, count, 1,
                                          d3d12_device_completed(device), &offset, &wait_mark);
        if (taken == D3D12_RING_TAKEN) {
            cpu->ptr = descriptors->cpu_start.ptr + (size_t)offset * descriptors->stride;
            gpu->ptr = descriptors->gpu_start.ptr + offset * descriptors->stride;
            return 1;
        }
        if (taken == D3D12_RING_WAIT) {
            d3d12_device_wait(device, wait_mark);
            continue;
        }
        *needs_submit = taken == D3D12_RING_SUBMIT;
        return 0;
    }
}

void d3d12_descriptor_ring_commit(d3d12_descriptor_ring_t* descriptors, uint64_t mark) {
    d3d12_ring_commit(&descriptors->ring, mark);
    descriptors->batch_number++;
}

int d3d12_sampler_tables_create(d3d12_sampler_tables_t* tables, d3d12_device_t* device) {
    memset(tables, 0, sizeof(*tables));
    tables->tables =
        (d3d12_sampler_table_t*)calloc(D3D12_SAMPLER_TABLES, sizeof(*tables->tables));
    tables->heap =
        d3d12_descriptors_heap(device, D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER, D3D12_SAMPLER_HEAP, 1);
    if (!tables->tables || !tables->heap) {
        d3d12_sampler_tables_destroy(tables);
        return 0;
    }
    tables->cpu_start = d3d12_heap_cpu_start(tables->heap);
    tables->gpu_start = d3d12_heap_gpu_start(tables->heap);
    tables->stride = ID3D12Device_GetDescriptorHandleIncrementSize(
        device->device, D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER);
    return 1;
}

void d3d12_sampler_tables_destroy(d3d12_sampler_tables_t* tables) {
    if (tables->heap) {
        ID3D12DescriptorHeap_Release(tables->heap);
    }
    free(tables->tables);
    memset(tables, 0, sizeof(*tables));
}

void d3d12_sampler_tables_reset(d3d12_sampler_tables_t* tables) {
    memset(tables->slots, 0, sizeof(tables->slots));
    tables->generation++;
    tables->table_count = 0;
    tables->descriptors_used = 0;
}

int d3d12_sampler_tables_get(d3d12_sampler_tables_t* tables, d3d12_device_t* device,
                             const D3D12_SAMPLER_DESC* samplers, uint32_t count,
                             D3D12_GPU_DESCRIPTOR_HANDLE* table) {
    const uint32_t slot_count = 2u * D3D12_SAMPLER_TABLES;
    const size_t bytes = (size_t)count * sizeof(samplers[0]);
    d3d12_sampler_table_t* made;
    uint64_t hash;
    uint32_t slot;
    uint32_t i;
    if (count == 0 || count > D3D12_SAMPLER_TABLE_SAMPLERS) {
        return 0;
    }
    hash = xxh3_64(samplers, bytes, count);
    slot = (uint32_t)(hash % slot_count);
    while (tables->slots[slot]) {
        const d3d12_sampler_table_t* const found = &tables->tables[tables->slots[slot] - 1u];
        if (found->table_hash == hash && found->sampler_count == count &&
            memcmp(found->samplers, samplers, bytes) == 0) {
            table->ptr = tables->gpu_start.ptr + (uint64_t)found->first_descriptor * tables->stride;
            return 1;
        }
        slot = (slot + 1u) % slot_count;
    }
    if (tables->table_count == D3D12_SAMPLER_TABLES ||
        tables->descriptors_used + count > D3D12_SAMPLER_HEAP) {
        return 0;
    }
    made = &tables->tables[tables->table_count];
    made->table_hash = hash;
    made->first_descriptor = (uint16_t)tables->descriptors_used;
    made->sampler_count = (uint16_t)count;
    memcpy(made->samplers, samplers, bytes);
    for (i = 0; i < count; i++) {
        D3D12_CPU_DESCRIPTOR_HANDLE handle;
        handle.ptr =
            tables->cpu_start.ptr + (size_t)(tables->descriptors_used + i) * tables->stride;
        ID3D12Device_CreateSampler(device->device, &samplers[i], handle);
    }
    tables->slots[slot] = (uint16_t)(++tables->table_count);
    table->ptr = tables->gpu_start.ptr + (uint64_t)made->first_descriptor * tables->stride;
    tables->descriptors_used += count;
    return 1;
}

int d3d12_descriptor_pool_create(d3d12_descriptor_pool_t* pool, d3d12_device_t* device,
                                 D3D12_DESCRIPTOR_HEAP_TYPE type, uint32_t count) {
    uint32_t i;
    memset(pool, 0, sizeof(*pool));
    pool->heap = d3d12_descriptors_heap(device, type, count, 0);
    pool->free_next = count ? (uint32_t*)malloc((size_t)count * sizeof(uint32_t)) : NULL;
    if (!pool->heap || !pool->free_next) {
        d3d12_descriptor_pool_destroy(pool);
        return 0;
    }
    pool->cpu_start = d3d12_heap_cpu_start(pool->heap);
    pool->stride = ID3D12Device_GetDescriptorHandleIncrementSize(device->device, type);
    pool->capacity = count;
    /* Taken in order at first */
    for (i = 0; i < count; i++) {
        pool->free_next[i] = i + 1u < count ? i + 1u : D3D12_DESCRIPTOR_POOL_NONE;
    }
    pool->free_first = 0;
    return 1;
}

void d3d12_descriptor_pool_destroy(d3d12_descriptor_pool_t* pool) {
    if (pool->heap) {
        ID3D12DescriptorHeap_Release(pool->heap);
    }
    free(pool->free_next);
    memset(pool, 0, sizeof(*pool));
}

uint32_t d3d12_descriptor_pool_take(d3d12_descriptor_pool_t* pool) {
    const uint32_t number = pool->free_first;
    if (number == D3D12_DESCRIPTOR_POOL_NONE || !pool->free_next) {
        return D3D12_DESCRIPTOR_POOL_NONE;
    }
    pool->free_first = pool->free_next[number];
    pool->used_count++;
    return number;
}

void d3d12_descriptor_pool_give_back(d3d12_descriptor_pool_t* pool, uint32_t number) {
    if (number >= pool->capacity) {
        return;
    }
    pool->free_next[number] = pool->free_first;
    pool->free_first = number;
    pool->used_count--;
}

D3D12_CPU_DESCRIPTOR_HANDLE d3d12_descriptor_pool_handle(const d3d12_descriptor_pool_t* pool,
                                                         uint32_t number) {
    D3D12_CPU_DESCRIPTOR_HANDLE handle;
    handle.ptr = pool->cpu_start.ptr + (size_t)number * pool->stride;
    return handle;
}
