/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "video_core/renderer_d3d12/d3d12_stream_buffer.h"

#include <string.h>

int d3d12_stream_buffer_create(d3d12_stream_buffer_t* stream, d3d12_device_t* device,
                               uint64_t size) {
    D3D12_HEAP_PROPERTIES heap;
    D3D12_RESOURCE_DESC desc;
    D3D12_RANGE read_nothing;
    void* mapped = NULL;
    memset(stream, 0, sizeof(*stream));
    if (size == 0) {
        return 0;
    }
    memset(&heap, 0, sizeof(heap));
    heap.Type = D3D12_HEAP_TYPE_UPLOAD;
    memset(&desc, 0, sizeof(desc));
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = size;
    desc.Height = 1;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    if (FAILED(ID3D12Device_CreateCommittedResource(
            device->device, &heap, D3D12_HEAP_FLAG_NONE, &desc,
            D3D12_RESOURCE_STATE_GENERIC_READ, NULL, &IID_ID3D12Resource,
            (void**)&stream->resource))) {
        memset(stream, 0, sizeof(*stream));
        return 0;
    }
    /* Mapped for as long as it lives; the CPU reads none of it */
    read_nothing.Begin = 0;
    read_nothing.End = 0;
    if (FAILED(ID3D12Resource_Map(stream->resource, 0, &read_nothing, &mapped)) || !mapped) {
        ID3D12Resource_Release(stream->resource);
        memset(stream, 0, sizeof(*stream));
        return 0;
    }
    stream->mapped = (uint8_t*)mapped;
    stream->gpu_address = ID3D12Resource_GetGPUVirtualAddress(stream->resource);
    d3d12_ring_init(&stream->ring, size);
    return 1;
}

void d3d12_stream_buffer_destroy(d3d12_stream_buffer_t* stream) {
    if (stream->resource) {
        ID3D12Resource_Unmap(stream->resource, 0, NULL);
        ID3D12Resource_Release(stream->resource);
    }
    memset(stream, 0, sizeof(*stream));
}

void* d3d12_stream_buffer_take(d3d12_stream_buffer_t* stream, d3d12_device_t* device,
                               uint64_t size, uint64_t alignment, uint64_t* offset,
                               int* needs_submit) {
    *needs_submit = 0;
    for (;;) {
        uint64_t wait_mark = 0;
        const int taken = d3d12_ring_take(&stream->ring, size, alignment,
                                          d3d12_device_completed(device), offset, &wait_mark);
        if (taken == D3D12_RING_TAKEN) {
            return stream->mapped + *offset;
        }
        if (taken == D3D12_RING_WAIT) {
            /* The circle has come round to what the GPU still reads */
            d3d12_device_wait(device, wait_mark);
            continue;
        }
        *needs_submit = taken == D3D12_RING_SUBMIT;
        return NULL;
    }
}

void d3d12_stream_buffer_commit(d3d12_stream_buffer_t* stream, uint64_t mark) {
    d3d12_ring_commit(&stream->ring, mark);
}
