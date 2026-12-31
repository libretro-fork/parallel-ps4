/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef SHADPS4_SHADER_RECOMPILER_GCN_RUNTIME_INFO_H
#define SHADPS4_SHADER_RECOMPILER_GCN_RUNTIME_INFO_H

/* What the console's registers say of a shader's stage at a draw, as far as its code is made for
 * it: a shader has a permutation for each. The enumerations' numbers are those of the C++ side
 * (runtime_info.h, video_core/amdgpu). */

#include <stddef.h>
#include <stdint.h>

#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* HwStage: what the console runs the shader as. Its GCN_STAGE_* (gcn_translate.h) is what the
 * shader is. */
enum gcn_hardware_stage {
    GCN_HARDWARE_PIXEL,
    GCN_HARDWARE_VERTEX,
    GCN_HARDWARE_GEOMETRY,
    GCN_HARDWARE_EXPORT,
    GCN_HARDWARE_HULL,
    GCN_HARDWARE_LOCAL,
    GCN_HARDWARE_COMPUTE
};

/* The stage's short name: fs, vs, gs, es, hs, ls or cs */
const char* gcn_stage_name(uint32_t hw_stage);

#define GCN_RUNTIME_TARGETS 8
#define GCN_RUNTIME_INPUTS 32
#define GCN_GEOMETRY_STREAMS 4
/* A shader of clip distances emulated in the pixel shader has at most so many */
#define GCN_CLIP_DISTANCES_MAX 4u

/* --- By what the shader is --- */

typedef struct gcn_vertex_info {
    uint32_t step_rate_0;
    uint32_t step_rate_1;
    uint16_t vertex_sgpr_offset;
    uint16_t instance_sgpr_offset;
    uint8_t is_indirect;
    uint8_t tess_emulated_primitive;
} gcn_vertex_info_t;

typedef struct gcn_tess_control_info {
    uint32_t hs_output_cp_stride;
    uint32_t num_input_control_points;
    uint32_t num_threads;
    uint32_t tess_type; /* liverpool_tess_type (liverpool_values.h) */
    uint32_t offchip_lds_enable;
    uint32_t ls_stride;
    uint32_t hs_output_base;
    /* liverpool_tess_topology and liverpool_tess_partitioning: only for a host whose hull
     * shader says them (Direct3D), and nought for another's */
    uint32_t tess_topology;
    uint32_t tess_partitioning;
} gcn_tess_control_info_t;

typedef struct gcn_tess_eval_info {
    uint32_t hs_output_cp_stride;
    uint32_t tess_type;
    uint32_t tess_topology;
    uint32_t tess_partitioning;
    /* For a host whose stages have to have what the next reads (Direct3D), else nought: the
     * points of a patch; the parameters the pixel shader reads that this has not, where it is the
     * last before that; and the fours of numbers for the patch that the hull shader has not */
    uint32_t num_control_points;
    uint32_t extra_parameters;
    uint32_t absent_patches;
} gcn_tess_eval_info_t;

/* --- By what the console runs it as --- */

typedef struct gcn_local_info {
    uint32_t ls_stride;
} gcn_local_info_t;

typedef struct gcn_export_info {
    uint32_t vertex_data_size;
} gcn_export_info_t;

typedef struct gcn_hw_vertex_info {
    uint32_t num_outputs;
    uint8_t outputs[3][4]; /* IR_OUTPUT_*: what the components of the positions after the first
                              are */
    uint8_t emulate_depth_negative_one_to_one;
    uint8_t clip_disable;
    /* Each vertex's position is stored for the motion vectors (spv_positions.h) */
    uint8_t store_positions;
    /* y is turned over for a viewport that has it running down, for a renderer without such
     * viewports (ShaderFrontDevice::viewport_y_up) */
    uint8_t turn_y;
    uint32_t user_clip_plane_mask;
    /* The parameters the pixel shader reads that a vertex shader which is the last stage before it
     * may not write: it writes nought there, for a renderer whose stages have to meet
     * (Direct3D 12 makes no pipeline of two that do not). Of those the shader does not store:
     * gcn_runtime_meet. A domain shader's are gcn_tess_eval_info_t's. */
    uint32_t extra_parameters;
} gcn_hw_vertex_info_t;

typedef struct gcn_geometry_info {
    uint32_t num_outputs;
    uint8_t outputs[3][4];
    uint32_t num_invocations;
    uint32_t output_vertices;
    uint32_t in_vertex_data_size;
    uint32_t out_vertex_data_size;
    uint32_t in_primitive; /* liverpool_primitive_type (liverpool_values.h) */
    uint32_t out_primitive[GCN_GEOMETRY_STREAMS]; /* liverpool_gs_output (liverpool_values.h) */
    uint32_t gs_scenario;                         /* liverpool_gs_scenario (liverpool_values.h) */
    /* For a renderer that wants what a stage reads written by the one before it
     * (ShaderFrontDevice::stages_meet), a bit for each parameter: those the stage before does not
     * write, and those the pixel shader reads. gcn_runtime_meet leaves of the first those the
     * shader reads, and of the second those it does not write. */
    uint32_t absent_parameters;
    uint32_t extra_parameters;
    /* And what gcn_hw_vertex_info_t has of the position, for the same */
    uint8_t emulate_depth_negative_one_to_one;
    uint8_t clip_disable;
    uint8_t turn_y;
    const uint32_t* copy_code; /* its copy shader, lent, and the hash of it */
    size_t copy_word_count;
    uint64_t copy_hash;
} gcn_geometry_info_t;

/* A render target */
typedef struct gcn_target_info {
    uint32_t data_format : 6;       /* AmdGpu::DataFormat */
    uint32_t number_format : 4;     /* AmdGpu::NumberFormat */
    uint32_t number_conversion : 3; /* AmdGpu::NumberConversion */
    uint32_t export_format : 4;     /* liverpool_export_format (liverpool_values.h) */
    uint32_t blend_self_scale : 1;
    uint32_t target_unused : 14;
    uint8_t selectors[4]; /* AmdGpu::CompSwizzle */
} gcn_target_info_t;

/* One of a pixel shader's inputs: the parameter's number, GCN_INPUT_* (gcn_translate.h) */
#define GCN_MAKE_INPUT(parameter, is_default, is_flat, default_value)                              \
    ((uint16_t)((parameter) | (is_default) << 5 | (is_flat) << 6 | (default_value) << 7))

typedef struct gcn_pixel_info {
    uint32_t enabled_registers;   /* SPI_PS_INPUT_ENA */
    uint32_t addressed_registers; /* SPI_PS_INPUT_ADDR */
    uint32_t num_inputs;
    uint16_t inputs[GCN_RUNTIME_INPUTS];
    gcn_target_info_t color_buffers[GCN_RUNTIME_TARGETS];
    uint8_t z_export_format; /* liverpool_export_format (liverpool_values.h) */
    uint8_t num_samples;
    uint8_t mrtz_mask;
    uint8_t front_face_all_bits;
    uint8_t dual_source_blending;
    uint8_t clip_distance_emulation;
    uint8_t depth_before_shader;
    /* The game tests depth and stencil before the pixel shader (DB_SHADER_CONTROL.Z_ORDER early,
     * with nothing exported that the tests need) */
    uint8_t early_z;
} gcn_pixel_info_t;

typedef struct gcn_compute_info {
    uint32_t shared_memory_size;
    uint32_t workgroup_size[3];
    uint8_t tgid_enable[3];
} gcn_compute_info_t;

/* --- */

typedef struct gcn_stage_props {
    uint8_t fp_denorm_mode32; /* liverpool_fp_denorm (liverpool_values.h) */
    uint8_t fp_denorm_mode16_64;
    uint8_t fp_round_mode32; /* liverpool_fp_round (liverpool_values.h) */
    uint8_t fp_round_mode16_64;
    uint8_t num_allocated_vgprs;
    uint8_t num_user_data;
    uint8_t num_input_vgprs;
    uint8_t dx10_clamp;
    /* The targets of the game's frame may be made smaller than it has them, and the shader counts
     * in its pixels (backend/spirv/spirv_scale.h) */
    uint8_t knows_scale;
} gcn_stage_props_t;

typedef struct gcn_runtime_info {
    uint32_t sw_stage; /* GCN_STAGE_* */
    uint32_t hw_stage; /* GCN_HARDWARE_* */
    gcn_stage_props_t props;
    union {
        gcn_vertex_info_t vs;
        gcn_tess_control_info_t tcs;
        gcn_tess_eval_info_t tes;
    } sw;
    union {
        gcn_local_info_t ls;
        gcn_export_info_t es;
        gcn_geometry_info_t gs;
        gcn_hw_vertex_info_t vs;
        gcn_pixel_info_t fs;
        gcn_compute_info_t cs;
    } hw;
} gcn_runtime_info_t;

/* What the driver tells the tessellation's shaders, in a buffer of the game's */
typedef struct gcn_tess_constants {
    uint32_t ls_stride;
    uint32_t hs_cp_stride;      /* HullStateConstants::m_cpStride, or ls_stride where that is 0 */
    uint32_t num_patches;       /* submitted in a thread group */
    uint32_t hs_output_base;    /* m_numInputCP * ls_stride * num_patches, 0 when passthrough */
    uint32_t patch_const_size;  /* 16 * num_patch_attrs */
    uint32_t patch_const_base;  /* hs_output_base + patch_output_size */
    uint32_t patch_output_size; /* output_cp_stride * num_output_cp_per_patch */
    float off_chip_tessellation_factor_threshold;
    uint32_t first_edge_tess_factor_index;
} gcn_tess_constants_t;

/* All of it 0 but for the stages: every byte, as it is kept and compared as those */
void gcn_runtime_begin(gcn_runtime_info_t* runtime, uint32_t hw_stage, uint32_t sw_stage);

/* What only the tessellation's constants say of a hull or domain shader's stage */
void gcn_runtime_add_tess(gcn_runtime_info_t* runtime, const gcn_tess_constants_t* constants);

/* Leaves of a geometry or domain shader's absent and extra parameters those that change its code,
 * by what the shader reads (@loads, by IR_ATTRIBUTE_*; @patches, gcn_info_t's uses_patches) and
 * writes (@stores): so that draws with other shaders beside it have the same code where they can */
void gcn_runtime_meet(gcn_runtime_info_t* runtime, const uint8_t* loads, const uint8_t* stores,
                      uint32_t patches);

/* Leaves of what the registers say of a vertex shader what its code is made for: how often it is
 * given another instance only where it is told in a register (what its attributes are read by is in
 * its key), and that the host tessellates its primitives only where it hands on what the stage
 * before that may not */
void gcn_runtime_reach_vertex(gcn_runtime_info_t* runtime);

/* Leaves of a pixel shader's targets what its code is made for: of those it writes (@written,
 * gcn_info_t's mrt_mask), and of their formats what is done to a color on its way there. So that
 * one drawn into other targets, or beside others, has the same code where it can. */
void gcn_runtime_reach(gcn_runtime_info_t* runtime, uint32_t written);

/* The parameters in so many bytes of a vertex or control point */
uint32_t gcn_parameters_in(uint32_t bytes);

/* Whether code made for one does for the other. The size of a compute shader's shared memory and
 * how many registers it has are the shader's own, and not looked at; nor a copy shader's code,
 * whose hash is. */
int gcn_runtime_is_equal(const gcn_runtime_info_t* runtime, const gcn_runtime_info_t* other);

/* A hull shader that hands its control points on as they are. One that does not may look as if:
 * then the host's has some outputs more, which nothing reads. */
int gcn_is_passthrough(const gcn_tess_control_info_t* tcs);

RETRO_END_DECLS

#endif /* SHADPS4_SHADER_RECOMPILER_GCN_RUNTIME_INFO_H */
