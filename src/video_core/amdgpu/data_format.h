/* SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* What the console's GPU calls the formats of texels: how many components and bits each of the 64
 * data formats has, and names for the log. Every number a register or a descriptor can hold has an
 * entry; one that means nothing has no bits. */

#ifndef SHADPS4_VIDEO_CORE_AMDGPU_DATA_FORMAT_H
#define SHADPS4_VIDEO_CORE_AMDGPU_DATA_FORMAT_H

#include <retro_common_api.h>
#include <stdint.h>

RETRO_BEGIN_DECLS

#define AMDGPU_DATA_FORMATS 64u
#define AMDGPU_NUMBER_FORMATS 16u

typedef struct amdgpu_data_format {
    const char* name;
    uint8_t components;
    uint8_t block_bits; /* of a texel, or of a compressed block of 4 by 4 */
    uint8_t texel_bits; /* of a texel, of a compressed one too */
} amdgpu_data_format_t;

extern const amdgpu_data_format_t amdgpu_data_formats[AMDGPU_DATA_FORMATS];
extern const char* const amdgpu_number_format_names[AMDGPU_NUMBER_FORMATS];

RETRO_END_DECLS

#endif
