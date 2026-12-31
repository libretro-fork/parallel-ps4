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

/* The stages a draw has by what its registers enable, in the order they are bound after the
 * pixel shader: each is told of those before it (stage_registers.c). */
#define AMDGPU_STAGE_PLAN_STAGES 4u

typedef struct amdgpu_stage_plan {
    uint8_t hw_stages[AMDGPU_STAGE_PLAN_STAGES]; /* GCN_HARDWARE_* */
    uint8_t sw_stages[AMDGPU_STAGE_PLAN_STAGES]; /* GCN_STAGE_* */
    uint8_t stage_count;
    /* The draw is not made where one of them is not bound. Not so of a vertex shader alone:
     * whether the draw is made without it is the caller's to say. */
    uint8_t needs_all;
} amdgpu_stage_plan_t;

#define AMDGPU_STAGE_PLAN_MADE 0
#define AMDGPU_STAGE_PLAN_NO_GEOMETRY 1       /* the host has no geometry shaders */
#define AMDGPU_STAGE_PLAN_GEOMETRY_FEATURES 2 /* on-chip geometry shaders, or stream out */
#define AMDGPU_STAGE_PLAN_NO_TESSELLATION 3   /* the host does not tessellate */
#define AMDGPU_STAGE_PLAN_UNKNOWN 4           /* stages enabled in a way that is not known */

/* @plan: all of it is given; no stages where the result is not AMDGPU_STAGE_PLAN_MADE */
int amdgpu_stage_plan(const uint32_t* regs, int has_geometry, int has_tessellation,
                      amdgpu_stage_plan_t* plan);

/* What the game's compiler leaves in a shader's code, after the code: seven bytes that say so
 * ("OrbShdr"), and then among other things how long the code is, a hash of it and a checksum. */
#define AMDGPU_SHADER_BINARY_BYTES 32u

/* Where that is in the code at @code: after it where the code begins by saying how long it is,
 * else the first place it is found in. NULL where it is not within 0x4000 words. */
const uint8_t* amdgpu_shader_binary_find(const uint32_t* code);
/* Whether the AMDGPU_SHADER_BINARY_BYTES at @binary are such a header: they start as one does */
int amdgpu_shader_binary_is(const uint8_t* binary);
uint32_t amdgpu_shader_binary_length(const uint8_t* binary); /* of the code, in bytes */
uint64_t amdgpu_shader_binary_hash(const uint8_t* binary);
uint32_t amdgpu_shader_binary_crc(const uint8_t* binary);

/* The program a stage runs, by its registers */
typedef struct amdgpu_stage_program {
    const uint32_t* code;
    const uint32_t* user_data; /* sixteen words: what the game puts in its first registers */
    const uint8_t* binary;     /* amdgpu_shader_binary_find's: NULL where the code has none */
    uint32_t word_count;       /* of the code, by what it says of itself */
    uint64_t hash;
} amdgpu_stage_program_t;

/* 0 where the stage (GCN_HARDWARE_*, not compute) is not enabled or has no program: @program is
 * nought then. A program without what says how long it is has no words. */
int amdgpu_stage_program(const uint32_t* regs, uint32_t hw_stage, amdgpu_stage_program_t* program);

/* The same of the compute program whose words are at @compute: 0 where it has no code */
int amdgpu_compute_program(const uint32_t* compute, amdgpu_stage_program_t* program);

/* The same of a compute shader. @program: its registers, from the first of a compute program's */
void amdgpu_compute_runtime(const uint32_t* program, int knows_scale, gcn_runtime_info_t* out);

RETRO_END_DECLS

#endif
