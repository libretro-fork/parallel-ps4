/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <string.h>

#include "video_core/renderer_d3d12/d3d12_output_images.h"

int d3d12_output_images_init(d3d12_output_images_t* images, d3d12_device_t* device) {
    D3D12_DESCRIPTOR_HEAP_DESC heap_desc;
    memset(images, 0, sizeof(*images));
    memset(&heap_desc, 0, sizeof(heap_desc));
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    heap_desc.NumDescriptors = D3D12_OUTPUT_IMAGES_ALL;
    if (FAILED(ID3D12Device_CreateDescriptorHeap(device->device, &heap_desc,
                                                 &IID_ID3D12DescriptorHeap,
                                                 (void**)&images->target_heap))) {
        return 0;
    }
    images->target_stride = ID3D12Device_GetDescriptorHandleIncrementSize(
        device->device, D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    return 1;
}

/* A set's images, or what there is of them, with their handles */
static void d3d12_output_images_release(ID3D12Resource** set, HANDLE* handles) {
    uint32_t i;
    for (i = 0; i < D3D12_OUTPUT_IMAGES_MAX; i++) {
#ifdef _WIN32
        if (handles[i]) {
            CloseHandle(handles[i]);
        }
#endif
        if (set[i]) {
            ID3D12Resource_Release(set[i]);
        }
        set[i] = NULL;
        handles[i] = NULL;
    }
}

/* Lets the replaced images go if the GPU is done with them; @wait: waits for it to be */
static void d3d12_output_images_collect(d3d12_output_images_t* images, d3d12_device_t* device,
                                        int wait) {
    uint32_t i;
    if (images->retired_count == 0) {
        return;
    }
    if (wait) {
        d3d12_device_wait(device, images->retired_mark);
    } else if (!d3d12_device_reached(device, images->retired_mark)) {
        return;
    }
    for (i = 0; i < images->retired_count; i++) {
#ifdef _WIN32
        if (images->retired_handles[i]) {
            CloseHandle(images->retired_handles[i]);
        }
#endif
        ID3D12Resource_Release(images->retired[i]);
        images->retired[i] = NULL;
        images->retired_handles[i] = NULL;
    }
    images->retired_count = 0;
}

static D3D12_CPU_DESCRIPTOR_HANDLE d3d12_output_images_slot(const d3d12_output_images_t* images,
                                                            uint32_t index) {
    D3D12_CPU_DESCRIPTOR_HANDLE handle = d3d12_heap_cpu_start(images->target_heap);
    handle.ptr += (size_t)index * images->target_stride;
    return handle;
}

static D3D12_HEAP_FLAGS d3d12_output_images_heap_flags(int shared) {
#ifdef _WIN32
    return shared ? D3D12_HEAP_FLAG_SHARED : D3D12_HEAP_FLAG_NONE;
#else
    (void)shared;
    return D3D12_HEAP_FLAG_NONE;
#endif
}

/* @count images into @made, with a handle each into @handles when they are @shared, numbered
 * from @first. Returns 0 with none made. */
static int d3d12_output_images_make(d3d12_device_t* device, uint32_t width, uint32_t height,
                                    uint32_t count, DXGI_FORMAT format, int shared, uint32_t first,
                                    ID3D12Resource** made, HANDLE* handles) {
    D3D12_HEAP_PROPERTIES heap;
    D3D12_RESOURCE_DESC desc;
    uint32_t i;
    int ok = 1;
    memset(made, 0, D3D12_OUTPUT_IMAGES_MAX * sizeof(*made));
    memset(handles, 0, D3D12_OUTPUT_IMAGES_MAX * sizeof(*handles));
    memset(&heap, 0, sizeof(heap));
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    memset(&desc, 0, sizeof(desc));
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = width;
    desc.Height = height;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.Format = format;
    desc.SampleDesc.Count = 1;
    /* Drawn into here; and, shared, read by the frontend's device while this one goes on to
     * the next, which an image has to be made for */
    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
#ifdef _WIN32
    if (shared) {
        desc.Flags |= D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS;
    }
#endif
    for (i = 0; i < count && ok; i++) {
        ok = SUCCEEDED(ID3D12Device_CreateCommittedResource(
            device->device, &heap, d3d12_output_images_heap_flags(shared), &desc,
            D3D12_RESOURCE_STATE_COMMON, NULL, &IID_ID3D12Resource, (void**)&made[i]));
#ifdef _WIN32
        (void)first;
        if (ok && shared) {
            ok = SUCCEEDED(ID3D12Device_CreateSharedHandle(
                device->device, (ID3D12DeviceChild*)made[i], NULL, GENERIC_ALL, NULL,
                &handles[i]));
        }
#else
        /* A handle another process opens is Windows'. Where the tests run this (vkd3d)
         * there is none: the image is a plain one and its handle a number, so that what
         * is done with shared images is run there too */
        if (ok && shared) {
            handles[i] = (HANDLE)(size_t)(first + i + 1u);
        }
#endif
    }
    for (i = 0; i < count && !ok; i++) {
#ifdef _WIN32
        if (handles[i]) {
            CloseHandle(handles[i]);
        }
#endif
        if (made[i]) {
            ID3D12Resource_Release(made[i]);
        }
        made[i] = NULL;
        handles[i] = NULL;
    }
    return ok;
}

/* @images of a set, which are replaced: kept until the GPU is done with them */
static void d3d12_output_images_retire(d3d12_output_images_t* images, ID3D12Resource** set,
                                       HANDLE* handles) {
    uint32_t i;
    for (i = 0; i < D3D12_OUTPUT_IMAGES_MAX; i++) {
        if (set[i]) {
            images->retired[images->retired_count] = set[i];
            images->retired_handles[images->retired_count++] = handles[i];
        }
        set[i] = NULL;
        handles[i] = NULL;
    }
}

int d3d12_output_images_create(d3d12_output_images_t* images, d3d12_device_t* device,
                               uint32_t width, uint32_t height, uint32_t count, DXGI_FORMAT format,
                               int shared) {
    ID3D12Resource* made[D3D12_OUTPUT_IMAGES_MAX];
    HANDLE handles[D3D12_OUTPUT_IMAGES_MAX];
    uint32_t i;
    if (count == 0 || count > D3D12_OUTPUT_IMAGES_MAX || width == 0 || height == 0 ||
        !d3d12_output_images_make(device, width, height, count, format, shared, 0, made, handles)) {
        return 0;
    }
    /* The ones there were: the GPU may still be drawing the last frame into one. Two changes
     * of size in a row wait for the first's to go. */
    d3d12_output_images_collect(images, device, 1);
    d3d12_output_images_retire(images, images->images, images->shared_handles);
    for (i = 0; i < D3D12_OUTPUT_INPUTS; i++) {
        d3d12_output_images_retire(images, images->inputs[i], images->input_handles[i]);
    }
    images->has_inputs = 0;
    if (images->retired_count != 0) {
        images->retired_mark = d3d12_device_mark(device);
    }
    for (i = 0; i < D3D12_OUTPUT_IMAGES_MAX; i++) {
        images->images[i] = made[i];
        images->shared_handles[i] = handles[i];
        if (made[i]) {
            ID3D12Device_CreateRenderTargetView(device->device, made[i], NULL,
                                                d3d12_output_images_slot(images, i));
        }
    }
    images->format = format;
    images->width = width;
    images->height = height;
    images->count = count;
    /* The first taken is the first of them */
    images->index = count - 1;
    return 1;
}

int d3d12_output_images_inputs(d3d12_output_images_t* images, d3d12_device_t* device, int shared) {
    static const DXGI_FORMAT formats[D3D12_OUTPUT_INPUTS] = {D3D12_OUTPUT_DEPTH_FORMAT,
                                                             D3D12_OUTPUT_MOTION_FORMAT};
    uint32_t kind;
    uint32_t i;
    if (images->count == 0 || images->has_inputs) {
        return images->has_inputs;
    }
    for (kind = 0; kind < D3D12_OUTPUT_INPUTS; kind++) {
        if (!d3d12_output_images_make(device, images->width, images->height, images->count,
                                      formats[kind], shared, (kind + 1u) * images->count,
                                      images->inputs[kind], images->input_handles[kind])) {
            /* Never drawn into: they go at once */
            while (kind-- != 0) {
                d3d12_output_images_release(images->inputs[kind], images->input_handles[kind]);
            }
            return 0;
        }
        for (i = 0; i < images->count; i++) {
            ID3D12Device_CreateRenderTargetView(
                device->device, images->inputs[kind][i], NULL,
                d3d12_output_images_slot(images, (kind + 1u) * D3D12_OUTPUT_IMAGES_MAX + i));
        }
    }
    images->has_inputs = 1;
    return 1;
}

void d3d12_output_images_acquire(d3d12_output_images_t* images, d3d12_device_t* device) {
    d3d12_output_images_collect(images, device, 0);
    if (images->count != 0) {
        images->index = (images->index + 1u) % images->count;
    }
}

void d3d12_output_images_take(d3d12_output_images_t* images, d3d12_device_t* device,
                              uint32_t index) {
    d3d12_output_images_collect(images, device, 0);
    if (index < images->count) {
        images->index = index;
    }
}

D3D12_CPU_DESCRIPTOR_HANDLE d3d12_output_images_target(const d3d12_output_images_t* images) {
    return d3d12_output_images_slot(images, images->index);
}

static void d3d12_output_images_transition(ID3D12GraphicsCommandList* list,
                                           ID3D12Resource* resource,
                                           D3D12_RESOURCE_STATES before,
                                           D3D12_RESOURCE_STATES after) {
    D3D12_RESOURCE_BARRIER barrier;
    memset(&barrier, 0, sizeof(barrier));
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = resource;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = before;
    barrier.Transition.StateAfter = after;
    ID3D12GraphicsCommandList_ResourceBarrier(list, 1, &barrier);
}

void d3d12_output_images_open(const d3d12_output_images_t* images, ID3D12GraphicsCommandList* list,
                              const float* rgba) {
    const D3D12_CPU_DESCRIPTOR_HANDLE target = d3d12_output_images_target(images);
    d3d12_output_images_transition(list, images->images[images->index], D3D12_RESOURCE_STATE_COMMON,
                                   D3D12_RESOURCE_STATE_RENDER_TARGET);
    ID3D12GraphicsCommandList_ClearRenderTargetView(list, target, rgba, 0, NULL);
    ID3D12GraphicsCommandList_OMSetRenderTargets(list, 1, &target, FALSE, NULL);
}

void d3d12_output_images_close(const d3d12_output_images_t* images,
                               ID3D12GraphicsCommandList* list) {
    d3d12_output_images_transition(list, images->images[images->index],
                                   D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COMMON);
}

void d3d12_output_images_blank(const d3d12_output_images_t* images,
                               ID3D12GraphicsCommandList* list, const float* rgba) {
    d3d12_output_images_open(images, list, rgba);
    d3d12_output_images_close(images, list);
}

void d3d12_output_images_copy(const d3d12_output_images_t* images, ID3D12GraphicsCommandList* list,
                              ID3D12Resource* picture, uint32_t width, uint32_t height) {
    ID3D12Resource* const image = images->images[images->index];
    D3D12_TEXTURE_COPY_LOCATION to;
    D3D12_TEXTURE_COPY_LOCATION from;
    D3D12_BOX box;
    memset(&to, 0, sizeof(to));
    to.pResource = image;
    to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    from = to;
    from.pResource = picture;
    memset(&box, 0, sizeof(box));
    box.right = width < images->width ? width : images->width;
    box.bottom = height < images->height ? height : images->height;
    box.back = 1;
    d3d12_output_images_transition(list, image, D3D12_RESOURCE_STATE_COMMON,
                                   D3D12_RESOURCE_STATE_COPY_DEST);
    ID3D12GraphicsCommandList_CopyTextureRegion(list, &to, 0, 0, 0, &from, &box);
    d3d12_output_images_transition(list, image, D3D12_RESOURCE_STATE_COPY_DEST,
                                   D3D12_RESOURCE_STATE_COMMON);
}

void d3d12_output_images_put_inputs(const d3d12_output_images_t* images,
                                    ID3D12GraphicsCommandList* list, ID3D12Resource* depth,
                                    ID3D12Resource* motion, float far_depth) {
    uint32_t kind;
    for (kind = 0; images->has_inputs && kind < D3D12_OUTPUT_INPUTS; kind++) {
        ID3D12Resource* const image = images->inputs[kind][images->index];
        ID3D12Resource* const from = kind == D3D12_OUTPUT_DEPTH ? depth : motion;
        const D3D12_RESOURCE_STATES state =
            from ? D3D12_RESOURCE_STATE_COPY_DEST : D3D12_RESOURCE_STATE_RENDER_TARGET;
        d3d12_output_images_transition(list, image, D3D12_RESOURCE_STATE_COMMON, state);
        if (from) {
            /* All of it: @from is as large or larger */
            D3D12_TEXTURE_COPY_LOCATION to;
            D3D12_TEXTURE_COPY_LOCATION source;
            D3D12_BOX box;
            memset(&to, 0, sizeof(to));
            to.pResource = image;
            to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            source = to;
            source.pResource = from;
            memset(&box, 0, sizeof(box));
            box.right = images->width;
            box.bottom = images->height;
            box.back = 1;
            ID3D12GraphicsCommandList_CopyTextureRegion(list, &to, 0, 0, 0, &source, &box);
        } else {
            float value[4];
            memset(value, 0, sizeof(value));
            value[0] = kind == D3D12_OUTPUT_DEPTH ? far_depth : 0.0f;
            ID3D12GraphicsCommandList_ClearRenderTargetView(
                list,
                d3d12_output_images_slot(images,
                                         (kind + 1u) * D3D12_OUTPUT_IMAGES_MAX + images->index),
                value, 0, NULL);
        }
        d3d12_output_images_transition(list, image, state, D3D12_RESOURCE_STATE_COMMON);
    }
}

void d3d12_output_images_destroy(d3d12_output_images_t* images, d3d12_device_t* device) {
    uint32_t i;
    if (device->queue) {
        d3d12_device_wait(device, d3d12_device_mark(device));
    }
    d3d12_output_images_collect(images, device, 1);
    d3d12_output_images_release(images->images, images->shared_handles);
    for (i = 0; i < D3D12_OUTPUT_INPUTS; i++) {
        d3d12_output_images_release(images->inputs[i], images->input_handles[i]);
    }
    if (images->target_heap) {
        ID3D12DescriptorHeap_Release(images->target_heap);
    }
    memset(images, 0, sizeof(*images));
}

/* A row of a copy into a buffer starts at a multiple of this many bytes */
#define D3D12_READBACK_ROW_ALIGN 256u

int d3d12_readback_record(d3d12_readback_t* readback, d3d12_device_t* device,
                          const d3d12_output_images_t* images, uint32_t index,
                          ID3D12GraphicsCommandList* list) {
    D3D12_TEXTURE_COPY_LOCATION from;
    D3D12_TEXTURE_COPY_LOCATION to;
    ID3D12Resource* const image = images->images[index];
    if (!readback->buffer || readback->width != images->width ||
        readback->height != images->height) {
        D3D12_HEAP_PROPERTIES heap;
        D3D12_RESOURCE_DESC desc;
        d3d12_readback_destroy(readback);
        /* Four bytes a pixel: the formats the output images are made in */
        readback->row_pitch = (images->width * 4u + D3D12_READBACK_ROW_ALIGN - 1u) &
                              ~(D3D12_READBACK_ROW_ALIGN - 1u);
        memset(&heap, 0, sizeof(heap));
        heap.Type = D3D12_HEAP_TYPE_READBACK;
        memset(&desc, 0, sizeof(desc));
        desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        desc.Width = (UINT64)readback->row_pitch * images->height;
        desc.Height = 1;
        desc.DepthOrArraySize = 1;
        desc.MipLevels = 1;
        desc.SampleDesc.Count = 1;
        desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        if (FAILED(ID3D12Device_CreateCommittedResource(
                device->device, &heap, D3D12_HEAP_FLAG_NONE, &desc,
                D3D12_RESOURCE_STATE_COPY_DEST, NULL, &IID_ID3D12Resource,
                (void**)&readback->buffer))) {
            readback->buffer = NULL;
            return 0;
        }
        readback->width = images->width;
        readback->height = images->height;
    }
    memset(&from, 0, sizeof(from));
    from.pResource = image;
    from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    memset(&to, 0, sizeof(to));
    to.pResource = readback->buffer;
    to.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    to.PlacedFootprint.Footprint.Format = images->format;
    to.PlacedFootprint.Footprint.Width = images->width;
    to.PlacedFootprint.Footprint.Height = images->height;
    to.PlacedFootprint.Footprint.Depth = 1;
    to.PlacedFootprint.Footprint.RowPitch = readback->row_pitch;
    d3d12_output_images_transition(list, image, D3D12_RESOURCE_STATE_COMMON,
                                   D3D12_RESOURCE_STATE_COPY_SOURCE);
    ID3D12GraphicsCommandList_CopyTextureRegion(list, &to, 0, 0, 0, &from, NULL);
    d3d12_output_images_transition(list, image, D3D12_RESOURCE_STATE_COPY_SOURCE,
                                   D3D12_RESOURCE_STATE_COMMON);
    return 1;
}

const uint8_t* d3d12_readback_map(d3d12_readback_t* readback) {
    void* pixels = NULL;
    D3D12_RANGE range;
    if (!readback->buffer) {
        return NULL;
    }
    range.Begin = 0;
    range.End = (SIZE_T)readback->row_pitch * readback->height;
    if (FAILED(ID3D12Resource_Map(readback->buffer, 0, &range, &pixels))) {
        return NULL;
    }
    return (const uint8_t*)pixels;
}

void d3d12_readback_unmap(d3d12_readback_t* readback) {
    D3D12_RANGE nothing_written;
    nothing_written.Begin = 0;
    nothing_written.End = 0;
    ID3D12Resource_Unmap(readback->buffer, 0, &nothing_written);
}

void d3d12_readback_destroy(d3d12_readback_t* readback) {
    if (readback->buffer) {
        ID3D12Resource_Release(readback->buffer);
    }
    memset(readback, 0, sizeof(*readback));
}
