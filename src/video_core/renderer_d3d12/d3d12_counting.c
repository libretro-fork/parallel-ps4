/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "video_core/renderer_d3d12/d3d12_counting.h"

#include <stdlib.h>
#include <string.h>

static void counting_tell(d3d12_counting_t* counting, int is_written) {
    if (counting->told) {
        counting->told(counting->told_ctx, is_written);
    }
}

/* Every other word from @address on, as the game's library has a query's ends */
static void counting_put(uint64_t address, uint32_t pair, uint64_t value) {
    retro_atomic_store_release_64(
        (retro_atomic_64_t*)(void*)(size_t)(address + (uint64_t)pair * 16u), (int64_t)value);
}

/* The pixels are in the first, and that is written last: a game can look at it first */
static void counting_result(const d3d12_counting_dump_t* dump, uint64_t pixels) {
    uint32_t i;
    for (i = 1; i < dump->pairs; i++) {
        counting_put(dump->address, i, D3D12_COUNTING_VALID);
    }
    if (dump->pairs != 0) {
        counting_put(dump->address, 0, pixels | D3D12_COUNTING_VALID);
    }
}

/* --- The thread --- */

static void counting_read(d3d12_counting_t* counting, const d3d12_counting_dump_t* dump) {
    uint64_t pixels = 0;
    uint32_t count;
    d3d12_device_wait(&counting->watch, dump->mark);
    if (stop_thread_stopping(&counting->thread)) {
        return; /* there may be no game any more */
    }
    if (dump->is_unknown || occ_book_all_visible() ||
        d3d12_device_completed(&counting->watch) == ~(uint64_t)0) {
        /* (the last is how a lost device's fence reads: it counted nothing) */
        pixels = D3D12_COUNTING_UNKNOWN;
    } else {
        for (count = dump->first; count != dump->end; count++) {
            pixels += counting->mapped[count & (D3D12_COUNTING_SLOTS - 1u)];
        }
    }
    counting_result(dump, pixels);
    if ((int32_t)(dump->bound - occ_book_freed(&counting->book)) > 0) {
        occ_book_set_freed(&counting->book, dump->bound);
    }
    counting_tell(counting, 1);
}

static void counting_run(void* arg) {
    d3d12_counting_t* const counting = (d3d12_counting_t*)arg;
    while (!stop_thread_stopping(&counting->thread)) {
        const int key = retro_eventcount_prepare_wait(&counting->results_event);
        d3d12_counting_dump_t dump;
        if (mpsc_ring_take(&counting->results, &dump)) {
            retro_eventcount_cancel_wait(&counting->results_event);
            counting_read(counting, &dump);
        } else if (stop_thread_stopping(&counting->thread)) {
            retro_eventcount_cancel_wait(&counting->results_event);
        } else {
            retro_eventcount_commit_wait(&counting->results_event, key);
        }
    }
    retro_eventcount_thread_cleanup();
}

/* --- Made and let go --- */

static int counting_room(d3d12_counting_t* counting, const d3d12_device_t* device) {
    D3D12_QUERY_HEAP_DESC queries;
    D3D12_HEAP_PROPERTIES heap;
    D3D12_RESOURCE_DESC desc;
    void* mapped = NULL;
    memset(&queries, 0, sizeof(queries));
    queries.Type = D3D12_QUERY_HEAP_TYPE_OCCLUSION;
    queries.Count = D3D12_COUNTING_SLOTS;
    if (FAILED(ID3D12Device_CreateQueryHeap(device->device, &queries, &IID_ID3D12QueryHeap,
                                            (void**)&counting->heap))) {
        counting->heap = NULL;
        return 0;
    }
    memset(&heap, 0, sizeof(heap));
    heap.Type = D3D12_HEAP_TYPE_READBACK;
    memset(&desc, 0, sizeof(desc));
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = (UINT64)D3D12_COUNTING_SLOTS * 8u;
    desc.Height = 1;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    if (FAILED(ID3D12Device_CreateCommittedResource(
            device->device, &heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COPY_DEST,
            NULL, &IID_ID3D12Resource, (void**)&counting->resource))) {
        counting->resource = NULL;
        return 0;
    }
    /* Mapped for good: each count is read only after the GPU's mark */
    if (FAILED(ID3D12Resource_Map(counting->resource, 0, NULL, &mapped)) || !mapped) {
        return 0;
    }
    counting->mapped = (const uint64_t*)mapped;
    return 1;
}

int d3d12_counting_create(d3d12_counting_t* counting, const d3d12_device_t* device) {
    memset(counting, 0, sizeof(*counting));
    occ_book_init(&counting->book, D3D12_COUNTING_SLOTS);
    counting->is_event_ready = retro_eventcount_init(&counting->results_event) != 0;
    if (!counting->is_event_ready || !counting_room(counting, device) ||
        !d3d12_device_watch(&counting->watch, device) ||
        !mpsc_ring_init(&counting->results, D3D12_COUNTING_RESULTS,
                        sizeof(d3d12_counting_dump_t)) ||
        !stop_thread_start(&counting->thread, counting_run, counting)) {
        d3d12_counting_destroy(counting);
        return 0;
    }
    return 1;
}

void d3d12_counting_stop(d3d12_counting_t* counting) {
    if (stop_thread_started(&counting->thread)) {
        stop_thread_request(&counting->thread);
        retro_eventcount_notify(&counting->results_event);
        stop_thread_join(&counting->thread);
    }
    counting->told = NULL;
}

void d3d12_counting_destroy(d3d12_counting_t* counting) {
    d3d12_counting_stop(counting);
    if (counting->results.items) {
        mpsc_ring_free(&counting->results);
    }
    if (counting->is_event_ready) {
        retro_eventcount_free(&counting->results_event);
    }
    d3d12_device_destroy(&counting->watch);
    if (counting->resource) {
        ID3D12Resource_Release(counting->resource);
    }
    if (counting->heap) {
        ID3D12QueryHeap_Release(counting->heap);
    }
    memset(counting, 0, sizeof(*counting));
}

/* --- The drawing thread's --- */

/* Handed to the thread. Without room there it is answered at once, as not known. */
static void counting_hand_over(d3d12_counting_t* counting, const d3d12_counting_dump_t* dump) {
    if (!mpsc_ring_put(&counting->results, dump)) {
        counting_result(dump, D3D12_COUNTING_UNKNOWN);
        counting_tell(counting, 1);
    }
}

void d3d12_counting_write(d3d12_counting_t* counting, uint64_t address, uint32_t pairs,
                          int is_recording, uint64_t submitted) {
    d3d12_counting_dump_t dump;
    int overflow = 0;
    uint32_t i;
    memset(&dump, 0, sizeof(dump));
    dump.address = address;
    dump.pairs = pairs;
    if (occ_book_dump(&counting->book, address, &dump.first, &dump.end, &dump.bound, &overflow)) {
        /* A query begins, at nought: its pixels are written at its end */
        for (i = 0; i < pairs; i++) {
            counting_put(address, i, D3D12_COUNTING_VALID);
        }
        return;
    }
    dump.is_unknown = overflow != 0;
    /* It is not there until the GPU is done: no valid bit */
    for (i = 0; i < pairs; i++) {
        counting_put(address, i, 0);
    }
    counting_tell(counting, 0);
    if (is_recording && counting->dump_count < D3D12_COUNTING_DUMPS) {
        counting->dumps[counting->dump_count++] = dump;
        return;
    }
    if (is_recording) {
        /* More than wait for one batch: it is not waited for, and its slots are the next's to
         * give back */
        dump.is_unknown = 1;
        dump.bound = occ_book_freed(&counting->book);
    }
    dump.mark = submitted;
    counting_hand_over(counting, &dump);
    retro_eventcount_notify(&counting->results_event);
}

int d3d12_counting_begin(d3d12_counting_t* counting, ID3D12GraphicsCommandList* list,
                         uint32_t* slot) {
    if (!occ_book_draw(&counting->book, slot)) {
        return 0;
    }
    ID3D12GraphicsCommandList_BeginQuery(list, counting->heap, D3D12_QUERY_TYPE_OCCLUSION, *slot);
    return 1;
}

void d3d12_counting_end(d3d12_counting_t* counting, ID3D12GraphicsCommandList* list,
                        uint32_t slot) {
    ID3D12GraphicsCommandList_EndQuery(list, counting->heap, D3D12_QUERY_TYPE_OCCLUSION, slot);
}

void d3d12_counting_missed(d3d12_counting_t* counting) {
    occ_book_missed(&counting->book);
}

void d3d12_counting_finish(d3d12_counting_t* counting, ID3D12GraphicsCommandList* list) {
    /* Round the ring's end: two stretches at most */
    while (counting->batch_first != counting->book.head) {
        const uint32_t at = counting->batch_first & (D3D12_COUNTING_SLOTS - 1u);
        uint32_t count = counting->book.head - counting->batch_first;
        if (count > D3D12_COUNTING_SLOTS - at) {
            count = D3D12_COUNTING_SLOTS - at;
        }
        ID3D12GraphicsCommandList_ResolveQueryData(list, counting->heap, D3D12_QUERY_TYPE_OCCLUSION,
                                                   at, count, counting->resource, (UINT64)at * 8u);
        counting->batch_first += count;
    }
}

void d3d12_counting_commit(d3d12_counting_t* counting, uint64_t mark, int is_refused) {
    uint32_t i;
    if (is_refused) {
        occ_book_missed(&counting->book);
    }
    for (i = 0; i < counting->dump_count; i++) {
        counting->dumps[i].mark = mark;
        counting->dumps[i].is_unknown |= is_refused;
        counting_hand_over(counting, &counting->dumps[i]);
    }
    if (counting->dump_count != 0) {
        counting->dump_count = 0;
        retro_eventcount_notify(&counting->results_event);
    }
}
