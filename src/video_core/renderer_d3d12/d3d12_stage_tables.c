/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "video_core/renderer_d3d12/d3d12_stage_tables.h"

#include <string.h>

int d3d12_stage_tables_create(d3d12_stage_tables_t* tables, d3d12_device_t* device) {
    D3D12_DESCRIPTOR_HEAP_DESC desc;
    memset(tables, 0, sizeof(*tables));
    memset(&desc, 0, sizeof(desc));
    desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    desc.NumDescriptors = D3D12_STAGE_TABLES * DXIL_EMIT_RESOURCES_MAX;
    if (FAILED(ID3D12Device_CreateDescriptorHeap(device->device, &desc, &IID_ID3D12DescriptorHeap,
                                                 (void**)&tables->heap))) {
        tables->heap = NULL;
        return 0;
    }
    tables->cpu_start = d3d12_heap_cpu_start(tables->heap);
    tables->stride = ID3D12Device_GetDescriptorHandleIncrementSize(device->device, desc.Type);
    return 1;
}

void d3d12_stage_tables_destroy(d3d12_stage_tables_t* tables) {
    if (tables->heap) {
        ID3D12DescriptorHeap_Release(tables->heap);
    }
    memset(tables, 0, sizeof(*tables));
}

static D3D12_CPU_DESCRIPTOR_HANDLE stage_tables_handle(const d3d12_stage_tables_t* tables,
                                                       uint32_t stage, uint32_t at) {
    D3D12_CPU_DESCRIPTOR_HANDLE handle;
    handle.ptr = tables->cpu_start.ptr +
                 ((size_t)stage * DXIL_EMIT_RESOURCES_MAX + at) * (size_t)tables->stride;
    return handle;
}

int d3d12_stage_tables_wants(d3d12_stage_tables_t* tables, uint32_t stage, uint32_t at,
                             const d3d12_view_name_t* name,
                             D3D12_CPU_DESCRIPTOR_HANDLE* descriptor) {
    d3d12_stage_table_t* const table = &tables->stages[stage];
    if (name->resource_number != 0 && memcmp(&table->names[at], name, sizeof(*name)) == 0) {
        return 0;
    }
    table->names[at] = *name;
    table->copied_count = 0;
    tables->views_written++;
    *descriptor = stage_tables_handle(tables, stage, at);
    return 1;
}

int d3d12_stage_tables_get(d3d12_stage_tables_t* tables, uint32_t stage, uint32_t count,
                           d3d12_descriptor_ring_t* ring, d3d12_device_t* device,
                           D3D12_GPU_DESCRIPTOR_HANDLE* table, int* needs_submit) {
    d3d12_stage_table_t* const kept = &tables->stages[stage];
    D3D12_CPU_DESCRIPTOR_HANDLE to;
    *needs_submit = 0;
    if (count <= kept->copied_count && kept->copied_batch == ring->batch_number) {
        *table = kept->copied_at;
        return 1;
    }
    if (!d3d12_descriptor_ring_take(ring, device, count, &to, table, needs_submit)) {
        return 0;
    }
    ID3D12Device_CopyDescriptorsSimple(device->device, count, to,
                                       stage_tables_handle(tables, stage, 0),
                                       D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    tables->tables_copied++;
    kept->copied_at = *table;
    kept->copied_batch = ring->batch_number;
    kept->copied_count = count;
    return 1;
}

int d3d12_stage_tables_samplers(const d3d12_stage_tables_t* tables, uint32_t stage,
                                const d3d12_stage_sampler_t* samplers, uint32_t count,
                                const d3d12_sampler_tables_t* made,
                                D3D12_GPU_DESCRIPTOR_HANDLE* table) {
    const d3d12_stage_table_t* const kept = &tables->stages[stage];
    if (count == 0 || count != kept->sampler_count ||
        kept->sampler_generation != made->generation ||
        memcmp(kept->samplers, samplers, count * sizeof(samplers[0])) != 0) {
        return 0;
    }
    *table = kept->samplers_at;
    return 1;
}

void d3d12_stage_tables_keep_samplers(d3d12_stage_tables_t* tables, uint32_t stage,
                                      const d3d12_stage_sampler_t* samplers, uint32_t count,
                                      const d3d12_sampler_tables_t* made,
                                      D3D12_GPU_DESCRIPTOR_HANDLE table) {
    d3d12_stage_table_t* const kept = &tables->stages[stage];
    memcpy(kept->samplers, samplers, count * sizeof(samplers[0]));
    kept->sampler_count = count;
    kept->sampler_generation = made->generation;
    kept->samplers_at = table;
}

void d3d12_stage_tables_unbound(d3d12_stage_tables_t* tables) {
    memset(tables->bound, 0, sizeof(tables->bound));
}

void d3d12_stage_tables_bind(d3d12_stage_tables_t* tables, ID3D12GraphicsCommandList* list,
                             uint32_t parameter, D3D12_GPU_DESCRIPTOR_HANDLE table) {
    if (tables->bound[parameter] != table.ptr) {
        tables->bound[parameter] = table.ptr;
        ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(list, parameter, table);
    }
}
