/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "video_core/renderer_d3d12/d3d12_landing.h"

#include <stdlib.h>
#include <string.h>

#define LANDING_PAGE ((uint64_t)4096)
/* A slot that is no window's (d3d12_landing_copy) */
#define LANDING_APART (~(uint64_t)0)

static retro_atomic_int_t* landing_count_of(const d3d12_landing_t* landing, uint64_t address) {
    return &landing->counts[address / D3D12_LANDING_WINDOW & (D3D12_LANDING_COUNTS - 1u)];
}

/* d3d12_buffers_t's told_marked: pages that were not marked are, or are no more */
static void landing_told(void* ctx, uint64_t address, uint64_t size, int is_marked) {
    d3d12_landing_t* const landing = (d3d12_landing_t*)ctx;
    uint64_t at;
    if (is_marked) {
        for (at = address; at < address + size; at += LANDING_PAGE) {
            retro_atomic_fetch_add_int(landing_count_of(landing, at), 1);
        }
    }
    if (landing->host->watch_reads) {
        landing->host->watch_reads(address, size, is_marked);
    }
    if (!is_marked) {
        for (at = address; at < address + size; at += LANDING_PAGE) {
            retro_atomic_fetch_add_int(landing_count_of(landing, at), -1);
        }
    }
}

int d3d12_landing_create(d3d12_landing_t* landing, d3d12_device_t* device, d3d12_buffers_t* buffers,
                         const d3d12_landing_host_t* host) {
    D3D12_HEAP_PROPERTIES heap;
    D3D12_RESOURCE_DESC desc;
    void* mapped = NULL;
    uint32_t i;
    memset(landing, 0, sizeof(*landing));
    landing->buffers = buffers;
    landing->host = host;
    hot_windows_init(&landing->hot);
    memset(&heap, 0, sizeof(heap));
    heap.Type = D3D12_HEAP_TYPE_READBACK;
    memset(&desc, 0, sizeof(desc));
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = D3D12_LANDING_SLOTS * D3D12_LANDING_WINDOW;
    desc.Height = 1;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    if (FAILED(ID3D12Device_CreateCommittedResource(
            device->device, &heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COPY_DEST,
            NULL, &IID_ID3D12Resource, (void**)&landing->resource))) {
        landing->resource = NULL;
        return 0;
    }
    /* Mapped for good: the CPU reads each piece only after the GPU's mark */
    if (FAILED(ID3D12Resource_Map(landing->resource, 0, NULL, &mapped)) || !mapped) {
        d3d12_landing_destroy(landing);
        return 0;
    }
    landing->mapped = (uint8_t*)mapped;
    if (host) {
        landing->counts =
            (retro_atomic_int_t*)malloc(D3D12_LANDING_COUNTS * sizeof(*landing->counts));
        if (!landing->counts) {
            d3d12_landing_destroy(landing);
            return 0;
        }
        for (i = 0; i < D3D12_LANDING_COUNTS; i++) {
            retro_atomic_int_init(&landing->counts[i], 0);
        }
        buffers->told_marked = landing_told;
        buffers->told_marked_ctx = landing;
    }
    return 1;
}

void d3d12_landing_destroy(d3d12_landing_t* landing) {
    uint32_t i;
    if (landing->counts) {
        for (i = 0; i < landing->buffers->count; i++) {
            d3d12_buffers_unmark_all(landing->buffers, &landing->buffers->buffers[i]);
        }
        landing->buffers->told_marked = NULL;
        free(landing->counts);
    }
    if (landing->resource) {
        ID3D12Resource_Release(landing->resource);
    }
    memset(landing, 0, sizeof(*landing));
}

int d3d12_landing_is_wanted(const d3d12_landing_t* landing, uint64_t address, uint64_t size) {
    uint64_t at = address & ~(D3D12_LANDING_WINDOW - 1u);
    uint32_t i;
    if (!landing->counts) {
        return 0;
    }
    /* No more windows are looked at than there are numbers for */
    for (i = 0; at < address + size && i < D3D12_LANDING_COUNTS; at += D3D12_LANDING_WINDOW, i++) {
        if (retro_atomic_load_acquire_int(landing_count_of(landing, at)) != 0) {
            return 1;
        }
    }
    return 0;
}

/* --- Copied out --- */

static uint32_t landing_free_slot(const d3d12_landing_t* landing) {
    uint32_t i;
    for (i = 0; i < D3D12_LANDING_SLOTS && landing->slots[i].bytes != 0; i++) {
    }
    return i;
}

static void landing_record(d3d12_landing_t* landing, ID3D12GraphicsCommandList* list, uint32_t slot,
                           d3d12_buffer_t* buffer, uint64_t offset, uint32_t bytes) {
    landing->slots[slot].bytes = bytes;
    landing->slots[slot].taken_at = landing->buffers->now;
    landing->slots[slot].mark = 0;
    d3d12_buffers_transition(buffer, list, D3D12_RESOURCE_STATE_COPY_SOURCE);
    ID3D12GraphicsCommandList_CopyBufferRegion(list, landing->resource,
                                               (uint64_t)slot * D3D12_LANDING_WINDOW,
                                               buffer->resource, offset, bytes);
}

/* A slot that has the piece as it was at @written or later */
static uint32_t landing_find(const d3d12_landing_t* landing, uint64_t begin, uint32_t bytes,
                             uint32_t written) {
    uint32_t i;
    for (i = 0; i < D3D12_LANDING_SLOTS; i++) {
        const d3d12_landing_slot_t* const slot = &landing->slots[i];
        if (slot->bytes >= bytes && slot->begin == begin && slot->taken_at >= written) {
            break;
        }
    }
    return i;
}

int d3d12_landing_take(d3d12_landing_t* landing, ID3D12GraphicsCommandList* list, uint64_t window,
                       uint64_t* mark) {
    d3d12_buffers_t* const buffers = landing->buffers;
    uint32_t i;
    for (i = 0; i < buffers->count; i++) {
        d3d12_buffer_t* const buffer = &buffers->buffers[i];
        const uint64_t begin = window > buffer->begin ? window : buffer->begin;
        const uint64_t end = window + D3D12_LANDING_WINDOW < buffer->end
                                 ? window + D3D12_LANDING_WINDOW
                                 : buffer->end;
        uint32_t written = 0;
        uint32_t slot;
        if (begin >= end || !d3d12_buffers_is_marked(buffer, begin, end, &written)) {
            continue;
        }
        slot = landing_find(landing, begin, (uint32_t)(end - begin), written);
        if (slot == D3D12_LANDING_SLOTS) {
            slot = landing_free_slot(landing);
            if (slot == D3D12_LANDING_SLOTS) {
                return 0;
            }
            landing->slots[slot].begin = begin;
            landing_record(landing, list, slot, buffer, begin - buffer->begin,
                           (uint32_t)(end - begin));
        }
        if (landing->slots[slot].mark == 0 || (*mark != 0 && landing->slots[slot].mark > *mark)) {
            *mark = landing->slots[slot].mark;
        }
    }
    return 1;
}

void d3d12_landing_note(d3d12_landing_t* landing, uint64_t window) {
    hot_windows_note(&landing->hot, window);
}

int d3d12_landing_ahead(d3d12_landing_t* landing, ID3D12GraphicsCommandList* list) {
    uint64_t windows[D3D12_LANDING_AHEAD];
    uint32_t count;
    uint32_t i;
    int any = 0;
    if (!landing->counts || landing->hot.count == 0) {
        return 0;
    }
    count = hot_windows_collect(&landing->hot, ~(uint64_t)0, windows, D3D12_LANDING_AHEAD);
    for (i = 0; i < count; i++) {
        uint64_t mark = ~(uint64_t)0;
        if (retro_atomic_load_relaxed_int(landing_count_of(landing, windows[i])) == 0) {
            continue;
        }
        if (!d3d12_landing_take(landing, list, windows[i], &mark)) {
            break;
        }
        any |= mark == 0;
    }
    return any;
}

uint32_t d3d12_landing_copy(d3d12_landing_t* landing, ID3D12GraphicsCommandList* list,
                            d3d12_buffer_t* buffer, uint64_t offset, uint32_t size) {
    const uint32_t slot = landing_free_slot(landing);
    if (slot == D3D12_LANDING_SLOTS || size > D3D12_LANDING_WINDOW) {
        return ~0u;
    }
    landing->slots[slot].begin = LANDING_APART;
    landing_record(landing, list, slot, buffer, offset, size);
    return slot;
}

void d3d12_landing_read(d3d12_landing_t* landing, uint32_t slot, void* to, uint32_t size) {
    memcpy(to, landing->mapped + (size_t)slot * (size_t)D3D12_LANDING_WINDOW, size);
    landing->slots[slot].bytes = 0;
}

void d3d12_landing_commit(d3d12_landing_t* landing, uint64_t mark) {
    uint32_t i;
    for (i = 0; i < D3D12_LANDING_SLOTS; i++) {
        if (landing->slots[i].bytes != 0 && landing->slots[i].mark == 0) {
            landing->slots[i].mark = mark;
        }
    }
}

/* --- Landed --- */

/* A page as the GPU has it, @now, where the game's memory was @had: the words that differ are
 * written, runs of them at a time */
static void landing_page(const d3d12_landing_t* landing, uint64_t address, const uint8_t* now,
                         uint8_t* had) {
    const uint32_t step = 64;
    uint32_t run = ~0u;
    uint32_t at = 0;
    while (at <= (uint32_t)LANDING_PAGE) {
        if (run == ~0u && (at & (step - 1u)) == 0 && at < (uint32_t)LANDING_PAGE &&
            memcmp(now + at, had + at, step) == 0) {
            at += step;
            continue;
        }
        if (at < (uint32_t)LANDING_PAGE && memcmp(now + at, had + at, 4) != 0) {
            if (run == ~0u) {
                run = at;
            }
        } else if (run != ~0u) {
            landing->host->write(address + run, now + run, at - run);
            memcpy(had + run, now + run, at - run);
            run = ~0u;
        }
        at += 4;
    }
}

static void landing_slot(d3d12_landing_t* landing, uint32_t number) {
    const d3d12_landing_slot_t* const slot = &landing->slots[number];
    const uint8_t* const from = landing->mapped + (size_t)number * (size_t)D3D12_LANDING_WINDOW;
    d3d12_buffers_t* const buffers = landing->buffers;
    uint32_t i;
    for (i = 0; i < buffers->count; i++) {
        d3d12_buffer_t* const buffer = &buffers->buffers[i];
        uint64_t at;
        if (buffer->is_own || buffer->begin >= slot->begin + slot->bytes ||
            buffer->end <= slot->begin) {
            continue;
        }
        for (at = slot->begin; at < slot->begin + slot->bytes; at += LANDING_PAGE) {
            uint32_t written = 0;
            /* One written since it was copied is not brought back as it was then */
            if (at >= buffer->begin && at < buffer->end &&
                d3d12_buffers_is_marked(buffer, at, at + LANDING_PAGE, &written) &&
                written <= slot->taken_at) {
                landing_page(landing, at, from + (at - slot->begin),
                             buffer->game_had + (at - buffer->begin));
                d3d12_buffers_unmark(buffers, buffer, at);
                landing->landed_pages++;
            }
        }
    }
}

void d3d12_landing_land(d3d12_landing_t* landing, d3d12_device_t* device) {
    uint64_t completed = 0;
    uint32_t i;
    for (i = 0; i < D3D12_LANDING_SLOTS; i++) {
        d3d12_landing_slot_t* const slot = &landing->slots[i];
        if (slot->bytes == 0 || slot->mark == 0 || slot->begin == LANDING_APART) {
            continue;
        }
        if (completed == 0) {
            completed = d3d12_device_completed(device);
        }
        if (slot->mark <= completed) {
            landing_slot(landing, i);
            slot->bytes = 0;
        }
    }
}
