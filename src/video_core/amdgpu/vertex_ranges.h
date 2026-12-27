/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The stretches of the game's memory a draw's vertex attributes are in. Several of them most often
 * are in one vertex buffer, at different offsets: that is put where the GPU reads it once, not once
 * an attribute. */

#ifndef SHADPS4_VIDEO_CORE_AMDGPU_VERTEX_RANGES_H
#define SHADPS4_VIDEO_CORE_AMDGPU_VERTEX_RANGES_H

#include <retro_common_api.h>
#include <stdint.h>

RETRO_BEGIN_DECLS

#define VERTEX_RANGES_MAX 32u
#define VERTEX_RANGES_NONE 0xFFu

typedef struct vertex_ranges {
    uint32_t range_count;
    /* Lowest first; those that touched or overlapped are one */
    struct {
        uint64_t begin;
        uint64_t end;
    } ranges[VERTEX_RANGES_MAX];
    /* Which one each attribute is in, VERTEX_RANGES_NONE for one without a buffer */
    uint8_t range_of[VERTEX_RANGES_MAX];
} vertex_ranges_t;

/* @count attributes, no more than VERTEX_RANGES_MAX, each of @sizes bytes from @addresses on. One
 * without an address or a size has no buffer. */
void vertex_ranges_make(vertex_ranges_t* out, const uint64_t* addresses, const uint32_t* sizes,
                        uint32_t count);

RETRO_END_DECLS

#endif
