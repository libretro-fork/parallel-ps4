/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The Direct3D 12 renderer's upload buffer and descriptors (d3d12_stream_buffer.c,
 * d3d12_descriptors.c), run for real through vkd3d: data written into the upload buffer is
 * copied by the GPU and read back, batch after batch and round the buffer's end many times;
 * tables are taken from the heap shaders read; sampler tables are made once and found
 * again; descriptors the CPU names are taken and given back. */

#include <stdio.h>
#include <string.h>

#include "video_core/renderer_d3d12/d3d12_commands.h"
#include "video_core/renderer_d3d12/d3d12_descriptors.h"
#include "video_core/renderer_d3d12/d3d12_stream_buffer.h"
#include "video_core/renderer_d3d12/liverpool_to_d3d12.h"

static int failures;

static void check(int ok, const char* what) {
    if (!ok) {
        printf("d3d12_resources_test: %s\n", what);
        failures++;
    }
}

#define STREAM_BYTES 4096u
#define PIECE_BYTES 600u

static ID3D12Resource* buffer_create(d3d12_device_t* device, D3D12_HEAP_TYPE type,
                                     D3D12_RESOURCE_STATES state, uint64_t size) {
    D3D12_HEAP_PROPERTIES heap;
    D3D12_RESOURCE_DESC desc;
    ID3D12Resource* buffer = NULL;
    memset(&heap, 0, sizeof(heap));
    heap.Type = type;
    memset(&desc, 0, sizeof(desc));
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = size;
    desc.Height = 1;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    if (FAILED(ID3D12Device_CreateCommittedResource(device->device, &heap, D3D12_HEAP_FLAG_NONE,
                                                    &desc, state, NULL, &IID_ID3D12Resource,
                                                    (void**)&buffer))) {
        return NULL;
    }
    return buffer;
}

static void test_stream(d3d12_device_t* device, d3d12_commands_t* commands) {
    d3d12_stream_buffer_t stream;
    ID3D12Resource* readback;
    uint64_t offset = 0;
    int needs_submit = -1;
    uint32_t batch;
    uint32_t wrong = 0;
    uint32_t rounds = 0;
    uint64_t last_offset = 0;
    check(d3d12_stream_buffer_create(&stream, device, STREAM_BYTES), "an upload buffer");
    readback = buffer_create(device, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST,
                             PIECE_BYTES * 2u);
    check(readback != NULL, "a buffer to read back into");
    if (!stream.resource || !readback) {
        return;
    }
    check(stream.mapped != NULL && stream.gpu_address != 0, "mapped, and at an address of the GPU's");
    check(d3d12_stream_buffer_take(&stream, device, STREAM_BYTES + 1u, 1, &offset,
                                   &needs_submit) == NULL &&
              !needs_submit,
          "more than the buffer holds is not given, and no submit would help");

    /* Batch after batch, two pieces each, written and copied by the GPU: forty batches of
     * 1200 bytes through a buffer of 4096 */
    for (batch = 0; batch < 40; batch++) {
        ID3D12GraphicsCommandList* const list = d3d12_commands_begin(commands, device);
        D3D12_RANGE range;
        void* mapped = NULL;
        uint64_t mark;
        uint32_t piece;
        if (!list) {
            check(0, "a command list");
            break;
        }
        for (piece = 0; piece < 2; piece++) {
            uint8_t* const bytes = (uint8_t*)d3d12_stream_buffer_take(
                &stream, device, PIECE_BYTES, 16, &offset, &needs_submit);
            uint32_t i;
            if (!bytes) {
                check(0, "a piece of the upload buffer");
                break;
            }
            check(offset % 16u == 0 && bytes == stream.mapped + offset, "at its alignment");
            if (offset < last_offset) {
                rounds++;
            }
            last_offset = offset;
            for (i = 0; i < PIECE_BYTES; i++) {
                bytes[i] = (uint8_t)(batch * 7u + piece * 3u + i);
            }
            ID3D12GraphicsCommandList_CopyBufferRegion(list, readback, piece * PIECE_BYTES,
                                                       stream.resource, offset, PIECE_BYTES);
        }
        mark = d3d12_commands_submit(commands, device);
        d3d12_stream_buffer_commit(&stream, mark);
        /* The readback is this test's own, and read each batch: waited for here. The
         * upload buffer is never waited for by the test. */
        d3d12_device_wait(device, mark);
        range.Begin = 0;
        range.End = PIECE_BYTES * 2u;
        if (SUCCEEDED(ID3D12Resource_Map(readback, 0, &range, &mapped)) && mapped) {
            const uint8_t* const got = (const uint8_t*)mapped;
            uint32_t i;
            for (piece = 0; piece < 2; piece++) {
                for (i = 0; i < PIECE_BYTES; i++) {
                    if (got[piece * PIECE_BYTES + i] != (uint8_t)(batch * 7u + piece * 3u + i)) {
                        wrong++;
                    }
                }
            }
            range.End = 0;
            ID3D12Resource_Unmap(readback, 0, &range);
        } else {
            wrong++;
        }
    }
    check(wrong == 0, "every byte the GPU copied is what was written");
    check(rounds >= 8, "the buffer went round many times");

    /* One batch given more than the buffer holds: it has to go to the GPU first */
    {
        uint32_t taken = 0;
        d3d12_commands_begin(commands, device);
        while (d3d12_stream_buffer_take(&stream, device, PIECE_BYTES, 1, &offset,
                                        &needs_submit)) {
            taken++;
            if (taken > 100) {
                break;
            }
        }
        check(taken >= 5 && taken <= 6 && needs_submit,
              "a batch that has had the whole buffer is told to submit");
        d3d12_stream_buffer_commit(&stream, d3d12_commands_submit(commands, device));
        check(d3d12_stream_buffer_take(&stream, device, PIECE_BYTES, 1, &offset,
                                       &needs_submit) != NULL,
              "and after it has, there is room (waited for, if the GPU is not done)");
    }
    d3d12_device_wait(device, d3d12_device_mark(device));
    ID3D12Resource_Release(readback);
    d3d12_stream_buffer_destroy(&stream);
    check(stream.resource == NULL, "an upload buffer let go");
}

static void test_descriptors(d3d12_device_t* device, d3d12_commands_t* commands) {
    d3d12_descriptor_ring_t ring;
    D3D12_CPU_DESCRIPTOR_HANDLE cpu;
    D3D12_CPU_DESCRIPTOR_HANDLE first_cpu;
    D3D12_GPU_DESCRIPTOR_HANDLE gpu;
    D3D12_GPU_DESCRIPTOR_HANDLE first_gpu;
    int needs_submit = -1;
    uint32_t i;
    check(d3d12_descriptor_ring_create(&ring, device, 256), "a heap of descriptors shaders read");
    if (!ring.heap) {
        return;
    }
    check(ring.stride != 0, "the size of a descriptor");
    check(d3d12_descriptor_ring_take(&ring, device, 10, &first_cpu, &first_gpu, &needs_submit) &&
              first_cpu.ptr == ring.cpu_start.ptr && first_gpu.ptr == ring.gpu_start.ptr,
          "a table at the heap's start");
    check(d3d12_descriptor_ring_take(&ring, device, 20, &cpu, &gpu, &needs_submit) &&
              cpu.ptr == first_cpu.ptr + 10u * ring.stride &&
              gpu.ptr == first_gpu.ptr + 10u * ring.stride,
          "the next after it, for the CPU and for the GPU");
    check(!d3d12_descriptor_ring_take(&ring, device, 257, &cpu, &gpu, &needs_submit) &&
              !needs_submit,
          "a table larger than the heap is not given");
    /* Batches of tables, round the heap */
    for (i = 0; i < 30; i++) {
        uint32_t table;
        d3d12_commands_begin(commands, device);
        for (table = 0; table < 3; table++) {
            check(d3d12_descriptor_ring_take(&ring, device, 40, &cpu, &gpu, &needs_submit) &&
                      cpu.ptr >= ring.cpu_start.ptr &&
                      cpu.ptr + 40u * ring.stride <= ring.cpu_start.ptr + 256u * ring.stride &&
                      gpu.ptr - ring.gpu_start.ptr == cpu.ptr - ring.cpu_start.ptr,
                  "a table inside the heap, batch after batch");
        }
        d3d12_descriptor_ring_commit(&ring, d3d12_commands_submit(commands, device));
    }
    d3d12_commands_begin(commands, device);
    for (i = 0; i < 8; i++) {
        if (!d3d12_descriptor_ring_take(&ring, device, 40, &cpu, &gpu, &needs_submit)) {
            break;
        }
    }
    check(i >= 6 && i < 8 && needs_submit, "a batch that has had the whole heap is told to submit");
    d3d12_descriptor_ring_commit(&ring, d3d12_commands_submit(commands, device));
    d3d12_device_wait(device, d3d12_device_mark(device));
    d3d12_descriptor_ring_destroy(&ring);
}

static void sampler_numbered(D3D12_SAMPLER_DESC* desc, uint32_t number) {
    /* A sampler as the renderer makes one, each a little different */
    liverpool_d3d12_sampler((uint64_t)(number % 3u) | (uint64_t)(number & 0xfffu) << 32,
                            (uint64_t)(number % 2u) << 20, NULL, 0, desc);
}

static void test_samplers(d3d12_device_t* device) {
    static d3d12_sampler_tables_t tables;
    D3D12_SAMPLER_DESC samplers[D3D12_SAMPLER_TABLE_SAMPLERS];
    D3D12_GPU_DESCRIPTOR_HANDLE first;
    D3D12_GPU_DESCRIPTOR_HANDLE second;
    D3D12_GPU_DESCRIPTOR_HANDLE again;
    uint32_t made = 0;
    uint32_t i;
    check(d3d12_sampler_tables_create(&tables, device), "the heap of samplers");
    if (!tables.heap) {
        return;
    }
    for (i = 0; i < D3D12_SAMPLER_TABLE_SAMPLERS; i++) {
        sampler_numbered(&samplers[i], i);
    }
    check(d3d12_sampler_tables_get(&tables, device, samplers, 3, &first) &&
              first.ptr == tables.gpu_start.ptr && tables.table_count == 1 &&
              tables.descriptors_used == 3,
          "a table of three samplers, written at the heap's start");
    check(d3d12_sampler_tables_get(&tables, device, samplers, 3, &again) &&
              again.ptr == first.ptr && tables.table_count == 1 && tables.descriptors_used == 3,
          "the same three again: the same table, nothing written");
    check(d3d12_sampler_tables_get(&tables, device, samplers, 2, &second) &&
              second.ptr == first.ptr + 3u * tables.stride && tables.table_count == 2,
          "two of them are another table");
    check(d3d12_sampler_tables_get(&tables, device, samplers + 1, 3, &second) &&
              second.ptr == first.ptr + 5u * tables.stride && tables.table_count == 3,
          "and three others another");
    check(!d3d12_sampler_tables_get(&tables, device, samplers, 0, &second) &&
              !d3d12_sampler_tables_get(&tables, device, samplers,
                                        D3D12_SAMPLER_TABLE_SAMPLERS + 1u, &second),
          "no table of none, or of more than a stage has");
    /* Until there is room for no more */
    for (i = 0; i < 4000; i++) {
        sampler_numbered(&samplers[0], 100u + i);
        if (!d3d12_sampler_tables_get(&tables, device, samplers, 8, &second)) {
            break;
        }
        made++;
    }
    check(made > 200 && made < 4000 &&
              (tables.table_count == D3D12_SAMPLER_TABLES ||
               tables.descriptors_used + 8u > D3D12_SAMPLER_HEAP),
          "the heap fills, and says so");
    sampler_numbered(&samplers[0], 0);
    check(d3d12_sampler_tables_get(&tables, device, samplers, 3, &again) && again.ptr == first.ptr,
          "a table made before is still found in a full heap");
    d3d12_sampler_tables_reset(&tables);
    check(tables.table_count == 0 && tables.descriptors_used == 0 &&
              d3d12_sampler_tables_get(&tables, device, samplers + 1, 3, &again) &&
              again.ptr == tables.gpu_start.ptr,
          "forgotten, the heap is written from its start again");
    d3d12_sampler_tables_destroy(&tables);
}

static void test_pool(d3d12_device_t* device) {
    d3d12_descriptor_pool_t pool;
    uint32_t numbers[4];
    uint32_t i;
    check(d3d12_descriptor_pool_create(&pool, device, D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 4),
          "descriptors the CPU names");
    if (!pool.heap) {
        return;
    }
    for (i = 0; i < 4; i++) {
        numbers[i] = d3d12_descriptor_pool_take(&pool);
        check(numbers[i] == i, "taken in order at first");
    }
    check(d3d12_descriptor_pool_take(&pool) == D3D12_DESCRIPTOR_POOL_NONE && pool.used_count == 4,
          "all taken: none");
    check(d3d12_descriptor_pool_handle(&pool, 2).ptr == pool.cpu_start.ptr + 2u * pool.stride,
          "where one is");
    d3d12_descriptor_pool_give_back(&pool, 1);
    d3d12_descriptor_pool_give_back(&pool, 3);
    check(pool.used_count == 2 && d3d12_descriptor_pool_take(&pool) == 3 &&
              d3d12_descriptor_pool_take(&pool) == 1 &&
              d3d12_descriptor_pool_take(&pool) == D3D12_DESCRIPTOR_POOL_NONE,
          "given back, they are taken again, the last given first");
    d3d12_descriptor_pool_give_back(&pool, 99);
    check(pool.used_count == 4, "a number that is none is not given back");
    d3d12_descriptor_pool_destroy(&pool);
    check(!d3d12_descriptor_pool_create(&pool, device, D3D12_DESCRIPTOR_HEAP_TYPE_DSV, 0) &&
              d3d12_descriptor_pool_take(&pool) == D3D12_DESCRIPTOR_POOL_NONE,
          "no pool of nothing");
}

int main(void) {
    d3d12_device_t device;
    d3d12_commands_t commands;
    char why[96];
    why[0] = 0;
    if (!d3d12_device_create(&device, NULL, why, sizeof(why))) {
        printf("d3d12_resources_test: skipped, %s\n", why);
        return 0;
    }
    if (!d3d12_commands_create(&commands, &device)) {
        printf("d3d12_resources_test: no command lists\n");
        d3d12_device_destroy(&device);
        return 1;
    }
    test_stream(&device, &commands);
    test_descriptors(&device, &commands);
    test_samplers(&device);
    test_pool(&device);
    d3d12_commands_destroy(&commands);
    d3d12_device_destroy(&device);
    if (failures) {
        return 1;
    }
    printf("d3d12_resources_test: ok\n");
    return 0;
}
