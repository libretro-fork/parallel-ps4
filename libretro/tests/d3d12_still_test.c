/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* What draws read that stands still (d3d12_still.c), against a game that writes some of it now
 * and then, some with every frame and some never: whatever is handed out as unchanged is copied
 * back by the GPU and compared with what the game's memory held when it was asked for. The
 * buffer is smaller than what is read, so places change hands all the time. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "video_core/renderer_d3d12/d3d12_still.h"

static int failures;

static void check(int ok, const char* what) {
    if (!ok) {
        printf("d3d12_still_test: FAILED: %s\n", what);
        failures++;
    }
}

static uint32_t seed = 4711;
static uint32_t rnd(uint32_t below) {
    seed = seed * 1664525u + 1013904223u;
    return (seed >> 8) % below;
}

#define PAGE 4096u
#define PAGES 2048u /* 8 MiB: windows of 4 are crossed */
#define STILL_BYTES ((uint64_t)1024 * 1024)
#define STREAM_BYTES ((uint64_t)8 * 1024 * 1024)
#define BACK_BYTES ((uint64_t)4 * 1024 * 1024)
#define RANGES 160u
#define FRAMES 900u

static uint8_t* memory;
static uint8_t watched[PAGES];
static uint32_t first_unwatchable = PAGES; /* pages from here on are not the GPU's */

static d3d12_device_t device;
static d3d12_commands_t commands;
static d3d12_stream_buffer_t stream;
static d3d12_still_t still;

static int host_is_watchable(uint64_t address, uint64_t size) {
    const uint64_t at = address - (uint64_t)(size_t)memory;
    check((address & (PAGE - 1u)) == 0 && (size & (PAGE - 1u)) == 0, "whole pages are asked about");
    return at + size <= (uint64_t)first_unwatchable * PAGE;
}

static void host_watch(uint64_t address, uint64_t size, int on) {
    const uint64_t at = address - (uint64_t)(size_t)memory;
    uint64_t page;
    for (page = at / PAGE; page < (at + size + PAGE - 1u) / PAGE; page++) {
        watched[page] = (uint8_t)on;
    }
}

static const d3d12_textures_host_t host = {NULL, NULL, host_watch, host_is_watchable};

/* The game writes: told of only where the page is watched, and then the page is so no more */
static void game_write(uint32_t at, uint32_t size) {
    uint32_t i;
    for (i = at; i < at + size; i++) {
        const uint32_t page = i / PAGE;
        if (watched[page]) {
            watched[page] = 0;
            d3d12_still_written(&still, (uint64_t)(size_t)(memory + i), 8);
        }
        memory[i] = (uint8_t)rnd(256);
    }
}

static ID3D12Resource* readback_create(void) {
    D3D12_HEAP_PROPERTIES heap;
    D3D12_RESOURCE_DESC desc;
    ID3D12Resource* resource = NULL;
    memset(&heap, 0, sizeof(heap));
    heap.Type = D3D12_HEAP_TYPE_READBACK;
    memset(&desc, 0, sizeof(desc));
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = BACK_BYTES;
    desc.Height = 1;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    if (FAILED(ID3D12Device_CreateCommittedResource(device.device, &heap, D3D12_HEAP_FLAG_NONE,
                                                    &desc, D3D12_RESOURCE_STATE_COPY_DEST, NULL,
                                                    &IID_ID3D12Resource, (void**)&resource))) {
        return NULL;
    }
    return resource;
}

typedef struct {
    uint32_t at, size, kind; /* 0: never written, 1: now and then, 2: with every frame */
} test_range_t;

static void submit(void) {
    uint64_t mark;
    d3d12_still_finish(&still, &commands);
    mark = d3d12_commands_submit(&commands, &device);
    d3d12_stream_buffer_commit(&stream, mark);
    d3d12_still_commit(&still, mark);
}

static void play(ID3D12Resource* readback, uint8_t* expected, int is_tight) {
    static test_range_t ranges[RANGES];
    uint32_t never_reads = 0, never_asked = 0, always_reads = 0, compared = 0;
    uint32_t frame, i;
    for (i = 0; i < RANGES; i++) {
        test_range_t* const range = &ranges[i];
        range->kind = i % 8u == 0 ? 2u : i % 3u == 0 ? 1u : 0u;
        range->size = 2048u + rnd(i % 40u == 7u ? 300000u : 20000u);
        /* What changes with every frame has the last pages to itself */
        range->at = range->kind == 2u ? (PAGES - 256u) * PAGE + rnd(200u * PAGE - 20000u)
                                      : rnd((PAGES - 256u) * PAGE - range->size);
        if (range->kind == 2u && range->size > 20000u) {
            range->size = 20000u;
        }
    }
    for (frame = 0; frame < FRAMES && !failures; frame++) {
        const uint32_t scene = frame / 100u; /* half of them are another scene's */
        uint64_t used = 0;
        uint32_t batches = 1u + rnd(3u);
        ID3D12GraphicsCommandList* list = d3d12_commands_begin(&commands, &device);
        for (i = 0; i < RANGES; i++) {
            const test_range_t* const range = &ranges[i];
            const d3d12_still_range_t* found;
            int needs_submit = 0;
            unsigned times = 1u + (rnd(4u) == 0);
            if (range->kind != 2u && (i / 16u + scene) % 2u != 0) {
                continue;
            }
            if (range->kind == 2u) {
                game_write(range->at + rnd(range->size - 16u), 16u);
            } else if (range->kind == 1u && rnd(150u) == 0) {
                game_write(range->at + rnd(range->size - 64u), 64u);
            }
            while (times--) {
                found = d3d12_still_get(&still, &device, &commands, &stream, NULL,
                                        (uint64_t)(size_t)(memory + range->at), range->size,
                                        &needs_submit);
                if (needs_submit) {
                    submit();
                    list = d3d12_commands_begin(&commands, &device);
                    times++;
                    continue;
                }
                if (scene >= 1u && range->kind == 0) {
                    never_asked++;
                    never_reads += found != NULL;
                }
                always_reads += found && range->kind == 2u;
                if (found && used + range->size <= BACK_BYTES) {
                    check((found->at & 255u) == 0 && found->at + range->size <= still.size,
                          "a place in the buffer");
                    ID3D12GraphicsCommandList_CopyBufferRegion(list, readback, used, still.resource,
                                                               found->at, range->size);
                    memcpy(expected + used, memory + range->at, range->size);
                    used += range->size;
                }
            }
            if (batches > 1u && rnd(RANGES / 3u) == 0) {
                batches--;
                submit();
                list = d3d12_commands_begin(&commands, &device);
            }
        }
        submit();
        d3d12_still_frame(&still);
        if (used != 0 && frame % 3u == 0) {
            D3D12_RANGE all;
            void* mapped = NULL;
            all.Begin = 0;
            all.End = (SIZE_T)used;
            d3d12_device_wait(&device, device.fence_submitted);
            if (SUCCEEDED(ID3D12Resource_Map(readback, 0, &all, &mapped)) && mapped) {
                check(memcmp(mapped, expected, (size_t)used) == 0,
                      "what is handed out is what the game had there");
                ID3D12Resource_Unmap(readback, 0, NULL);
                compared++;
            }
        }
    }
    printf("d3d12_still_test: %u of %u reads of what is never written copied nothing, %u copies, "
           "%u frames compared\n",
           (unsigned)never_reads, (unsigned)never_asked, (unsigned)still.copies,
           (unsigned)compared);
    check(compared > 100u, "frames were compared");
    check(never_reads > (is_tight ? 0u : never_asked / 2u), "most of what is never written stays");
    check(always_reads < FRAMES * RANGES / 8u / 10u,
          "what is written with every frame is left alone");
}

/* What cannot be watched is never kept; what goes away is not kept any more */
static void test_rules(void) {
    const uint64_t here = (uint64_t)(size_t)memory;
    const d3d12_still_range_t* found = NULL;
    int needs_submit = 0;
    uint32_t i;
    first_unwatchable = 100;
    for (i = 0; i < 12; i++) {
        d3d12_commands_begin(&commands, &device);
        check(!d3d12_still_get(&still, &device, &commands, &stream, NULL, here + 99u * PAGE, 5000,
                               &needs_submit),
              "memory whose writes nobody tells of");
        check(!d3d12_still_get(&still, &device, &commands, &stream, NULL, here, 64, &needs_submit),
              "what is not worth it");
        found = d3d12_still_get(&still, &device, &commands, &stream, NULL, here + 100u, 5000,
                                &needs_submit);
        check((found != NULL) == (i >= 3u), "from the fourth frame on");
        check((d3d12_still_find(&still, here + 100u, 5000) != NULL) == (found != NULL),
              "it is found when it is there");
        submit();
        d3d12_still_frame(&still);
    }
    d3d12_still_written(&still, here + 9000u, 8);
    check(d3d12_still_find(&still, here + 100u, 5000) != NULL, "a write beside it, pages away");
    d3d12_still_written(&still, here + 8000u, 8);
    check(d3d12_still_find(&still, here + 100u, 5000) == NULL, "one in a page of its");
    for (i = 0; i < 12; i++) {
        d3d12_commands_begin(&commands, &device);
        found = d3d12_still_get(&still, &device, &commands, &stream, NULL, here + 100u, 5000,
                                &needs_submit);
        submit();
        d3d12_still_frame(&still);
    }
    check(found != NULL, "and it comes back");
    d3d12_still_written(&still, 0, ~(uint64_t)0);
    check(d3d12_still_find(&still, here + 100u, 5000) == NULL,
          "all there is may have been written");
    first_unwatchable = PAGES;
}

int main(void) {
    ID3D12Resource* readback = NULL;
    uint8_t* expected = (uint8_t*)malloc((size_t)BACK_BYTES);
    uint8_t* space = (uint8_t*)malloc((PAGES + 1u) * PAGE);
    char why[96];
    uint32_t i;
    why[0] = 0;
    if (!expected || !space) {
        return 1;
    }
    memory = (uint8_t*)(((size_t)space + PAGE - 1u) & ~(size_t)(PAGE - 1u));
    for (i = 0; i < PAGES * PAGE; i++) {
        memory[i] = (uint8_t)rnd(256);
    }
    if (!d3d12_device_create(&device, NULL, why, sizeof(why))) {
        printf("d3d12_still_test: skipped, %s\n", why);
        free(space);
        free(expected);
        return 0;
    }
    readback = readback_create();
    check(readback && d3d12_commands_create(&commands, &device) &&
              d3d12_stream_buffer_create(&stream, &device, STREAM_BYTES) &&
              d3d12_still_create(&still, &device, &host, STILL_BYTES),
          "a device's commands and buffers");
    if (!failures) {
        test_rules();
        play(readback, expected, 0);
        /* Room for less than a scene */
        d3d12_device_wait(&device, device.fence_submitted);
        d3d12_still_destroy(&still);
        memset(watched, 0, sizeof(watched));
        check(d3d12_still_create(&still, &device, &host, STILL_BYTES / 4u), "a smaller buffer");
        play(readback, expected, 1);
    }
    d3d12_device_wait(&device, device.fence_submitted);
    d3d12_still_destroy(&still);
    d3d12_stream_buffer_destroy(&stream);
    d3d12_commands_destroy(&commands);
    if (readback) {
        ID3D12Resource_Release(readback);
    }
    d3d12_device_destroy(&device);
    free(space);
    free(expected);
    if (failures) {
        return 1;
    }
    printf("d3d12_still_test: ok\n");
    return 0;
}
