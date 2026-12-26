/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "video_core/renderer_d3d12/d3d12_buffers.h"

#include <stdlib.h>
#include <string.h>

#define D3D12_BUFFERS_PAGE ((uint64_t)4096)
/* As much of the upload buffer as is taken at once */
#define D3D12_BUFFERS_PIECE_PAGES 2048u

/* A page: the game may have changed it; it was never read; the GPU wrote some of it */
#define D3D12_BUFFER_PAGE_DOUBTFUL 1u
#define D3D12_BUFFER_PAGE_UNREAD 2u
#define D3D12_BUFFER_PAGE_GPU 4u
/* And that has not been brought back to the game's memory */
#define D3D12_BUFFER_PAGE_MARKED 8u

/* --- Made and let go --- */

ID3D12Resource* d3d12_buffers_resource(d3d12_device_t* device, uint64_t size) {
    D3D12_HEAP_PROPERTIES heap;
    D3D12_RESOURCE_DESC desc;
    ID3D12Resource* resource = NULL;
    memset(&heap, 0, sizeof(heap));
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    memset(&desc, 0, sizeof(desc));
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = size;
    desc.Height = 1;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    if (FAILED(ID3D12Device_CreateCommittedResource(device->device, &heap, D3D12_HEAP_FLAG_NONE,
                                                    &desc, D3D12_RESOURCE_STATE_COMMON, NULL,
                                                    &IID_ID3D12Resource, (void**)&resource))) {
        return NULL;
    }
    return resource;
}

int d3d12_buffers_create(d3d12_buffers_t* buffers, d3d12_device_t* device) {
    memset(buffers, 0, sizeof(*buffers));
    buffers->buffers = (d3d12_buffer_t*)calloc(D3D12_BUFFERS_MAX, sizeof(*buffers->buffers));
    buffers->retired =
        (d3d12_buffers_retired_t*)calloc(D3D12_BUFFERS_RETIRED, sizeof(*buffers->retired));
    buffers->scratch.resource = d3d12_buffers_resource(device, D3D12_BUFFERS_SCRATCH_BYTES);
    if (!buffers->buffers || !buffers->retired || !buffers->scratch.resource ||
        !d3d12_spans_create(&buffers->spans, D3D12_BUFFERS_MAX)) {
        d3d12_buffers_destroy(buffers);
        return 0;
    }
    buffers->scratch.is_own = 1;
    buffers->scratch.resource_number = ++device->resource_count;
    buffers->scratch.gpu_address = ID3D12Resource_GetGPUVirtualAddress(buffers->scratch.resource);
    d3d12_ring_init(&buffers->scratch_ring, D3D12_BUFFERS_SCRATCH_BYTES);
    buffers->number = 1;
    return 1;
}

static void d3d12_buffers_free(d3d12_buffer_t* buffer) {
    free(buffer->game_had);
    free(buffer->pages);
    free(buffer->written_at);
    memset(buffer, 0, sizeof(*buffer));
}

void d3d12_buffers_destroy(d3d12_buffers_t* buffers) {
    uint32_t i;
    for (i = 0; buffers->retired && i < buffers->retired_count; i++) {
        ID3D12Resource_Release(buffers->retired[i].resource);
    }
    for (i = 0; buffers->buffers && i < buffers->count; i++) {
        ID3D12Resource_Release(buffers->buffers[i].resource);
        d3d12_buffers_free(&buffers->buffers[i]);
    }
    if (buffers->scratch.resource) {
        ID3D12Resource_Release(buffers->scratch.resource);
    }
    d3d12_spans_destroy(&buffers->spans);
    free(buffers->retired);
    free(buffers->buffers);
    memset(buffers, 0, sizeof(*buffers));
}

int d3d12_buffers_retire(d3d12_buffers_t* buffers, ID3D12Resource* resource) {
    if (buffers->retired_count == D3D12_BUFFERS_RETIRED) {
        return 0;
    }
    buffers->retired[buffers->retired_count].resource = resource;
    buffers->retired[buffers->retired_count].mark = 0;
    buffers->retired_count++;
    return 1;
}

void d3d12_buffers_commit(d3d12_buffers_t* buffers, uint64_t mark) {
    uint32_t i;
    for (i = buffers->retired_count; i-- > 0 && buffers->retired[i].mark == 0;) {
        buffers->retired[i].mark = mark;
    }
    /* A buffer is in no state between batches, and nothing of one is before the next's */
    for (i = 0; i < buffers->count; i++) {
        buffers->buffers[i].state = D3D12_RESOURCE_STATE_COMMON;
    }
    buffers->scratch.state = D3D12_RESOURCE_STATE_COMMON;
    d3d12_ring_commit(&buffers->scratch_ring, mark);
}

void d3d12_buffers_frame(d3d12_buffers_t* buffers, d3d12_device_t* device) {
    uint32_t done = 0;
    while (done < buffers->retired_count && buffers->retired[done].mark != 0 &&
           d3d12_device_reached(device, buffers->retired[done].mark)) {
        ID3D12Resource_Release(buffers->retired[done].resource);
        done++;
    }
    if (done != 0) {
        buffers->retired_count -= done;
        memmove(buffers->retired, buffers->retired + done,
                buffers->retired_count * sizeof(*buffers->retired));
    }
}

/* Its place is the last one's. Returns 0 if its resource cannot be let go yet. */
static int d3d12_buffers_drop(d3d12_buffers_t* buffers, uint32_t number) {
    if (!d3d12_buffers_retire(buffers, buffers->buffers[number].resource)) {
        return 0;
    }
    d3d12_spans_take(&buffers->spans, buffers->buffers[number].begin);
    d3d12_buffers_free(&buffers->buffers[number]);
    buffers->count--;
    if (number != buffers->count) {
        buffers->buffers[number] = buffers->buffers[buffers->count];
        d3d12_spans_renumber(&buffers->spans, buffers->buffers[number].begin, number);
    }
    memset(&buffers->buffers[buffers->count], 0, sizeof(d3d12_buffer_t));
    return 1;
}

int d3d12_buffers_own(d3d12_buffers_t* buffers, d3d12_device_t* device, uint64_t address,
                      uint64_t size) {
    d3d12_buffer_t* const buffer = &buffers->buffers[buffers->count];
    if (buffers->count == D3D12_BUFFERS_MAX) {
        return 0;
    }
    buffer->resource = d3d12_buffers_resource(device, size);
    if (!buffer->resource) {
        return 0;
    }
    buffer->resource_number = ++device->resource_count;
    buffer->gpu_address = ID3D12Resource_GetGPUVirtualAddress(buffer->resource);
    buffer->begin = address;
    buffer->end = address + size;
    buffer->is_own = 1;
    d3d12_spans_put(&buffers->spans, buffer->begin, buffer->end, buffers->count);
    buffers->count++;
    return 1;
}

/* --- What the game does --- */

static void d3d12_buffers_doubt(d3d12_buffer_t* buffer, uint64_t begin, uint64_t end) {
    uint64_t page;
    if (buffer->is_own || begin >= buffer->end || end <= buffer->begin) {
        return;
    }
    if (begin < buffer->begin) {
        begin = buffer->begin;
    }
    if (end > buffer->end) {
        end = buffer->end;
    }
    for (page = (begin - buffer->begin) / D3D12_BUFFERS_PAGE;
         page * D3D12_BUFFERS_PAGE + buffer->begin < end; page++) {
        buffer->pages[page] |= D3D12_BUFFER_PAGE_DOUBTFUL;
    }
}

void d3d12_buffers_written(d3d12_buffers_t* buffers, uint64_t address, uint64_t size) {
    const d3d12_spans_t* const spans = &buffers->spans;
    const uint64_t end = size > ~(uint64_t)0 - address ? ~(uint64_t)0 : address + size;
    uint32_t i;
    for (i = d3d12_spans_find(spans, address, end); i < spans->count && spans->begins[i] < end;
         i++) {
        d3d12_buffers_doubt(&buffers->buffers[spans->numbers[i]], address, end);
    }
}

void d3d12_buffers_gone(d3d12_buffers_t* buffers, uint64_t address, uint64_t size) {
    uint32_t i = 0;
    while (i < buffers->count) {
        d3d12_buffer_t* const buffer = &buffers->buffers[i];
        if (!buffer->is_own && buffer->begin >= address && buffer->end <= address + size) {
            d3d12_buffers_unmark_all(buffers, buffer);
            if (d3d12_buffers_drop(buffers, i)) {
                continue;
            }
        }
        d3d12_buffers_doubt(buffer, address, address + size);
        i++;
    }
}

int d3d12_buffers_has(const d3d12_buffers_t* buffers, uint64_t address, uint64_t size) {
    return d3d12_spans_find(&buffers->spans, address, address + size) != buffers->spans.count;
}

int d3d12_buffers_gpu_wrote(const d3d12_buffers_t* buffers, uint64_t address, uint64_t size) {
    const d3d12_spans_t* const spans = &buffers->spans;
    uint32_t i;
    for (i = d3d12_spans_find(spans, address, address + size);
         i < spans->count && spans->begins[i] < address + size; i++) {
        const d3d12_buffer_t* const buffer = &buffers->buffers[spans->numbers[i]];
        const uint64_t begin = address > buffer->begin ? address : buffer->begin;
        const uint64_t end = address + size < buffer->end ? address + size : buffer->end;
        uint64_t page;
        if (begin >= end) {
            continue;
        }
        if (buffer->is_own) {
            return 1;
        }
        for (page = (begin - buffer->begin) / D3D12_BUFFERS_PAGE;
             page * D3D12_BUFFERS_PAGE + buffer->begin < end; page++) {
            if (buffer->pages[page] & D3D12_BUFFER_PAGE_GPU) {
                return 1;
            }
        }
    }
    return 0;
}

uint32_t d3d12_buffers_written_since(const d3d12_buffers_t* buffers, uint64_t address,
                                     uint64_t size, uint32_t since) {
    uint32_t last = 0;
    const d3d12_spans_t* const spans = &buffers->spans;
    uint32_t i;
    for (i = d3d12_spans_find(spans, address, address + size);
         i < spans->count && spans->begins[i] < address + size; i++) {
        const d3d12_buffer_t* const buffer = &buffers->buffers[spans->numbers[i]];
        const uint64_t begin = address > buffer->begin ? address : buffer->begin;
        const uint64_t end = address + size < buffer->end ? address + size : buffer->end;
        uint64_t page;
        if (begin >= end || buffer->is_own || buffer->last_written_at < since) {
            continue;
        }
        for (page = (begin - buffer->begin) / D3D12_BUFFERS_PAGE;
             page * D3D12_BUFFERS_PAGE + buffer->begin < end; page++) {
            if (buffer->written_at[page] > last) {
                last = buffer->written_at[page];
            }
        }
    }
    return last >= since ? last : 0;
}

/* --- Marked, until it is in the game's memory --- */

/* Pages @first to @last are, those that were not in runs */
static void d3d12_buffers_mark(d3d12_buffers_t* buffers, d3d12_buffer_t* buffer, uint64_t first,
                               uint64_t last) {
    while (first <= last) {
        uint64_t run = 0;
        while (first + run <= last && !(buffer->pages[first + run] & D3D12_BUFFER_PAGE_MARKED)) {
            buffer->pages[first + run] |= D3D12_BUFFER_PAGE_MARKED;
            run++;
        }
        if (run != 0) {
            buffers->told_marked(buffers->told_marked_ctx,
                                 buffer->begin + first * D3D12_BUFFERS_PAGE,
                                 run * D3D12_BUFFERS_PAGE, 1);
        }
        first += run + 1u;
    }
}

int d3d12_buffers_is_marked(const d3d12_buffer_t* buffer, uint64_t begin, uint64_t end,
                            uint32_t* written) {
    uint64_t page = (begin - buffer->begin) / D3D12_BUFFERS_PAGE;
    int any = 0;
    if (buffer->is_own) {
        return 0;
    }
    for (; page * D3D12_BUFFERS_PAGE + buffer->begin < end; page++) {
        if (buffer->pages[page] & D3D12_BUFFER_PAGE_MARKED) {
            any = 1;
            if (buffer->written_at[page] > *written) {
                *written = buffer->written_at[page];
            }
        }
    }
    return any;
}

void d3d12_buffers_unmark(d3d12_buffers_t* buffers, d3d12_buffer_t* buffer, uint64_t address) {
    const uint64_t page = (address - buffer->begin) / D3D12_BUFFERS_PAGE;
    if (buffer->pages[page] & D3D12_BUFFER_PAGE_MARKED) {
        buffer->pages[page] &= (uint8_t)~D3D12_BUFFER_PAGE_MARKED;
        buffers->told_marked(buffers->told_marked_ctx, buffer->begin + page * D3D12_BUFFERS_PAGE,
                             D3D12_BUFFERS_PAGE, 0);
    }
}

void d3d12_buffers_unmark_all(d3d12_buffers_t* buffers, d3d12_buffer_t* buffer) {
    uint64_t at;
    if (buffer->is_own || !buffers->told_marked) {
        return;
    }
    for (at = buffer->begin; at < buffer->end; at += D3D12_BUFFERS_PAGE) {
        d3d12_buffers_unmark(buffers, buffer, at);
    }
}

/* --- States --- */

void d3d12_buffers_transition(d3d12_buffer_t* buffer, ID3D12GraphicsCommandList* list,
                              D3D12_RESOURCE_STATES state) {
    D3D12_RESOURCE_BARRIER barrier;
    if (buffer->state == state) {
        return;
    }
    memset(&barrier, 0, sizeof(barrier));
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = buffer->resource;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = buffer->state;
    barrier.Transition.StateAfter = state;
    ID3D12GraphicsCommandList_ResourceBarrier(list, 1, &barrier);
    buffer->state = state;
}

void d3d12_buffers_begin(d3d12_buffers_t* buffers) {
    buffers->number++;
    buffers->used_count = 0;
}

int d3d12_buffers_is_free_to_read(const d3d12_buffers_t* buffers, const d3d12_buffer_t* buffer) {
    return buffer->used_number != buffers->number ||
           !(buffer->used_states & D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
}

void d3d12_buffers_use(d3d12_buffers_t* buffers, d3d12_buffer_t* buffer, uint32_t states) {
    if (buffer->used_number != buffers->number) {
        if (buffers->used_count == D3D12_BUFFERS_USED) {
            return;
        }
        buffer->used_number = buffers->number;
        buffer->used_states = 0;
        buffers->used[buffers->used_count++] = buffer;
    }
    buffer->used_states |= states;
}

void d3d12_buffers_ready(d3d12_buffers_t* buffers, ID3D12GraphicsCommandList* list, int writes) {
    uint32_t i;
    for (i = 0; i < buffers->used_count; i++) {
        d3d12_buffer_t* const buffer = buffers->used[i];
        /* All it is read as, if it was read as more before: no going back and forth */
        const uint32_t states = buffer->used_states;
        if ((buffer->state & states) != states) {
            d3d12_buffers_transition(buffer, list, (D3D12_RESOURCE_STATES)states);
        }
    }
    if (writes) {
        if (buffers->writes_pending) {
            D3D12_RESOURCE_BARRIER barrier;
            memset(&barrier, 0, sizeof(barrier));
            barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
            ID3D12GraphicsCommandList_ResourceBarrier(list, 1, &barrier);
        }
        buffers->writes_pending = 1;
    }
}

/* --- A buffer --- */

static void d3d12_buffers_send(d3d12_buffer_t* buffer, ID3D12GraphicsCommandList* list,
                               const d3d12_stream_buffer_t* stream, uint64_t from, uint64_t to,
                               uint64_t bytes) {
    d3d12_buffers_transition(buffer, list, D3D12_RESOURCE_STATE_COPY_DEST);
    ID3D12GraphicsCommandList_CopyBufferRegion(list, buffer->resource, to, stream->resource, from,
                                               bytes);
}

/* A page the GPU wrote some of: the words the game changed, a run of them at a time */
static void d3d12_buffers_send_changed(d3d12_buffer_t* buffer, ID3D12GraphicsCommandList* list,
                                       const d3d12_stream_buffer_t* stream, uint8_t* room,
                                       uint64_t room_at, uint64_t page_at, const uint8_t* memory,
                                       uint64_t there) {
    uint8_t* const had = buffer->game_had + page_at;
    uint32_t run = ~0u;
    uint32_t at;
    for (at = 0; at <= (uint32_t)D3D12_BUFFERS_PAGE; at += 4) {
        uint32_t now = 0;
        uint32_t before = 0;
        if (at < (uint32_t)D3D12_BUFFERS_PAGE) {
            memcpy(&before, had + at, 4);
            now = before;
            if (page_at + at + 4u <= there) {
                memcpy(&now, memory + page_at + at, 4);
            }
        }
        if (now != before) {
            memcpy(had + at, &now, 4);
            memcpy(room + at, &now, 4);
            if (run == ~0u) {
                run = at;
            }
        } else if (run != ~0u) {
            d3d12_buffers_send(buffer, list, stream, room_at + run, page_at + run, at - run);
            run = ~0u;
        }
    }
}

/* What of @first to @last (pages) the game may have changed, or was never read, is read */
static int d3d12_buffers_read(d3d12_buffers_t* buffers, d3d12_device_t* device,
                              ID3D12GraphicsCommandList* list, d3d12_stream_buffer_t* stream,
                              d3d12_buffer_t* buffer, uint64_t first, uint64_t last,
                              int* needs_submit) {
    const uint64_t bytes = buffer->end - buffer->begin;
    const uint32_t stale = D3D12_BUFFER_PAGE_DOUBTFUL | D3D12_BUFFER_PAGE_UNREAD;
    const uint8_t* memory = NULL;
    uint64_t there = bytes;
    uint64_t page = first;
    while (page <= last) {
        uint64_t run = 0;
        uint64_t offset = 0;
        uint64_t i;
        uint8_t* room;
        int whole;
        if (!(buffer->pages[page] & stale)) {
            page++;
            continue;
        }
        if (!memory) {
            memory = buffers->host
                         ? (const uint8_t*)buffers->host->lend(buffer->begin, bytes, &there)
                         : (const uint8_t*)(size_t)buffer->begin;
            if (!memory) {
                there = 0;
            }
        }
        /* Pages the GPU has written none of go whole, as many as there are together */
        whole = !(buffer->pages[page] & D3D12_BUFFER_PAGE_GPU);
        do {
            run++;
        } while (whole && run < D3D12_BUFFERS_PIECE_PAGES && page + run <= last &&
                 (buffer->pages[page + run] & stale) &&
                 !(buffer->pages[page + run] & D3D12_BUFFER_PAGE_GPU));
        room = (uint8_t*)d3d12_stream_buffer_take(stream, device, run * D3D12_BUFFERS_PAGE, 256u,
                                                  &offset, needs_submit);
        if (!room) {
            return 0;
        }
        /* Watched, and only then read: what is written from here on is told of */
        if (buffers->host) {
            buffers->host->watch(buffer->begin + page * D3D12_BUFFERS_PAGE,
                                 run * D3D12_BUFFERS_PAGE, 1);
        }
        if (whole) {
            const uint64_t from = page * D3D12_BUFFERS_PAGE;
            uint8_t* const had = buffer->game_had + from;
            uint64_t readable = from < there ? there - from : 0;
            if (readable > run * D3D12_BUFFERS_PAGE) {
                readable = run * D3D12_BUFFERS_PAGE;
            }
            /* By way of what is kept: the two have to be the same */
            if (readable) {
                memcpy(had, memory + from, (size_t)readable);
            }
            memset(had + readable, 0, (size_t)(run * D3D12_BUFFERS_PAGE - readable));
            memcpy(room, had, (size_t)(run * D3D12_BUFFERS_PAGE));
            d3d12_buffers_send(buffer, list, stream, offset, from, run * D3D12_BUFFERS_PAGE);
        } else {
            d3d12_buffers_send_changed(buffer, list, stream, room, offset,
                                       page * D3D12_BUFFERS_PAGE, memory, there);
            /* What was copied out of it before is not what it holds now */
            buffer->written_at[page] = buffers->now;
            buffer->last_written_at = buffers->now;
        }
        for (i = 0; i < run; i++) {
            buffer->pages[page + i] &= (uint8_t)~stale;
        }
        page += run;
    }
    return 1;
}

/* A buffer from @begin to @end, holding what those it takes the place of do. Its place, or ~0. */
static uint32_t d3d12_buffers_make(d3d12_buffers_t* buffers, d3d12_device_t* device,
                                   ID3D12GraphicsCommandList* list, uint64_t begin, uint64_t end) {
    d3d12_buffer_t made;
    uint32_t replaced = 0;
    uint32_t i;
    size_t pages;
    /* All that touches it, and what touches that */
    for (i = 0; i < buffers->count; i++) {
        const d3d12_buffer_t* const other = &buffers->buffers[i];
        if (other->begin < end && other->end > begin) {
            if (other->is_own) {
                return ~0u;
            }
            if (other->begin < begin || other->end > end) {
                begin = other->begin < begin ? other->begin : begin;
                end = other->end > end ? other->end : end;
                i = ~0u; /* from the start again */
            }
        }
    }
    for (i = 0; i < buffers->count; i++) {
        replaced += buffers->buffers[i].begin < end && buffers->buffers[i].end > begin;
    }
    if (end - begin > D3D12_BUFFERS_LARGEST ||
        buffers->retired_count + replaced > D3D12_BUFFERS_RETIRED ||
        buffers->count - replaced >= D3D12_BUFFERS_MAX) {
        return ~0u;
    }
    memset(&made, 0, sizeof(made));
    made.begin = begin;
    made.end = end;
    pages = (size_t)((end - begin) / D3D12_BUFFERS_PAGE);
    made.game_had = (uint8_t*)malloc((size_t)(end - begin));
    made.pages = (uint8_t*)malloc(pages);
    made.written_at = (uint32_t*)calloc(pages, sizeof(*made.written_at));
    made.resource = made.game_had && made.pages && made.written_at
                        ? d3d12_buffers_resource(device, end - begin)
                        : NULL;
    if (!made.resource) {
        free(made.written_at);
        free(made.pages);
        free(made.game_had);
        return ~0u;
    }
    made.resource_number = ++device->resource_count;
    made.gpu_address = ID3D12Resource_GetGPUVirtualAddress(made.resource);
    memset(made.pages, D3D12_BUFFER_PAGE_UNREAD, pages);
    for (i = 0; i < buffers->count;) {
        d3d12_buffer_t* const other = &buffers->buffers[i];
        const uint64_t bytes = other->end - other->begin;
        const uint64_t at = other->begin - begin;
        if (other->begin >= end || other->end <= begin) {
            i++;
            continue;
        }
        d3d12_buffers_transition(other, list, D3D12_RESOURCE_STATE_COPY_SOURCE);
        d3d12_buffers_transition(&made, list, D3D12_RESOURCE_STATE_COPY_DEST);
        ID3D12GraphicsCommandList_CopyBufferRegion(list, made.resource, at, other->resource, 0,
                                                   bytes);
        memcpy(made.game_had + at, other->game_had, (size_t)bytes);
        memcpy(made.pages + at / D3D12_BUFFERS_PAGE, other->pages,
               (size_t)(bytes / D3D12_BUFFERS_PAGE));
        memcpy(made.written_at + at / D3D12_BUFFERS_PAGE, other->written_at,
               (size_t)(bytes / D3D12_BUFFERS_PAGE) * sizeof(*made.written_at));
        if (other->last_written_at > made.last_written_at) {
            made.last_written_at = other->last_written_at;
        }
        d3d12_buffers_drop(buffers, i);
    }
    buffers->buffers[buffers->count] = made;
    d3d12_spans_put(&buffers->spans, begin, end, buffers->count);
    return buffers->count++;
}

d3d12_buffer_t* d3d12_buffers_get(d3d12_buffers_t* buffers, d3d12_device_t* device,
                                  ID3D12GraphicsCommandList* list, d3d12_stream_buffer_t* stream,
                                  uint64_t address, uint64_t size, int use, int* needs_submit) {
    const uint64_t begin = address & ~(D3D12_BUFFERS_PAGE - 1);
    const uint64_t end = (address + size + D3D12_BUFFERS_PAGE - 1) & ~(D3D12_BUFFERS_PAGE - 1);
    uint32_t number = ~0u;
    int touches = 0;
    d3d12_buffer_t* buffer;
    uint64_t first;
    uint64_t last;
    uint32_t i;
    *needs_submit = 0;
    i = d3d12_spans_find(&buffers->spans, address, address + size);
    if (i != buffers->spans.count) {
        touches = 1;
        if (buffers->spans.begins[i] <= address && buffers->spans.ends[i] >= address + size) {
            number = buffers->spans.numbers[i];
        }
    }
    if (number == ~0u) {
        if (use == D3D12_BUFFERS_READ && !touches) {
            return NULL;
        }
        number = d3d12_buffers_make(buffers, device, list, begin, end);
        if (number == ~0u) {
            return NULL;
        }
    }
    buffer = &buffers->buffers[number];
    if (buffer->is_own) {
        return buffer;
    }
    first = (begin - buffer->begin) / D3D12_BUFFERS_PAGE;
    last = (end - 1u - buffer->begin) / D3D12_BUFFERS_PAGE;
    if (!d3d12_buffers_read(buffers, device, list, stream, buffer, first, last, needs_submit)) {
        return NULL;
    }
    if (use == D3D12_BUFFERS_WRITE && buffers->told_marked) {
        d3d12_buffers_mark(buffers, buffer, first, last);
    }
    for (; use == D3D12_BUFFERS_WRITE && first <= last; first++) {
        buffer->pages[first] |= D3D12_BUFFER_PAGE_GPU;
        buffer->written_at[first] = buffers->now;
        buffer->last_written_at = buffers->now;
    }
    return buffer;
}

int d3d12_buffers_room(d3d12_buffers_t* buffers, d3d12_device_t* device, uint64_t size,
                       uint32_t alignment, uint64_t* at, int* needs_submit) {
    uint64_t wait_mark = 0;
    int taken;
    *needs_submit = 0;
    for (;;) {
        taken = d3d12_ring_take(&buffers->scratch_ring, size, alignment,
                                d3d12_device_completed(device), at, &wait_mark);
        if (taken != D3D12_RING_WAIT) {
            break;
        }
        d3d12_device_wait(device, wait_mark);
    }
    *needs_submit = taken == D3D12_RING_SUBMIT;
    return taken == D3D12_RING_TAKEN;
}

int d3d12_buffers_has_room(const d3d12_buffers_t* buffers, d3d12_device_t* device, uint64_t size,
                           uint32_t alignment) {
    d3d12_ring_t tried = buffers->scratch_ring;
    uint64_t wait_mark = 0;
    uint64_t at = 0;
    return d3d12_ring_take(&tried, size, alignment, d3d12_device_completed(device), &at,
                           &wait_mark) == D3D12_RING_TAKEN;
}

d3d12_buffer_t* d3d12_buffers_aside(d3d12_buffers_t* buffers, d3d12_device_t* device,
                                    ID3D12GraphicsCommandList* list, d3d12_buffer_t* buffer,
                                    uint64_t offset, uint64_t size, uint64_t* at,
                                    int* needs_submit) {
    if (!d3d12_buffers_room(buffers, device, size, 256u, at, needs_submit)) {
        return NULL;
    }
    d3d12_buffers_transition(buffer, list, D3D12_RESOURCE_STATE_COPY_SOURCE);
    d3d12_buffers_transition(&buffers->scratch, list, D3D12_RESOURCE_STATE_COPY_DEST);
    ID3D12GraphicsCommandList_CopyBufferRegion(list, buffers->scratch.resource, *at,
                                               buffer->resource, offset, size);
    return &buffers->scratch;
}
