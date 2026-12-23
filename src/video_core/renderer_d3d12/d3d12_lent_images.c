/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "video_core/renderer_d3d12/d3d12_lent_images.h"

#include <string.h>

#include "video_core/renderer_d3d12/d3d12_output_images.h"

int d3d12_lent_images_create(const uint8_t* adapter_luid, uint32_t width, uint32_t height,
                             uint32_t count, uint32_t format, uint64_t* handles, char* why,
                             size_t why_size) {
    static const char no_images[] = "the Direct3D 12 device makes no images to share";
    d3d12_device_t device;
    d3d12_output_images_t images;
    uint32_t i;
    int made;
    memset(handles, 0, count * sizeof(*handles));
    if (!d3d12_device_create_bare(&device, adapter_luid, why, why_size)) {
        return 0;
    }
    made =
        d3d12_output_images_init(&images, &device) &&
        d3d12_output_images_create(&images, &device, width, height, count, (DXGI_FORMAT)format, 1);
    if (made) {
        for (i = 0; i < count; i++) {
            handles[i] = (uint64_t)(size_t)images.shared_handles[i];
            images.shared_handles[i] = NULL; /* the caller's now */
        }
    } else if (why && why_size != 0) {
        strncpy(why, no_images, why_size - 1);
        why[why_size - 1] = 0;
    }
    d3d12_output_images_destroy(&images, &device);
    d3d12_device_destroy(&device);
    return made;
}
