/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The Direct3D 12 renderer behind the seam (d3d12_presenter.c), run for real through vkd3d
 * as d3d12_device_test is, with a stand-in for the rest of the core: frames are presented
 * and what reaches the frontend's side is looked at (black frames of the right size, in a
 * place of the shared memory when one is free and pushed when none is); the picture follows
 * the game's size; and the rasterizer that draws nothing still does the emulated GPU's own
 * writes. Called through the seam's tables, as on Windows. */

#define GPU_BACKEND_DISPATCH

#include <stdio.h>
#include <string.h>

#include "core/libraries/videoout/buffer.h"
#include "video_core/gpu_backend.h"

static int failures;

static void check(int ok, const char* what) {
    if (!ok) {
        printf("d3d12_presenter_test: %s\n", what);
        failures++;
    }
}

/* The stand-in host */
#define SLOT_BYTES (256u * 256u * 4u)
static uint8_t slot_memory[SLOT_BYTES];
static int slot_free = 1;
static uint32_t game_size[2];
static int game_size_new;
static uint32_t published_size[2];
static unsigned published, pushed, released, not_shared_told;
static const uint8_t* shown_pixels;
static uint32_t shown_size[2];

static int host_take_game_size(uint32_t* width, uint32_t* height) {
    if (!game_size_new) {
        return 0;
    }
    game_size_new = 0;
    *width = game_size[0];
    *height = game_size[1];
    return 1;
}

static void host_default_size(uint32_t* width, uint32_t* height) {
    *width = 96;
    *height = 54;
}

static void host_set_game_size(uint32_t width, uint32_t height) {
    game_size[0] = width;
    game_size[1] = height;
    game_size_new = 1;
}

static uint8_t* host_acquire_frame_slot(uint32_t* slot) {
    if (!slot_free) {
        return NULL;
    }
    *slot = 3;
    memset(slot_memory, 0xee, sizeof(slot_memory));
    return slot_memory;
}

static void host_publish_frame_slot(uint32_t slot, uint32_t width, uint32_t height) {
    check(slot == 3, "the place published is the one taken");
    published++;
    published_size[0] = width;
    published_size[1] = height;
    shown_pixels = slot_memory;
    shown_size[0] = width;
    shown_size[1] = height;
}

static void host_release_frame_slot(uint32_t slot) {
    (void)slot;
    released++;
}

static uint8_t pushed_copy[SLOT_BYTES];

static void host_push_frame(const void* pixels, uint32_t width, uint32_t height) {
    pushed++;
    if ((size_t)width * height * 4u <= sizeof(pushed_copy)) {
        memcpy(pushed_copy, pixels, (size_t)width * height * 4u);
    }
    shown_pixels = pushed_copy;
    shown_size[0] = width;
    shown_size[1] = height;
}

static void host_frames_not_shared(const char* why) {
    check(why && why[0], "why frames are not shared is said");
    not_shared_told++;
}

static const gpu_d3d12_host_t host = {host_take_game_size,     host_default_size,
                                      host_set_game_size,      host_acquire_frame_slot,
                                      host_publish_frame_slot, host_release_frame_slot,
                                      host_push_frame,         host_frames_not_shared};

/* Every pixel shown is black with nothing through it, and the bytes after are untouched */
static int shown_is_black(uint32_t width, uint32_t height) {
    size_t i;
    if (!shown_pixels || shown_size[0] != width || shown_size[1] != height) {
        return 0;
    }
    for (i = 0; i < (size_t)width * height; i++) {
        const uint8_t* const pixel = shown_pixels + i * 4;
        if (pixel[0] != 0 || pixel[1] != 0 || pixel[2] != 0 || pixel[3] != 0xff) {
            return 0;
        }
    }
    return shown_pixels != slot_memory || slot_memory[(size_t)width * height * 4u] == 0xee;
}

static unsigned in_order_ran;

static void in_order(void* ctx, const uint32_t* data, uint32_t words) {
    check(ctx == &in_order_ran && words == 2 && data[0] == 7 && data[1] == 9,
          "work in order is given what it was given");
    in_order_ran++;
}

int main(void) {
    char why[96];
    gpu_presenter_t* presenter;
    gpu_rasterizer_t* rasterizer;
    struct videoout_frame* frame;
    struct videoout_frame* other;
    struct BufferAttributeGroup group;
    uint32_t words[8];
    uint64_t counters[4];
    static const uint32_t ordered[2] = {7, 9};
    char progress[48];
    unsigned i;
    why[0] = 0;
    presenter = gpu_d3d12_presenter_create(&host, why, sizeof(why));
    if (!presenter) {
        printf("d3d12_presenter_test: skipped, %s\n", why);
        return 0;
    }
    check(gpu_presenter_prepare_last_frame(presenter) == NULL, "no frame shown yet, none to repeat");
    check(!gpu_presenter_is_hdr_supported(presenter), "no HDR until the output pass is written");

    /* A blank frame at the size shown before the game says its own */
    frame = gpu_presenter_prepare_blank_frame(presenter, 1);
    check(frame != NULL, "a blank frame to show");
    gpu_presenter_present(presenter, frame, 0, 0);
    check(not_shared_told == 1, "the frontend is told once that frames come through memory");
    check(published == 1 && pushed == 0 && shown_is_black(96, 54),
          "a black frame in the shared memory's place, rows closed up, nothing past it");
    check(gpu_presenter_prepare_last_frame(presenter) == frame, "the frame shown is the last");

    /* The game registers a buffer: the picture takes its size */
    memset(&group, 0, sizeof(group));
    group.attrib.width = 100;
    group.attrib.height = 40;
    gpu_presenter_register_surface(presenter, &group, 0x1000);
    other = gpu_presenter_prepare_frame(presenter, &group, 0x1000, 0);
    check(other != NULL && other != frame, "a frame of the game's buffer, another handle");
    gpu_presenter_present(presenter, other, 0, 1);
    check(published == 2 && shown_is_black(100, 40), "the picture at the game's size");

    /* No place free: the frame is pushed, its rows closed up first (100 pixels are not a
     * whole number of the copy's row alignment) */
    slot_free = 0;
    gpu_presenter_present(presenter, other, 1, 1);
    check(published == 2 && pushed == 1 && shown_is_black(100, 40),
          "with no place free the frame is pushed, rows closed up");
    check(gpu_presenter_prepare_last_frame(presenter) == other,
          "a frame shown again does not become another");
    slot_free = 1;
    for (i = 0; i < 12; i++) {
        gpu_presenter_present(presenter, gpu_presenter_prepare_blank_frame(presenter, 0), 0, 0);
    }
    check(published == 14 && not_shared_told == 1 && shown_is_black(100, 40),
          "frame after frame, each shown");
    gpu_presenter_set_gamma(presenter, 2.2f);

    /* The rasterizer: draws are taken and not done; the GPU's own writes are */
    rasterizer = gpu_d3d12_presenter_rasterizer(presenter);
    check(rasterizer != NULL && !gpu_rasterizer_pipe_on(rasterizer), "a rasterizer, no draw pipe");
    gpu_rasterizer_draw(rasterizer, 1, 0);
    gpu_rasterizer_dispatch_direct(rasterizer);
    gpu_rasterizer_on_submit(rasterizer);
    check(gpu_rasterizer_flush(rasterizer) == 0, "nothing to flush");
    gpu_rasterizer_describe_progress(rasterizer, progress, sizeof(progress));
    check(progress[0] != 0 && strlen(progress) < sizeof(progress), "what it is doing, as text");
    memset(words, 0, sizeof(words));
    gpu_rasterizer_fill_buffer(rasterizer, (uint64_t)(uintptr_t)&words[1], 8, 0xabcd1234u, 0);
    check(words[0] == 0 && words[1] == 0xabcd1234u && words[2] == 0xabcd1234u && words[3] == 0,
          "a fill of the game's memory is done, and no further");
    gpu_rasterizer_copy_buffer(rasterizer, (uint64_t)(uintptr_t)&words[5],
                               (uint64_t)(uintptr_t)&words[1], 8, 0, 0);
    check(words[5] == 0xabcd1234u && words[6] == 0xabcd1234u && words[7] == 0, "and a copy");
    gpu_rasterizer_fill_buffer(rasterizer, 0x40, 4, 0x55aa55aau, 1);
    check(gpu_rasterizer_read_data_from_gds(rasterizer, 0x40) == 0x55aa55aau &&
              gpu_rasterizer_read_data_from_gds(rasterizer, 0x44) == 0,
          "the GPU's data store keeps what is filled into it");
    gpu_rasterizer_copy_buffer(rasterizer, (uint64_t)(uintptr_t)&words[0], 0x40, 4, 0, 1);
    check(words[0] == 0x55aa55aau, "and gives it back to the game's memory");
    gpu_rasterizer_fill_buffer(rasterizer, 0xfffe, 8, 1, 1);
    check(gpu_rasterizer_read_data_from_gds(rasterizer, 0xfffc) == 0,
          "a fill past the data store's end is not done");
    gpu_rasterizer_in_order(rasterizer, in_order, &in_order_ran, ordered, 2, 0, 0);
    check(in_order_ran == 1, "work to be done in order with the draws is done at once");
    memset(counters, 0x11, sizeof(counters));
    check(gpu_rasterizer_occlusion_dump(rasterizer, (uint64_t)(uintptr_t)counters, 2) &&
              counters[0] == ((uint64_t)1 << 63) && counters[2] == ((uint64_t)1 << 63) &&
              counters[1] == 0x1111111111111111ull,
          "an occlusion query has its result at once: no pixels");
    check(!gpu_rasterizer_invalidate_memory(rasterizer, 0x1000, 0x1000, 0) &&
              !gpu_rasterizer_is_mapped(rasterizer, 0x1000, 0x1000) &&
              !gpu_rasterizer_on_write_fault(rasterizer, 0x1000, 8, 0),
          "none of the game's memory is the renderer's");

    gpu_presenter_destroy(presenter);
    check(released == 0, "no place was taken and not used");
    if (failures) {
        return 1;
    }
    printf("d3d12_presenter_test: ok\n");
    return 0;
}
