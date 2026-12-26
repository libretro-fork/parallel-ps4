/* SPDX-FileCopyrightText: Copyright 2025 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Where the levels and slices of an image are in the game's memory, and how large it is there:
 * worked out from its size and tile mode, as the console's GPU does. For both renderers. */

#ifndef SHADPS4_VIDEO_CORE_AMDGPU_IMAGE_LAYOUT_H
#define SHADPS4_VIDEO_CORE_AMDGPU_IMAGE_LAYOUT_H

#include <retro_common_api.h>
#include <stdint.h>

RETRO_BEGIN_DECLS

#define IMAGE_LAYOUT_LEVELS 16u

/* A level, all its slices. The Vulkan renderer's tiling shader reads these as they are. */
typedef struct image_layout_level {
    uint32_t size;
    uint16_t pitch; /* texels, with the padding, of compressed ones too */
    uint16_t height;
    uint32_t offset;
} image_layout_level_t;

typedef struct image_layout_request {
    uint32_t pitch;
    uint32_t height;
    uint32_t depth;
    uint32_t levels; /* IMAGE_LAYOUT_LEVELS at most */
    uint32_t layers;
    uint32_t bits;      /* of a texel, or a block of 4 by 4 */
    uint32_t samples;   /* 1, 2, 4 or 8 a pixel */
    uint32_t tile_mode; /* AMDGPU_TILE_*, not AMDGPU_TILE_DISPLAY_LINEAR_GENERAL */
    uint8_t is_block;
    uint8_t is_pow2; /* its levels are rounded up to a power of two */
    uint8_t is_alt;  /* a PS4 Pro's alternate tiling */
} image_layout_request_t;

typedef struct image_layout {
    uint32_t size;               /* of all of it */
    uint32_t micro_tiled_levels; /* a bit for each level too small for a macro tiled image's */
} image_layout_t;

/* Fills in as many of @levels as are asked for */
image_layout_t image_layout_make(const image_layout_request_t* request,
                                 image_layout_level_t* levels);

/* The bytes of one slice in rows (AMDGPU_TILE_DISPLAY_LINEAR_ALIGNED) */
uint32_t image_layout_rows(uint32_t pitch, uint32_t height, uint32_t bits, uint32_t samples);

/* What an untiler has to know of the tiles of such an image (detile_init, and the constants the
 * Vulkan renderer's tiling shaders are made with) */
void image_layout_tiling(uint32_t tile_mode, uint32_t bits, uint32_t samples, int is_tiler,
                         uint32_t params[12]);

RETRO_END_DECLS

#endif
