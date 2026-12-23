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

#ifdef __cplusplus
}
#endif

#endif
