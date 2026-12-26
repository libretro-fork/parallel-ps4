/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The Direct3D 12 renderer's descriptors.
 *
 * - The heap shaders read buffers and images from (d3d12_descriptor_ring_t): one heap, made
 *   once, handed out in a circle (d3d12_ring.h). A draw's tables are written into it where
 *   they are taken and are the GPU's until its batch is done.
 * - Sampler tables (d3d12_sampler_tables_t): Direct3D 12 has few sampler descriptors
 *   (2048 in the heap shaders read), and a game few different sets of samplers: each set
 *   a stage uses is written into the heap once and found again by what it holds.
 * - Descriptors only the CPU names (d3d12_descriptor_pool_t): the views draws are made
 *   into, and views kept to be copied into a draw's table. Taken and given back one by one.
 *
 * All made once at their full size; nothing is allocated as draws are made. The drawing
 * thread's. */

#ifndef SHADPS4_VIDEO_CORE_RENDERER_D3D12_DESCRIPTORS_H
#define SHADPS4_VIDEO_CORE_RENDERER_D3D12_DESCRIPTORS_H

#include "video_core/renderer_d3d12/d3d12_device.h"
#include "video_core/renderer_d3d12/d3d12_ring.h"

RETRO_BEGIN_DECLS

typedef struct d3d12_descriptor_ring {
    ID3D12DescriptorHeap* heap;
    D3D12_CPU_DESCRIPTOR_HANDLE cpu_start;
    D3D12_GPU_DESCRIPTOR_HANDLE gpu_start;
    uint32_t stride;
    uint32_t batch_number; /* another after each d3d12_descriptor_ring_commit */
    d3d12_ring_t ring;
} d3d12_descriptor_ring_t;

/* A heap of @count descriptors of buffers and images, which shaders read. Returns 0 if the
 * device gives none. */
int d3d12_descriptor_ring_create(d3d12_descriptor_ring_t* descriptors, d3d12_device_t* device,
                                 uint32_t count);
void d3d12_descriptor_ring_destroy(d3d12_descriptor_ring_t* descriptors);

/* @count descriptors in a row, for one table: where the CPU writes them and where the GPU
 * finds them. Returns 0 with *@needs_submit set when the batch being recorded has to be
 * given to the GPU first, and with it clear when more is asked for than the heap holds.
 * Waits, on the fence's event, only if the circle has come round to what the GPU still
 * reads. */
int d3d12_descriptor_ring_take(d3d12_descriptor_ring_t* descriptors, d3d12_device_t* device,
                               uint32_t count, D3D12_CPU_DESCRIPTOR_HANDLE* cpu,
                               D3D12_GPU_DESCRIPTOR_HANDLE* gpu, int* needs_submit);
void d3d12_descriptor_ring_commit(d3d12_descriptor_ring_t* descriptors, uint64_t mark);

/* Sampler tables */
#define D3D12_SAMPLER_TABLE_SAMPLERS 16u /* DXIL_EMIT_SAMPLERS_MAX */
#define D3D12_SAMPLER_TABLES 512u
#define D3D12_SAMPLER_HEAP 2048u /* the most Direct3D 12 lets shaders read */

typedef struct d3d12_sampler_table {
    uint64_t table_hash;
    uint16_t first_descriptor;
    uint16_t sampler_count;
    D3D12_SAMPLER_DESC samplers[D3D12_SAMPLER_TABLE_SAMPLERS];
} d3d12_sampler_table_t;

typedef struct d3d12_sampler_tables {
    ID3D12DescriptorHeap* heap;
    D3D12_CPU_DESCRIPTOR_HANDLE cpu_start;
    D3D12_GPU_DESCRIPTOR_HANDLE gpu_start;
    uint32_t stride;
    uint32_t generation; /* another after each d3d12_sampler_tables_reset */
    uint32_t descriptors_used;
    uint32_t table_count;
    /* A table's number plus one by its hash; 0: free */
    uint16_t slots[2u * D3D12_SAMPLER_TABLES];
    d3d12_sampler_table_t* tables; /* D3D12_SAMPLER_TABLES of them, made once */
} d3d12_sampler_tables_t;

int d3d12_sampler_tables_create(d3d12_sampler_tables_t* tables, d3d12_device_t* device);
void d3d12_sampler_tables_destroy(d3d12_sampler_tables_t* tables);

/* The table of these @count samplers (1 to D3D12_SAMPLER_TABLE_SAMPLERS, each wholly set:
 * liverpool_d3d12_sampler), in the order given: found, or written into the heap. Returns 0
 * when there is room for no more: every table is then in use by draws given to the GPU,
 * and the caller waits for those and calls d3d12_sampler_tables_reset. */
int d3d12_sampler_tables_get(d3d12_sampler_tables_t* tables, d3d12_device_t* device,
                             const D3D12_SAMPLER_DESC* samplers, uint32_t count,
                             D3D12_GPU_DESCRIPTOR_HANDLE* table);

/* Forgets every table: when the GPU is done with every draw that used one. */
void d3d12_sampler_tables_reset(d3d12_sampler_tables_t* tables);

/* Descriptors only the CPU names */
#define D3D12_DESCRIPTOR_POOL_NONE 0xffffffffu

typedef struct d3d12_descriptor_pool {
    ID3D12DescriptorHeap* heap;
    D3D12_CPU_DESCRIPTOR_HANDLE cpu_start;
    uint32_t stride;
    uint32_t capacity;
    uint32_t used_count;
    uint32_t free_first; /* the first free one; D3D12_DESCRIPTOR_POOL_NONE: none */
    uint32_t* free_next; /* for each free one, the next */
} d3d12_descriptor_pool_t;

/* @count descriptors of @type (render target views, depth stencil views, or views of
 * buffers and images kept for copying). Returns 0 if the device gives none. */
int d3d12_descriptor_pool_create(d3d12_descriptor_pool_t* pool, d3d12_device_t* device,
                                 D3D12_DESCRIPTOR_HEAP_TYPE type, uint32_t count);
void d3d12_descriptor_pool_destroy(d3d12_descriptor_pool_t* pool);

/* One descriptor's number; D3D12_DESCRIPTOR_POOL_NONE when all are taken. */
uint32_t d3d12_descriptor_pool_take(d3d12_descriptor_pool_t* pool);
void d3d12_descriptor_pool_give_back(d3d12_descriptor_pool_t* pool, uint32_t number);
D3D12_CPU_DESCRIPTOR_HANDLE d3d12_descriptor_pool_handle(const d3d12_descriptor_pool_t* pool,
                                                         uint32_t number);

RETRO_END_DECLS

#endif
