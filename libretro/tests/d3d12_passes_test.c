/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The shaders of what the Direct3D 12 renderer draws by itself (d3d12_passes.h): each is made,
 * known by its hash alone, and written to the directory given, for Microsoft's validator. */

#include <stdio.h>
#include <string.h>

#include "video_core/renderer_d3d12/d3d12_passes.h"

int main(int argc, char** argv) {
    d3d12_passes_t passes;
    uint32_t i;
    int failures = 0;
    if (!d3d12_passes_create(&passes)) {
        printf("d3d12_passes_test: FAILED: they are not made\n");
        return 1;
    }
    for (i = 0; i < D3D12_PASS_SHADERS; i++) {
        const d3d12_shader_t* const shader = passes.shaders[i];
        if (d3d12_passes_kept(&passes, d3d12_passes_hash(i)) != shader ||
            shader->vertex_number_added) {
            printf("d3d12_passes_test: FAILED: shader %u is not known again\n", (unsigned)i);
            failures++;
        }
        if (argc > 1) {
            char path[512];
            FILE* file;
            sprintf(path, "%.480s/pass_%02u.dxil", argv[1], (unsigned)i);
            file = fopen(path, "wb");
            if (!file ||
                fwrite(shader->bytecode, 1, shader->bytecode_size, file) != shader->bytecode_size) {
                printf("d3d12_passes_test: FAILED: %s is not written\n", path);
                failures++;
            }
            if (file) {
                fclose(file);
            }
        }
    }
    if (d3d12_passes_kept(&passes, d3d12_passes_hash(D3D12_PASS_SHADERS)) ||
        d3d12_passes_kept(&passes, 0)) {
        printf("d3d12_passes_test: FAILED: one that is none of them is known\n");
        failures++;
    }
    /* The motion pass reads the draw's words and two runs, and by numbers alone */
    if (passes.shaders[D3D12_PASS_MOTION_VERTEX]->resource_count != 3 ||
        passes.shaders[D3D12_PASS_MOTION_VERTEX]->input_count != 2 ||
        passes.shaders[D3D12_PASS_MOTION]->resource_count != 0) {
        printf("d3d12_passes_test: FAILED: what the motion pass reads\n");
        failures++;
    }
    d3d12_passes_destroy(&passes);
    if (!failures) {
        printf("d3d12_passes_test: ok, %u shaders\n", (unsigned)D3D12_PASS_SHADERS);
    }
    return failures != 0;
}
