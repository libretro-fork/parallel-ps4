/* SPDX-FileCopyrightText: Copyright 2025 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* How the console's GPU has the texels of an image in memory: what each of its 32 tile modes is,
 * and the banks, pipes and splits of its macro tiles. */

#ifndef SHADPS4_VIDEO_CORE_AMDGPU_TILING_H
#define SHADPS4_VIDEO_CORE_AMDGPU_TILING_H

#include <retro_common_api.h>
#include <stdint.h>

RETRO_BEGIN_DECLS

/* The index into the table of tile modes, as a surface's register or descriptor has it */
#define AMDGPU_TILE_MODES 32u
#define AMDGPU_TILE_DEPTH_2D_THIN_64 0u
#define AMDGPU_TILE_DEPTH_2D_THIN_128 1u
#define AMDGPU_TILE_DEPTH_2D_THIN_256 2u
#define AMDGPU_TILE_DEPTH_2D_THIN_512 3u
#define AMDGPU_TILE_DEPTH_2D_THIN_1K 4u
#define AMDGPU_TILE_DEPTH_1D_THIN 5u
#define AMDGPU_TILE_DEPTH_2D_THIN_PRT_256 6u
#define AMDGPU_TILE_DEPTH_2D_THIN_PRT_1K 7u
#define AMDGPU_TILE_DISPLAY_LINEAR_ALIGNED 8u
#define AMDGPU_TILE_DISPLAY_1D_THIN 9u
#define AMDGPU_TILE_DISPLAY_2D_THIN 10u
#define AMDGPU_TILE_DISPLAY_THIN_PRT 11u
#define AMDGPU_TILE_DISPLAY_2D_THIN_PRT 12u
#define AMDGPU_TILE_THIN_1D_THIN 13u
#define AMDGPU_TILE_THIN_2D_THIN 14u
#define AMDGPU_TILE_THIN_3D_THIN 15u
#define AMDGPU_TILE_THIN_THIN_PRT 16u
#define AMDGPU_TILE_THIN_2D_THIN_PRT 17u
#define AMDGPU_TILE_THIN_3D_THIN_PRT 18u
#define AMDGPU_TILE_THICK_1D_THICK 19u
#define AMDGPU_TILE_THICK_2D_THICK 20u
#define AMDGPU_TILE_THICK_3D_THICK 21u
#define AMDGPU_TILE_THICK_THICK_PRT 22u
#define AMDGPU_TILE_THICK_2D_THICK_PRT 23u
#define AMDGPU_TILE_THICK_3D_THICK_PRT 24u
#define AMDGPU_TILE_THICK_2D_XTHICK 25u
#define AMDGPU_TILE_THICK_3D_XTHICK 26u
#define AMDGPU_TILE_DISPLAY_LINEAR_GENERAL 31u

/* How the tiles of a mode are put together. PRT: an image only partly in memory */
#define AMDGPU_ARRAY_LINEAR_GENERAL 0u
#define AMDGPU_ARRAY_LINEAR_ALIGNED 1u
#define AMDGPU_ARRAY_1D_THIN 2u
#define AMDGPU_ARRAY_1D_THICK 3u
#define AMDGPU_ARRAY_2D_THIN 4u
#define AMDGPU_ARRAY_PRT_THIN 5u
#define AMDGPU_ARRAY_PRT_2D_THIN 6u
#define AMDGPU_ARRAY_2D_THICK 7u
#define AMDGPU_ARRAY_2D_XTHICK 8u
#define AMDGPU_ARRAY_PRT_THICK 9u
#define AMDGPU_ARRAY_PRT_2D_THICK 10u
#define AMDGPU_ARRAY_PRT_3D_THIN 11u
#define AMDGPU_ARRAY_3D_THIN 12u
#define AMDGPU_ARRAY_3D_THICK 13u
#define AMDGPU_ARRAY_3D_XTHICK 14u
#define AMDGPU_ARRAY_PRT_3D_THICK 15u

/* The order of the texels in a tile of 8 by 8 */
#define AMDGPU_MICRO_TILE_DISPLAY 0u
#define AMDGPU_MICRO_TILE_THIN 1u
#define AMDGPU_MICRO_TILE_DEPTH 2u
#define AMDGPU_MICRO_TILE_ROTATED 3u
#define AMDGPU_MICRO_TILE_THICK 4u

/* The hardware's own numbers for how many pipes there are and how they lie */
#define AMDGPU_PIPES_P2 0u
#define AMDGPU_PIPES_P8_32X32_8X16 10u
#define AMDGPU_PIPES_P8_32X32_16X16 12u

/* What a tile mode is. One the hardware has not is read as AMDGPU_TILE_DISPLAY_2D_THIN: a stale or
 * garbage descriptor is no reason to end the game. */
typedef struct amdgpu_tile_mode {
    uint8_t array_mode; /* AMDGPU_ARRAY_* */
    uint8_t micro_mode; /* AMDGPU_MICRO_TILE_* */
    uint8_t thickness;  /* slices a tile holds: 1, 4 or 8 */
    uint8_t is_macro;   /* its tiles are in macro tiles, over the banks and pipes */
    uint8_t is_prt;
    uint8_t pipes;        /* AMDGPU_PIPES_* */
    uint8_t sample_split; /* colour: samples before a tile is split */
    uint16_t depth_split; /* depth: bytes before it is */
} amdgpu_tile_mode_t;

/* The banks of a macro tile (the hardware's macro tile mode) */
typedef struct amdgpu_macro_mode {
    uint8_t bank_width;
    uint8_t bank_height;
    uint8_t banks;
    uint8_t aspect;
    uint8_t alt_banks; /* as a PS4 Pro has them for the alternate tiling */
} amdgpu_macro_mode_t;

const amdgpu_tile_mode_t* amdgpu_tile_mode(uint32_t tile_mode);
const char* amdgpu_tile_mode_name(uint32_t tile_mode);
/* Of a macro tiled mode. @bits: of a texel or a block; @samples: a pixel, a power of two. */
const amdgpu_macro_mode_t* amdgpu_macro_mode(uint32_t tile_mode, uint32_t bits, uint32_t samples);
/* Bytes of a tile before the rest of it is in another slice of the macro tile */
uint32_t amdgpu_tile_split(uint32_t tile_mode, uint32_t bits);

RETRO_END_DECLS

#endif
