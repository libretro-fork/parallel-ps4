/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "video_core/renderer_d3d12/d3d12_results.h"

#include <string.h>

#include "video_core/amdgpu/detile.h"

int d3d12_results_create(d3d12_results_t* results, d3d12_device_t* device, uint64_t bytes,
                         d3d12_results_write_t write) {
    D3D12_HEAP_PROPERTIES heap;
    D3D12_RESOURCE_DESC desc;
    void* mapped = NULL;
    memset(results, 0, sizeof(*results));
    memset(&heap, 0, sizeof(heap));
    heap.Type = D3D12_HEAP_TYPE_READBACK;
    memset(&desc, 0, sizeof(desc));
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = bytes;
    desc.Height = 1;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    if (FAILED(ID3D12Device_CreateCommittedResource(
            device->device, &heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COPY_DEST,
            NULL, &IID_ID3D12Resource, (void**)&results->resource))) {
        results->resource = NULL;
        return 0;
    }
    /* Mapped for good: read only once the GPU is done */
    if (FAILED(ID3D12Resource_Map(results->resource, 0, NULL, &mapped)) || !mapped) {
        d3d12_results_destroy(results);
        return 0;
    }
    results->mapped = (const uint8_t*)mapped;
    results->bytes = bytes;
    results->write = write;
    return 1;
}

void d3d12_results_destroy(d3d12_results_t* results) {
    if (results->resource) {
        ID3D12Resource_Release(results->resource);
    }
    memset(results, 0, sizeof(*results));
}

int d3d12_results_fits(const d3d12_results_t* results, const d3d12_texture_desc_t* desc) {
    /* A row takes 16 bytes a texel at most, and begins at a multiple of 256 */
    const uint64_t row = ((uint64_t)desc->image.width * (desc->texel_bits / 8u) + 255u) & ~255u;
    detile_t tiling;
    return results->resource != NULL && desc->bytes != 0 && !desc->is_block && !desc->is_turned &&
           desc->image.depth_or_layers == 1 && row * desc->image.height <= results->bytes &&
           (!desc->is_tiled || detile_init(&tiling, desc->texel_bits, desc->is_macro_tiled,
                                           desc->tiling, desc->bank_swizzle));
}

int d3d12_results_take(d3d12_results_t* results, d3d12_device_t* device,
                       ID3D12GraphicsCommandList* list, d3d12_image_t* image,
                       const d3d12_texture_desc_t* desc) {
    const uint64_t at = (results->used + D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT - 1u) &
                        ~(uint64_t)(D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT - 1u);
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT placed;
    d3d12_image_upload_t rows;
    d3d12_result_t* result;
    const uint64_t total = d3d12_image_upload_layout(image, device, 0, 0, &rows);
    if (results->count == D3D12_RESULTS_MAX || total == 0 || at + total > results->bytes) {
        return 0;
    }
    d3d12_image_copy_out(image, device, list, 0, 0, results->resource, at, &placed);
    result = &results->results[results->count++];
    result->desc = *desc;
    result->at = at;
    result->row_pitch = placed.Footprint.RowPitch;
    results->used = at + total;
    return 1;
}

static void results_write_tiled(const d3d12_results_t* results, const d3d12_result_t* result) {
    const d3d12_texture_desc_t* const desc = &result->desc;
    const uint32_t bytes = desc->texel_bits / 8u;
    detile_t tiling;
    detile_level_t level;
    uint32_t y;
    if (!detile_init(&tiling, desc->texel_bits, desc->is_macro_tiled, desc->tiling,
                     desc->bank_swizzle)) {
        return;
    }
    level.pitch = desc->levels[0].pitch;
    level.height = desc->levels[0].height;
    level.offset =
        desc->levels[0].offset - (uint64_t)desc->first_layer * desc->levels[0].layer_bytes;
    level.is_micro = (int)(desc->micro_tiled_levels & 1u);
    for (y = 0; y < desc->image.height; y++) {
        const uint8_t* const row = results->mapped + result->at + (uint64_t)y * result->row_pitch;
        uint32_t x = 0;
        while (x < desc->image.width) {
            /* As many as lie one after the other there */
            const uint64_t to = detile_texel(&tiling, &level, desc->first_layer, x, y);
            uint32_t run = 1;
            while (x + run < desc->image.width &&
                   detile_texel(&tiling, &level, desc->first_layer, x + run, y) ==
                       to + (uint64_t)run * bytes) {
                run++;
            }
            if (to + (uint64_t)run * bytes <= desc->bytes) {
                results->write(desc->address + to, row + (size_t)x * bytes, (uint64_t)run * bytes);
            }
            x += run;
        }
    }
}

void d3d12_results_write(d3d12_results_t* results) {
    uint32_t i;
    for (i = 0; i < results->count; i++) {
        const d3d12_result_t* const result = &results->results[i];
        const d3d12_texture_desc_t* const desc = &result->desc;
        const uint32_t bytes = desc->texel_bits / 8u;
        const uint64_t row_bytes = (uint64_t)desc->image.width * bytes;
        const uint64_t pitch = (uint64_t)desc->levels[0].pitch * bytes;
        uint32_t y;
        if (desc->is_tiled) {
            results_write_tiled(results, result);
            continue;
        }
        for (y = 0; y < desc->image.height; y++) {
            const uint64_t to = desc->levels[0].offset + y * pitch;
            if (to + row_bytes <= desc->bytes) {
                results->write(desc->address + to,
                               results->mapped + result->at + (uint64_t)y * result->row_pitch,
                               row_bytes);
            }
        }
    }
    results->count = 0;
    results->used = 0;
}
