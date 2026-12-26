/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "video_core/renderer_d3d12/d3d12_untile.h"

#include <stdlib.h>
#include <string.h>

#include "video_core/amdgpu/detile.h"

/* --- The shaders --- */

/* The program's buffers: the game's memory, the table, the rows */
#define UNTILE_MEMORY 0u
#define UNTILE_TABLE 1u
#define UNTILE_ROWS 2u

/* The table's first words, and what is behind them. Places are in words but for the tiles',
 * which are in bytes. */
#define UNTILE_TO 0u       /* where the rows begin */
#define UNTILE_TO_PITCH 1u /* from one to the next */
#define UNTILE_FROM 2u     /* in rows already: where the level begins */
#define UNTILE_FROM_PITCH 3u
#define UNTILE_ACROSS 4u  /* tiles in a row of them */
#define UNTILE_PIECES 5u  /* of a tile */
#define UNTILE_SHIFT 6u   /* a piece is 1 << this many bytes */
#define UNTILE_TEXEL 7u   /* a texel is 1 << this many words, of 32 bits and more */
#define UNTILE_ORDER 8u   /* 64: where each texel is in a tile */
#define UNTILE_PLACES 72u /* where each piece is */

#define UNTILE_TURNED_TILES 4u /* of the shaders */
#define UNTILE_TURNED_ROWS 5u

#define UNTILE_GROUP 64u /* words of a row a group of threads writes: a row's alignment */

#define UNTILE_ADD(x, y) d3d12_kernel_op(b, DXIL_IR_OP_IAdd32, (x), (y))
#define UNTILE_MUL(x, y) d3d12_kernel_op(b, DXIL_IR_OP_IMul32, (x), (y))
#define UNTILE_AND(x, y) d3d12_kernel_op(b, DXIL_IR_OP_BitwiseAnd32, (x), (y))
#define UNTILE_OR(x, y) d3d12_kernel_op(b, DXIL_IR_OP_BitwiseOr32, (x), (y))
#define UNTILE_LEFT(x, y) d3d12_kernel_op(b, DXIL_IR_OP_ShiftLeftLogical32, (x), (y))
#define UNTILE_RIGHT(x, y) d3d12_kernel_op(b, DXIL_IR_OP_ShiftRightLogical32, (x), (y))
#define UNTILE_LOAD(buffer, at) d3d12_kernel_load(b, (buffer), (at))

/* Where texel @x of row @y is in the game's memory, in bytes */
static dxil_ir_value_t untile_texel(d3d12_kernel_builder_t* b, dxil_ir_value_t x,
                                    dxil_ir_value_t y) {
    const dxil_ir_value_t shift = UNTILE_LOAD(UNTILE_TABLE, d3d12_kernel_word(UNTILE_SHIFT));
    dxil_ir_value_t tile;
    dxil_ir_value_t in_tile;
    dxil_ir_value_t piece;
    dxil_ir_value_t mask;
    tile = UNTILE_MUL(UNTILE_RIGHT(y, d3d12_kernel_word(3)),
                      UNTILE_LOAD(UNTILE_TABLE, d3d12_kernel_word(UNTILE_ACROSS)));
    tile = UNTILE_ADD(tile, UNTILE_RIGHT(x, d3d12_kernel_word(3)));
    in_tile = UNTILE_LEFT(UNTILE_AND(y, d3d12_kernel_word(7)), d3d12_kernel_word(3));
    in_tile = UNTILE_OR(in_tile, UNTILE_AND(x, d3d12_kernel_word(7)));
    in_tile = UNTILE_LOAD(UNTILE_TABLE, UNTILE_ADD(in_tile, d3d12_kernel_word(UNTILE_ORDER)));
    piece = UNTILE_MUL(tile, UNTILE_LOAD(UNTILE_TABLE, d3d12_kernel_word(UNTILE_PIECES)));
    piece = UNTILE_ADD(piece, UNTILE_RIGHT(in_tile, shift));
    piece = UNTILE_LOAD(UNTILE_TABLE, UNTILE_ADD(piece, d3d12_kernel_word(UNTILE_PLACES)));
    mask = UNTILE_ADD(UNTILE_LEFT(d3d12_kernel_word(1), shift), d3d12_kernel_word(0xffffffffu));
    return UNTILE_ADD(piece, UNTILE_AND(in_tile, mask));
}

/* Thread @x, @y makes word @x of row @y. @shader: as D3D12_UNTILE_SHADERS has them. */
static void untile_program(d3d12_kernel_builder_t* b, unsigned shader) {
    const unsigned kind = shader == UNTILE_TURNED_TILES  ? 1u
                          : shader == UNTILE_TURNED_ROWS ? 3u
                                                         : shader;
    dxil_ir_value_t at[2];
    dxil_ir_value_t word;
    dxil_ir_value_t to;
    uint32_t i;
    d3d12_kernel_begin(b);
    for (i = 0; i < 2; i++) {
        at[i] = d3d12_kernel_thread(b, i);
    }
    if (kind == 3) {
        word = UNTILE_MUL(at[1], UNTILE_LOAD(UNTILE_TABLE, d3d12_kernel_word(UNTILE_FROM_PITCH)));
        word = UNTILE_ADD(word, UNTILE_LOAD(UNTILE_TABLE, d3d12_kernel_word(UNTILE_FROM)));
        word = UNTILE_LOAD(UNTILE_MEMORY, UNTILE_ADD(word, at[0]));
    } else if (kind == 2) {
        const dxil_ir_value_t texel = UNTILE_LOAD(UNTILE_TABLE, d3d12_kernel_word(UNTILE_TEXEL));
        const dxil_ir_value_t x = UNTILE_RIGHT(at[0], texel);
        const dxil_ir_value_t from = UNTILE_RIGHT(untile_texel(b, x, at[1]), d3d12_kernel_word(2));
        /* Which of the texel's words this is */
        dxil_ir_value_t part =
            UNTILE_ADD(UNTILE_LEFT(d3d12_kernel_word(1), texel), d3d12_kernel_word(0xffffffffu));
        part = UNTILE_AND(at[0], part);
        word = UNTILE_LOAD(UNTILE_MEMORY, UNTILE_ADD(from, part));
    } else {
        const uint32_t texels = kind == 0 ? 4u : 2u;
        const uint32_t bits = kind == 0 ? 8u : 16u;
        const dxil_ir_value_t first = UNTILE_LEFT(at[0], d3d12_kernel_word(kind == 0 ? 2u : 1u));
        word = d3d12_kernel_word(0);
        for (i = 0; i < texels; i++) {
            const dxil_ir_value_t from =
                untile_texel(b, UNTILE_ADD(first, d3d12_kernel_word(i)), at[1]);
            dxil_ir_value_t texel =
                UNTILE_LOAD(UNTILE_MEMORY, UNTILE_RIGHT(from, d3d12_kernel_word(2)));
            texel = UNTILE_RIGHT(
                texel, UNTILE_LEFT(UNTILE_AND(from, d3d12_kernel_word(3)), d3d12_kernel_word(3)));
            texel = UNTILE_AND(texel, d3d12_kernel_word((1u << bits) - 1u));
            word = UNTILE_OR(word, UNTILE_LEFT(texel, d3d12_kernel_word(i * bits)));
        }
    }
    if (shader != kind) {
        /* Two texels, each with its lowest bit moved above the others (detile_turn) */
        const dxil_ir_value_t low = UNTILE_AND(word, d3d12_kernel_word(0x00010001u));
        word = UNTILE_AND(UNTILE_RIGHT(word, d3d12_kernel_word(1)), d3d12_kernel_word(0x7fff7fffu));
        word = UNTILE_OR(word, UNTILE_LEFT(low, d3d12_kernel_word(15)));
    }
    to = UNTILE_MUL(at[1], UNTILE_LOAD(UNTILE_TABLE, d3d12_kernel_word(UNTILE_TO_PITCH)));
    to = UNTILE_ADD(to, UNTILE_LOAD(UNTILE_TABLE, d3d12_kernel_word(UNTILE_TO)));
    to = UNTILE_ADD(to, at[0]);
    d3d12_kernel_store(b, UNTILE_ROWS, to, word);
}

int d3d12_untile_create(d3d12_untile_t* untile, d3d12_device_t* device) {
    d3d12_kernel_builder_t* const b = (d3d12_kernel_builder_t*)malloc(sizeof(*b));
    unsigned kind;
    int made = b != NULL;
    memset(untile, 0, sizeof(*untile));
    for (kind = 0; made && kind < D3D12_UNTILE_SHADERS; kind++) {
        untile_program(b, kind);
        made = d3d12_kernel_create(&untile->kernels[kind], b, device, UNTILE_GROUP);
    }
    free(b);
    if (!made) {
        d3d12_untile_destroy(untile);
    }
    return made;
}

void d3d12_untile_destroy(d3d12_untile_t* untile) {
    unsigned kind;
    for (kind = 0; kind < D3D12_UNTILE_SHADERS; kind++) {
        d3d12_kernel_destroy(&untile->kernels[kind]);
    }
}

/* --- A level --- */

/* The size of a slice's table, and its words, but for where the rows go */
typedef struct untile_slice {
    detile_t tiling;
    detile_level_t level;
    uint32_t slice;
    uint32_t across;
    uint32_t down;
    uint32_t pieces;
    uint32_t words;
    uint16_t order[64];
    uint32_t shift;
} untile_slice_t;

static void untile_table(const untile_slice_t* slice, const d3d12_texture_desc_t* desc,
                         const d3d12_image_upload_t* rows, uint32_t from, uint64_t to,
                         uint32_t texel_shift, uint32_t* table) {
    uint32_t i;
    memset(table, 0, UNTILE_ORDER * 4u);
    table[UNTILE_TO] = (uint32_t)(to / 4u);
    table[UNTILE_TO_PITCH] = rows->row_pitch / 4u;
    if (!desc->is_tiled) {
        const uint32_t row_bytes = slice->level.pitch * (desc->texel_bits / 8u);
        table[UNTILE_FROM] = (uint32_t)((from + slice->level.offset +
                                         (uint64_t)slice->slice * row_bytes * slice->level.height) /
                                        4u);
        table[UNTILE_FROM_PITCH] = row_bytes / 4u;
        return;
    }
    table[UNTILE_ACROSS] = slice->across;
    table[UNTILE_PIECES] = slice->pieces;
    table[UNTILE_SHIFT] = slice->shift;
    table[UNTILE_TEXEL] = texel_shift;
    for (i = 0; i < 64; i++) {
        table[UNTILE_ORDER + i] = slice->order[i];
    }
    detile_table_pieces(&slice->tiling, &slice->level, slice->slice, slice->across, slice->down,
                        from, table + UNTILE_PLACES);
}

int d3d12_untile_level(d3d12_untile_t* untile, const d3d12_kernel_batch_t* batch,
                       const d3d12_texture_desc_t* desc, d3d12_image_t* image,
                       d3d12_buffer_t* buffer, uint32_t mip, uint32_t layer, int* needs_submit) {
    const uint32_t texel_words = desc->texel_bits / 32u;
    const uint32_t texel_shift = texel_words >= 4u ? 2u : texel_words >= 2u ? 1u : 0u;
    const unsigned kind = desc->is_turned
                              ? desc->is_tiled ? UNTILE_TURNED_TILES : UNTILE_TURNED_ROWS
                          : !desc->is_tiled         ? 3u
                          : desc->texel_bits == 8u  ? 0u
                          : desc->texel_bits == 16u ? 1u
                                                    : 2u;
    d3d12_image_upload_t rows;
    untile_slice_t slice;
    uint64_t total;
    uint64_t to = 0;
    uint32_t z;
    memset(&slice, 0, sizeof(slice));
    *needs_submit = 0;
    slice.level.pitch = desc->levels[mip].pitch;
    slice.level.height = desc->levels[mip].height;
    slice.level.offset = desc->levels[mip].offset;
    if (desc->is_tiled) {
        slice.level.offset -= (uint64_t)desc->first_layer * desc->levels[mip].layer_bytes;
    }
    slice.level.is_micro = (int)(desc->micro_tiled_levels >> mip & 1u);
    total = d3d12_image_upload_layout(image, batch->device, mip, layer, &rows);
    if (total == 0 || rows.row_count > D3D12_KERNEL_GROUPS_MAX ||
        ((desc->address | slice.level.offset) & 3u) ||
        (!desc->is_tiled && ((slice.level.pitch * (desc->texel_bits / 8u)) & 3u)) ||
        (desc->is_tiled && !detile_init(&slice.tiling, desc->texel_bits, desc->is_macro_tiled,
                                        desc->tiling, desc->bank_swizzle))) {
        return 0;
    }
    /* The last row is written whole, as far as the next would begin */
    total = (uint64_t)rows.row_pitch * rows.row_count * rows.slice_count;
    if (!d3d12_buffers_room(batch->buffers, batch->device, total,
                            D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT, &to, needs_submit)) {
        return 0;
    }
    d3d12_buffers_transition(buffer, batch->list, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    d3d12_buffers_transition(&batch->buffers->scratch, batch->list,
                             D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    for (z = 0; z < rows.slice_count; z++) {
        d3d12_kernel_buffer_t used[3];
        uint64_t table_at = 0;
        uint32_t* table;
        slice.slice = desc->image.dimensions == 3 ? z
                      : desc->is_tiled            ? desc->first_layer + layer
                                                  : layer;
        slice.words = UNTILE_ORDER;
        if (desc->is_tiled) {
            slice.pieces = detile_table_order(&slice.tiling, &slice.level, slice.slice, slice.order,
                                              &slice.shift);
            /* As far as the rows are written */
            slice.across = (rows.row_pitch / (desc->texel_bits / 8u) + DETILE_TILE_SIDE - 1u) /
                           DETILE_TILE_SIDE;
            slice.down = (rows.row_count + DETILE_TILE_SIDE - 1u) / DETILE_TILE_SIDE;
            slice.words = UNTILE_PLACES + slice.across * slice.down * slice.pieces;
        }
        table = (uint32_t*)d3d12_stream_buffer_take(batch->stream, batch->device,
                                                    (uint64_t)slice.words * 4u, 256u, &table_at,
                                                    needs_submit);
        if (!table) {
            return 0;
        }
        memset(used, 0, sizeof(used));
        used[UNTILE_MEMORY].resource = buffer->resource;
        used[UNTILE_MEMORY].bytes = buffer->end - buffer->begin;
        used[UNTILE_TABLE].resource = batch->stream->resource;
        used[UNTILE_TABLE].at = table_at;
        used[UNTILE_TABLE].bytes = (uint64_t)slice.words * 4u;
        used[UNTILE_ROWS].resource = batch->buffers->scratch.resource;
        used[UNTILE_ROWS].at = to;
        used[UNTILE_ROWS].bytes = total;
        used[UNTILE_ROWS].is_written = 1;
        if (!d3d12_kernel_set(&untile->kernels[kind], batch, used, needs_submit)) {
            return 0;
        }
        untile_table(&slice, desc, &rows, (uint32_t)(desc->address - buffer->begin),
                     (uint64_t)z * rows.row_pitch * rows.row_count, texel_shift, table);
        ID3D12GraphicsCommandList_Dispatch(batch->list,
                                           (rows.row_pitch / 4u + UNTILE_GROUP - 1u) / UNTILE_GROUP,
                                           rows.row_count, 1);
    }
    d3d12_buffers_transition(&batch->buffers->scratch, batch->list,
                             D3D12_RESOURCE_STATE_COPY_SOURCE);
    d3d12_image_upload_from(image, batch->list, batch->buffers->scratch.resource, to, &rows);
    return 1;
}
