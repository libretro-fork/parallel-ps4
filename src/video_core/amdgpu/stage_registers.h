/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* What the registers say of a shader's stage at a draw or dispatch (gcn_runtime_info.h), and what
 * the stages bound before it do. For both renderers. */

#ifndef SHADPS4_VIDEO_CORE_AMDGPU_STAGE_REGISTERS_H
#define SHADPS4_VIDEO_CORE_AMDGPU_STAGE_REGISTERS_H

#include <retro_common_api.h>
#include <stdint.h>

#include "shader_recompiler/gcn_info.h"

RETRO_BEGIN_DECLS

/* What the host's renderer leaves to the shaders */
typedef struct amdgpu_stage_host {
    uint8_t has_depth_clip_control; /* depths from -1 on are clipped as they are */
    uint8_t has_viewport_y_up;      /* and no other: ShaderFrontDevice::viewport_y_up */
    uint8_t has_stages_meet;        /* ShaderFrontDevice::stages_meet */
    uint8_t tessellates_rects;      /* rectangles and quads are made of patches */
    uint8_t emulates_clip_distances;
} amdgpu_stage_host_t;

/* What is known of the draw beside the registers */
typedef struct amdgpu_stage_draw {
    const gcn_target_info_t* targets;   /* GCN_RUNTIME_TARGETS */
    const gcn_info_t* const* infos;     /* by GCN_STAGE_*, those bound; NULL for the others */
    const gcn_runtime_info_t* runtimes; /* by GCN_STAGE_*, of those bound */
    const gcn_tess_constants_t* tess;   /* what the hull shader's constants are now */
    uint16_t vertex_sgpr_offset;        /* an indirect draw's: where its shader is told */
    uint16_t instance_sgpr_offset;
    uint8_t is_indirect;
    uint8_t knows_scale;
    uint8_t stores_positions;
} amdgpu_stage_draw_t;

/* @out: all of it is given. @regs: the file of registers. Not of the code a geometry shader's
 * copy shader is, which is the caller's to find. */
void amdgpu_stage_runtime(const uint32_t* regs, uint32_t hw_stage, uint32_t sw_stage,
                          const amdgpu_stage_host_t* host, const amdgpu_stage_draw_t* draw,
                          gcn_runtime_info_t* out);

/* The same of a compute shader. @program: its registers, from the first of a compute program's */
void amdgpu_compute_runtime(const uint32_t* program, int knows_scale, gcn_runtime_info_t* out);

RETRO_END_DECLS

#endif
