/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* What a Direct3D 12 draw sets beside its pipeline (d3d12_draw_state.c): the
 * registers' viewports as Direct3D 12 has them, the state given to a command
 * list only where it is other than the list has, and a draw's vertex inputs
 * from the fetch shader's attributes. The command list is a real one where
 * there is a Direct3D 12 to make it. */

#include <stdio.h>
#include <string.h>

#include "video_core/renderer_d3d12/d3d12_commands.h"
#include "video_core/renderer_d3d12/d3d12_draw_state.h"
#include "video_core/renderer_d3d12/liverpool_to_d3d12.h"

static int failures;

static void check(int ok, const char* what) {
    if (!ok) {
        printf("d3d12_draw_state_test: FAILED: %s\n", what);
        failures++;
    }
}

static void viewports(void) {
    static d3d12_draw_state_t state;
    amdgpu_viewport_t in[2];
    memset(&state, 0, sizeof(state));
    d3d12_draw_state_invalidate(&state);
    state.dirty = 0;
    memset(in, 0, sizeof(in));
    /* The usual picture, as Vulkan is given it: from the bottom edge, a height
     * below nought */
    in[0].x = 0.f;
    in[0].y = 1080.f;
    in[0].width = 1920.f;
    in[0].height = -1080.f;
    in[0].max_depth = 1.f;
    in[0].scissor_x = 10;
    in[0].scissor_y = 20;
    in[0].scissor_width = 100;
    in[0].scissor_height = 200;
    /* And one whose y runs the other way */
    in[1].x = 8.f;
    in[1].y = 16.f;
    in[1].width = 32.f;
    in[1].height = 64.f;
    in[1].min_depth = 0.25f;
    in[1].max_depth = 0.75f;
    in[1].scissor_x = -5;
    in[1].scissor_width = 5;
    in[1].scissor_height = 7;
    d3d12_draw_state_viewports(&state, in, 2);
    check(state.viewport_count == 2 &&
              state.dirty == (D3D12_DRAW_STATE_VIEWPORTS | D3D12_DRAW_STATE_SCISSORS),
          "two viewports and their scissors to set");
    check(state.viewports[0].TopLeftX == 0.f && state.viewports[0].TopLeftY == 0.f &&
              state.viewports[0].Width == 1920.f && state.viewports[0].Height == 1080.f &&
              state.viewports[0].MinDepth == 0.f && state.viewports[0].MaxDepth == 1.f,
          "the usual picture: from its top edge");
    check(state.scissors[0].left == 10 && state.scissors[0].top == 20 &&
              state.scissors[0].right == 110 && state.scissors[0].bottom == 220,
          "a scissor's edges");
    check(state.viewports[1].TopLeftY == 16.f && state.viewports[1].Height == 64.f &&
              state.viewports[1].MinDepth == 0.25f && state.viewports[1].MaxDepth == 0.75f,
          "the other way round: the same pixels");
    check(state.viewports_y_turned == 2u, "and it is said which has y turned");
    check(state.scissors[1].left == -5 && state.scissors[1].right == 0 &&
              state.scissors[1].bottom == 7,
          "a scissor left of the picture");
    state.dirty = 0;
    d3d12_draw_state_viewports(&state, in, 2);
    check(state.dirty == 0, "the same again is nothing to set");
    in[1].scissor_height = 8;
    d3d12_draw_state_viewports(&state, in, 2);
    check(state.dirty == D3D12_DRAW_STATE_SCISSORS, "another scissor is only that");
    state.dirty = 0;
    d3d12_draw_state_viewports(&state, in, 1);
    check(state.dirty == (D3D12_DRAW_STATE_VIEWPORTS | D3D12_DRAW_STATE_SCISSORS) &&
              state.viewport_count == 1 && state.viewports_y_turned == 0,
          "fewer viewports are both to set");
    state.dirty = 0;
    d3d12_draw_state_viewports(&state, in, 0);
    check(state.viewport_count == 1 && state.viewports[0].TopLeftX == -1.f &&
              state.viewports[0].Width == 1.f && state.scissors[0].right == 1,
          "no viewport is one nothing is drawn through");
}

static void vertex_inputs(void) {
    d3d12_vertex_attribute_t attributes[5];
    d3d12_pipeline_vertex_input_t inputs[5];
    d3d12_pipeline_vertex_input_t zero;
    d3d12_vertex_range_t ranges[5];
    D3D12_VERTEX_BUFFER_VIEW views[5];
    unsigned count;
    memset(attributes, 0, sizeof(attributes));
    memset(inputs, 0xa5, sizeof(inputs));
    memset(&zero, 0, sizeof(zero));
    /* A position and a normal in one buffer, 24 bytes a vertex */
    attributes[0].address = 0x10000;
    attributes[0].size = 24 * 99 + 12;
    attributes[0].stride = 24;
    attributes[0].data_format = LIVERPOOL_FORMAT_32_32_32;
    attributes[0].number_format = LIVERPOOL_NUMBER_FLOAT;
    attributes[1] = attributes[0];
    attributes[1].address = 0x1000c;
    /* A colour in a buffer after it, with room between */
    attributes[2].address = 0x20000;
    attributes[2].size = 400;
    attributes[2].stride = 4;
    attributes[2].data_format = LIVERPOOL_FORMAT_8_8_8_8;
    attributes[2].number_format = LIVERPOOL_NUMBER_UNORM;
    /* An attribute with no buffer */
    attributes[3].stride = 16;
    attributes[3].data_format = LIVERPOOL_FORMAT_32_32_32_32;
    attributes[3].number_format = LIVERPOOL_NUMBER_FLOAT;
    attributes[3].step = D3D12_VERTEX_STEP_OVER_RATE_1;
    /* An instance's values, before the others in memory */
    attributes[4].address = 0x8000;
    attributes[4].size = 64;
    attributes[4].stride = 8;
    attributes[4].data_format = LIVERPOOL_FORMAT_16_16_16_16;
    attributes[4].number_format = LIVERPOOL_NUMBER_UINT;
    attributes[4].step = D3D12_VERTEX_STEP_INSTANCE;

    d3d12_vertex_inputs_key(attributes, 5, 3, 7, inputs);
    check(inputs[0].semantic_index == 0 && inputs[0].buffer_slot == 0 &&
              inputs[0].format == DXGI_FORMAT_R32G32B32_FLOAT && inputs[0].per_instance == 0 &&
              inputs[0].offset == 0 && inputs[0].step_rate == 0,
          "a position: its own slot, from the buffer's start");
    check(inputs[1].semantic_index == 1 && inputs[1].buffer_slot == 1 &&
              inputs[2].format == DXGI_FORMAT_R8G8B8A8_UNORM,
          "attribute n is input n in slot n");
    check(inputs[3].per_instance == 1 && inputs[3].step_rate == 7 &&
              inputs[3].format == DXGI_FORMAT_R32G32B32A32_FLOAT,
          "over the second step rate");
    check(inputs[4].per_instance == 1 && inputs[4].step_rate == 1 &&
              inputs[4].format == DXGI_FORMAT_R16G16B16A16_UINT,
          "an instance's, one a step");
    inputs[0].semantic_index = 0;
    inputs[0].buffer_slot = 0;
    inputs[0].format = 0;
    check(memcmp(&inputs[0], &zero, sizeof(zero)) == 0, "the gaps of a key's input are zero");

    count = d3d12_vertex_ranges(attributes, 5, ranges);
    check(count == 3, "three stretches of memory for four buffers");
    check(ranges[0].begin == 0x8000 && ranges[0].end == 0x8040, "lowest first");
    check(ranges[1].begin == 0x10000 && ranges[1].end == 0x1000c + 24 * 99 + 12,
          "the position's and the normal's are one");
    check(ranges[2].begin == 0x20000 && ranges[2].end == 0x20000 + 400, "the colour's");
    ranges[0].gpu_address = 0x7000000;
    ranges[1].gpu_address = 0x7100000;
    ranges[2].gpu_address = 0x7200000;
    d3d12_vertex_views(attributes, 5, ranges, count, views);
    check(views[0].BufferLocation == 0x7100000 && views[0].StrideInBytes == 24 &&
              views[0].SizeInBytes == 24 * 99 + 12,
          "the position's view");
    check(views[1].BufferLocation == 0x710000c, "the normal's, twelve bytes on");
    check(views[2].BufferLocation == 0x7200000 && views[2].SizeInBytes == 400, "the colour's");
    check(views[3].BufferLocation == 0 && views[3].SizeInBytes == 0 && views[3].StrideInBytes == 16,
          "no buffer: an empty view");
    check(views[4].BufferLocation == 0x7000000 && views[4].StrideInBytes == 8, "the instance's");

    /* Buffers that touch are one stretch; one inside another adds nothing */
    memset(attributes, 0, sizeof(attributes));
    attributes[0].address = 0x1100;
    attributes[0].size = 0x100;
    attributes[1].address = 0x1000;
    attributes[1].size = 0x100;
    attributes[2].address = 0x1010;
    attributes[2].size = 0x10;
    count = d3d12_vertex_ranges(attributes, 3, ranges);
    check(count == 1 && ranges[0].begin == 0x1000 && ranges[0].end == 0x1200,
          "touching and nested buffers are one stretch");
    check(d3d12_vertex_ranges(attributes, 0, ranges) == 0, "no attributes, no stretches");
}

static void commit(void) {
    static d3d12_draw_state_t state;
    static const float factor[4] = {0.1f, 0.2f, 0.3f, 0.4f};
    static const float bounds[2] = {0.25f, 0.5f};
    static const float other_bounds[2] = {0.25f, 0.75f};
    d3d12_device_t device;
    d3d12_commands_t commands;
    ID3D12GraphicsCommandList* list;
    D3D12_VERTEX_BUFFER_VIEW views[3];
    D3D12_INDEX_BUFFER_VIEW indices;
    D3D12_HEAP_PROPERTIES heap;
    D3D12_RESOURCE_DESC desc;
    ID3D12Resource* buffer = NULL;
    unsigned i;
    amdgpu_viewport_t in;
    char why[96];
    why[0] = 0;
    if (!d3d12_device_create(&device, NULL, why, sizeof(why))) {
        printf("d3d12_draw_state_test: no command list to set it on, %s\n", why);
        return;
    }
    if (!d3d12_commands_create(&commands, &device)) {
        check(0, "a command batch");
        d3d12_device_destroy(&device);
        return;
    }
    memset(&state, 0, sizeof(state));
    memset(&in, 0, sizeof(in));
    in.width = 64.f;
    in.height = -64.f;
    in.y = 64.f;
    in.max_depth = 1.f;
    in.scissor_width = 64;
    in.scissor_height = 64;
    list = d3d12_commands_begin(&commands, &device);
    d3d12_draw_state_invalidate(&state);
    d3d12_draw_state_viewports(&state, &in, 1);
    d3d12_draw_state_blend_factor(&state, factor);
    d3d12_draw_state_stencil_ref(&state, 0x80);
    d3d12_draw_state_depth_bounds(&state, bounds);
    d3d12_draw_state_topology(&state, D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    check(d3d12_draw_state_commit(&state, list) == D3D12_DRAW_STATE_ALL,
          "a new command list is given all of it");
    d3d12_draw_state_viewports(&state, &in, 1);
    d3d12_draw_state_blend_factor(&state, factor);
    d3d12_draw_state_stencil_ref(&state, 0x80);
    d3d12_draw_state_topology(&state, D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    check(d3d12_draw_state_commit(&state, list) == 0, "a draw like the last gives it nothing");
    d3d12_draw_state_depth_bounds(&state, other_bounds);
    d3d12_draw_state_depth_bounds(&state, NULL);
    check(d3d12_draw_state_commit(&state, list) == 0, "nor bounds that are not looked at");
    d3d12_draw_state_depth_bounds(&state, other_bounds);
    check(d3d12_draw_state_commit(&state, list) == D3D12_DRAW_STATE_DEPTH_BOUNDS,
          "but when they are");
    d3d12_draw_state_stencil_ref(&state, 0x81);
    d3d12_draw_state_topology(&state, D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    check(d3d12_draw_state_commit(&state, list) ==
              (D3D12_DRAW_STATE_STENCIL_REF | D3D12_DRAW_STATE_TOPOLOGY),
          "only what is other");
    memset(views, 0, sizeof(views));
    memset(&indices, 0, sizeof(indices));
    memset(&heap, 0, sizeof(heap));
    heap.Type = D3D12_HEAP_TYPE_UPLOAD;
    memset(&desc, 0, sizeof(desc));
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = 256;
    desc.Height = desc.DepthOrArraySize = desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    if (FAILED(ID3D12Device_CreateCommittedResource(device.device, &heap, D3D12_HEAP_FLAG_NONE,
                                                    &desc, D3D12_RESOURCE_STATE_GENERIC_READ, NULL,
                                                    &IID_ID3D12Resource, (void**)&buffer))) {
        check(0, "a buffer");
        return;
    }
    indices.BufferLocation = ID3D12Resource_GetGPUVirtualAddress(buffer);
    indices.SizeInBytes = 64;
    for (i = 0; i < 3; i++) {
        views[i].BufferLocation = indices.BufferLocation;
        views[i].SizeInBytes = 256;
    }
    views[1].StrideInBytes = 12;
    indices.Format = DXGI_FORMAT_R16_UINT;
    check(d3d12_draw_state_vertices(&state, list, views, 2) &&
              !d3d12_draw_state_vertices(&state, list, views, 2) &&
              !d3d12_draw_state_vertices(&state, list, views, 1),
          "the same vertex buffers, or fewer of them, are there");
    check(d3d12_draw_state_vertices(&state, list, views, 3), "one more is not");
    views[0].StrideInBytes = 8;
    check(d3d12_draw_state_vertices(&state, list, views, 1) &&
              !d3d12_draw_state_vertices(&state, list, views, 3),
          "the first is another, the two behind it are as they were");
    check(d3d12_draw_state_indices(&state, list, &indices) &&
              !d3d12_draw_state_indices(&state, list, &indices),
          "the index buffer the same");
    indices.Format = DXGI_FORMAT_R32_UINT;
    check(d3d12_draw_state_indices(&state, list, &indices), "and one of another size of index");
    d3d12_device_wait(&device, d3d12_commands_submit(&commands, &device));
    list = d3d12_commands_begin(&commands, &device);
    d3d12_draw_state_invalidate(&state);
    check(d3d12_draw_state_vertices(&state, list, views, 3) &&
              d3d12_draw_state_indices(&state, list, &indices),
          "the next command list has none");
    check(d3d12_draw_state_commit(&state, list) == D3D12_DRAW_STATE_ALL,
          "the next command list all of it again");
    d3d12_device_wait(&device, d3d12_commands_submit(&commands, &device));
    ID3D12Resource_Release(buffer);
    d3d12_commands_destroy(&commands);
    d3d12_device_destroy(&device);
}

int main(void) {
    viewports();
    vertex_inputs();
    commit();
    if (failures) {
        return 1;
    }
    printf("d3d12_draw_state_test: ok\n");
    return 0;
}
