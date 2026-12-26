/* SPDX-FileCopyrightText: Copyright 2025 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "video_core/amdgpu/tiling.h"

#define TILE_BYTES_ROW 1024u /* of the memory's rows: no tile is in two */

#define MODE(array, micro, thickness, is_macro, is_prt, pipes, samples, depth)                     \
    {AMDGPU_ARRAY_##array,                                                                         \
     AMDGPU_MICRO_TILE_##micro,                                                                    \
     thickness,                                                                                    \
     is_macro,                                                                                     \
     is_prt,                                                                                       \
     AMDGPU_PIPES_##pipes,                                                                         \
     samples,                                                                                      \
     depth}

static const amdgpu_tile_mode_t tile_modes[AMDGPU_TILE_MODES] = {
    /* Depth2DThin64 */
    MODE(2D_THIN, DEPTH, 1, 1, 0, P8_32X32_16X16, 1, 64),
    /* Depth2DThin128 */
    MODE(2D_THIN, DEPTH, 1, 1, 0, P8_32X32_16X16, 1, 128),
    /* Depth2DThin256 */
    MODE(2D_THIN, DEPTH, 1, 1, 0, P8_32X32_16X16, 1, 256),
    /* Depth2DThin512 */
    MODE(2D_THIN, DEPTH, 1, 1, 0, P8_32X32_16X16, 1, 512),
    /* Depth2DThin1K */
    MODE(2D_THIN, DEPTH, 1, 1, 0, P8_32X32_16X16, 1, 1024),
    /* Depth1DThin */
    MODE(1D_THIN, DEPTH, 1, 0, 0, P8_32X32_16X16, 1, 64),
    /* Depth2DThinPrt256 */
    MODE(PRT_2D_THIN, DEPTH, 1, 1, 1, P8_32X32_16X16, 1, 256),
    /* Depth2DThinPrt1K */
    MODE(PRT_2D_THIN, DEPTH, 1, 1, 1, P8_32X32_16X16, 1, 1024),
    /* DisplayLinearAligned */
    MODE(LINEAR_ALIGNED, DISPLAY, 1, 0, 0, P8_32X32_16X16, 1, 64),
    /* Display1DThin */
    MODE(1D_THIN, DISPLAY, 1, 0, 0, P8_32X32_16X16, 1, 64),
    /* Display2DThin */
    MODE(2D_THIN, DISPLAY, 1, 1, 0, P8_32X32_16X16, 2, 64),
    /* DisplayThinPrt */
    MODE(PRT_THIN, DISPLAY, 1, 1, 1, P8_32X32_8X16, 2, 64),
    /* Display2DThinPrt */
    MODE(PRT_2D_THIN, DISPLAY, 1, 1, 1, P8_32X32_16X16, 2, 64),
    /* Thin1DThin */
    MODE(1D_THIN, THIN, 1, 0, 0, P8_32X32_16X16, 1, 64),
    /* Thin2DThin */
    MODE(2D_THIN, THIN, 1, 1, 0, P8_32X32_16X16, 2, 64),
    /* Thin3DThin */
    MODE(3D_THIN, THIN, 1, 1, 0, P8_32X32_8X16, 2, 64),
    /* ThinThinPrt */
    MODE(PRT_THIN, THIN, 1, 1, 1, P8_32X32_8X16, 2, 64),
    /* Thin2DThinPrt */
    MODE(PRT_2D_THIN, THIN, 1, 1, 1, P8_32X32_16X16, 2, 64),
    /* Thin3DThinPrt */
    MODE(PRT_3D_THIN, THIN, 1, 1, 1, P8_32X32_16X16, 2, 64),
    /* Thick1DThick */
    MODE(1D_THICK, THICK, 4, 0, 0, P8_32X32_16X16, 1, 64),
    /* Thick2DThick */
    MODE(2D_THICK, THICK, 4, 1, 0, P8_32X32_16X16, 1, 64),
    /* Thick3DThick */
    MODE(3D_THICK, THICK, 4, 1, 0, P8_32X32_8X16, 1, 64),
    /* ThickThickPrt */
    MODE(PRT_THICK, THICK, 4, 1, 1, P8_32X32_8X16, 1, 64),
    /* Thick2DThickPrt */
    MODE(PRT_2D_THICK, THICK, 4, 1, 1, P8_32X32_16X16, 1, 64),
    /* Thick3DThickPrt */
    MODE(PRT_3D_THICK, THICK, 4, 1, 1, P8_32X32_8X16, 1, 64),
    /* Thick2DXThick */
    MODE(2D_XTHICK, THICK, 8, 1, 0, P8_32X32_16X16, 1, 64),
    /* Thick3DXThick */
    MODE(3D_XTHICK, THICK, 8, 1, 0, P8_32X32_8X16, 1, 64),
    /* none */
    MODE(2D_THIN, DISPLAY, 1, 1, 0, P8_32X32_16X16, 2, 64),
    /* none */
    MODE(2D_THIN, DISPLAY, 1, 1, 0, P8_32X32_16X16, 2, 64),
    /* none */
    MODE(2D_THIN, DISPLAY, 1, 1, 0, P8_32X32_16X16, 2, 64),
    /* none */
    MODE(2D_THIN, DISPLAY, 1, 1, 0, P8_32X32_16X16, 2, 64),
    /* DisplayLinearGeneral */
    MODE(LINEAR_GENERAL, DISPLAY, 1, 0, 0, P2, 1, 64),
};

static const char* const tile_mode_names[AMDGPU_TILE_MODES] = {
    "Depth2DThin64",
    "Depth2DThin128",
    "Depth2DThin256",
    "Depth2DThin512",
    "Depth2DThin1K",
    "Depth1DThin",
    "Depth2DThinPrt256",
    "Depth2DThinPrt1K",
    "DisplayLinearAligned",
    "Display1DThin",
    "Display2DThin",
    "DisplayThinPrt",
    "Display2DThinPrt",
    "Thin1DThin",
    "Thin2DThin",
    "Thin3DThin",
    "ThinThinPrt",
    "Thin2DThinPrt",
    "Thin3DThinPrt",
    "Thick1DThick",
    "Thick2DThick",
    "Thick3DThick",
    "ThickThickPrt",
    "Thick2DThickPrt",
    "Thick3DThickPrt",
    "Thick2DXThick",
    "Thick3DXThick",
    "?",
    "?",
    "?",
    "?",
    "DisplayLinearGeneral",
};

/* By the bytes of a tile, from 64 on, and from the ninth again for PRT */
static const amdgpu_macro_mode_t macro_modes[16] = {
    {1, 4, 16, 4, 8},  {1, 2, 16, 2, 8}, {1, 1, 16, 2, 8}, {1, 1, 16, 2, 8},
    {1, 1, 8, 1, 8},   {1, 1, 4, 1, 8},  {1, 1, 2, 1, 4},  {1, 1, 2, 1, 2},
    {1, 8, 16, 4, 16}, {1, 4, 16, 4, 8}, {1, 2, 16, 2, 8}, {1, 1, 16, 2, 8},
    {1, 1, 8, 1, 4},   {1, 1, 4, 1, 4},  {1, 1, 2, 1, 2},  {1, 1, 2, 1, 2},
};

const amdgpu_tile_mode_t* amdgpu_tile_mode(uint32_t tile_mode) {
    return &tile_modes[tile_mode % AMDGPU_TILE_MODES];
}

const char* amdgpu_tile_mode_name(uint32_t tile_mode) {
    return tile_mode_names[tile_mode % AMDGPU_TILE_MODES];
}

uint32_t amdgpu_tile_split(uint32_t tile_mode, uint32_t bits) {
    const amdgpu_tile_mode_t* const mode = amdgpu_tile_mode(tile_mode);
    uint32_t split = mode->depth_split;
    if (mode->micro_mode != AMDGPU_MICRO_TILE_DEPTH) {
        split =
            mode->sample_split * (bits * 8u * mode->thickness); /* (64 texels of so many bits) */
        split = split < 256u ? 256u : split;
    }
    return split < TILE_BYTES_ROW ? split : TILE_BYTES_ROW;
}

const amdgpu_macro_mode_t* amdgpu_macro_mode(uint32_t tile_mode, uint32_t bits, uint32_t samples) {
    const amdgpu_tile_mode_t* const mode = amdgpu_tile_mode(tile_mode);
    const uint32_t split = amdgpu_tile_split(tile_mode, bits);
    uint32_t bytes = bits * 8u * mode->thickness * samples;
    uint32_t number = mode->is_prt ? 8u : 0u;
    /* A row of the memory at most, which is the fifth of the eight there are */
    for (bytes = bytes < split ? bytes : split; bytes >= 128u; bytes >>= 1) {
        number++;
    }
    return &macro_modes[number];
}
