// SPDX-FileCopyrightText: Copyright 2025 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <cstring>
#include "video_core/amdgpu/liverpool_values.h"
#include "video_core/amdgpu/registers.h"
#include "video_core/amdgpu/regs.h"
#include "video_core/amdgpu/resource.h"
#include "video_core/amdgpu/viewports.h"

namespace AmdGpu {

// The following values are taken from fpPS4:
// https://github.com/red-prig/fpPS4/blob/436b43064be4c78229500f3d3c054fc76639247d/chip/pm4_pfp.pas#L410
static constexpr u32 REG_ARRAY_DEFAULT[] = {
    0x00000000u, 0x80000000u, 0x40004000u, 0xdeadbeefu, 0x00000000u, 0x40004000u, 0x00000000u,
    0x40004000u, 0x00000000u, 0x40004000u, 0x00000000u, 0x40004000u, 0xaa99aaaau, 0x00000000u,
    0xdeadbeefu, 0xdeadbeefu, 0x80000000u, 0x40004000u, 0x00000000u, 0x00000000u, 0x80000000u,
    0x40004000u, 0x80000000u, 0x40004000u, 0x80000000u, 0x40004000u, 0x80000000u, 0x40004000u,
    0x80000000u, 0x40004000u, 0x80000000u, 0x40004000u, 0x80000000u, 0x40004000u, 0x80000000u,
    0x40004000u, 0x80000000u, 0x40004000u, 0x80000000u, 0x40004000u, 0x80000000u, 0x40004000u,
    0x80000000u, 0x40004000u, 0x80000000u, 0x40004000u, 0x80000000u, 0x40004000u, 0x80000000u,
    0x40004000u, 0x80000000u, 0x40004000u, 0x00000000u, 0x3f800000u, 0x00000000u, 0x3f800000u,
    0x00000000u, 0x3f800000u, 0x00000000u, 0x3f800000u, 0x00000000u, 0x3f800000u, 0x00000000u,
    0x3f800000u, 0x00000000u, 0x3f800000u, 0x00000000u, 0x3f800000u, 0x00000000u, 0x3f800000u,
    0x00000000u, 0x3f800000u, 0x00000000u, 0x3f800000u, 0x00000000u, 0x3f800000u, 0x00000000u,
    0x3f800000u, 0x00000000u, 0x3f800000u, 0x00000000u, 0x3f800000u, 0x00000000u, 0x3f800000u,
    0x2a00161au,
};

void Regs::SetDefaults() {
    memset(reg_array, 0, sizeof(reg_array));

    memcpy(&reg_array[ContextRegWordOffset + 0x80], REG_ARRAY_DEFAULT, sizeof(REG_ARRAY_DEFAULT));

    // Individual context regs values
    reg_array[ContextRegWordOffset + 0x000d] = 0x40004000u;
    reg_array[ContextRegWordOffset + 0x01b6] = 0x00000002u;
    reg_array[ContextRegWordOffset + 0x0204] = 0x00090000u;
    reg_array[ContextRegWordOffset + 0x0205] = 0x00000004u;
    reg_array[ContextRegWordOffset + 0x0295] = 0x00000100u;
    reg_array[ContextRegWordOffset + 0x0296] = 0x00000080u;
    reg_array[ContextRegWordOffset + 0x0297] = 0x00000002u;
    reg_array[ContextRegWordOffset + 0x02aa] = 0x00001000u;
    reg_array[ContextRegWordOffset + 0x02f7] = 0x00001000u;
    reg_array[ContextRegWordOffset + 0x02f9] = 0x00000005u;
    reg_array[ContextRegWordOffset + 0x02fa] = 0x3f800000u;
    reg_array[ContextRegWordOffset + 0x02fb] = 0x3f800000u;
    reg_array[ContextRegWordOffset + 0x02fc] = 0x3f800000u;
    reg_array[ContextRegWordOffset + 0x02fd] = 0x3f800000u;
    reg_array[ContextRegWordOffset + 0x0316] = 0x0000000eu;
    reg_array[ContextRegWordOffset + 0x0317] = 0x00000010u;
}

#define GFX6_3D_REG_INDEX(field_name) (offsetof(AmdGpu::Regs, field_name) / sizeof(u32))

static_assert(GFX6_3D_REG_INDEX(ps_program) == 0x2C08);
static_assert(GFX6_3D_REG_INDEX(vs_program) == 0x2C48);
static_assert(GFX6_3D_REG_INDEX(vs_program.user_data) == 0x2C4C);
static_assert(GFX6_3D_REG_INDEX(gs_program) == 0x2C88);
static_assert(GFX6_3D_REG_INDEX(es_program) == 0x2CC8);
static_assert(GFX6_3D_REG_INDEX(hs_program) == 0x2D08);
static_assert(GFX6_3D_REG_INDEX(ls_program) == 0x2D48);
static_assert(GFX6_3D_REG_INDEX(cs_program) == 0x2E00);
static_assert(GFX6_3D_REG_INDEX(cs_program.dim_z) == 0x2E03);
static_assert(GFX6_3D_REG_INDEX(cs_program.user_data) == 0x2E40);
static_assert(GFX6_3D_REG_INDEX(depth_render_control) == 0xA000);
static_assert(GFX6_3D_REG_INDEX(depth_view) == 0xA002);
static_assert(GFX6_3D_REG_INDEX(depth_htile_data_base) == 0xA005);
static_assert(GFX6_3D_REG_INDEX(screen_scissor) == 0xA00C);
static_assert(GFX6_3D_REG_INDEX(depth_buffer.z_info) == 0xA010);
static_assert(GFX6_3D_REG_INDEX(depth_buffer.depth_slice) == 0xA017);
static_assert(GFX6_3D_REG_INDEX(ta_bc_base) == 0xA020);
static_assert(GFX6_3D_REG_INDEX(window_offset) == 0xA080);
static_assert(GFX6_3D_REG_INDEX(window_scissor) == 0xA081);
static_assert(GFX6_3D_REG_INDEX(color_target_mask) == 0xA08E);
static_assert(GFX6_3D_REG_INDEX(color_shader_mask) == 0xA08F);
static_assert(GFX6_3D_REG_INDEX(generic_scissor) == 0xA090);
static_assert(GFX6_3D_REG_INDEX(viewport_scissors) == 0xA094);
static_assert(GFX6_3D_REG_INDEX(index_offset) == 0xA102);
static_assert(GFX6_3D_REG_INDEX(primitive_restart_index) == 0xA103);
static_assert(GFX6_3D_REG_INDEX(stencil_control) == 0xA10B);
static_assert(GFX6_3D_REG_INDEX(viewports) == 0xA10F);
static_assert(GFX6_3D_REG_INDEX(clip_user_data) == 0xA16F);
static_assert(GFX6_3D_REG_INDEX(ps_inputs) == 0xA191);
static_assert(GFX6_3D_REG_INDEX(vs_output_config) == 0xA1B1);
static_assert(GFX6_3D_REG_INDEX(ps_input_ena) == 0xA1B3);
static_assert(GFX6_3D_REG_INDEX(ps_input_addr) == 0xA1B4);
static_assert(GFX6_3D_REG_INDEX(shader_pos_format) == 0xA1C3);
static_assert(GFX6_3D_REG_INDEX(z_export_format) == 0xA1C4);
static_assert(GFX6_3D_REG_INDEX(color_export_format) == 0xA1C5);
static_assert(GFX6_3D_REG_INDEX(blend_control) == 0xA1E0);
static_assert(GFX6_3D_REG_INDEX(index_base_address) == 0xA1F9);
static_assert(GFX6_3D_REG_INDEX(draw_initiator) == 0xA1FC);
static_assert(GFX6_3D_REG_INDEX(depth_control) == 0xA200);
static_assert(GFX6_3D_REG_INDEX(color_control) == 0xA202);
static_assert(GFX6_3D_REG_INDEX(clipper_control) == 0xA204);
static_assert(GFX6_3D_REG_INDEX(viewport_control) == 0xA206);
static_assert(GFX6_3D_REG_INDEX(vs_output_control) == 0xA207);
static_assert(GFX6_3D_REG_INDEX(line_control) == 0xA282);
static_assert(GFX6_3D_REG_INDEX(hs_clamp) == 0xA287);
static_assert(GFX6_3D_REG_INDEX(vgt_gs_mode) == 0xA290);
static_assert(GFX6_3D_REG_INDEX(vgt_gs_onchip_control) == 0xA291);
static_assert(GFX6_3D_REG_INDEX(mode_control) == 0xA292);
static_assert(GFX6_3D_REG_INDEX(vgt_gsvs_ring_offset_1) == 0xA298);
static_assert(GFX6_3D_REG_INDEX(vgt_gsvs_ring_offset_2) == 0xA299);
static_assert(GFX6_3D_REG_INDEX(vgt_gsvs_ring_offset_3) == 0xA29A);
static_assert(GFX6_3D_REG_INDEX(vgt_gs_out_prim_type) == 0xA29B);
static_assert(GFX6_3D_REG_INDEX(index_size) == 0xA29D);
static_assert(GFX6_3D_REG_INDEX(index_buffer_type) == 0xA29F);
static_assert(GFX6_3D_REG_INDEX(enable_primitive_id) == 0xA2A1);
static_assert(GFX6_3D_REG_INDEX(enable_primitive_restart) == 0xA2A5);
static_assert(GFX6_3D_REG_INDEX(vgt_instance_step_rate_0) == 0xA2A8);
static_assert(GFX6_3D_REG_INDEX(vgt_instance_step_rate_1) == 0xA2A9);
static_assert(GFX6_3D_REG_INDEX(vgt_esgs_ring_itemsize) == 0xA2AB);
static_assert(GFX6_3D_REG_INDEX(vgt_gsvs_ring_itemsize) == 0xA2AC);
static_assert(GFX6_3D_REG_INDEX(stage_enable) == 0xA2D5);
static_assert(GFX6_3D_REG_INDEX(vgt_gs_vert_itemsize[0]) == 0xA2D7);
static_assert(GFX6_3D_REG_INDEX(tess_config) == 0xA2DB);
static_assert(GFX6_3D_REG_INDEX(db_alpha_to_mask) == 0xA2DC);
static_assert(GFX6_3D_REG_INDEX(poly_offset_db_fmt_cntl) == 0xA2DE);
static_assert(GFX6_3D_REG_INDEX(poly_offset) == 0xA2DF);
static_assert(GFX6_3D_REG_INDEX(vgt_gs_instance_cnt) == 0xA2E4);
static_assert(GFX6_3D_REG_INDEX(vgt_strmout_config) == 0xA2E5);
static_assert(GFX6_3D_REG_INDEX(vgt_strmout_buffer_config) == 0xA2E6);
static_assert(GFX6_3D_REG_INDEX(aa_config) == 0xA2F8);
static_assert(GFX6_3D_REG_INDEX(aa_sample_locs) == 0xA2FE);
static_assert(GFX6_3D_REG_INDEX(aa_mask) == 0xA30E);
static_assert(GFX6_3D_REG_INDEX(color_buffers[0].base_address) == 0xA318);
static_assert(GFX6_3D_REG_INDEX(color_buffers[0].pitch) == 0xA319);
static_assert(GFX6_3D_REG_INDEX(color_buffers[0].slice) == 0xA31A);
static_assert(GFX6_3D_REG_INDEX(color_buffers[7].base_address) == 0xA381);
static_assert(GFX6_3D_REG_INDEX(cp_strmout_cntl) == 0xC03F);
static_assert(GFX6_3D_REG_INDEX(vgt_esgs_ring_size) == 0xC240);
static_assert(GFX6_3D_REG_INDEX(vgt_gsvs_ring_size) == 0xC241);
static_assert(GFX6_3D_REG_INDEX(primitive_type) == 0xC242);
static_assert(GFX6_3D_REG_INDEX(num_instances) == 0xC24D);
static_assert(GFX6_3D_REG_INDEX(vgt_tf_memory_base) == 0xc250);

// The same for C (registers.h). Two of them are bits of a word, whose neighbours are told
static_assert(GFX6_3D_REG_INDEX(ps_program) == AMDGPU_REG_PS_PROGRAM);
static_assert(GFX6_3D_REG_INDEX(vs_program) == AMDGPU_REG_VS_PROGRAM);
static_assert(GFX6_3D_REG_INDEX(gs_program) == AMDGPU_REG_GS_PROGRAM);
static_assert(GFX6_3D_REG_INDEX(es_program) == AMDGPU_REG_ES_PROGRAM);
static_assert(GFX6_3D_REG_INDEX(hs_program) == AMDGPU_REG_HS_PROGRAM);
static_assert(GFX6_3D_REG_INDEX(ls_program) == AMDGPU_REG_LS_PROGRAM);
static_assert(GFX6_3D_REG_INDEX(viewports) == AMDGPU_REG_VIEWPORTS);
static_assert(GFX6_3D_REG_INDEX(ps_inputs) == AMDGPU_REG_PS_INPUTS);
static_assert(GFX6_3D_REG_INDEX(ps_input_ena) == AMDGPU_REG_PS_INPUT_ENA);
static_assert(GFX6_3D_REG_INDEX(ps_input_addr) == AMDGPU_REG_PS_INPUT_ADDR);
static_assert(GFX6_3D_REG_INDEX(barycentric_control) == AMDGPU_REG_BARYCENTRIC_CONTROL);
static_assert(GFX6_3D_REG_INDEX(z_export_format) == AMDGPU_REG_Z_EXPORT_FORMAT);
static_assert(GFX6_3D_REG_INDEX(blend_control) == AMDGPU_REG_BLEND_CONTROL);
static_assert(GFX6_3D_REG_INDEX(depth_shader_control) == AMDGPU_REG_DEPTH_SHADER_CONTROL);
static_assert(GFX6_3D_REG_INDEX(clipper_control) == AMDGPU_REG_CLIPPER_CONTROL);
static_assert(GFX6_3D_REG_INDEX(viewport_control) == AMDGPU_REG_VIEWPORT_CONTROL);
static_assert(GFX6_3D_REG_INDEX(vs_output_control) == AMDGPU_REG_VS_OUTPUT_CONTROL);
static_assert(GFX6_3D_REG_INDEX(vgt_gs_mode) == AMDGPU_REG_GS_MODE);
static_assert(GFX6_3D_REG_INDEX(vgt_gs_out_prim_type) == AMDGPU_REG_GS_OUT_PRIMITIVE);
static_assert(GFX6_3D_REG_INDEX(vgt_instance_step_rate_0) == AMDGPU_REG_INSTANCE_STEP_RATE_0);
static_assert(GFX6_3D_REG_INDEX(vgt_instance_step_rate_1) == AMDGPU_REG_INSTANCE_STEP_RATE_1);
static_assert(GFX6_3D_REG_INDEX(vgt_esgs_ring_itemsize) == AMDGPU_REG_ESGS_RING_ITEMSIZE);
static_assert(GFX6_3D_REG_INDEX(stage_enable) == AMDGPU_REG_STAGE_ENABLE);
static_assert(GFX6_3D_REG_INDEX(ls_hs_config) == AMDGPU_REG_LS_HS_CONFIG);
static_assert(GFX6_3D_REG_INDEX(vgt_gs_vert_itemsize) == AMDGPU_REG_GS_VERT_ITEMSIZE);
static_assert(GFX6_3D_REG_INDEX(tess_config) == AMDGPU_REG_TESS_CONFIG);
static_assert(GFX6_3D_REG_INDEX(vgt_gs_instance_cnt) == AMDGPU_REG_GS_INSTANCE_COUNT);
static_assert(GFX6_3D_REG_INDEX(aa_config) == AMDGPU_REG_AA_CONFIG);
static_assert(GFX6_3D_REG_INDEX(primitive_type) == AMDGPU_REG_PRIMITIVE_TYPE);
static_assert(GFX6_3D_REG_INDEX(depth_render_override) == AMDGPU_REG_DEPTH_RENDER_OVERRIDE);
static_assert(GFX6_3D_REG_INDEX(depth_buffer) == AMDGPU_REG_DEPTH_BUFFER);
static_assert(GFX6_3D_REG_INDEX(color_target_mask) == AMDGPU_REG_COLOR_TARGET_MASK);
static_assert(GFX6_3D_REG_INDEX(color_shader_mask) == AMDGPU_REG_COLOR_SHADER_MASK);
static_assert(GFX6_3D_REG_INDEX(color_export_format) == AMDGPU_REG_COLOR_EXPORT_FORMAT);
static_assert(GFX6_3D_REG_INDEX(color_control) == AMDGPU_REG_COLOR_CONTROL);
static_assert(GFX6_3D_REG_INDEX(polygon_control) == AMDGPU_REG_POLYGON_CONTROL);
static_assert(GFX6_3D_REG_INDEX(db_alpha_to_mask) == AMDGPU_REG_ALPHA_TO_MASK);
static_assert(GFX6_3D_REG_INDEX(aa_sample_locs) == AMDGPU_REG_AA_SAMPLE_LOCS);
static_assert(GFX6_3D_REG_INDEX(aa_mask) == AMDGPU_REG_AA_MASK);
static_assert(GFX6_3D_REG_INDEX(vgt_esgs_ring_size) == AMDGPU_REG_ESGS_RING_SIZE);
static_assert(GFX6_3D_REG_INDEX(cp_strmout_cntl) == AMDGPU_REG_STREAM_OUT_CONTROL);
static_assert(GFX6_3D_REG_INDEX(vgt_gsvs_ring_size) == AMDGPU_REG_GSVS_RING_SIZE);
static_assert(GFX6_3D_REG_INDEX(vgt_instance_step_rate_1) == AMDGPU_REG_INSTANCE_STEP_RATE_1);
static_assert(GFX6_3D_REG_INDEX(db_eqaa) == AMDGPU_REG_DB_EQAA);
static_assert(GFX6_3D_REG_INDEX(color_buffers) == AMDGPU_REG_COLOR_BUFFERS);
static_assert(GFX6_3D_REG_INDEX(depth_render_control) == AMDGPU_REG_DEPTH_RENDER_CONTROL);
static_assert(GFX6_3D_REG_INDEX(depth_view) == AMDGPU_REG_DEPTH_VIEW);
static_assert(GFX6_3D_REG_INDEX(depth_htile_data_base) == AMDGPU_REG_DEPTH_HTILE);
static_assert(GFX6_3D_REG_INDEX(depth_bounds_min) == AMDGPU_REG_DEPTH_BOUNDS);
static_assert(GFX6_3D_REG_INDEX(stencil_clear) == AMDGPU_REG_STENCIL_CLEAR);
static_assert(GFX6_3D_REG_INDEX(depth_clear) == AMDGPU_REG_DEPTH_CLEAR);
static_assert(GFX6_3D_REG_INDEX(screen_scissor) == AMDGPU_REG_SCREEN_SCISSOR);
static_assert(GFX6_3D_REG_INDEX(ta_bc_base) == AMDGPU_REG_BORDER_COLORS);
static_assert(GFX6_3D_REG_INDEX(window_offset) == AMDGPU_REG_WINDOW_OFFSET);
static_assert(GFX6_3D_REG_INDEX(window_scissor) == AMDGPU_REG_WINDOW_SCISSOR);
static_assert(GFX6_3D_REG_INDEX(generic_scissor) == AMDGPU_REG_GENERIC_SCISSOR);
static_assert(GFX6_3D_REG_INDEX(viewport_scissors) == AMDGPU_REG_VIEWPORT_SCISSORS);
static_assert(GFX6_3D_REG_INDEX(index_offset) == AMDGPU_REG_INDEX_OFFSET);
static_assert(GFX6_3D_REG_INDEX(blend_constants) == AMDGPU_REG_BLEND_CONSTANTS);
static_assert(GFX6_3D_REG_INDEX(stencil_control) == AMDGPU_REG_STENCIL_CONTROL);
static_assert(GFX6_3D_REG_INDEX(stencil_ref_front) == AMDGPU_REG_STENCIL_REF_FRONT);
static_assert(GFX6_3D_REG_INDEX(stencil_ref_back) == AMDGPU_REG_STENCIL_REF_BACK);
static_assert(GFX6_3D_REG_INDEX(clip_user_data) == AMDGPU_REG_CLIP_PLANES);
static_assert(GFX6_3D_REG_INDEX(index_base_address) == AMDGPU_REG_INDEX_BASE);
static_assert(GFX6_3D_REG_INDEX(depth_control) == AMDGPU_REG_DEPTH_CONTROL);
static_assert(GFX6_3D_REG_INDEX(mode_control) == AMDGPU_REG_MODE_CONTROL);
static_assert(GFX6_3D_REG_INDEX(max_index_size) == AMDGPU_REG_INDEX_MOST);
static_assert(GFX6_3D_REG_INDEX(draw_initiator) == AMDGPU_REG_DRAW_INITIATOR);
static_assert(offsetof(IndexBufferBase, base_addr_lo) == sizeof(u32));
static_assert(GFX6_3D_REG_INDEX(index_buffer_type) == AMDGPU_REG_INDEX_TYPE);
static_assert(GFX6_3D_REG_INDEX(enable_primitive_restart) == AMDGPU_REG_PRIMITIVE_RESTART);
static_assert(GFX6_3D_REG_INDEX(primitive_restart_index) == AMDGPU_REG_PRIMITIVE_RESTART_INDEX);
static_assert(GFX6_3D_REG_INDEX(line_control) == AMDGPU_REG_LINE_CONTROL);
static_assert(GFX6_3D_REG_INDEX(poly_offset_db_fmt_cntl) == AMDGPU_REG_POLYGON_OFFSET_FORMAT);
static_assert(GFX6_3D_REG_INDEX(poly_offset) == AMDGPU_REG_POLYGON_OFFSETS);
static_assert(GFX6_3D_REG_INDEX(num_indices) == AMDGPU_REG_INDEX_COUNT);
static_assert(GFX6_3D_REG_INDEX(num_instances) == AMDGPU_REG_INSTANCE_COUNT);
static_assert(offsetof(ComputeProgram, dim_x) / sizeof(u32) == AMDGPU_COMPUTE_GROUPS_X);
static_assert(GFX6_3D_REG_INDEX(barycentric_control) - 2 == AMDGPU_REG_NUM_INTERP);
static_assert(GFX6_3D_REG_INDEX(stage_enable) - 7 == AMDGPU_REG_GS_MAX_VERT_OUT);
static_assert(offsetof(ShaderProgram, settings) / sizeof(u32) == AMDGPU_PROGRAM_RESOURCES_1);
static_assert(offsetof(ShaderProgram, user_data) / sizeof(u32) == AMDGPU_PROGRAM_USER_DATA);
static_assert(offsetof(ComputeProgram, num_thread_x) / sizeof(u32) == AMDGPU_COMPUTE_THREADS_X);
static_assert(offsetof(ComputeProgram, settings) / sizeof(u32) == AMDGPU_COMPUTE_RESOURCES_1);
static_assert(offsetof(ComputeProgram, pad1) / sizeof(u32) == AMDGPU_COMPUTE_ADDRESS + 2);
static_assert(offsetof(ComputeProgram, user_data) / sizeof(u32) == AMDGPU_COMPUTE_USER_DATA);
static_assert(u32{ShaderStageEnable::LsHs} == AMDGPU_STAGES_LS_HS);
static_assert(u32{ShaderStageEnable::LsHsEsGs} == AMDGPU_STAGES_LS_HS_ES_GS);
static_assert(u32{ShaderStageEnable::EsGs} == AMDGPU_STAGES_ES_GS);

#undef GFX6_3D_REG_INDEX

// The registers' values as the Direct3D 12 renderer's C names them
// (renderer_d3d12/liverpool_to_d3d12.h): each held to the value it has here.
#define LIVERPOOL_SAME(c_name, value) static_assert(static_cast<u32>(value) == u32{c_name})
LIVERPOOL_SAME(LIVERPOOL_STENCIL_KEEP, StencilFunc::Keep);
LIVERPOOL_SAME(LIVERPOOL_STENCIL_ZERO, StencilFunc::Zero);
LIVERPOOL_SAME(LIVERPOOL_STENCIL_ONES, StencilFunc::Ones);
LIVERPOOL_SAME(LIVERPOOL_STENCIL_REPLACE_TEST, StencilFunc::ReplaceTest);
LIVERPOOL_SAME(LIVERPOOL_STENCIL_REPLACE_OP, StencilFunc::ReplaceOp);
LIVERPOOL_SAME(LIVERPOOL_STENCIL_ADD_CLAMP, StencilFunc::AddClamp);
LIVERPOOL_SAME(LIVERPOOL_STENCIL_SUB_CLAMP, StencilFunc::SubClamp);
LIVERPOOL_SAME(LIVERPOOL_STENCIL_INVERT, StencilFunc::Invert);
LIVERPOOL_SAME(LIVERPOOL_STENCIL_ADD_WRAP, StencilFunc::AddWrap);
LIVERPOOL_SAME(LIVERPOOL_STENCIL_SUB_WRAP, StencilFunc::SubWrap);
LIVERPOOL_SAME(LIVERPOOL_STENCIL_AND, StencilFunc::And);
LIVERPOOL_SAME(LIVERPOOL_STENCIL_OR, StencilFunc::Or);
LIVERPOOL_SAME(LIVERPOOL_STENCIL_XOR, StencilFunc::Xor);
LIVERPOOL_SAME(LIVERPOOL_STENCIL_NAND, StencilFunc::Nand);
LIVERPOOL_SAME(LIVERPOOL_STENCIL_NOR, StencilFunc::Nor);
LIVERPOOL_SAME(LIVERPOOL_STENCIL_XNOR, StencilFunc::Xnor);
LIVERPOOL_SAME(LIVERPOOL_COMPARE_NEVER, CompareFunc::Never);
LIVERPOOL_SAME(LIVERPOOL_COMPARE_LESS, CompareFunc::Less);
LIVERPOOL_SAME(LIVERPOOL_COMPARE_EQUAL, CompareFunc::Equal);
LIVERPOOL_SAME(LIVERPOOL_COMPARE_LESS_EQUAL, CompareFunc::LessEqual);
LIVERPOOL_SAME(LIVERPOOL_COMPARE_GREATER, CompareFunc::Greater);
LIVERPOOL_SAME(LIVERPOOL_COMPARE_NOT_EQUAL, CompareFunc::NotEqual);
LIVERPOOL_SAME(LIVERPOOL_COMPARE_GREATER_EQUAL, CompareFunc::GreaterEqual);
LIVERPOOL_SAME(LIVERPOOL_COMPARE_ALWAYS, CompareFunc::Always);
LIVERPOOL_SAME(LIVERPOOL_PRIMITIVE_NONE, PrimitiveType::None);
LIVERPOOL_SAME(LIVERPOOL_PRIMITIVE_POINT_LIST, PrimitiveType::PointList);
LIVERPOOL_SAME(LIVERPOOL_PRIMITIVE_LINE_LIST, PrimitiveType::LineList);
LIVERPOOL_SAME(LIVERPOOL_PRIMITIVE_LINE_STRIP, PrimitiveType::LineStrip);
LIVERPOOL_SAME(LIVERPOOL_PRIMITIVE_TRIANGLE_LIST, PrimitiveType::TriangleList);
LIVERPOOL_SAME(LIVERPOOL_PRIMITIVE_TRIANGLE_FAN, PrimitiveType::TriangleFan);
LIVERPOOL_SAME(LIVERPOOL_PRIMITIVE_TRIANGLE_STRIP, PrimitiveType::TriangleStrip);
LIVERPOOL_SAME(LIVERPOOL_PRIMITIVE_PATCH, PrimitiveType::PatchPrimitive);
LIVERPOOL_SAME(LIVERPOOL_PRIMITIVE_ADJ_LINE_LIST, PrimitiveType::AdjLineList);
LIVERPOOL_SAME(LIVERPOOL_PRIMITIVE_ADJ_LINE_STRIP, PrimitiveType::AdjLineStrip);
LIVERPOOL_SAME(LIVERPOOL_PRIMITIVE_ADJ_TRIANGLE_LIST, PrimitiveType::AdjTriangleList);
LIVERPOOL_SAME(LIVERPOOL_PRIMITIVE_ADJ_TRIANGLE_STRIP, PrimitiveType::AdjTriangleStrip);
LIVERPOOL_SAME(LIVERPOOL_PRIMITIVE_RECT_LIST, PrimitiveType::RectList);
LIVERPOOL_SAME(LIVERPOOL_PRIMITIVE_LINE_LOOP, PrimitiveType::LineLoop);
LIVERPOOL_SAME(LIVERPOOL_PRIMITIVE_QUAD_LIST, PrimitiveType::QuadList);
LIVERPOOL_SAME(LIVERPOOL_PRIMITIVE_QUAD_STRIP, PrimitiveType::QuadStrip);
LIVERPOOL_SAME(LIVERPOOL_PRIMITIVE_POLYGON, PrimitiveType::Polygon);
LIVERPOOL_SAME(LIVERPOOL_POLYGON_POINT, PolygonMode::Point);
LIVERPOOL_SAME(LIVERPOOL_POLYGON_LINE, PolygonMode::Line);
LIVERPOOL_SAME(LIVERPOOL_POLYGON_FILL, PolygonMode::Fill);
LIVERPOOL_SAME(LIVERPOOL_CULL_NONE, CullMode::None);
LIVERPOOL_SAME(LIVERPOOL_CULL_FRONT, CullMode::Front);
LIVERPOOL_SAME(LIVERPOOL_CULL_BACK, CullMode::Back);
LIVERPOOL_SAME(LIVERPOOL_CULL_FRONT_AND_BACK, CullMode::FrontAndBack);
LIVERPOOL_SAME(LIVERPOOL_FRONT_COUNTER_CLOCKWISE, FrontFace::CounterClockwise);
LIVERPOOL_SAME(LIVERPOOL_FRONT_CLOCKWISE, FrontFace::Clockwise);
LIVERPOOL_SAME(LIVERPOOL_BLEND_ZERO, BlendControl::BlendFactor::Zero);
LIVERPOOL_SAME(LIVERPOOL_BLEND_ONE, BlendControl::BlendFactor::One);
LIVERPOOL_SAME(LIVERPOOL_BLEND_SRC_COLOR, BlendControl::BlendFactor::SrcColor);
LIVERPOOL_SAME(LIVERPOOL_BLEND_ONE_MINUS_SRC_COLOR, BlendControl::BlendFactor::OneMinusSrcColor);
LIVERPOOL_SAME(LIVERPOOL_BLEND_SRC_ALPHA, BlendControl::BlendFactor::SrcAlpha);
LIVERPOOL_SAME(LIVERPOOL_BLEND_ONE_MINUS_SRC_ALPHA, BlendControl::BlendFactor::OneMinusSrcAlpha);
LIVERPOOL_SAME(LIVERPOOL_BLEND_DST_ALPHA, BlendControl::BlendFactor::DstAlpha);
LIVERPOOL_SAME(LIVERPOOL_BLEND_ONE_MINUS_DST_ALPHA, BlendControl::BlendFactor::OneMinusDstAlpha);
LIVERPOOL_SAME(LIVERPOOL_BLEND_DST_COLOR, BlendControl::BlendFactor::DstColor);
LIVERPOOL_SAME(LIVERPOOL_BLEND_ONE_MINUS_DST_COLOR, BlendControl::BlendFactor::OneMinusDstColor);
LIVERPOOL_SAME(LIVERPOOL_BLEND_SRC_ALPHA_SATURATE, BlendControl::BlendFactor::SrcAlphaSaturate);
LIVERPOOL_SAME(LIVERPOOL_BLEND_CONSTANT_COLOR, BlendControl::BlendFactor::ConstantColor);
LIVERPOOL_SAME(LIVERPOOL_BLEND_ONE_MINUS_CONSTANT_COLOR,
               BlendControl::BlendFactor::OneMinusConstantColor);
LIVERPOOL_SAME(LIVERPOOL_BLEND_SRC1_COLOR, BlendControl::BlendFactor::Src1Color);
LIVERPOOL_SAME(LIVERPOOL_BLEND_INV_SRC1_COLOR, BlendControl::BlendFactor::InvSrc1Color);
LIVERPOOL_SAME(LIVERPOOL_BLEND_SRC1_ALPHA, BlendControl::BlendFactor::Src1Alpha);
LIVERPOOL_SAME(LIVERPOOL_BLEND_INV_SRC1_ALPHA, BlendControl::BlendFactor::InvSrc1Alpha);
LIVERPOOL_SAME(LIVERPOOL_BLEND_CONSTANT_ALPHA, BlendControl::BlendFactor::ConstantAlpha);
LIVERPOOL_SAME(LIVERPOOL_BLEND_ONE_MINUS_CONSTANT_ALPHA,
               BlendControl::BlendFactor::OneMinusConstantAlpha);
LIVERPOOL_SAME(LIVERPOOL_BLEND_FUNC_ADD, BlendControl::BlendFunc::Add);
LIVERPOOL_SAME(LIVERPOOL_BLEND_FUNC_SUBTRACT, BlendControl::BlendFunc::Subtract);
LIVERPOOL_SAME(LIVERPOOL_BLEND_FUNC_MIN, BlendControl::BlendFunc::Min);
LIVERPOOL_SAME(LIVERPOOL_BLEND_FUNC_MAX, BlendControl::BlendFunc::Max);
LIVERPOOL_SAME(LIVERPOOL_BLEND_FUNC_REVERSE_SUBTRACT, BlendControl::BlendFunc::ReverseSubtract);
LIVERPOOL_SAME(LIVERPOOL_LOGIC_CLEAR, ColorControl::LogicOp::Clear);
LIVERPOOL_SAME(LIVERPOOL_LOGIC_NOR, ColorControl::LogicOp::Nor);
LIVERPOOL_SAME(LIVERPOOL_LOGIC_AND_INVERTED, ColorControl::LogicOp::AndInverted);
LIVERPOOL_SAME(LIVERPOOL_LOGIC_COPY_INVERTED, ColorControl::LogicOp::CopyInverted);
LIVERPOOL_SAME(LIVERPOOL_LOGIC_AND_REVERSE, ColorControl::LogicOp::AndReverse);
LIVERPOOL_SAME(LIVERPOOL_LOGIC_INVERT, ColorControl::LogicOp::Invert);
LIVERPOOL_SAME(LIVERPOOL_LOGIC_BRUSH_XOR, ColorControl::LogicOp::BrushXor);
LIVERPOOL_SAME(LIVERPOOL_LOGIC_XOR, ColorControl::LogicOp::Xor);
LIVERPOOL_SAME(LIVERPOOL_LOGIC_NAND, ColorControl::LogicOp::Nand);
LIVERPOOL_SAME(LIVERPOOL_LOGIC_AND, ColorControl::LogicOp::And);
LIVERPOOL_SAME(LIVERPOOL_LOGIC_EQUIV, ColorControl::LogicOp::Equiv);
LIVERPOOL_SAME(LIVERPOOL_LOGIC_NOOP, ColorControl::LogicOp::Noop);
LIVERPOOL_SAME(LIVERPOOL_LOGIC_OR_INVERTED, ColorControl::LogicOp::OrInverted);
LIVERPOOL_SAME(LIVERPOOL_LOGIC_COPY, ColorControl::LogicOp::Copy);
LIVERPOOL_SAME(LIVERPOOL_LOGIC_OR_REVERSE, ColorControl::LogicOp::OrReverse);
LIVERPOOL_SAME(LIVERPOOL_LOGIC_OR, ColorControl::LogicOp::Or);
LIVERPOOL_SAME(LIVERPOOL_LOGIC_SET, ColorControl::LogicOp::Set);
LIVERPOOL_SAME(LIVERPOOL_CLAMP_WRAP, ClampMode::Wrap);
LIVERPOOL_SAME(LIVERPOOL_CLAMP_MIRROR, ClampMode::Mirror);
LIVERPOOL_SAME(LIVERPOOL_CLAMP_LAST_TEXEL, ClampMode::ClampLastTexel);
LIVERPOOL_SAME(LIVERPOOL_CLAMP_MIRROR_ONCE_LAST_TEXEL, ClampMode::MirrorOnceLastTexel);
LIVERPOOL_SAME(LIVERPOOL_CLAMP_HALF_BORDER, ClampMode::ClampHalfBorder);
LIVERPOOL_SAME(LIVERPOOL_CLAMP_MIRROR_ONCE_HALF_BORDER, ClampMode::MirrorOnceHalfBorder);
LIVERPOOL_SAME(LIVERPOOL_CLAMP_BORDER, ClampMode::ClampBorder);
LIVERPOOL_SAME(LIVERPOOL_CLAMP_MIRROR_ONCE_BORDER, ClampMode::MirrorOnceBorder);
LIVERPOOL_SAME(LIVERPOOL_FILTER_POINT, Filter::Point);
LIVERPOOL_SAME(LIVERPOOL_FILTER_BILINEAR, Filter::Bilinear);
LIVERPOOL_SAME(LIVERPOOL_FILTER_ANISO_POINT, Filter::AnisoPoint);
LIVERPOOL_SAME(LIVERPOOL_FILTER_ANISO_LINEAR, Filter::AnisoLinear);
LIVERPOOL_SAME(LIVERPOOL_MIP_FILTER_NONE, MipFilter::None);
LIVERPOOL_SAME(LIVERPOOL_MIP_FILTER_POINT, MipFilter::Point);
LIVERPOOL_SAME(LIVERPOOL_MIP_FILTER_LINEAR, MipFilter::Linear);
LIVERPOOL_SAME(LIVERPOOL_BORDER_TRANSPARENT_BLACK, BorderColor::TransparentBlack);
LIVERPOOL_SAME(LIVERPOOL_BORDER_OPAQUE_BLACK, BorderColor::OpaqueBlack);
LIVERPOOL_SAME(LIVERPOOL_BORDER_WHITE, BorderColor::White);
LIVERPOOL_SAME(LIVERPOOL_BORDER_CUSTOM, BorderColor::Custom);
LIVERPOOL_SAME(LIVERPOOL_SWIZZLE_ZERO, CompSwizzle::Zero);
LIVERPOOL_SAME(LIVERPOOL_SWIZZLE_ONE, CompSwizzle::One);
LIVERPOOL_SAME(LIVERPOOL_SWIZZLE_RED, CompSwizzle::Red);
LIVERPOOL_SAME(LIVERPOOL_SWIZZLE_GREEN, CompSwizzle::Green);
LIVERPOOL_SAME(LIVERPOOL_SWIZZLE_BLUE, CompSwizzle::Blue);
LIVERPOOL_SAME(LIVERPOOL_SWIZZLE_ALPHA, CompSwizzle::Alpha);
LIVERPOOL_SAME(LIVERPOOL_FORMAT_INVALID, DataFormat::FormatInvalid);
LIVERPOOL_SAME(LIVERPOOL_FORMAT_8, DataFormat::Format8);
LIVERPOOL_SAME(LIVERPOOL_FORMAT_16, DataFormat::Format16);
LIVERPOOL_SAME(LIVERPOOL_FORMAT_8_8, DataFormat::Format8_8);
LIVERPOOL_SAME(LIVERPOOL_FORMAT_32, DataFormat::Format32);
LIVERPOOL_SAME(LIVERPOOL_FORMAT_16_16, DataFormat::Format16_16);
LIVERPOOL_SAME(LIVERPOOL_FORMAT_10_11_11, DataFormat::Format10_11_11);
LIVERPOOL_SAME(LIVERPOOL_FORMAT_11_11_10, DataFormat::Format11_11_10);
LIVERPOOL_SAME(LIVERPOOL_FORMAT_10_10_10_2, DataFormat::Format10_10_10_2);
LIVERPOOL_SAME(LIVERPOOL_FORMAT_2_10_10_10, DataFormat::Format2_10_10_10);
LIVERPOOL_SAME(LIVERPOOL_FORMAT_8_8_8_8, DataFormat::Format8_8_8_8);
LIVERPOOL_SAME(LIVERPOOL_FORMAT_32_32, DataFormat::Format32_32);
LIVERPOOL_SAME(LIVERPOOL_FORMAT_16_16_16_16, DataFormat::Format16_16_16_16);
LIVERPOOL_SAME(LIVERPOOL_FORMAT_32_32_32, DataFormat::Format32_32_32);
LIVERPOOL_SAME(LIVERPOOL_FORMAT_32_32_32_32, DataFormat::Format32_32_32_32);
LIVERPOOL_SAME(LIVERPOOL_FORMAT_5_6_5, DataFormat::Format5_6_5);
LIVERPOOL_SAME(LIVERPOOL_FORMAT_1_5_5_5, DataFormat::Format1_5_5_5);
LIVERPOOL_SAME(LIVERPOOL_FORMAT_5_5_5_1, DataFormat::Format5_5_5_1);
LIVERPOOL_SAME(LIVERPOOL_FORMAT_4_4_4_4, DataFormat::Format4_4_4_4);
LIVERPOOL_SAME(LIVERPOOL_FORMAT_8_24, DataFormat::Format8_24);
LIVERPOOL_SAME(LIVERPOOL_FORMAT_24_8, DataFormat::Format24_8);
LIVERPOOL_SAME(LIVERPOOL_FORMAT_X24_8_32, DataFormat::FormatX24_8_32);
LIVERPOOL_SAME(LIVERPOOL_FORMAT_5_9_9_9, DataFormat::Format5_9_9_9);
LIVERPOOL_SAME(LIVERPOOL_FORMAT_BC1, DataFormat::FormatBc1);
LIVERPOOL_SAME(LIVERPOOL_FORMAT_BC2, DataFormat::FormatBc2);
LIVERPOOL_SAME(LIVERPOOL_FORMAT_BC3, DataFormat::FormatBc3);
LIVERPOOL_SAME(LIVERPOOL_FORMAT_BC4, DataFormat::FormatBc4);
LIVERPOOL_SAME(LIVERPOOL_FORMAT_BC5, DataFormat::FormatBc5);
LIVERPOOL_SAME(LIVERPOOL_FORMAT_BC6, DataFormat::FormatBc6);
LIVERPOOL_SAME(LIVERPOOL_FORMAT_BC7, DataFormat::FormatBc7);
LIVERPOOL_SAME(LIVERPOOL_NUMBER_UNORM, NumberFormat::Unorm);
LIVERPOOL_SAME(LIVERPOOL_NUMBER_SNORM, NumberFormat::Snorm);
LIVERPOOL_SAME(LIVERPOOL_NUMBER_USCALED, NumberFormat::Uscaled);
LIVERPOOL_SAME(LIVERPOOL_NUMBER_SSCALED, NumberFormat::Sscaled);
LIVERPOOL_SAME(LIVERPOOL_NUMBER_UINT, NumberFormat::Uint);
LIVERPOOL_SAME(LIVERPOOL_NUMBER_SINT, NumberFormat::Sint);
LIVERPOOL_SAME(LIVERPOOL_NUMBER_SNORM_NZ, NumberFormat::SnormNz);
LIVERPOOL_SAME(LIVERPOOL_NUMBER_FLOAT, NumberFormat::Float);
LIVERPOOL_SAME(LIVERPOOL_NUMBER_SRGB, NumberFormat::Srgb);
LIVERPOOL_SAME(LIVERPOOL_NUMBER_UBNORM, NumberFormat::Ubnorm);
LIVERPOOL_SAME(LIVERPOOL_NUMBER_UBNORM_NZ, NumberFormat::UbnormNz);
LIVERPOOL_SAME(LIVERPOOL_NUMBER_UBINT, NumberFormat::Ubint);
LIVERPOOL_SAME(LIVERPOOL_NUMBER_UBSCALED, NumberFormat::Ubscaled);
LIVERPOOL_SAME(LIVERPOOL_Z_INVALID, DepthBuffer::ZFormat::Invalid);
LIVERPOOL_SAME(LIVERPOOL_Z_16, DepthBuffer::ZFormat::Z16);
LIVERPOOL_SAME(LIVERPOOL_Z_32_FLOAT, DepthBuffer::ZFormat::Z32Float);
LIVERPOOL_SAME(LIVERPOOL_STENCIL_FORMAT_INVALID, DepthBuffer::StencilFormat::Invalid);
LIVERPOOL_SAME(LIVERPOOL_STENCIL_FORMAT_8, DepthBuffer::StencilFormat::Stencil8);
#undef LIVERPOOL_SAME
static_assert(LIVERPOOL_FORMAT_COUNT == 64 && LIVERPOOL_NUMBER_COUNT == 16);

// amdgpu/viewports.h reads the viewports and their scissors where the register file has them
static_assert(sizeof(ViewportBounds) == AMDGPU_VIEWPORT_FLOATS * sizeof(float));
static_assert(sizeof(ViewportScissor) == AMDGPU_VIEWPORT_SCISSOR_WORDS * sizeof(u16));
static_assert(NUM_VIEWPORTS == AMDGPU_VIEWPORTS_MAX);
static_assert(offsetof(ViewportBounds, xscale) == 0 && offsetof(ViewportBounds, xoffset) == 4 &&
              offsetof(ViewportBounds, yscale) == 8 && offsetof(ViewportBounds, yoffset) == 12 &&
              offsetof(ViewportBounds, zscale) == 16 && offsetof(ViewportBounds, zoffset) == 20);

} // namespace AmdGpu
