/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The Direct3D 12 renderer's own compute shaders (d3d12_untile.h, d3d12_remake.h, d3d12_planes.h):
 * each is translated and written to the directory given, for Microsoft's validator. What they do is
 * looked at by d3d12_draws_test. */

#include <stdio.h>
#include <string.h>

#include "video_core/renderer_d3d12/d3d12_kernel.h"

static const char* directory;
static unsigned kernels;

/* In d3d12_kernel_create's place: with no device there is no pipeline to make */
static int written_kernel(d3d12_kernel_t* kernel, d3d12_kernel_builder_t* b, d3d12_device_t* device,
                          uint32_t group) {
    const size_t size = d3d12_kernel_translate(b, group);
    int made = size != 0 && b->result.shader.resource_count <= D3D12_KERNEL_BUFFERS;
    (void)device;
    memset(kernel, 0, sizeof(*kernel));
    if (made && directory) {
        char path[512];
        FILE* file;
        sprintf(path, "%.480s/kernel_%02u.dxil", directory, kernels);
        file = fopen(path, "wb");
        made = file && fwrite(b->container, 1, size, file) == size;
        if (file) {
            fclose(file);
        }
    }
    kernels++;
    return made;
}

#define d3d12_kernel_create written_kernel
#include "video_core/renderer_d3d12/d3d12_planes.c"
#include "video_core/renderer_d3d12/d3d12_remake.c"
#include "video_core/renderer_d3d12/d3d12_untile.c"

static d3d12_untile_t untile;
static d3d12_remake_t remake;
static d3d12_planes_t planes;

int main(int argc, char** argv) {
    directory = argc > 1 ? argv[1] : NULL;
    if (!d3d12_untile_create(&untile, NULL) || !d3d12_remake_create(&remake, NULL) ||
        !d3d12_planes_create(&planes, NULL)) {
        printf("d3d12_kernels_test: FAILED: number %u is not made\n", kernels);
        return 1;
    }
    d3d12_planes_destroy(&planes);
    d3d12_remake_destroy(&remake);
    d3d12_untile_destroy(&untile);
    printf("d3d12_kernels_test: ok, %u shaders\n", kernels);
    return 0;
}
