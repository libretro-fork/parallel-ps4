/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The Direct3D 12 renderer's device, command batches and output images
 * (src/video_core/renderer_d3d12), run for real: on the build machine through vkd3d, which
 * makes Direct3D 12 of Vulkan, over a software Vulkan driver. Frames of one colour are drawn
 * into the output images in turn and read back; the images are resized while the GPU has
 * work; more batches are submitted than there is memory for at once.
 *
 * Not covered here, because vkd3d has neither: images shared with another device, and
 * shaders (DXIL). */

#include <stdio.h>
#include <string.h>

#include "video_core/renderer_d3d12/d3d12_commands.h"
#include "video_core/renderer_d3d12/d3d12_device.h"
#include "video_core/renderer_d3d12/d3d12_lent_images.h"
#include "video_core/renderer_d3d12/d3d12_output_images.h"

static int failures;

static void check(int ok, const char* what) {
    if (!ok) {
        printf("d3d12_device_test: %s\n", what);
        failures++;
    }
}

static d3d12_device_t device;
static d3d12_commands_t commands;
static d3d12_output_images_t images;
static d3d12_readback_t readback;

/* A frame of @shade drawn into the next image and read back: every pixel is it */
static void frame(unsigned shade, uint32_t expected_index) {
    ID3D12GraphicsCommandList* list;
    const uint8_t* pixels;
    float rgba[4];
    uint64_t mark;
    uint32_t x, y;
    int same = 1;
    rgba[0] = (float)(shade & 0xffu) / 255.0f;
    rgba[1] = (float)((shade >> 8) & 0xffu) / 255.0f;
    rgba[2] = (float)((shade >> 16) & 0xffu) / 255.0f;
    rgba[3] = 1.0f;
    d3d12_output_images_acquire(&images, &device);
    check(images.index == expected_index, "the images are taken in turn");
    list = d3d12_commands_begin(&commands, &device);
    check(list != NULL, "a batch begins");
    if (!list) {
        return;
    }
    check(d3d12_commands_begin(&commands, &device) == list, "the same list until it is given");
    d3d12_output_images_blank(&images, list, rgba);
    check(d3d12_readback_record(&readback, &device, &images, images.index, list),
          "a buffer to read the frame back into");
    mark = d3d12_commands_submit(&commands, &device);
    d3d12_device_wait(&device, mark);
    check(d3d12_device_reached(&device, mark), "after the wait the GPU is there");
    pixels = d3d12_readback_map(&readback);
    check(pixels != NULL, "the frame is read back");
    if (!pixels) {
        return;
    }
    for (y = 0; y < images.height && same; y++) {
        const uint8_t* row = pixels + (size_t)y * readback.row_pitch;
        for (x = 0; x < images.width; x++) {
            if (row[x * 4] != (shade & 0xffu) || row[x * 4 + 1] != ((shade >> 8) & 0xffu) ||
                row[x * 4 + 2] != ((shade >> 16) & 0xffu) || row[x * 4 + 3] != 0xffu) {
                same = 0;
                break;
            }
        }
    }
    check(same, "every pixel of the frame is the colour drawn");
    d3d12_readback_unmap(&readback);
}

int main(void) {
    char why[96];
    ID3D12Resource* first;
    uint64_t mark = 0;
    unsigned i;
    why[0] = 0;
    if (!d3d12_device_create(&device, NULL, why, sizeof(why))) {
        /* No Vulkan driver to make it of: nothing to test on this machine */
        printf("d3d12_device_test: skipped, %s\n", why);
        return 0;
    }
    check(device.device && device.queue && device.fence && device.fence_event,
          "a device with its queue and fence");
    check(d3d12_device_reached(&device, 0) && d3d12_device_reached(&device, device.fence_submitted),
          "nothing submitted is nothing to wait for");
    check(d3d12_commands_create(&commands, &device), "command batches");
    check(d3d12_output_images_init(&images, &device), "the output images' targets");
    check(!d3d12_output_images_create(&images, &device, 64, 48, D3D12_OUTPUT_IMAGES_MAX + 1,
                                      DXGI_FORMAT_R8G8B8A8_UNORM, 0) &&
              !d3d12_output_images_create(&images, &device, 0, 48, 3, DXGI_FORMAT_R8G8B8A8_UNORM,
                                          0) &&
              images.count == 0,
          "too many images, or none of a size, are refused");
    check(d3d12_output_images_create(&images, &device, 64, 48, D3D12_OUTPUT_IMAGES_OFFSCREEN,
                                     DXGI_FORMAT_R8G8B8A8_UNORM, 0) &&
              images.count == 3 && images.width == 64 && images.height == 48,
          "three output images");

    /* Frames in turn, each its own colour */
    for (i = 0; i < 7; i++) {
        frame(0x102030u + i * 0x070503u, i % 3u);
    }

    /* More batches than there is memory for at once, none waited for: taking a batch's
     * memory again waits for the GPU to be done with it, and nothing else does */
    for (i = 0; i < D3D12_COMMANDS_BATCHES * 5u; i++) {
        ID3D12GraphicsCommandList* const list = d3d12_commands_begin(&commands, &device);
        static const float grey[4] = {0.5f, 0.5f, 0.5f, 1.0f};
        check(list != NULL, "a batch begins while others are with the GPU");
        if (!list) {
            break;
        }
        d3d12_output_images_acquire(&images, &device);
        d3d12_output_images_blank(&images, list, grey);
        mark = d3d12_commands_submit(&commands, &device);
        check(mark == device.fence_submitted, "a batch's mark is the queue's last");
    }

    /* A change of size with that work still the GPU's: the old images are kept until it is
     * done, then let go */
    first = images.images[0];
    check(d3d12_output_images_create(&images, &device, 32, 16, D3D12_OUTPUT_IMAGES_MAX,
                                     DXGI_FORMAT_R8G8B8A8_UNORM, 0) &&
              images.count == 6 && images.retired_count == 3 && images.retired[0] == first &&
              images.images[0] != first,
          "new images, and the ones before kept for the GPU");
    d3d12_device_wait(&device, images.retired_mark);
    for (i = 0; i < 8; i++) {
        frame(0x405060u + i * 0x030609u, i % 6u);
    }
    check(images.retired_count == 0, "the images before are gone once the GPU was done");
    check(readback.width == 32 && readback.height == 16, "the readback buffer follows the size");

    d3d12_readback_destroy(&readback);
    d3d12_output_images_destroy(&images, &device);
    d3d12_commands_destroy(&commands);
    d3d12_device_destroy(&device);
    check(device.device == NULL && images.count == 0, "everything let go");

#ifndef _WIN32
    {
        /* The images lent to the Vulkan renderer: a device alone, and a handle to each. A real
         * handle is Windows' (here a number stands in for it, d3d12_output_images.c) */
        uint64_t handles[4];
        why[0] = 0;
        check(d3d12_lent_images_create(NULL, 64, 48, 4, D3D12_LENT_FORMAT_R10G10B10A2, handles, why,
                                       sizeof(why)) &&
                  handles[0] != 0 && handles[3] != 0 && handles[0] != handles[3],
              "images to lend, each with a handle");
        check(!d3d12_lent_images_create(NULL, 0, 48, 4, D3D12_LENT_FORMAT_B8G8R8A8, handles, why,
                                        sizeof(why)) &&
                  handles[0] == 0 && handles[3] == 0 && why[0] != 0,
              "none of no size, and it is said why");
    }
#endif
    if (failures) {
        return 1;
    }
    printf("d3d12_device_test: ok\n");
    return 0;
}
