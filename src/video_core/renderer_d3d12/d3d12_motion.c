/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "video_core/renderer_d3d12/d3d12_motion.h"

#include <stdlib.h>
#include <string.h>

int d3d12_motion_create(d3d12_motion_t* motion, d3d12_device_t* device) {
    D3D12_HEAP_PROPERTIES heap;
    D3D12_RESOURCE_DESC desc;
    memset(motion, 0, sizeof(*motion));
    memset(&heap, 0, sizeof(heap));
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    memset(&desc, 0, sizeof(desc));
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = (uint64_t)2 * D3D12_MOTION_POSITIONS * D3D12_MOTION_PLACE_BYTES;
    desc.Height = 1;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    motion->draws = (d3d12_motion_draw_t*)malloc(D3D12_MOTION_DRAWS * sizeof(*motion->draws));
    if (!motion->draws ||
        !draw_match_create(&motion->match, D3D12_MOTION_DRAWS, D3D12_MOTION_POSITIONS) ||
        !d3d12_stream_buffer_create(&motion->indices, device, D3D12_MOTION_INDEX_BYTES) ||
        FAILED(ID3D12Device_CreateCommittedResource(
            device->device, &heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COMMON, NULL,
            &IID_ID3D12Resource, (void**)&motion->positions))) {
        motion->positions = NULL;
        d3d12_motion_destroy(motion);
        return 0;
    }
    return 1;
}

void d3d12_motion_destroy(d3d12_motion_t* motion) {
    if (motion->positions) {
        ID3D12Resource_Release(motion->positions);
    }
    d3d12_stream_buffer_destroy(&motion->indices);
    draw_match_destroy(&motion->match);
    free(motion->draws);
    memset(motion, 0, sizeof(*motion));
}

void d3d12_motion_turn(d3d12_motion_t* motion, int on) {
    on = on && motion->positions;
    if (motion->is_on == on) {
        return;
    }
    motion->is_on = on;
    motion->draw_count = 0;
    motion->draws_without = 0;
    motion->depth_address = 0;
    motion->is_usable = 0;
    motion->is_picked = 0;
    depth_pick_init(&motion->pick);
    if (motion->positions) {
        draw_match_reset(&motion->match);
    }
}

void d3d12_motion_depth_draw(d3d12_motion_t* motion, uint64_t address, uint32_t width,
                             uint32_t height, uint32_t control) {
    /* DepthControl: tested, written, and in the three bits from 4 how it is compared */
    const uint32_t compared = control >> 4 & 7u;
    const uint32_t order = compared == 1u || compared == 3u   ? DEPTH_PICK_ORDER_LESS
                           : compared == 4u || compared == 6u ? DEPTH_PICK_ORDER_GREATER
                                                              : DEPTH_PICK_ORDER_NONE;
    if (address == 0 || (control & 6u) != 6u) {
        return;
    }
    if (width == motion->frame_width && height > motion->frame_height &&
        height < motion->frame_height + 64u) {
        height = motion->frame_height; /* as the console rounds it up to whole tiles */
    }
    depth_pick_draw(&motion->pick, address, width, height, order);
}

d3d12_motion_draw_t* d3d12_motion_note(d3d12_motion_t* motion, uint64_t signature, uint32_t lowest,
                                       uint32_t count, uint32_t vertex_count, uint32_t instances) {
    const uint64_t places = (uint64_t)count * instances + 1u;
    d3d12_motion_draw_t* draw;
    draw_match_run_t now;
    draw_match_run_t before;
    if (motion->draw_count == D3D12_MOTION_DRAWS || places > D3D12_MOTION_POSITIONS ||
        !draw_match_draw(&motion->match, signature, (uint32_t)places, &now, &before)) {
        return NULL;
    }
    draw = &motion->draws[motion->draw_count++];
    memset(draw, 0, sizeof(*draw));
    draw->lowest = lowest;
    draw->count = count;
    draw->now = now.first;
    draw->before = before.count != 0 ? before.first : now.first;
    draw->places = (uint32_t)places;
    draw->vertex_count = vertex_count;
    draw->instance_count = instances;
    return draw;
}

void d3d12_motion_forget(d3d12_motion_t* motion, const d3d12_motion_draw_t* draw) {
    if (motion->draw_count != 0 && draw == &motion->draws[motion->draw_count - 1u]) {
        motion->draw_count--;
    }
}

void* d3d12_motion_indices(d3d12_motion_t* motion, d3d12_device_t* device, uint64_t bytes,
                           D3D12_GPU_VIRTUAL_ADDRESS* address) {
    uint64_t offset = 0;
    uint64_t wait_mark = 0;
    if (bytes == 0 ||
        d3d12_ring_take(&motion->indices.ring, bytes, 4u, d3d12_device_completed(device), &offset,
                        &wait_mark) != D3D12_RING_TAKEN) {
        return NULL;
    }
    *address = motion->indices.gpu_address + offset;
    return motion->indices.mapped + offset;
}

void d3d12_motion_use(d3d12_motion_t* motion, ID3D12GraphicsCommandList* list, int state) {
    /* A buffer is in no state when a list begins, and gets one by being used: only a change
     * within the list is said. Draws write runs of their own, which need nothing between them. */
    if (motion->list_state != D3D12_MOTION_LIST_NOTHING && motion->list_state != state) {
        const int is_read = state == D3D12_MOTION_LIST_READ;
        D3D12_RESOURCE_BARRIER barrier;
        memset(&barrier, 0, sizeof(barrier));
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Transition.pResource = motion->positions;
        barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        barrier.Transition.StateBefore = is_read ? D3D12_RESOURCE_STATE_UNORDERED_ACCESS
                                                 : D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        barrier.Transition.StateAfter = is_read ? D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE
                                                : D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        ID3D12GraphicsCommandList_ResourceBarrier(list, 1, &barrier);
    }
    motion->list_state = state;
}

uint64_t d3d12_motion_pick(d3d12_motion_t* motion, uint32_t width, uint32_t height) {
    const uint64_t noted_for = motion->depth_address;
    if (!motion->is_on || motion->is_picked) {
        return motion->depth_address;
    }
    motion->depth_address = depth_pick_frame(&motion->pick, width, height, NULL);
    motion->is_usable = noted_for != 0 && noted_for == motion->depth_address;
    motion->is_picked = 1;
    motion->frame_width = width;
    motion->frame_height = height;
    return motion->depth_address;
}

void d3d12_motion_frame(d3d12_motion_t* motion, uint64_t mark) {
    if (!motion->is_on) {
        return;
    }
    d3d12_stream_buffer_commit(&motion->indices, mark);
    draw_match_frame(&motion->match);
    if (!motion->is_picked || !motion->is_usable) {
        draw_match_reset(&motion->match);
    }
    motion->draw_count = 0;
    motion->draws_without = 0;
    motion->is_picked = 0;
}
