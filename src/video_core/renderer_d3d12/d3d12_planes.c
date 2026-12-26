/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "video_core/renderer_d3d12/d3d12_planes.h"

#include <stdlib.h>
#include <string.h>

#include "video_core/renderer_d3d12/liverpool_to_d3d12.h"

/* The program's buffers: the rows, read and written, and where they are, in words */
#define PLANES_ROWS 0u
#define PLANES_TABLE 1u
#define PLANES_FROM 0u
#define PLANES_FROM_PITCH 1u
#define PLANES_TO 2u
#define PLANES_TO_PITCH 3u

#define PLANES_THREADS 64u

#define PLANES_ADD(x, y) d3d12_kernel_op(b, DXIL_IR_OP_IAdd32, (x), (y))
#define PLANES_MUL(x, y) d3d12_kernel_op(b, DXIL_IR_OP_IMul32, (x), (y))
#define PLANES_AND(x, y) d3d12_kernel_op(b, DXIL_IR_OP_BitwiseAnd32, (x), (y))
#define PLANES_OR(x, y) d3d12_kernel_op(b, DXIL_IR_OP_BitwiseOr32, (x), (y))
#define PLANES_LEFT(x, y) d3d12_kernel_op(b, DXIL_IR_OP_ShiftLeftLogical32, (x), (y))
#define PLANES_RIGHT(x, y) d3d12_kernel_op(b, DXIL_IR_OP_ShiftRightLogical32, (x), (y))
#define PLANES_OF(word) d3d12_kernel_load(b, PLANES_TABLE, d3d12_kernel_word(word))

/* A thread makes a word, two texels of a row, of the upper 16 bits of two of 24 */
static void planes_program(d3d12_kernel_builder_t* b) {
    dxil_ir_value_t x;
    dxil_ir_value_t y;
    dxil_ir_value_t from;
    dxil_ir_value_t to;
    dxil_ir_value_t word;
    uint32_t i;
    d3d12_kernel_begin(b);
    x = d3d12_kernel_thread(b, 0);
    y = d3d12_kernel_thread(b, 1);
    from = PLANES_ADD(PLANES_MUL(y, PLANES_OF(PLANES_FROM_PITCH)), PLANES_OF(PLANES_FROM));
    from = PLANES_ADD(from, PLANES_LEFT(x, d3d12_kernel_word(1)));
    word = d3d12_kernel_word(0);
    for (i = 0; i < 2; i++) {
        dxil_ir_value_t texel =
            d3d12_kernel_load(b, PLANES_ROWS, PLANES_ADD(from, d3d12_kernel_word(i)));
        texel = PLANES_AND(PLANES_RIGHT(texel, d3d12_kernel_word(8)), d3d12_kernel_word(0xffffu));
        word = PLANES_OR(word, PLANES_LEFT(texel, d3d12_kernel_word(16u * i)));
    }
    to = PLANES_ADD(PLANES_MUL(y, PLANES_OF(PLANES_TO_PITCH)), PLANES_OF(PLANES_TO));
    d3d12_kernel_store(b, PLANES_ROWS, PLANES_ADD(to, x), word);
}

/* And one takes a word, two texels of 16 bits, and makes each one of 24 whose upper 16 it is */
static void planes_program_back(d3d12_kernel_builder_t* b) {
    dxil_ir_value_t x;
    dxil_ir_value_t y;
    dxil_ir_value_t from;
    dxil_ir_value_t to;
    dxil_ir_value_t word;
    uint32_t i;
    d3d12_kernel_begin(b);
    x = d3d12_kernel_thread(b, 0);
    y = d3d12_kernel_thread(b, 1);
    from = PLANES_ADD(PLANES_MUL(y, PLANES_OF(PLANES_FROM_PITCH)), PLANES_OF(PLANES_FROM));
    word = d3d12_kernel_load(b, PLANES_ROWS, PLANES_ADD(from, x));
    to = PLANES_ADD(PLANES_MUL(y, PLANES_OF(PLANES_TO_PITCH)), PLANES_OF(PLANES_TO));
    to = PLANES_ADD(to, PLANES_LEFT(x, d3d12_kernel_word(1)));
    for (i = 0; i < 2; i++) {
        /* All ones stay all ones */
        const dxil_ir_value_t texel =
            PLANES_AND(PLANES_RIGHT(word, d3d12_kernel_word(16u * i)), d3d12_kernel_word(0xffffu));
        d3d12_kernel_store(b, PLANES_ROWS, PLANES_ADD(to, d3d12_kernel_word(i)),
                           PLANES_OR(PLANES_LEFT(texel, d3d12_kernel_word(8)),
                                     PLANES_RIGHT(texel, d3d12_kernel_word(8))));
    }
}

int d3d12_planes_create(d3d12_planes_t* planes, d3d12_device_t* device) {
    d3d12_kernel_builder_t* const b = (d3d12_kernel_builder_t*)malloc(sizeof(*b));
    int made = b != NULL;
    memset(planes, 0, sizeof(*planes));
    if (made) {
        planes_program(b);
        made = d3d12_kernel_create(&planes->halves, b, device, PLANES_THREADS);
        if (made) {
            planes_program_back(b);
            made = d3d12_kernel_create(&planes->doubles, b, device, PLANES_THREADS);
        }
    }
    free(b);
    if (!made) {
        d3d12_planes_destroy(planes);
    }
    return made;
}

void d3d12_planes_destroy(d3d12_planes_t* planes) {
    d3d12_kernel_destroy(&planes->halves);
    d3d12_kernel_destroy(&planes->doubles);
}

int d3d12_planes_fits(uint32_t depth_format, uint32_t texture_format, int is_stencil) {
    const DXGI_FORMAT texture = liverpool_d3d12_typeless_format((DXGI_FORMAT)texture_format);
    if (is_stencil) {
        return liverpool_d3d12_stencil_view_format((DXGI_FORMAT)depth_format) !=
                   DXGI_FORMAT_UNKNOWN &&
               texture == DXGI_FORMAT_R8_TYPELESS;
    }
    return (depth_format == DXGI_FORMAT_D32_FLOAT_S8X24_UINT &&
            texture == DXGI_FORMAT_R32_TYPELESS) ||
           (depth_format == DXGI_FORMAT_D24_UNORM_S8_UINT && texture == DXGI_FORMAT_R16_TYPELESS);
}

int d3d12_planes_copy(d3d12_planes_t* planes, const d3d12_kernel_batch_t* batch,
                      d3d12_image_t* from, uint32_t from_layer, int is_stencil, d3d12_image_t* to,
                      uint32_t mip, uint32_t layer, int* needs_submit) {
    d3d12_buffer_t* const scratch = &batch->buffers->scratch;
    const int from_24 = from->desc.format == DXGI_FORMAT_D24_UNORM_S8_UINT;
    const int to_24 = to->desc.format == DXGI_FORMAT_D24_UNORM_S8_UINT;
    const int is_halved = !is_stencil && from_24 && !to_24;
    const int is_doubled = !is_stencil && to_24 && !from_24;
    const int is_made = is_halved || is_doubled;
    /* The stencils of all layers come after the depths */
    const uint32_t part = from_layer + (is_stencil ? from->desc.depth_or_layers : 0u);
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT placed;
    d3d12_image_upload_t taken;
    d3d12_image_upload_t rows;
    uint64_t bytes;
    uint64_t rows_bytes;
    uint64_t at = 0;
    *needs_submit = 0;
    if (d3d12_image_upload_layout(from, batch->device, 0, part, &taken) == 0 ||
        d3d12_image_upload_layout(to, batch->device, mip, layer, &rows) == 0 ||
        taken.row_count != rows.row_count || rows.row_count > D3D12_KERNEL_GROUPS_MAX) {
        return 0;
    }
    if (!is_made) {
        /* As far apart as the plane's are, which can be further than the texture's have to be */
        rows.placed.Footprint.RowPitch = taken.row_pitch;
    }
    /* Both whole to the last row's end; the second where a texture's rows can begin */
    bytes = (uint64_t)taken.row_pitch * taken.row_count;
    bytes = (bytes + D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT - 1u) &
            ~(uint64_t)(D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT - 1u);
    rows_bytes = is_made ? (uint64_t)rows.row_pitch * rows.row_count : 0u;
    if (!d3d12_buffers_room(batch->buffers, batch->device, bytes + rows_bytes,
                            D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT, &at, needs_submit)) {
        return 0;
    }
    if (is_made) {
        d3d12_kernel_buffer_t used[2];
        uint64_t table_at = 0;
        uint32_t* const table = (uint32_t*)d3d12_stream_buffer_take(
            batch->stream, batch->device, 16u, 256u, &table_at, needs_submit);
        if (!table) {
            return 0;
        }
        table[PLANES_FROM] = 0;
        table[PLANES_FROM_PITCH] = taken.row_pitch / 4u;
        table[PLANES_TO] = (uint32_t)(bytes / 4u);
        table[PLANES_TO_PITCH] = rows.row_pitch / 4u;
        memset(used, 0, sizeof(used));
        used[PLANES_ROWS].resource = scratch->resource;
        used[PLANES_ROWS].at = at;
        used[PLANES_ROWS].bytes = bytes + rows_bytes;
        used[PLANES_ROWS].is_written = 1;
        used[PLANES_TABLE].resource = batch->stream->resource;
        used[PLANES_TABLE].at = table_at;
        used[PLANES_TABLE].bytes = 16;
        if (!d3d12_kernel_set(is_halved ? &planes->halves : &planes->doubles, batch, used,
                              needs_submit)) {
            return 0;
        }
    }
    d3d12_buffers_transition(scratch, batch->list, D3D12_RESOURCE_STATE_COPY_DEST);
    d3d12_image_copy_out(from, batch->device, batch->list, 0, part, scratch->resource, at, &placed);
    if (is_made) {
        d3d12_buffers_transition(scratch, batch->list, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        ID3D12GraphicsCommandList_Dispatch(
            batch->list,
            (((is_halved ? rows.row_bytes : taken.row_bytes) + 3u) / 4u + PLANES_THREADS - 1u) /
                PLANES_THREADS,
            rows.row_count, 1);
        at += bytes;
    }
    d3d12_buffers_transition(scratch, batch->list, D3D12_RESOURCE_STATE_COPY_SOURCE);
    d3d12_image_upload_from(to, batch->list, scratch->resource, at, &rows);
    return 1;
}
