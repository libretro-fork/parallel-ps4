/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Where a draw's vertices landed, kept for motion vectors (docs/temporal_upscaler.md).
 *
 * A vertex shader made to store positions writes the position it ends with, as the
 * rasterizer gets it, into the draw's run of a buffer (amdgpu/draw_match.h): four floats a
 * vertex, instance after instance. The motion pass (host_spirv_motion_vert) draws the same
 * triangles from this run and the one of the frame before. The buffer is reached by its
 * address, in push constants, so that no descriptor of the game's shader moves.
 *
 * A run is one place longer than its positions: the first is spare. A vertex beyond the
 * count (an index past what the draw's buffers were taken to hold) goes there, so the store
 * needs no branch and cannot land in another draw's run. */

#ifndef SHADPS4_SHADER_RECOMPILER_BACKEND_SPIRV_SPV_POSITIONS_H
#define SHADPS4_SHADER_RECOMPILER_BACKEND_SPIRV_SPV_POSITIONS_H

#include <stdint.h>

#include "shader_recompiler/backend/spirv/spv_module.h"

#ifdef __cplusplus
extern "C" {
#endif

/* What the shader is told, in push constants behind those every shader of the game's has
 * (Shader::PushData) */
#define SPV_POSITIONS_PUSH_OFFSET 72u
#define SPV_POSITIONS_PUSH_MEMBERS 5u

typedef struct spv_positions_push {
    uint64_t run;           /* the address of the draw's run */
    uint32_t base_vertex;   /* the draw's vertex offset, which its vertex index has in it */
    uint32_t base_instance; /* its first instance, likewise */
    uint32_t count;         /* positions an instance */
    uint32_t reserved;
} spv_positions_push_t;

/* The places a run of @count positions for each of @instances takes */
#define SPV_POSITIONS_PLACES(count, instances) ((uint64_t)(count) * (instances) + 1u)

/* The module can reach a buffer by its address: capabilities and extension. Its addressing
 * model has to be PhysicalStorageBuffer64, which is the caller's to set. */
void spv_positions_enable(spv_module_t* m);

/* The types of the push constants' members, in order, for the caller's block */
void spv_positions_push_types(spv_module_t* m, uint32_t types[SPV_POSITIONS_PUSH_MEMBERS]);

/* A pointer to the place of vertex @vertex of instance @instance, both counted from nought,
 * in the run at @run (64 bits) of @count positions an instance; all are ids. *@inside, when
 * not NULL, is set to whether the vertex is within the count. */
uint32_t spv_positions_place(spv_module_t* m, uint32_t run, uint32_t vertex, uint32_t instance,
                             uint32_t count, uint32_t* inside);

/* At a vertex shader's end: the position in @position (an output variable, four floats) into
 * its place. @block is the push constant variable, whose members from @member on are those
 * of spv_positions_push_t; @vertex_index and @instance_index the built-in variables. */
void spv_positions_store(spv_module_t* m, uint32_t block, uint32_t member, uint32_t vertex_index,
                         uint32_t instance_index, uint32_t position);

#ifdef __cplusplus
}
#endif

#endif
