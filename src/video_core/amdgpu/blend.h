/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* A target's blend as a host does it, in the registers' own words. Blends that come to the same are
 * the same word, so that no pipeline is made twice for one. For both renderers. */

#ifndef SHADPS4_VIDEO_CORE_AMDGPU_BLEND_H
#define SHADPS4_VIDEO_CORE_AMDGPU_BLEND_H

#include <retro_common_api.h>
#include <stdint.h>

RETRO_BEGIN_DECLS

/* The fields of CB_BLEND_CONTROL: LIVERPOOL_BLEND_* and LIVERPOOL_BLEND_FUNC_* */
#define AMDGPU_BLEND_SOURCE(word) ((word) & 31u)
#define AMDGPU_BLEND_FUNC(word) ((word) >> 5 & 7u)
#define AMDGPU_BLEND_TARGET(word) ((word) >> 8 & 31u)
#define AMDGPU_BLEND_ALPHA_SOURCE(word) ((word) >> 16 & 31u)
#define AMDGPU_BLEND_ALPHA_FUNC(word) ((word) >> 21 & 7u)
#define AMDGPU_BLEND_ALPHA_TARGET(word) ((word) >> 24 & 31u)
#define AMDGPU_BLEND_IS_SEPARATE(word) ((word) >> 29 & 1u)
#define AMDGPU_BLEND_IS_ON(word) ((word) >> 30 & 1u)

/* @has_alpha: the shader gives the target an alpha. It is one where it does not, which a host has
 * no word for: the factors say it. @is_squared: the shader squares its colour, for the least or
 * most of the colours each times itself. @number_format: the target's, LIVERPOOL_NUMBER_*.
 *
 * Returns 0 for no blend. Else the alpha's part is always said, with the factors of an alpha.
 * *@is_exact: 0 when it is the least or most of what was scaled, which a host does not do. */
uint32_t amdgpu_blend_of(uint32_t control, int has_alpha, int is_squared, uint32_t number_format,
                         int* is_exact);

RETRO_END_DECLS

#endif
