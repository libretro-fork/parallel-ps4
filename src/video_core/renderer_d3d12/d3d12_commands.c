/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <string.h>

#include "video_core/renderer_d3d12/d3d12_commands.h"

int d3d12_commands_create(d3d12_commands_t* commands, d3d12_device_t* device) {
    HRESULT hr = S_OK;
    unsigned i;
    memset(commands, 0, sizeof(*commands));
    for (i = 0; i < D3D12_COMMANDS_BATCHES && SUCCEEDED(hr); i++) {
        hr = ID3D12Device_CreateCommandAllocator(device->device, D3D12_COMMAND_LIST_TYPE_DIRECT,
                                                 &IID_ID3D12CommandAllocator,
                                                 (void**)&commands->allocators[i]);
        if (SUCCEEDED(hr)) {
            hr = ID3D12Device_CreateCommandAllocator(device->device, D3D12_COMMAND_LIST_TYPE_DIRECT,
                                                     &IID_ID3D12CommandAllocator,
                                                     (void**)&commands->before_allocators[i]);
        }
    }
    if (SUCCEEDED(hr)) {
        hr = ID3D12Device_CreateCommandList(
            device->device, 0, D3D12_COMMAND_LIST_TYPE_DIRECT, commands->allocators[0], NULL,
            &IID_ID3D12GraphicsCommandList, (void**)&commands->list);
    }
    if (SUCCEEDED(hr)) {
        hr = ID3D12Device_CreateCommandList(
            device->device, 0, D3D12_COMMAND_LIST_TYPE_DIRECT, commands->before_allocators[0], NULL,
            &IID_ID3D12GraphicsCommandList, (void**)&commands->before);
    }
    if (FAILED(hr)) {
        d3d12_commands_destroy(commands);
        return 0;
    }
    /* A list is made recording: closed here, so that every batch starts the same way */
    ID3D12GraphicsCommandList_Close(commands->list);
    ID3D12GraphicsCommandList_Close(commands->before);
    return 1;
}

void d3d12_commands_destroy(d3d12_commands_t* commands) {
    unsigned i;
    if (commands->list) {
        ID3D12GraphicsCommandList_Release(commands->list);
    }
    if (commands->before) {
        ID3D12GraphicsCommandList_Release(commands->before);
    }
    for (i = 0; i < D3D12_COMMANDS_BATCHES; i++) {
        if (commands->allocators[i]) {
            ID3D12CommandAllocator_Release(commands->allocators[i]);
        }
        if (commands->before_allocators[i]) {
            ID3D12CommandAllocator_Release(commands->before_allocators[i]);
        }
    }
    memset(commands, 0, sizeof(*commands));
}

ID3D12GraphicsCommandList* d3d12_commands_begin(d3d12_commands_t* commands,
                                                d3d12_device_t* device) {
    ID3D12CommandAllocator* allocator;
    if (commands->recording) {
        return commands->list;
    }
    /* This batch's memory was last used a whole round ago: the GPU is done with that unless
     * it has fallen that far behind, and then this waits for it to be */
    d3d12_device_wait(device, commands->batch_marks[commands->batch]);
    allocator = commands->allocators[commands->batch];
    if (FAILED(ID3D12CommandAllocator_Reset(allocator)) ||
        FAILED(ID3D12GraphicsCommandList_Reset(commands->list, allocator, NULL))) {
        return NULL;
    }
    commands->recording = 1;
    return commands->list;
}

ID3D12GraphicsCommandList* d3d12_commands_before(d3d12_commands_t* commands) {
    ID3D12CommandAllocator* allocator;
    if (!commands->recording) {
        return NULL;
    }
    if (!commands->before_recording) {
        /* The GPU is done with this one as it is with the batch's own (d3d12_commands_begin) */
        allocator = commands->before_allocators[commands->batch];
        if (FAILED(ID3D12CommandAllocator_Reset(allocator)) ||
            FAILED(ID3D12GraphicsCommandList_Reset(commands->before, allocator, NULL))) {
            return NULL;
        }
        commands->before_recording = 1;
    }
    return commands->before;
}

/* Closed, and to be given to the queue: 0 when the device refuses what was recorded */
static int d3d12_commands_close(d3d12_commands_t* commands, ID3D12GraphicsCommandList* list) {
    const HRESULT hr = ID3D12GraphicsCommandList_Close(list);
    if (FAILED(hr)) {
        commands->refused_lists++;
        commands->refused_result = hr;
        return 0;
    }
    return 1;
}

uint64_t d3d12_commands_submit(d3d12_commands_t* commands, d3d12_device_t* device) {
    ID3D12CommandList* lists[2];
    UINT count = 0;
    uint64_t mark;
    if (!commands->recording) {
        return device->fence_submitted;
    }
    if (commands->before_recording) {
        if (d3d12_commands_close(commands, commands->before)) {
            lists[count++] = (ID3D12CommandList*)commands->before;
        }
        commands->before_recording = 0;
    }
    if (d3d12_commands_close(commands, commands->list)) {
        lists[count++] = (ID3D12CommandList*)commands->list;
    }
    if (count != 0) {
        ID3D12CommandQueue_ExecuteCommandLists(device->queue, count, lists);
    }
    mark = d3d12_device_mark(device);
    commands->batch_marks[commands->batch] = mark;
    commands->batch = (commands->batch + 1u) % D3D12_COMMANDS_BATCHES;
    commands->recording = 0;
    return mark;
}
