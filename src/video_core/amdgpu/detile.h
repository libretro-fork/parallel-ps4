/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef SHADPS4_VIDEO_CORE_AMDGPU_DETILE_H
#define SHADPS4_VIDEO_CORE_AMDGPU_DETILE_H

/* The texels of a tiled image, read by the CPU from where the game has them straight into
 * where they are wanted in rows (an upload buffer): the same addressing as the shader's
 * (host_shaders/host_spirv.c, after AMD's addrlib), for a renderer that does not untile on the
 * GPU. An image's texels lie in tiles of 8 by 8, whose texels are in an order of the image's
 * kind; a macro tiled image's tiles are spread over the memory's pipes and banks 256 bytes at
 * a time. Where such a piece is, is worked out once a tile; the rest is loads and stores.
 *
 * The rows are written from left to right, 128 texels or more at a time, as memory that is
 * write-combined wants. Nothing is allocated. */

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct detile {
    uint32_t texel_bytes;
    uint32_t bits;
    uint32_t micro_tile_mode;
    uint32_t thickness;
    int is_macro;
    uint32_t array_mode, pipe_config, bank_width, bank_height, num_banks, bank_bits;
    uint32_t num_pipes, pipe_bits;
    uint32_t slices_per_tile; /* a tile larger than the split is in as many slices */
    uint32_t split_bytes;     /* what of a tile is in one of them */
    uint32_t macro_pitch, macro_height, macro_bytes;
    uint32_t bank_swizzle;
    /* For the caller to set: each texel of 16 bits is written with its lowest bit above the others
     * (detile_turn). detile_slice alone looks at it. */
    int is_turned;
} detile_t;

/* A level, in the tiled data: its pitch and height in texels (or blocks) with the padding,
 * where it starts, and whether it is too small for the macro tiles of the ones before it */
typedef struct detile_level {
    uint32_t pitch, height;
    uint64_t offset;
    int is_micro;
} detile_level_t;

/* From the values the tiling shader is made with (tile_manager.cpp: TilingParams): samples,
 * micro tile mode, thickness, (not used), and for a macro tiled image array mode, pipe
 * config, bank width, height, count and bits, tile split bytes, macro tile aspect. @bits a
 * texel or block. Returns 0 for what it does not read: more than one sample, 96 bits (which
 * are not tiled), or values no image has. */
int detile_init(detile_t* t, uint32_t bits, int is_macro, const uint32_t params[12],
                uint32_t bank_swizzle);

/* @width by @height texels (or blocks) of @slice of @level, from the image at @tiled of @size
 * bytes, to @rows, each @row_pitch bytes after the one before. What lies past @size reads as
 * 0. */
void detile_slice(const detile_t* t, const detile_level_t* level, uint32_t slice, const void* tiled,
                  uint64_t size, uint32_t width, uint32_t height, void* rows, size_t row_pitch);

/* @count texels of 16 bits, each with its lowest bit moved above the others: a format with alpha
 * there (5_5_5_1) as the one with it on top */
void detile_turn(void* turned, const void* texels, uint32_t count);

/* How many bytes from the image's start texel @x, @y of the slice is: for writing a few back */
uint64_t detile_texel(const detile_t* t, const detile_level_t* level, uint32_t slice, uint32_t x,
                      uint32_t y);

/* The same for a shader, which reads the texels by a table of where the tiles are: tile @i of
 * the slice, row after row of them, is in @count pieces of 1 << *@shift bytes, piece @p of it
 * at pieces[i * count + p]; and texel x, y of a tile is order[y * 8 + x] bytes into the tile.
 * detile_table_order returns the count, 32 at most. */
#define DETILE_TILE_SIDE 8u
uint32_t detile_table_order(const detile_t* t, const detile_level_t* level, uint32_t slice,
                            uint16_t order[64], uint32_t* shift);
/* @across by @down tiles of the slice, @base added to each */
void detile_table_pieces(const detile_t* t, const detile_level_t* level, uint32_t slice,
                         uint32_t across, uint32_t down, uint32_t base, uint32_t* pieces);

#ifdef __cplusplus
}
#endif

#endif
