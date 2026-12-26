/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Occlusion queries handed between the drawing thread and the one that waits for the GPU
 * (d3d12_counting.h), for the sanitizers: with a device and no draws, so each counts nothing.
 * What draws let through is looked at by d3d12_presenter_test. */

#include <stdio.h>
#include <string.h>

#include "video_core/renderer_d3d12/d3d12_commands.h"
#include "video_core/renderer_d3d12/d3d12_counting.h"

static int failures;

static void check(int ok, const char* what) {
    if (!ok) {
        printf("d3d12_counting_test: FAILED: %s\n", what);
        failures++;
    }
}

static d3d12_device_t device;
static d3d12_commands_t commands;
static d3d12_counting_t counting;
static uint64_t words[1200][4];
static retro_atomic_int_t pending;
static retro_atomic_int_t answered;
static retro_eventcount_t event;

static void told(void* ctx, int is_written) {
    check(ctx == &pending, "told with what was given");
    if (!is_written) {
        retro_atomic_fetch_add_int(&pending, 1);
        return;
    }
    retro_atomic_fetch_add_int(&answered, 1);
    retro_atomic_fetch_add_int(&pending, -1);
    retro_eventcount_notify(&event);
}

static void wait_for_all(void) {
    for (;;) {
        const int key = retro_eventcount_prepare_wait(&event);
        if (retro_atomic_load_acquire_int(&pending) == 0) {
            retro_eventcount_cancel_wait(&event);
            return;
        }
        retro_eventcount_commit_wait(&event, key);
    }
}

static void mark(unsigned query, int is_end, int is_recording) {
    d3d12_counting_write(&counting, (uint64_t)(size_t)&words[query][is_end], 2, is_recording,
                         device.fence_submitted);
}

static void submit(ID3D12GraphicsCommandList* list, int is_refused) {
    uint64_t at;
    d3d12_counting_finish(&counting, list);
    at = d3d12_commands_submit(&commands, &device);
    d3d12_counting_commit(&counting, at, is_refused);
}

static uint64_t pixels(unsigned query) {
    check((words[query][1] & D3D12_COUNTING_VALID) && (words[query][3] & D3D12_COUNTING_VALID),
          "the counters hold results");
    return words[query][1] & ~D3D12_COUNTING_VALID;
}

int main(void) {
    char why[96];
    uint32_t slot;
    unsigned round;
    unsigned i;
    why[0] = 0;
    if (!d3d12_device_create(&device, NULL, why, sizeof(why))) {
        printf("d3d12_counting_test: skipped, %s\n", why);
        return 0;
    }
    retro_atomic_int_init(&pending, 0);
    retro_atomic_int_init(&answered, 0);
    retro_eventcount_init(&event);
    if (!d3d12_commands_create(&commands, &device) || !d3d12_counting_create(&counting, &device)) {
        check(0, "the device gives what queries are counted with");
        d3d12_device_destroy(&device);
        return 1;
    }
    counting.told = told;
    counting.told_ctx = &pending;
    for (round = 0; round < 60; round++) {
        ID3D12GraphicsCommandList* const list = d3d12_commands_begin(&commands, &device);
        for (i = 0; i < 40; i++) {
            unsigned draw;
            mark(i, 0, 1);
            for (draw = 0; draw < 10; draw++) {
                if (d3d12_counting_begin(&counting, list, &slot)) {
                    d3d12_counting_end(&counting, list, slot);
                } else {
                    check(0, "there is room to count");
                }
            }
            mark(i, 1, 1);
        }
        submit(list, round == 30);
        wait_for_all();
        for (i = 0; i < 40 && pixels(i) == (round == 30 ? D3D12_COUNTING_UNKNOWN : 0u); i++) {
        }
        check(i == 40, "nothing drawn, nothing counted; and not known of a batch that was refused");
    }
    check(retro_atomic_load_acquire_int(&answered) == 60 * 40, "each is answered once");
    /* More than wait for one batch: the ones past that are not known, and are not waited for */
    {
        ID3D12GraphicsCommandList* const list = d3d12_commands_begin(&commands, &device);
        for (i = 0; i < 1200; i++) {
            mark(i, 0, 1);
            if (d3d12_counting_begin(&counting, list, &slot)) {
                d3d12_counting_end(&counting, list, slot);
            }
            mark(i, 1, 1);
        }
        submit(list, 0);
        wait_for_all();
        check(pixels(0) == 0 && pixels(D3D12_COUNTING_DUMPS - 1u) == 0 &&
                  pixels(D3D12_COUNTING_DUMPS) == D3D12_COUNTING_UNKNOWN &&
                  pixels(1199) == D3D12_COUNTING_UNKNOWN,
              "as many as there is room for");
    }
    /* With no batch being recorded */
    mark(0, 0, 0);
    mark(0, 1, 0);
    wait_for_all();
    check(pixels(0) == 0, "answered with nothing to be given to the GPU");
    /* Stopped with some to come: nobody is told of them after */
    {
        ID3D12GraphicsCommandList* const list = d3d12_commands_begin(&commands, &device);
        int count;
        for (i = 0; i < 100; i++) {
            mark(i, 0, 1);
            mark(i, 1, 1);
        }
        submit(list, 0);
        d3d12_counting_stop(&counting);
        count = retro_atomic_load_acquire_int(&answered);
        mark(200, 0, 0);
        mark(200, 1, 0);
        d3d12_device_wait(&device, device.fence_submitted);
        check(retro_atomic_load_acquire_int(&answered) == count, "nobody is told once stopped");
    }
    d3d12_counting_destroy(&counting);
    d3d12_commands_destroy(&commands);
    d3d12_device_destroy(&device);
    retro_eventcount_free(&event);
    if (!failures) {
        printf("d3d12_counting_test: ok\n");
    }
    return failures != 0;
}
