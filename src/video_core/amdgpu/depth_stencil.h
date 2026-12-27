/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* What the registers of the stencil test and of the depth bias come to on a host, whose tests have
 * less to say. For both renderers. */

#ifndef SHADPS4_VIDEO_CORE_AMDGPU_DEPTH_STENCIL_H
#define SHADPS4_VIDEO_CORE_AMDGPU_DEPTH_STENCIL_H

#include <retro_common_api.h>
#include <stdint.h>

RETRO_BEGIN_DECLS

typedef struct amdgpu_stencil_face {
    uint8_t fail; /* LIVERPOOL_STENCIL_*: of those that put a value there REPLACE_OP alone, which */
    uint8_t pass; /* is @reference then. What never comes to pass, or changes nothing, is KEEP. */
    uint8_t depth_fail;
    uint8_t compare; /* LIVERPOOL_COMPARE_* */
    uint8_t reference;
    uint8_t compare_mask;
    uint8_t write_mask;
    uint8_t is_exact; /* 0: a host cannot do it, and this is what is nearest */
} amdgpu_stencil_face_t;

/* The front's and the back's, of DB_DEPTH_CONTROL, DB_STENCIL_CONTROL and the two
 * DB_STENCILREFMASK. The console has a value to compare with and another to write, and a host one
 * for both: where the bits that are compared are not those that are written it is put together of
 * the two. @is_kept: nothing is written. @has_depth: there is a depth for the test of that. */
void amdgpu_stencil_faces(uint32_t depth_control, uint32_t stencil_control, uint32_t front,
                          uint32_t back, int is_kept, int has_depth,
                          amdgpu_stencil_face_t faces[2]);

/* A host's depth buffer: this many bits of a whole number, or a float */
#define AMDGPU_DEPTH_IS_FLOAT 0u

typedef struct amdgpu_depth_bias {
    float constant; /* in the host's depth buffer's smallest steps */
    float clamp;
    float slope;
} amdgpu_depth_bias_t;

/* PA_SU_SC_MODE_CNTL, PA_SU_POLY_OFFSET_DB_FMT_CNTL and the five that follow it: the clamp, and the
 * front's scale and offset and the back's. A host has one bias for both faces: that of the face
 * that is not culled, or the front's. Returns 0 for none. */
int amdgpu_depth_bias(uint32_t polygon_control, uint32_t format_control, const float offsets[5],
                      uint32_t host_bits, amdgpu_depth_bias_t* bias);

RETRO_END_DECLS

#endif
