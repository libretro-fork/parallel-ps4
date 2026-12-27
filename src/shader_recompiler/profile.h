/* SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef SHADPS4_SHADER_RECOMPILER_PROFILE_H
#define SHADPS4_SHADER_RECOMPILER_PROFILE_H

#include <stdint.h>

#include <boolean.h>

/* What the host's GPU and its driver can do, as the shader recompiler goes by it */
typedef struct shader_profile {
    uint32_t max_viewport_width;
    uint32_t max_viewport_height;
    uint32_t max_shared_memory_size;
    uint32_t supported_spirv;
    uint32_t subgroup_size;
    uint32_t sparse_page_shift;
    bool support_int8;
    bool support_int16;
    bool support_int64;
    bool support_float16;
    bool support_float64;
    bool supports_denorm_behavior_independence;
    bool supports_rounding_mode_independence;
    bool support_fp16_denorm_preserve;
    bool support_fp16_denorm_flush;
    bool support_fp16_round_to_zero;
    bool support_fp32_denorm_preserve;
    bool support_fp32_denorm_flush;
    bool support_fp32_round_to_zero;
    bool support_fp64_denorm_preserve;
    bool support_fp64_denorm_flush;
    bool support_fp64_round_to_zero;
    bool support_fp16_signed_zero_inf_nan_preserve;
    bool support_fp32_signed_zero_inf_nan_preserve;
    bool support_fp64_signed_zero_inf_nan_preserve;
    bool supports_image_load_store_lod;
    bool supports_native_cube_calc;
    bool supports_trinary_minmax;
    bool supports_buffer_fp32_atomic_min_max;
    bool supports_image_fp32_atomic_min_max;
    bool supports_buffer_int64_atomics;
    bool supports_shared_int64_atomics;
    bool supports_workgroup_explicit_memory_layout;
    bool supports_amd_shader_explicit_vertex_parameter;
    bool supports_fragment_shader_barycentric;
    bool supports_shader_subgroup_clock;
    bool has_broken_spirv_clamp;
    bool lower_left_origin_mode;
    bool needs_manual_interpolation;
    /* A flat input is read as one, not at its first vertex, though the host could do that too */
    bool prefers_flat_inputs;
    bool needs_lds_barriers;
    bool needs_buffer_offsets;
    bool needs_unorm_fixup;
    bool needs_clip_distance_emulation;
    bool supports_shader_stencil_export;
    bool fast_shader_math;
    /* A vertex's and an instance's number count from the draw's own first, and the shader is
     * not told what that is (Direct3D 12): it is in a buffer (GCN_BUFFER_DRAW_START) */
    bool numbers_from_draw_start;
} shader_profile_t;

#ifdef __cplusplus
namespace Shader {
using Profile = shader_profile_t;
}
#endif

#endif /* SHADPS4_SHADER_RECOMPILER_PROFILE_H */
