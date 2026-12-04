/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef SHADPS4_VIDEO_CORE_AMDGPU_STENCIL_FILL_H
#define SHADPS4_VIDEO_CORE_AMDGPU_STENCIL_FILL_H

/* A compute shader that fills a depth buffer's stencil plane.
 *
 * The console keeps a depth buffer's stencil in memory of its own, a byte a
 * pixel, and a game may clear it as memory: Unreal Engine 4 on this console
 * clears the stencil of its scene depth by running its buffer filling
 * compute shader (one word stored per thread, the same word in every one)
 * over the plane, three times a frame, the last of them before it draws its
 * shadows. The plane is tiled, but a fill of one byte is the same in any
 * layout.
 *
 * Here the stencil is a plane of the depth image, which a write to the
 * game's memory does not reach: the fill has to be done to the image. Left
 * undone, the stencil the shadow draws test still holds what the scene's
 * draws wrote, so each shadow made for one object is laid over everything
 * in its box.
 *
 * The fill is taken for one when:
 * - the words stored reach the end of the plane: the count the shader is
 *   given, the threads dispatched and the buffer bound all cover it;
 * - the word's four bytes are the same, so every pixel gets that byte.
 *
 * Returns the byte, or -1 when it is not such a fill. */

#include <stdint.h>

#include <retro_inline.h>

static INLINE int stencil_fill_byte(uint32_t word, uint32_t count, uint64_t threads,
                                    uint64_t buffer_size, uint64_t plane_size) {
    const uint32_t byte = word & 0xffu;
    if (plane_size == 0 || (plane_size & 3u) != 0)
        return -1;
    if ((uint64_t)count * 4u < plane_size || threads * 4u < plane_size ||
        buffer_size < plane_size)
        return -1;
    if (word != byte * 0x01010101u)
        return -1;
    return (int)byte;
}

#endif
