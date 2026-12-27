/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "video_core/renderer_d3d12/d3d12_draw_state.h"

#include <string.h>

#include "video_core/renderer_d3d12/liverpool_to_d3d12.h"

void d3d12_draw_state_invalidate(d3d12_draw_state_t* state) {
    state->dirty = D3D12_DRAW_STATE_ALL;
    state->vertex_view_count = 0;
    memset(&state->index_view, 0, sizeof(state->index_view));
}

void d3d12_draw_state_viewports(d3d12_draw_state_t* state, const amdgpu_viewport_t* viewports,
                                unsigned count) {
    D3D12_VIEWPORT set[AMDGPU_VIEWPORTS_MAX];
    D3D12_RECT rects[AMDGPU_VIEWPORTS_MAX];
    uint32_t y_turned = 0;
    unsigned i;
    /* Zeroed whole, so that two sets can be compared as bytes */
    memset(set, 0, sizeof(set));
    memset(rects, 0, sizeof(rects));
    if (count > AMDGPU_VIEWPORTS_MAX) {
        count = AMDGPU_VIEWPORTS_MAX;
    }
    for (i = 0; i < count; i++) {
        const amdgpu_viewport_t* const in = &viewports[i];
        set[i].TopLeftX = in->x;
        if (in->height < 0.f) {
            /* The game's own: its y scale is below nought, the top of the picture at the
             * top. Vulkan is given the bottom edge and a height below nought for it;
             * Direct3D 12 the top edge and the height. */
            set[i].TopLeftY = in->y + in->height;
            set[i].Height = -in->height;
        } else {
            set[i].TopLeftY = in->y;
            set[i].Height = in->height;
            y_turned |= 1u << i;
        }
        set[i].Width = in->width;
        set[i].MinDepth = in->min_depth;
        set[i].MaxDepth = in->max_depth;
        rects[i].left = (LONG)in->scissor_x;
        rects[i].top = (LONG)in->scissor_y;
        rects[i].right = (LONG)(in->scissor_x + (int32_t)in->scissor_width);
        rects[i].bottom = (LONG)(in->scissor_y + (int32_t)in->scissor_height);
    }
    if (count == 0) {
        /* A draw has to have a viewport: one nothing is drawn through */
        set[0].TopLeftX = -1.f;
        set[0].TopLeftY = -1.f;
        set[0].Width = 1.f;
        set[0].Height = 1.f;
        set[0].MaxDepth = 1.f;
        rects[0].right = 1;
        rects[0].bottom = 1;
        count = 1;
    }
    if (state->viewport_count != count ||
        memcmp(state->viewports, set, count * sizeof(set[0])) != 0) {
        memcpy(state->viewports, set, count * sizeof(set[0]));
        state->dirty |= D3D12_DRAW_STATE_VIEWPORTS;
    }
    if (state->viewport_count != count ||
        memcmp(state->scissors, rects, count * sizeof(rects[0])) != 0) {
        memcpy(state->scissors, rects, count * sizeof(rects[0]));
        state->dirty |= D3D12_DRAW_STATE_SCISSORS;
    }
    state->viewport_count = count;
    state->viewports_y_turned = y_turned;
}

void d3d12_draw_state_blend_factor(d3d12_draw_state_t* state, const float* rgba) {
    if (memcmp(state->blend_factor, rgba, sizeof(state->blend_factor)) != 0) {
        memcpy(state->blend_factor, rgba, sizeof(state->blend_factor));
        state->dirty |= D3D12_DRAW_STATE_BLEND_FACTOR;
    }
}

void d3d12_draw_state_stencil_ref(d3d12_draw_state_t* state, uint32_t ref) {
    if (state->stencil_ref != ref) {
        state->stencil_ref = ref;
        state->dirty |= D3D12_DRAW_STATE_STENCIL_REF;
    }
}

void d3d12_draw_state_depth_bounds(d3d12_draw_state_t* state, const float* bounds) {
    state->has_depth_bounds = bounds != NULL;
    if (bounds && memcmp(state->depth_bounds, bounds, sizeof(state->depth_bounds)) != 0) {
        memcpy(state->depth_bounds, bounds, sizeof(state->depth_bounds));
        state->dirty |= D3D12_DRAW_STATE_DEPTH_BOUNDS;
    }
}

void d3d12_draw_state_topology(d3d12_draw_state_t* state, uint32_t topology) {
    if (state->topology != topology) {
        state->topology = topology;
        state->dirty |= D3D12_DRAW_STATE_TOPOLOGY;
    }
}

int d3d12_draw_state_vertices(d3d12_draw_state_t* state, ID3D12GraphicsCommandList* list,
                              const D3D12_VERTEX_BUFFER_VIEW* views, uint32_t count) {
    if (count <= state->vertex_view_count &&
        memcmp(state->vertex_views, views, count * sizeof(views[0])) == 0) {
        return 0;
    }
    memcpy(state->vertex_views, views, count * sizeof(views[0]));
    if (count > state->vertex_view_count) {
        state->vertex_view_count = count;
    }
    ID3D12GraphicsCommandList_IASetVertexBuffers(list, 0, count, views);
    return 1;
}

int d3d12_draw_state_indices(d3d12_draw_state_t* state, ID3D12GraphicsCommandList* list,
                             const D3D12_INDEX_BUFFER_VIEW* view) {
    if (memcmp(&state->index_view, view, sizeof(*view)) == 0) {
        return 0;
    }
    state->index_view = *view;
    ID3D12GraphicsCommandList_IASetIndexBuffer(list, view);
    return 1;
}

uint32_t d3d12_draw_state_commit(d3d12_draw_state_t* state, ID3D12GraphicsCommandList* list) {
    const uint32_t kept = state->has_depth_bounds ? 0 : D3D12_DRAW_STATE_DEPTH_BOUNDS;
    const uint32_t dirty = state->dirty & ~kept;
    if (dirty == 0) {
        return 0;
    }
    if (dirty & D3D12_DRAW_STATE_VIEWPORTS) {
        ID3D12GraphicsCommandList_RSSetViewports(list, state->viewport_count, state->viewports);
    }
    if (dirty & D3D12_DRAW_STATE_SCISSORS) {
        ID3D12GraphicsCommandList_RSSetScissorRects(list, state->viewport_count, state->scissors);
    }
    if (dirty & D3D12_DRAW_STATE_BLEND_FACTOR) {
        ID3D12GraphicsCommandList_OMSetBlendFactor(list, state->blend_factor);
    }
    if (dirty & D3D12_DRAW_STATE_STENCIL_REF) {
        ID3D12GraphicsCommandList_OMSetStencilRef(list, state->stencil_ref);
    }
    if (dirty & D3D12_DRAW_STATE_DEPTH_BOUNDS) {
        ID3D12GraphicsCommandList1* list1 = NULL;
        if (SUCCEEDED(ID3D12GraphicsCommandList_QueryInterface(
                list, &IID_ID3D12GraphicsCommandList1, (void**)&list1))) {
            ID3D12GraphicsCommandList1_OMSetDepthBounds(list1, state->depth_bounds[0],
                                                        state->depth_bounds[1]);
            ID3D12GraphicsCommandList1_Release(list1);
        }
    }
    if (dirty & D3D12_DRAW_STATE_TOPOLOGY) {
        ID3D12GraphicsCommandList_IASetPrimitiveTopology(list,
                                                         (D3D12_PRIMITIVE_TOPOLOGY)state->topology);
    }
    state->dirty = 0;
    return dirty;
}

void d3d12_vertex_inputs_key(const d3d12_vertex_attribute_t* attributes, unsigned count,
                             uint32_t step_rate_0, uint32_t step_rate_1,
                             d3d12_pipeline_vertex_input_t* out) {
    unsigned i;
    if (count > D3D12_PIPELINE_VERTEX_INPUTS) {
        count = D3D12_PIPELINE_VERTEX_INPUTS;
    }
    /* Whole, the gaps too: a key is compared and hashed as bytes */
    memset(out, 0, count * sizeof(out[0]));
    for (i = 0; i < count; i++) {
        const d3d12_vertex_attribute_t* const attribute = &attributes[i];
        liverpool_d3d12_format_t format;
        out[i].semantic_index = (uint8_t)i;
        out[i].buffer_slot = (uint8_t)i;
        if (liverpool_d3d12_surface_format(attribute->data_format, attribute->number_format,
                                           &format)) {
            out[i].format = (uint16_t)format.format;
        } else {
            out[i].format = (uint16_t)liverpool_d3d12_surface_format_or_near(
                attribute->data_format, attribute->number_format);
        }
        if (attribute->step != D3D12_VERTEX_STEP_VERTEX) {
            out[i].per_instance = 1;
            out[i].step_rate = attribute->step == D3D12_VERTEX_STEP_OVER_RATE_0   ? step_rate_0
                               : attribute->step == D3D12_VERTEX_STEP_OVER_RATE_1 ? step_rate_1
                                                                                  : 1u;
        }
    }
}

unsigned d3d12_vertex_ranges(const d3d12_vertex_attribute_t* attributes, unsigned count,
                             d3d12_vertex_range_t* out) {
    unsigned range_count = 0;
    unsigned merged = 0;
    unsigned i;
    /* By where they begin; there are no more than a vertex shader's few inputs */
    for (i = 0; i < count; i++) {
        unsigned j;
        uint64_t begin;
        uint64_t end;
        if (attributes[i].address == 0 || attributes[i].size == 0) {
            continue;
        }
        begin = attributes[i].address;
        end = begin + attributes[i].size;
        for (j = range_count; j > 0 && begin < out[j - 1].begin; j--) {
            out[j] = out[j - 1];
        }
        out[j].begin = begin;
        out[j].end = end;
        out[j].gpu_address = 0;
        range_count++;
    }
    if (range_count == 0) {
        return 0;
    }
    for (i = 1; i < range_count; i++) {
        if (out[merged].end < out[i].begin) {
            out[++merged] = out[i];
        } else if (out[merged].end < out[i].end) {
            out[merged].end = out[i].end;
        }
    }
    return merged + 1;
}

void d3d12_vertex_views(const d3d12_vertex_attribute_t* attributes, unsigned count,
                        const d3d12_vertex_range_t* ranges, unsigned range_count,
                        D3D12_VERTEX_BUFFER_VIEW* out) {
    unsigned i;
    for (i = 0; i < count; i++) {
        const d3d12_vertex_attribute_t* const attribute = &attributes[i];
        unsigned r;
        out[i].BufferLocation = 0;
        out[i].SizeInBytes = 0;
        out[i].StrideInBytes = attribute->stride;
        if (attribute->address == 0 || attribute->size == 0) {
            continue;
        }
        for (r = 0; r < range_count; r++) {
            if (attribute->address >= ranges[r].begin && attribute->address < ranges[r].end) {
                out[i].BufferLocation =
                    ranges[r].gpu_address + (attribute->address - ranges[r].begin);
                out[i].SizeInBytes = attribute->size;
                break;
            }
        }
    }
}
