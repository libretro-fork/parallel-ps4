/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* What each stage's descriptor tables held last, for the Direct3D 12 renderer's draws.
 *
 * One draw after another reads mostly the same: the same pictures through the same samplers, and
 * the buffers that did not change. A stage's descriptors are written into a heap of the CPU's own,
 * each under a name that says all of it, and only where the one there has another. The heap
 * shaders read gets them by one copy, and none where the last one there has them all; then the
 * table that is set stays set. A set of samplers is looked for when what the game asks for is
 * another than the stage's last.
 *
 * All made once; the drawing thread's. */

#ifndef SHADPS4_VIDEO_CORE_RENDERER_D3D12_STAGE_TABLES_H
#define SHADPS4_VIDEO_CORE_RENDERER_D3D12_STAGE_TABLES_H

#include "video_core/renderer_d3d12/d3d12_descriptors.h"
#include "video_core/renderer_d3d12/d3d12_pipeline.h"

RETRO_BEGIN_DECLS

/* The stages of draws, and that of dispatches */
#define D3D12_STAGE_TABLES_COMPUTE D3D12_PIPELINE_STAGES
#define D3D12_STAGE_TABLES (D3D12_PIPELINE_STAGES + 1u)

/* What a descriptor is of */
#define D3D12_VIEW_NAME_SAMPLED 1u
#define D3D12_VIEW_NAME_WRITTEN 2u
#define D3D12_VIEW_NAME_BUFFER 3u
#define D3D12_VIEW_NAME_BUFFER_WRITTEN 4u
#define D3D12_VIEW_NAME_NOTHING 5u

/* All there is to a descriptor. Two that are the same byte for byte are one: set whole. */
typedef struct d3d12_view_name {
    /* The resource, by its number (d3d12_device_t::resource_count), which no other has, now or
     * later: its address can be another's once it is gone. 0: one of no number, whose descriptor is
     * written each time. */
    uint64_t resource_number;
    uint32_t view_type; /* D3D12_VIEW_NAME_* */
    uint32_t view_words[5];
} d3d12_view_name_t;

typedef struct d3d12_stage_sampler {
    uint64_t words[2];
    float border[4];
    float more_bias;
    uint32_t sampler_kind; /* the caller's; 0: a number the shader passes over */
} d3d12_stage_sampler_t;

typedef struct d3d12_stage_table {
    d3d12_view_name_t names[DXIL_EMIT_RESOURCES_MAX];
    /* The last copy shaders can read: of the first @copied_count, in batch @copied_batch of the
     * ring. 0: something was written since. */
    D3D12_GPU_DESCRIPTOR_HANDLE copied_at;
    uint32_t copied_batch;
    uint32_t copied_count;
    d3d12_stage_sampler_t samplers[D3D12_SAMPLER_TABLE_SAMPLERS];
    uint32_t sampler_count; /* 0: none yet */
    uint32_t sampler_generation;
    D3D12_GPU_DESCRIPTOR_HANDLE samplers_at;
} d3d12_stage_table_t;

typedef struct d3d12_stage_tables {
    ID3D12DescriptorHeap* heap; /* D3D12_STAGE_TABLES times DXIL_EMIT_RESOURCES_MAX */
    D3D12_CPU_DESCRIPTOR_HANDLE cpu_start;
    uint32_t stride;
    uint32_t views_written; /* and copies made, since the start */
    uint32_t tables_copied;
    uint64_t bound[2u * D3D12_PIPELINE_STAGES]; /* what each of a draw's root parameters is */
    d3d12_stage_table_t stages[D3D12_STAGE_TABLES];
} d3d12_stage_tables_t;

/* Returns 0 if the device gives no heap. */
int d3d12_stage_tables_create(d3d12_stage_tables_t* tables, d3d12_device_t* device);
void d3d12_stage_tables_destroy(d3d12_stage_tables_t* tables);

/* Descriptor @at of the stage is to be @name's. 1: it has to be written, at *@descriptor; 0: it is
 * there. */
int d3d12_stage_tables_wants(d3d12_stage_tables_t* tables, uint32_t stage, uint32_t at,
                             const d3d12_view_name_t* name,
                             D3D12_CPU_DESCRIPTOR_HANDLE* descriptor);

/* The stage's first @count descriptors, each of them asked for since the draw began, where shaders
 * read them. Returns 0 as d3d12_descriptor_ring_take does. */
int d3d12_stage_tables_get(d3d12_stage_tables_t* tables, uint32_t stage, uint32_t count,
                           d3d12_descriptor_ring_t* ring, d3d12_device_t* device,
                           D3D12_GPU_DESCRIPTOR_HANDLE* table, int* needs_submit);

/* The table of the @count @samplers, each set whole, if they are the stage's last. Else 0: it is
 * then found otherwise, and kept with them (d3d12_stage_tables_keep_samplers). */
int d3d12_stage_tables_samplers(const d3d12_stage_tables_t* tables, uint32_t stage,
                                const d3d12_stage_sampler_t* samplers, uint32_t count,
                                const d3d12_sampler_tables_t* made,
                                D3D12_GPU_DESCRIPTOR_HANDLE* table);
void d3d12_stage_tables_keep_samplers(d3d12_stage_tables_t* tables, uint32_t stage,
                                      const d3d12_stage_sampler_t* samplers, uint32_t count,
                                      const d3d12_sampler_tables_t* made,
                                      D3D12_GPU_DESCRIPTOR_HANDLE table);

/* A root signature for draws was set: none of its parameters is */
void d3d12_stage_tables_unbound(d3d12_stage_tables_t* tables);
/* Sets the draws' root parameter, unless it is that already */
void d3d12_stage_tables_bind(d3d12_stage_tables_t* tables, ID3D12GraphicsCommandList* list,
                             uint32_t parameter, D3D12_GPU_DESCRIPTOR_HANDLE table);

RETRO_END_DECLS

#endif
