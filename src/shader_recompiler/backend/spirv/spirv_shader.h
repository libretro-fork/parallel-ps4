/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef SHADPS4_SHADER_RECOMPILER_BACKEND_SPIRV_SHADER_H
#define SHADPS4_SHADER_RECOMPILER_BACKEND_SPIRV_SHADER_H

/* A whole shader as SPIR-V, of a program that is through the recompiler's passes, and the small
 * ones that stand in for stages of the console's the host has not. */

#include <stddef.h>
#include <stdint.h>

#include "shader_recompiler/backend/spirv/spv_module.h"
#include "shader_recompiler/ir/ir_block.h"
#include "shader_recompiler/profile.h"

RETRO_BEGIN_DECLS

/* HwStage's numbers: what the console runs the shader as */
enum spirv_hardware_stage {
    SPIRV_HARDWARE_PIXEL,
    SPIRV_HARDWARE_VERTEX, /* the last before the rasterizer */
    SPIRV_HARDWARE_GEOMETRY,
    SPIRV_HARDWARE_EXPORT, /* before a geometry shader */
    SPIRV_HARDWARE_HULL,
    SPIRV_HARDWARE_LOCAL, /* before a hull shader */
    SPIRV_HARDWARE_COMPUTE
};

/* BufferType's */
enum spirv_buffer_kind {
    SPIRV_BUFFER_GUEST,
    SPIRV_BUFFER_USER_DATA,
    SPIRV_BUFFER_PAGE_TABLE, /* where the host has the game's memory, */
    SPIRV_BUFFER_FAULTS,     /* and what of it a shader wanted that it has not */
    SPIRV_BUFFER_GLOBAL_SHARE,
    SPIRV_BUFFER_SHARED_MEMORY,
    SPIRV_BUFFER_CLIP_PLANES,
    SPIRV_BUFFER_DRAW_START
};

typedef struct spirv_buffer_use {
    uint32_t used_types; /* IR_VALUE_*, together */
    uint8_t buffer_kind;
    uint8_t is_written;
    uint8_t is_coherent; /* what one thread writes others look for */
} spirv_buffer_use_t;

typedef struct spirv_image_use {
    uint8_t view_type;     /* IR_IMAGE_* */
    uint8_t data_format;   /* IR_FORMAT_* */
    uint8_t number_format; /* IR_NUMBER_*, or another that is floats to the shader */
    uint8_t is_storage;
    uint8_t is_atomic;
    uint8_t is_raw;          /* the host has its texels' bits as whole numbers */
    uint8_t has_level_views; /* bound as an array of so many views, one of each level */
    uint8_t binding_count;
} spirv_image_use_t;

#define SPIRV_INPUTS 32
#define SPIRV_TARGETS 8
#define SPIRV_PATCHES 30

/* What there is to know of a shader beside its code. The arrays are lent. */
typedef struct spirv_shader {
    uint32_t shader_stage;   /* GCN_STAGE_* */
    uint32_t hardware_stage; /* SPIRV_HARDWARE_* */
    uint64_t shader_hash;
    uint32_t usage_bits; /* IR_USES_* */
    uint32_t shared_types;
    uint32_t patches_used;
    int reads_game_memory; /* through addresses only it knows */
    const uint8_t* loads;  /* by attribute, a bit for each component */
    const uint8_t* stores;
    const spirv_buffer_use_t* buffers;
    const spirv_image_use_t* images;
    uint32_t buffer_count;
    uint32_t image_count;
    uint32_t sampler_count;
    uint32_t first_binding; /* those before are other stages' */
    uint32_t first_buffer;

    /* AmdGpu::FpDenormMode and FpRoundMode, of floats of 32 bits and of the others */
    uint8_t denorm_modes[2];
    uint8_t round_modes[2];

    /* Vertices */
    uint32_t input_count;                /* and pixels' */
    uint8_t input_formats[SPIRV_INPUTS]; /* IR_NUMBER_*, or another that is floats */
    uint8_t is_input_by_instance[SPIRV_INPUTS];
    /* The last stage before the rasterizer */
    int has_wide_depth;    /* from -w to w */
    int has_window_places; /* positions are the window's already */
    int stores_positions;  /* spv_positions.h */

    /* Pixels */
    const uint16_t* inputs; /* GCN_INPUT_*, and below them the parameter's number */
    const uint8_t (*input_qualifiers)[2];
    uint32_t pixel_registers;              /* SPI_PS_INPUT_ADDR */
    int reads_clip_distances;              /* they are the last input, at the first location */
    int is_tested_before;                  /* depth and stencil, whatever the shader does */
    int may_be_tested_before;              /* where nothing the shader does tells */
    int has_dual_source;                   /* the second target is the first's second source */
    uint8_t target_formats[SPIRV_TARGETS]; /* IR_NUMBER_* */
    uint8_t squared_targets;               /* whose colours are written squared, a bit each */

    /* Tessellation and geometry */
    uint32_t vertex_inputs;  /* how many each vertex that comes in has, */
    uint32_t vertex_outputs; /* and each that goes out */
    uint32_t point_count;    /* control points, or the most vertices one run gives */
    int is_one_thread;       /* a hull shader the console runs once for all its points */
    uint8_t tess_type;       /* AmdGpu::TessellationType, Partitioning, Topology */
    uint8_t tess_partitioning;
    uint8_t tess_topology;
    uint8_t input_primitive; /* AmdGpu::PrimitiveType */
    uint8_t output_primitive;
    uint32_t run_count; /* a geometry shader's for each primitive */

    /* Compute */
    uint32_t group_size[3];
    uint32_t shared_bytes;
} spirv_shader_t;

typedef struct spirv_program {
    const ir_syntax_node_t* nodes;
    ir_block_t* const* blocks;
    uint32_t node_count;
    uint32_t block_count;
} spirv_program_t;

/* Clip distances the host's hardware gets wrong are the first output of the last stage before the
 * rasterizer, so many, and the pixel shader drops what is beyond them */
#define SPIRV_CLIP_DISTANCES 4u
int spirv_hands_on_clip_distances(const shader_profile_t* host, uint32_t shader_stage,
                                  uint32_t hardware_stage, const uint8_t* stores);

/* The program written into @spv, which is reset for it. Gives its words, @word_count of them,
 * which lie in the module until its next reset. What is not the module's is in the scratch
 * memory of the blocks' pool. */
const uint32_t* spirv_write_shader(spv_module_t* spv, const shader_profile_t* host,
                                   const spirv_shader_t* shader, const spirv_program_t* program,
                                   size_t* word_count);

/* --- Stand-ins (spirv_stand_ins.c). Each resets @spv and gives its words as above. --- */

/* The hull shaders that make four corners of the three a rectangle comes with, or hand on a
 * quad's, and the domain shader for both. @inputs: those of the pixel shader (GCN_INPUT_*),
 * behind the clip distances if the vertex shader hands them on as one more. */
enum spirv_patch_shader { SPIRV_PATCH_RECTANGLE_HULL, SPIRV_PATCH_QUAD_HULL, SPIRV_PATCH_DOMAIN };
const uint32_t* spirv_write_patch_shader(spv_module_t* spv, enum spirv_patch_shader which,
                                         const uint16_t* inputs, uint32_t input_count,
                                         int has_clip_distances, size_t* word_count);

/* The pixel shader of a draw that has none, which drops what is beyond the clip distances */
const uint32_t* spirv_write_clip_shader(spv_module_t* spv, size_t* word_count);

RETRO_END_DECLS

#endif /* SHADPS4_SHADER_RECOMPILER_BACKEND_SPIRV_SHADER_H */
