/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef SHADPS4_SHADER_RECOMPILER_IR_PASSES_STAGES_H
#define SHADPS4_SHADER_RECOMPILER_IR_PASSES_STAGES_H

/* What the stages of the console's pipeline hand on to each other. Its shaders write it to
 * memory of a workgroup's or to rings, at addresses they work out, and the next stage reads it
 * there; the host's have inputs and outputs. And what its fixed hardware does with positions
 * that the host's does not. @blocks is a whole program's. */

#include "shader_recompiler/frontend/copy_shader.h"
#include "shader_recompiler/ir/ir_block.h"

RETRO_BEGIN_DECLS

/* What a shader takes in and gives out beside its buffers and images */
enum ir_attribute {
    IR_ATTRIBUTE_RENDER_TARGET_0 = 0,
    IR_ATTRIBUTE_RENDER_TARGET_1 = 1,
    IR_ATTRIBUTE_RENDER_TARGET_7 = 7,
    IR_ATTRIBUTE_DEPTH = 8,
    IR_ATTRIBUTE_NULL = 9,
    IR_ATTRIBUTE_POSITION_0 = 12,
    IR_ATTRIBUTE_POSITION_3 = 15,
    IR_ATTRIBUTE_PARAMETER_0 = 32,
    IR_ATTRIBUTE_CLIP_DISTANCE = 64,
    IR_ATTRIBUTE_CULL_DISTANCE = 65,
    IR_ATTRIBUTE_RENDER_TARGET_INDEX = 66,
    IR_ATTRIBUTE_VIEWPORT_INDEX = 67,
    IR_ATTRIBUTE_VERTEX_ID = 68,
    IR_ATTRIBUTE_PRIMITIVE_ID = 69,
    IR_ATTRIBUTE_INSTANCE_ID = 70,
    IR_ATTRIBUTE_IS_FRONT_FACE = 71,
    IR_ATTRIBUTE_SAMPLE_INDEX = 72,
    IR_ATTRIBUTE_WORKGROUP_ID = 74,
    IR_ATTRIBUTE_WORKGROUP_INDEX = 75,
    IR_ATTRIBUTE_LOCAL_INVOCATION_ID = 76,
    IR_ATTRIBUTE_LOCAL_INVOCATION_INDEX = 77,
    IR_ATTRIBUTE_PIXEL_PLACE = 78,                /* FragCoord */
    IR_ATTRIBUTE_BARYCENTRIC_NO_PERSPECTIVE = 79, /* at the pixel, then the centroid and the */
    IR_ATTRIBUTE_BARYCENTRIC_SMOOTH = 82,         /* sample: three of each */
    IR_ATTRIBUTE_BARYCENTRIC_PULL_MODEL = 85,
    IR_ATTRIBUTE_INVOCATION_ID = 86,
    IR_ATTRIBUTE_PATCH_VERTICES = 87,
    IR_ATTRIBUTE_TESS_POINT_U = 88,
    IR_ATTRIBUTE_TESS_POINT_V = 89,
    IR_ATTRIBUTE_PACKED_HULL_INVOCATION = 90,
    IR_ATTRIBUTE_OFF_CHIP_BASE = 91,
    IR_ATTRIBUTE_TESS_FACTORS_BASE = 92,
    IR_ATTRIBUTE_POINT_SIZE = 93,
    IR_ATTRIBUTE_STENCIL_REFERENCE = 94,
    IR_ATTRIBUTE_SAMPLE_MASK = 95,
    IR_ATTRIBUTE_PACKED_ANCILLARY = 96,
    IR_ATTRIBUTE_SUBGROUP_LT_MASK = 97,
    IR_ATTRIBUTE_BASE_VERTEX = 98,
    IR_ATTRIBUTE_BASE_INSTANCE = 99,
    IR_ATTRIBUTE_IS_HELPER = 100,
    IR_ATTRIBUTE_COUNT
};

/* The values of a whole patch: the levels of the outer edges, of the inside, and the generic
 * components */
#define IR_PATCH_LEVEL_INSIDE 4u
#define IR_PATCH_COMPONENT_0 6u
#define IR_PATCH_COMPONENTS 120u

/* The place behind what every program begins with: the prologue, and the lanes set running */
ir_place_t ir_after_prologue(ir_block_t* first);

/* --- tessellation.c --- */

/* Where a stage of the tessellation reads the driver's constants through: a V# in the user
 * data, or in a table it points to */
typedef struct ir_tess_sharp {
    uint32_t pointer_register; /* of the user data: the table's address, or IR_TESS_NO_POINTER */
    uint32_t word_offset;      /* in the table, or the user data */
} ir_tess_sharp_t;

#define IR_TESS_NO_POINTER 0xFFFFFFFFu

typedef struct ir_tess_info {
    int is_hull;            /* or a domain shader */
    int is_passthrough;     /* a hull shader that leaves its control points as they are */
    uint32_t input_stride;  /* bytes of a control point the hull shader reads */
    uint32_t output_stride; /* of one it writes, and the domain shader reads */
    uint32_t outer_count;   /* how many outer levels the domain has, */
    uint32_t patch_words;   /* what the hull shader writes for the whole patch */
    uint32_t inner_count;   /* and inner */
} ir_tess_info_t;

/* Each of these gives what is wrong with the program for it, or NULL */

/* Finds the constants by the addresses that are worked out with them */
const char* ir_find_tess_constants(ir_block_t* const* blocks, uint32_t count,
                                   ir_tess_sharp_t* sharp);

/* Puts in what the shader reads of the constants of @sharp. What only leads to the patch in the
 * memory becomes 0, and tells first which part of the memory an access is for. */
const char* ir_resolve_tess_constants(ir_block_t* const* blocks, uint32_t count,
                                      const ir_tess_sharp_t* sharp, const ir_tess_info_t* info);

/* Makes inputs, outputs and tessellation levels of the accesses. After the folding of what
 * ir_resolve_tess_constants put in. */
const char* ir_lower_tessellation(ir_block_t* const* blocks, uint32_t count,
                                  const ir_tess_info_t* info);

/* --- rings.c --- */

/* What a component of the positions after the first is */
enum ir_position_output {
    IR_OUTPUT_NONE,
    IR_OUTPUT_POINT_SIZE,
    IR_OUTPUT_EDGE_FLAG,
    IR_OUTPUT_KILL_FLAG,
    IR_OUTPUT_GS_CUT_FLAG,
    IR_OUTPUT_RENDER_TARGET_INDEX,
    IR_OUTPUT_VIEWPORT_INDEX,
    IR_OUTPUT_CULL_DISTANCE_0,
    IR_OUTPUT_CLIP_DISTANCE_0 = IR_OUTPUT_CULL_DISTANCE_0 + 8,
    IR_OUTPUT_END = IR_OUTPUT_CLIP_DISTANCE_0 + 8
};

/* Sets a component of a position. @outputs: what those of the positions after the first are,
 * four each. 0 if it is nothing the host has. */
int ir_export_position(ir_place_t place, uint32_t attribute, uint32_t component, ir_value_t value,
                       const uint8_t* outputs);

/* A vertex shader's outputs for the hull shader, in the workgroup's memory */
const char* ir_lower_local_outputs(ir_block_t* const* blocks, uint32_t count);

/* And for the geometry shader, in a ring: a vertex has @vertex_words */
const char* ir_lower_export_ring(ir_block_t* const* blocks, uint32_t count, uint32_t vertex_words);

typedef struct ir_geometry_info {
    const gcn_copy_shader_t* copy;
    const uint8_t* outputs; /* ir_export_position's */
    uint32_t vertex_count;  /* the shader gives at most */
    uint32_t vertex_words;
} ir_geometry_info_t;

/* A geometry shader's inputs out of that ring, and its outputs to the next */
const char* ir_lower_geometry_rings(ir_block_t* const* blocks, uint32_t count,
                                    const ir_geometry_info_t* info);

/* --- clipping.c --- */

/* Clip distances to the planes of @enabled_mask, whose equations are in buffer @binding */
void ir_lower_clip_planes(ir_block_t* const* blocks, uint32_t count, uint32_t enabled_mask,
                          uint32_t binding);

/* Reads the first vertex and instance of a draw from buffer @binding. 0 if there is no need. */
int ir_lower_draw_start(ir_block_t* const* blocks, uint32_t count, uint32_t binding);

/* A pixel shader that drops what is beyond any of the @count clip distances, which the vertex
 * shader gives in the components of @attribute */
void ir_discard_by_distances(ir_block_t* first, uint32_t attribute, uint32_t count);

RETRO_END_DECLS

#endif /* SHADPS4_SHADER_RECOMPILER_IR_PASSES_STAGES_H */
