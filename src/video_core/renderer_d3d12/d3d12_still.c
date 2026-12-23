/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "video_core/renderer_d3d12/d3d12_still.h"

#include <stdlib.h>
#include <string.h>

#define D3D12_STILL_PAGE ((uint64_t)4096)
#define D3D12_STILL_ALIGNMENT ((uint64_t)256)
/* As long as the longest range, so that none lies in more than two */
#define D3D12_STILL_WINDOW_SHIFT 22u

/* Frames it is read in before it is taken to stand still */
#define D3D12_STILL_SEEN 4u
/* And how far apart they may be */
#define D3D12_STILL_APART 8u
/* Frames its place is its own for after it was last read there */
#define D3D12_STILL_HOT 8u
/* Frames it is left alone for after it was written, the first time */
#define D3D12_STILL_WRITTEN 8u
#define D3D12_STILL_WRITTEN_DOUBLINGS 8u
/* Copied in one frame, so that a new scene comes in over some of them */
#define D3D12_STILL_FRAME_COPIES 128u
#define D3D12_STILL_FRAME_BYTES ((uint64_t)16 * 1024 * 1024)
/* Places passed over in the search for one, and ranges */
#define D3D12_STILL_PLACE_STEPS 64u
#define D3D12_STILL_RANGE_STEPS 32u

/* --- Made and let go --- */

int d3d12_still_create(d3d12_still_t* still, d3d12_device_t* device,
                       const d3d12_textures_host_t* host, uint64_t size) {
    D3D12_HEAP_PROPERTIES heap;
    D3D12_RESOURCE_DESC desc;
    memset(still, 0, sizeof(*still));
    if (!host || !host->is_watchable) {
        return 0;
    }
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
    still->ranges = (d3d12_still_range_t*)calloc(D3D12_STILL_RANGES + 1u, sizeof(*still->ranges));
    still->hashes = (uint32_t*)calloc(D3D12_STILL_HASHES, sizeof(*still->hashes));
    still->windows = (uint32_t*)calloc(D3D12_STILL_WINDOWS, sizeof(*still->windows));
    if (!still->ranges || !still->hashes || !still->windows ||
        FAILED(ID3D12Device_CreateCommittedResource(
            device->device, &heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COMMON, NULL,
            &IID_ID3D12Resource, (void**)&still->resource))) {
        d3d12_still_destroy(still);
        return 0;
    }
    still->gpu_address = ID3D12Resource_GetGPUVirtualAddress(still->resource);
    still->size = size;
    still->host = host;
    still->range_hand = 1;
    still->copies_left = D3D12_STILL_FRAME_COPIES;
    still->bytes_left = D3D12_STILL_FRAME_BYTES;
    return 1;
}

void d3d12_still_destroy(d3d12_still_t* still) {
    if (still->resource) {
        ID3D12Resource_Release(still->resource);
    }
    free(still->ranges);
    free(still->hashes);
    free(still->windows);
    memset(still, 0, sizeof(*still));
}

/* --- Found by what they are, and by where --- */

static uint32_t d3d12_still_hash(uint64_t address, uint64_t bytes) {
    uint64_t hash =
        (address ^ (bytes << 40) ^ (bytes >> 8)) * (((uint64_t)0x9e3779b9u << 32) | 0x7f4a7c15u);
    hash ^= hash >> 32;
    return (uint32_t)hash & (D3D12_STILL_HASHES - 1u);
}

static uint32_t d3d12_still_window(uint64_t address) {
    const uint64_t window = address >> D3D12_STILL_WINDOW_SHIFT;
    return (uint32_t)(window ^ (window >> 12)) & (D3D12_STILL_WINDOWS - 1u);
}

/* The list of the window a range begins in (0) or of the one it ends in, if that is another's
 * (1): -1 for none */
static int64_t d3d12_still_list(const d3d12_still_range_t* range, unsigned which) {
    const uint32_t first = d3d12_still_window(range->address);
    const uint32_t last = d3d12_still_window(range->address + range->bytes - 1u);
    if (which == 0) {
        return first;
    }
    return last == first ? -1 : (int64_t)last;
}

/* Which of a range's two lists the window's is: one it is known to be in */
static unsigned d3d12_still_which(const d3d12_still_range_t* range, uint32_t window) {
    return d3d12_still_window(range->address) == window ? 0u : 1u;
}

static void d3d12_still_watched(d3d12_still_t* still, uint32_t number) {
    d3d12_still_range_t* const range = &still->ranges[number];
    unsigned which;
    for (which = 0; which < 2u; which++) {
        const int64_t list = d3d12_still_list(range, which);
        if (list >= 0) {
            range->next_window[which] = still->windows[list];
            still->windows[list] = number;
        }
    }
    range->is_current = 1;
}

/* What is in its place is not what the game has any more, or not known to be */
static void d3d12_still_forget(d3d12_still_t* still, uint32_t number) {
    d3d12_still_range_t* const range = &still->ranges[number];
    unsigned which;
    if (!range->is_current) {
        return;
    }
    for (which = 0; which < 2u; which++) {
        const int64_t list = d3d12_still_list(range, which);
        uint32_t* at;
        if (list < 0) {
            continue;
        }
        at = &still->windows[list];
        while (*at != number) {
            d3d12_still_range_t* const other = &still->ranges[*at];
            at = &other->next_window[d3d12_still_which(other, (uint32_t)list)];
        }
        *at = range->next_window[which];
        range->next_window[which] = 0;
    }
    range->is_current = 0;
    range->index_size = 0;
}

static uint32_t d3d12_still_number(const d3d12_still_t* still, uint64_t address, uint64_t bytes) {
    uint32_t number = still->hashes[d3d12_still_hash(address, bytes)];
    while (number != 0 &&
           (still->ranges[number].address != address || still->ranges[number].bytes != bytes)) {
        number = still->ranges[number].next_hash;
    }
    return number;
}

/* --- Places --- */

static int d3d12_still_gpu_is_done(const d3d12_still_t* still, d3d12_device_t* device,
                                   const d3d12_still_range_t* range) {
    const uint32_t ago = still->batch - range->used_batch;
    if (ago == 0) {
        return 0;
    }
    /* A batch's memory is not used again before the GPU is done with it, so neither is one
     * that long ago still going */
    return ago > D3D12_COMMANDS_BATCHES ||
           d3d12_device_reached(
               device, still->batch_marks[range->used_batch % (D3D12_COMMANDS_BATCHES + 1u)]);
}

static void d3d12_still_unplace(d3d12_still_t* still, uint32_t number) {
    d3d12_still_range_t* const range = &still->ranges[number];
    d3d12_still_forget(still, number);
    if (range->place_below) {
        still->ranges[range->place_below].place_above = range->place_above;
    } else {
        still->place_lowest = range->place_above;
    }
    if (range->place_above) {
        still->ranges[range->place_above].place_below = range->place_below;
    } else {
        still->place_highest = range->place_below;
    }
    if (still->place_next == number) {
        still->place_next = range->place_above;
    }
    range->place_below = range->place_above = 0;
    range->is_placed = 0;
}

static int d3d12_still_may_go(const d3d12_still_t* still, d3d12_device_t* device,
                              const d3d12_still_range_t* range) {
    return (!range->is_current || still->frame - range->used_frame > D3D12_STILL_HOT) &&
           d3d12_still_gpu_is_done(still, device, range);
}

static uint64_t d3d12_still_round(uint64_t size) {
    return (size + D3D12_STILL_ALIGNMENT - 1u) & ~(D3D12_STILL_ALIGNMENT - 1u);
}

/* A place for @number, which has none: round the buffer from where the last was found, past
 * those that may not go. Returns 0 if there is none near. */
static int d3d12_still_place(d3d12_still_t* still, d3d12_device_t* device, uint32_t number) {
    d3d12_still_range_t* const range = &still->ranges[number];
    const uint64_t size = d3d12_still_round(range->bytes);
    uint64_t at = still->place_hand;
    uint32_t next = still->place_next;
    unsigned steps;
    int is_round = 0;
    for (steps = 0; steps < D3D12_STILL_PLACE_STEPS;) {
        const uint64_t end = next ? still->ranges[next].at : still->size;
        if (end >= at + size) {
            range->at = at;
            range->is_placed = 1;
            range->place_above = next;
            range->place_below = next ? still->ranges[next].place_below : still->place_highest;
            if (range->place_below) {
                still->ranges[range->place_below].place_above = number;
            } else {
                still->place_lowest = number;
            }
            if (next) {
                still->ranges[next].place_below = number;
            } else {
                still->place_highest = number;
            }
            still->place_hand = at + size;
            still->place_next = next;
            return 1;
        }
        if (!next) {
            if (is_round) {
                break;
            }
            is_round = 1;
            at = 0;
            next = still->place_lowest;
        } else if (d3d12_still_may_go(still, device, &still->ranges[next])) {
            const uint32_t gone = next;
            next = still->ranges[gone].place_above;
            d3d12_still_unplace(still, gone);
        } else {
            at = still->ranges[next].at + d3d12_still_round(still->ranges[next].bytes);
            next = still->ranges[next].place_above;
            steps++;
        }
    }
    still->place_hand = at;
    still->place_next = next;
    return 0;
}

/* --- Ranges --- */

/* A range not known yet, known from now on; 0 when all there is room for are in use */
static uint32_t d3d12_still_note(d3d12_still_t* still, d3d12_device_t* device, uint64_t address,
                                 uint64_t bytes) {
    const uint32_t hash = d3d12_still_hash(address, bytes);
    d3d12_still_range_t* range;
    uint32_t number = 0;
    if (still->range_count < D3D12_STILL_RANGES) {
        number = ++still->range_count;
    } else {
        unsigned steps;
        for (steps = 0; steps < D3D12_STILL_RANGE_STEPS && number == 0; steps++) {
            const uint32_t tried = still->range_hand;
            uint32_t* at;
            range = &still->ranges[tried];
            still->range_hand = tried == D3D12_STILL_RANGES ? 1u : tried + 1u;
            if (range->is_placed ? !d3d12_still_may_go(still, device, range)
                                 : still->frame - range->seen_frame <= D3D12_STILL_APART) {
                continue;
            }
            if (range->is_placed) {
                d3d12_still_unplace(still, tried);
            }
            at = &still->hashes[d3d12_still_hash(range->address, range->bytes)];
            while (*at != tried) {
                at = &still->ranges[*at].next_hash;
            }
            *at = range->next_hash;
            number = tried;
        }
        if (number == 0) {
            return 0;
        }
    }
    range = &still->ranges[number];
    memset(range, 0, sizeof(*range));
    range->address = address;
    range->bytes = bytes;
    range->seen_frame = still->frame;
    range->seen_count = 1;
    range->not_before = still->frame;
    range->next_hash = still->hashes[hash];
    still->hashes[hash] = number;
    return number;
}

d3d12_still_range_t* d3d12_still_find(d3d12_still_t* still, uint64_t address, uint64_t bytes) {
    uint32_t number;
    if (!still->host) {
        return NULL;
    }
    number = d3d12_still_number(still, address, bytes);
    return number != 0 && still->ranges[number].is_current ? &still->ranges[number] : NULL;
}

/* Copied into its place, by the list before this batch. Returns 0 when it is not, for this
 * time. */
static int d3d12_still_copy(d3d12_still_t* still, d3d12_device_t* device,
                            d3d12_commands_t* commands, d3d12_stream_buffer_t* stream,
                            void (*copy)(void* to, uint64_t address, uint64_t size),
                            uint32_t number, int* needs_submit) {
    d3d12_still_range_t* const range = &still->ranges[number];
    const uint64_t page = range->address & ~(D3D12_STILL_PAGE - 1u);
    const uint64_t page_end =
        (range->address + range->bytes + D3D12_STILL_PAGE - 1u) & ~(D3D12_STILL_PAGE - 1u);
    ID3D12GraphicsCommandList* list;
    uint64_t offset = 0;
    void* room;
    if (!still->host->is_watchable(page, page_end - page)) {
        /* Nobody would say that it was written */
        range->not_before = still->frame + (D3D12_STILL_WRITTEN << D3D12_STILL_WRITTEN_DOUBLINGS);
        return 0;
    }
    if (range->is_placed ? !d3d12_still_gpu_is_done(still, device, range)
                         : !d3d12_still_place(still, device, number)) {
        range->not_before = still->frame + 1u;
        return 0;
    }
    room = d3d12_stream_buffer_take(stream, device, range->bytes, 16u, &offset, needs_submit);
    list = room ? d3d12_commands_before(commands) : NULL;
    if (!list) {
        return 0;
    }
    /* Watched, and only then read: what is written from here on is told of */
    still->host->watch(page, page_end - page, 1);
    if (copy) {
        copy(room, range->address, range->bytes);
    } else {
        memcpy(room, (const void*)(size_t)range->address, (size_t)range->bytes);
    }
    /* The buffer is in no state yet, or a place to copy to since the first of these */
    ID3D12GraphicsCommandList_CopyBufferRegion(list, still->resource, range->at, stream->resource,
                                               offset, range->bytes);
    still->is_written = 1;
    still->copies++;
    still->copies_left--;
    still->bytes_left -= range->bytes < still->bytes_left ? range->bytes : still->bytes_left;
    d3d12_still_watched(still, number);
    return 1;
}

const d3d12_still_range_t* d3d12_still_get(d3d12_still_t* still, d3d12_device_t* device,
                                           d3d12_commands_t* commands,
                                           d3d12_stream_buffer_t* stream,
                                           void (*copy)(void* to, uint64_t address, uint64_t size),
                                           uint64_t address, uint64_t bytes, int* needs_submit) {
    d3d12_still_range_t* range;
    uint32_t number;
    *needs_submit = 0;
    if (!still->host || bytes < D3D12_STILL_LEAST || bytes > D3D12_STILL_MOST) {
        return NULL;
    }
    number = d3d12_still_number(still, address, bytes);
    if (number == 0) {
        d3d12_still_note(still, device, address, bytes);
        return NULL;
    }
    range = &still->ranges[number];
    if (range->seen_frame != still->frame) {
        if (still->frame - range->seen_frame > D3D12_STILL_APART) {
            range->seen_count = 0;
        }
        range->seen_count += range->seen_count < 0xffu ? 1u : 0u;
        range->seen_frame = still->frame;
    }
    if (!range->is_current &&
        (range->seen_count < D3D12_STILL_SEEN || (int32_t)(still->frame - range->not_before) < 0 ||
         still->copies_left == 0 || still->bytes_left == 0 ||
         !d3d12_still_copy(still, device, commands, stream, copy, number, needs_submit))) {
        return NULL;
    }
    range->used_frame = still->frame;
    range->used_batch = still->batch;
    still->reads++;
    return range;
}

/* --- What the game writes --- */

static void d3d12_still_was_written(d3d12_still_t* still, uint32_t number) {
    d3d12_still_range_t* const range = &still->ranges[number];
    d3d12_still_forget(still, number);
    range->not_before = still->frame + (D3D12_STILL_WRITTEN << range->written_count);
    if (range->written_count < D3D12_STILL_WRITTEN_DOUBLINGS) {
        range->written_count++;
    }
}

void d3d12_still_written(d3d12_still_t* still, uint64_t address, uint64_t size) {
    /* The whole of its pages: none of them is watched any more */
    const uint64_t begin = address & ~(D3D12_STILL_PAGE - 1u);
    const uint64_t last = address + size - 1u; /* of all there is, the end would be nought */
    const uint64_t last_byte = last | (D3D12_STILL_PAGE - 1u);
    uint64_t window = begin >> D3D12_STILL_WINDOW_SHIFT;
    if (!still->host || size == 0) {
        return;
    }
    if ((last_byte >> D3D12_STILL_WINDOW_SHIFT) - window >= D3D12_STILL_WINDOWS / 4u) {
        uint32_t i;
        for (i = 1; i <= still->range_count; i++) {
            const d3d12_still_range_t* const range = &still->ranges[i];
            if (range->is_current && range->address <= last_byte &&
                range->address + range->bytes > begin) {
                d3d12_still_was_written(still, i);
            }
        }
        return;
    }
    for (; window <= last_byte >> D3D12_STILL_WINDOW_SHIFT; window++) {
        const uint32_t list = d3d12_still_window(window << D3D12_STILL_WINDOW_SHIFT);
        uint32_t number = still->windows[list];
        while (number != 0) {
            const d3d12_still_range_t* const range = &still->ranges[number];
            const uint32_t next = range->next_window[d3d12_still_which(range, list)];
            if (range->address <= last_byte && range->address + range->bytes > begin) {
                d3d12_still_was_written(still, number);
            }
            number = next;
        }
    }
}

/* --- Batches and frames --- */

void d3d12_still_finish(d3d12_still_t* still, d3d12_commands_t* commands) {
    D3D12_RESOURCE_BARRIER barrier;
    ID3D12GraphicsCommandList* list;
    if (!still->is_written) {
        return;
    }
    still->is_written = 0;
    list = d3d12_commands_before(commands);
    if (!list) {
        return;
    }
    memset(&barrier, 0, sizeof(barrier));
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = still->resource;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_GENERIC_READ;
    ID3D12GraphicsCommandList_ResourceBarrier(list, 1, &barrier);
}

void d3d12_still_commit(d3d12_still_t* still, uint64_t mark) {
    still->batch_marks[still->batch % (D3D12_COMMANDS_BATCHES + 1u)] = mark;
    still->batch++;
}

void d3d12_still_frame(d3d12_still_t* still) {
    still->frame++;
    still->copies_left = D3D12_STILL_FRAME_COPIES;
    still->bytes_left = D3D12_STILL_FRAME_BYTES;
}
