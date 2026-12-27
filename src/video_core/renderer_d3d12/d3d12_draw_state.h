/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* What a draw sets on the command list beside its pipeline and its tables: viewports and
 * scissors, the blend factor, the stencil reference, the topology, and where its vertices
 * and indices are; and its vertex inputs, from the attributes the fetch shader names.
 *
 * The state is kept as the command list has it, and a draw gives the list only what is
 * other than the draw before had: most draws change none of it. A new command list has
 * nothing set (d3d12_draw_state_invalidate).
 *
 * Nothing here allocates. The drawing thread's. */

#ifndef SHADPS4_VIDEO_CORE_RENDERER_D3D12_DRAW_STATE_H
#define SHADPS4_VIDEO_CORE_RENDERER_D3D12_DRAW_STATE_H

#include "video_core/amdgpu/viewports.h"
#include "video_core/renderer_d3d12/d3d12_pipeline.h"

RETRO_BEGIN_DECLS

#define D3D12_DRAW_STATE_VIEWPORTS 1u
#define D3D12_DRAW_STATE_SCISSORS 2u
#define D3D12_DRAW_STATE_BLEND_FACTOR 4u
#define D3D12_DRAW_STATE_STENCIL_REF 8u
#define D3D12_DRAW_STATE_TOPOLOGY 16u
#define D3D12_DRAW_STATE_DEPTH_BOUNDS 32u
#define D3D12_DRAW_STATE_ALL 63u

typedef struct d3d12_draw_state {
    D3D12_VIEWPORT viewports[AMDGPU_VIEWPORTS_MAX];
    D3D12_RECT scissors[AMDGPU_VIEWPORTS_MAX];
    uint32_t viewport_count;
    /* A bit a viewport: the game's has y running the other way from Direct3D 12's (a
     * height above nought, which Vulkan draws as it is and Direct3D 12 has no viewport
     * for). The viewport set covers the same pixels; the vertex stage has to turn y round
     * and the pipeline its facing. */
    uint32_t viewports_y_turned;
    float blend_factor[4];
    uint32_t stencil_ref;
    float depth_bounds[2];
    int has_depth_bounds; /* the draw's pipeline has that test: else they are not given */
    uint32_t topology;    /* D3D12_PRIMITIVE_TOPOLOGY */
    uint32_t dirty;    /* D3D12_DRAW_STATE_*: what the list has yet to be given */
    /* As the list has them; none and 0 for nothing it is known to have */
    D3D12_VERTEX_BUFFER_VIEW vertex_views[D3D12_PIPELINE_VERTEX_INPUTS];
    uint32_t vertex_view_count;
    D3D12_INDEX_BUFFER_VIEW index_view;
} d3d12_draw_state_t;

/* Nothing is set on the command list: a new one, or one something else drew on */
void d3d12_draw_state_invalidate(d3d12_draw_state_t* state);

/* The registers' viewports (amdgpu_viewports, asked for depths within nought to one: all
 * Direct3D 12 has). None is one empty viewport, as a draw has to have one. */
void d3d12_draw_state_viewports(d3d12_draw_state_t* state, const amdgpu_viewport_t* viewports,
                                unsigned count);
void d3d12_draw_state_blend_factor(d3d12_draw_state_t* state, const float* rgba);
void d3d12_draw_state_stencil_ref(d3d12_draw_state_t* state, uint32_t ref);
/* NULL for a pipeline without the test */
void d3d12_draw_state_depth_bounds(d3d12_draw_state_t* state, const float* bounds);
void d3d12_draw_state_topology(d3d12_draw_state_t* state, uint32_t topology);

/* The first @count vertex buffers, and the index buffer: given to @list at once, if it has others.
 * Return whether they were. */
int d3d12_draw_state_vertices(d3d12_draw_state_t* state, ID3D12GraphicsCommandList* list,
                              const D3D12_VERTEX_BUFFER_VIEW* views, uint32_t count);
int d3d12_draw_state_indices(d3d12_draw_state_t* state, ID3D12GraphicsCommandList* list,
                             const D3D12_INDEX_BUFFER_VIEW* view);

/* Gives @list what it has not got. Returns what was given (D3D12_DRAW_STATE_*). */
uint32_t d3d12_draw_state_commit(d3d12_draw_state_t* state, ID3D12GraphicsCommandList* list);

/* --- Vertex inputs --- */

/* How an attribute's values go with the vertices (the fetch shader's instance id types) */
#define D3D12_VERTEX_STEP_VERTEX 0u
#define D3D12_VERTEX_STEP_OVER_RATE_0 1u
#define D3D12_VERTEX_STEP_OVER_RATE_1 2u
#define D3D12_VERTEX_STEP_INSTANCE 3u

/* An attribute of the fetch shader, with the buffer its descriptor names */
typedef struct d3d12_vertex_attribute {
    uint64_t address; /* in the game's memory; 0 for none */
    uint32_t size;    /* bytes; 0 for none */
    uint32_t stride;
    /* The emulated GPU's pair, after its own remapping (Buffer::GetDataFmt and
     * GetNumberFmt: scaled numbers come as integers, which the shader converts) */
    uint8_t data_format;
    uint8_t number_format;
    uint8_t step; /* D3D12_VERTEX_STEP_* */
    uint8_t reserved;
} d3d12_vertex_attribute_t;

/* A pipeline key's vertex inputs for @count attributes (no more than
 * D3D12_PIPELINE_VERTEX_INPUTS): attribute i is the shader's TEXCOORD<i> and reads buffer
 * slot i from its start, as the Vulkan renderer's are. A pair Direct3D 12 has no format
 * for gets the nearest (liverpool_d3d12_surface_format_or_near). */
void d3d12_vertex_inputs_key(const d3d12_vertex_attribute_t* attributes, unsigned count,
                             uint32_t step_rate_0, uint32_t step_rate_1,
                             d3d12_pipeline_vertex_input_t* out);

/* A stretch of the game's memory a draw's vertex buffers are in */
typedef struct d3d12_vertex_range {
    uint64_t begin;
    uint64_t end;
    /* Where the renderer has put it: the GPU's address of the byte at begin */
    uint64_t gpu_address;
} d3d12_vertex_range_t;

/* The stretches the attributes' buffers cover, lowest first, those that touch or overlap
 * made one (attributes read from one vertex buffer at different offsets, mostly): each is
 * put where the GPU reads it once, not once an attribute. @out has room for @count.
 * Returns how many. */
unsigned d3d12_vertex_ranges(const d3d12_vertex_attribute_t* attributes, unsigned count,
                             d3d12_vertex_range_t* out);

/* The views to bind, one an attribute in slot order, once each range has its gpu_address.
 * An attribute without a buffer gets an empty view. */
void d3d12_vertex_views(const d3d12_vertex_attribute_t* attributes, unsigned count,
                        const d3d12_vertex_range_t* ranges, unsigned range_count,
                        D3D12_VERTEX_BUFFER_VIEW* out);

RETRO_END_DECLS

#endif
