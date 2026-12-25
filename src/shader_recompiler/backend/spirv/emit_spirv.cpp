// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <bit>
#include "common/alignment.h"
#include "common/assert.h"
#include "core/emulator_settings.h"
#include "shader_recompiler/backend/spirv/emit_spirv.h"
#include "shader_recompiler/backend/spirv/spirv_shader.h"
#include "shader_recompiler/frontend/fetch_shader.h"
#include "shader_recompiler/frontend/translate/gcn_translate.h"
#include "shader_recompiler/ir/passes/resources.h"
#include "shader_recompiler/ir/passes/stages.h"
#include "shader_recompiler/ir/program.h"
#include "shader_recompiler/runtime_info.h"

namespace Shader::Backend::SPIRV {

static_assert(u32(HwStage::Fragment) == SPIRV_HARDWARE_PIXEL &&
              u32(HwStage::Vertex) == SPIRV_HARDWARE_VERTEX &&
              u32(HwStage::Geometry) == SPIRV_HARDWARE_GEOMETRY &&
              u32(HwStage::Export) == SPIRV_HARDWARE_EXPORT &&
              u32(HwStage::Hull) == SPIRV_HARDWARE_HULL &&
              u32(HwStage::Local) == SPIRV_HARDWARE_LOCAL &&
              u32(HwStage::Compute) == SPIRV_HARDWARE_COMPUTE);
static_assert(u32(BufferType::Guest) == SPIRV_BUFFER_GUEST &&
              u32(BufferType::Flatbuf) == SPIRV_BUFFER_USER_DATA &&
              u32(BufferType::BdaPagetable) == SPIRV_BUFFER_PAGE_TABLE &&
              u32(BufferType::FaultBuffer) == SPIRV_BUFFER_FAULTS &&
              u32(BufferType::GdsBuffer) == SPIRV_BUFFER_GLOBAL_SHARE &&
              u32(BufferType::SharedMemory) == SPIRV_BUFFER_SHARED_MEMORY &&
              u32(BufferType::ClipPlanes) == SPIRV_BUFFER_CLIP_PLANES &&
              u32(BufferType::DrawStart) == SPIRV_BUFFER_DRAW_START);
static_assert(u32(AmdGpu::NumberFormat::Uint) == IR_NUMBER_UINT &&
              u32(AmdGpu::NumberFormat::Sint) == IR_NUMBER_SINT);
static_assert(IR::NumAttributes == IR_ATTRIBUTE_COUNT && IR::NumParams == SPIRV_INPUTS &&
              IR::NumRenderTargets == SPIRV_TARGETS && GCN_FETCH_ATTRIBUTES_MAX <= SPIRV_INPUTS &&
              MaxEmulatedClipDistances == SPIRV_CLIP_DISTANCES);
static_assert(PushData::BufOffsetIndex == 4 && offsetof(PushData, buf_offsets) == 16 &&
              offsetof(PushData, yoffset) == 4 && offsetof(PushData, xscale) == 8);

/// The parameters of four floats in so many bytes
static u32 ParametersIn(u32 bytes) {
    return Common::AlignUp(bytes, 16) >> 4;
}

/// The descriptors the shader's buffers and images are given, into the program's scratch memory
static void DescribeResources(spirv_shader_t& shader, const Info& info, ir_inst_pool_t* pool) {
    shader.buffer_count = static_cast<u32>(info.buffers.size());
    shader.image_count = static_cast<u32>(info.images.size());
    shader.sampler_count = static_cast<u32>(info.samplers.size());
    auto* const buffers = static_cast<spirv_buffer_use_t*>(
        ir_scratch_take_zeroed(pool, shader.buffer_count * sizeof(spirv_buffer_use_t)));
    auto* const images = static_cast<spirv_image_use_t*>(
        ir_scratch_take_zeroed(pool, shader.image_count * sizeof(spirv_image_use_t)));
    for (u32 i = 0; i < shader.buffer_count; i++) {
        const BufferResource& desc = info.buffers[i];
        buffers[i].used_types = static_cast<u32>(desc.used_types);
        buffers[i].buffer_kind = static_cast<u8>(desc.buffer_type);
        buffers[i].is_written = desc.is_written;
        // MTYPE class 3 marks guest buffers shared between invocations; shared memory lowered to
        // a storage buffer needs the same guarantee.
        buffers[i].is_coherent = desc.is_written && (desc.buffer_type == BufferType::SharedMemory ||
                                                     desc.GetSharp(info).mtype == 3);
    }
    for (u32 i = 0; i < shader.image_count; i++) {
        const ImageResource& desc = info.images[i];
        const AmdGpu::Image sharp = desc.GetSharp(info);
        images[i].view_type = static_cast<u8>(sharp.GetViewType(desc.is_array));
        images[i].data_format = static_cast<u8>(sharp.GetDataFmt());
        images[i].number_format = static_cast<u8>(sharp.GetNumberFmt());
        images[i].is_storage = desc.is_written;
        images[i].is_atomic = desc.is_atomic;
        images[i].is_raw = desc.IsRaw(sharp);
        images[i].has_level_views = desc.mip_fallback_mode == MipStorageFallbackMode::DynamicIndex;
        images[i].binding_count = static_cast<u8>(desc.NumBindings(info));
    }
    shader.buffers = buffers;
    shader.images = images;
}

static void DescribeVertexInputs(spirv_shader_t& shader, const Info& info) {
    Gcn::FetchShaderData storage;
    const Gcn::FetchShaderData* const fetch = Gcn::FindFetchShader(info, storage);
    if (!fetch) {
        return;
    }
    shader.input_count = fetch->num_attributes;
    for (u32 i = 0; i < fetch->num_attributes; i++) {
        const Gcn::VertexAttribute& attribute = fetch->Attributes()[i];
        shader.input_formats[i] = static_cast<u8>(attribute.GetSharp(info).GetNumberFmt());
        shader.is_input_by_instance[i] =
            attribute.GetStepRate() != Gcn::VertexAttribute::InstanceIdType::None;
    }
}

static void DescribePixels(spirv_shader_t& shader, const Info& info,
                           const HwFragmentRuntimeInfo& fs) {
    shader.inputs = reinterpret_cast<const uint16_t*>(fs.inputs.data());
    shader.input_qualifiers = reinterpret_cast<const uint8_t(*)[2]>(info.fs_interpolation.data());
    shader.input_count = fs.num_inputs;
    shader.pixel_registers = std::bit_cast<u32>(fs.addr_flags);
    shader.reads_clip_distances = fs.clip_distance_emulation;
    shader.is_tested_before = fs.depth_before_shader;
    shader.may_be_tested_before = fs.early_z;
    shader.has_dual_source = fs.dual_source_blending;
    for (u32 i = 0; i < SPIRV_TARGETS; i++) {
        shader.target_formats[i] = static_cast<u8>(fs.color_buffers[i].num_format);
        shader.squared_targets |= static_cast<u8>(fs.color_buffers[i].blend_self_scale << i);
    }
}

/// What the stages before the rasterizer hand on, and the workgroups
static void DescribeStage(spirv_shader_t& shader, const Info& info, const RuntimeInfo& runtime) {
    switch (info.sw_stage) {
    case SwStage::Vertex:
        DescribeVertexInputs(shader, info);
        if (info.hw_stage == HwStage::Local) {
            shader.vertex_outputs = ParametersIn(runtime.hw.ls.ls_stride);
        }
        break;
    case SwStage::TessellationControl: {
        const SwTessControlRuntimeInfo& tcs = runtime.sw.tcs;
        shader.vertex_inputs = ParametersIn(tcs.ls_stride);
        shader.vertex_outputs = ParametersIn(tcs.hs_output_cp_stride);
        shader.point_count = tcs.NumOutputControlPoints();
        shader.is_one_thread = tcs.IsPassthrough();
        break;
    }
    case SwStage::TessellationEval: {
        const SwTessEvalRuntimeInfo& tes = runtime.sw.tes;
        shader.vertex_inputs = ParametersIn(tes.hs_output_cp_stride);
        shader.tess_type = static_cast<u8>(tes.tess_type);
        shader.tess_partitioning = static_cast<u8>(tes.tess_partitioning);
        shader.tess_topology = static_cast<u8>(tes.tess_topology);
        break;
    }
    case SwStage::Geometry: {
        const HwGeometryRuntimeInfo& gs = runtime.hw.gs;
        shader.vertex_inputs = gs.in_vertex_data_size / 4 - 1; // The position is one of them
        shader.vertex_outputs = info.gs_num_params;
        shader.point_count = gs.output_vertices;
        shader.run_count = gs.num_invocations;
        shader.input_primitive = static_cast<u8>(gs.in_primitive);
        shader.output_primitive = static_cast<u8>(gs.out_primitive[0]);
        break;
    }
    case SwStage::Fragment:
        DescribePixels(shader, info, runtime.hw.fs);
        break;
    case SwStage::Compute: {
        const HwComputeRuntimeInfo& cs = runtime.hw.cs;
        for (u32 i = 0; i < 3; i++) {
            shader.group_size[i] = cs.workgroup_size[i];
        }
        shader.shared_bytes = cs.shared_memory_size + info.shared_memory_scratch_size;
        break;
    }
    default:
        UNREACHABLE_MSG("Stage %u", u32(info.sw_stage));
    }
    if (info.hw_stage == HwStage::Vertex) {
        const HwVertexRuntimeInfo& vs = runtime.hw.vs;
        shader.has_wide_depth = vs.emulate_depth_negative_one_to_one;
        shader.has_window_places = vs.clip_disable;
        shader.stores_positions = vs.store_positions && info.sw_stage == SwStage::Vertex;
    }
}

Common::Span<const u32> EmitSPIRV(spv_module_t& module, const Profile& profile,
                                  const RuntimeInfo& runtime_info, const IR::Program& program,
                                  Bindings& binding) {
    const Info& info = program.info;
    spirv_shader_t shader{};
    shader.shader_stage = static_cast<u32>(info.sw_stage);
    shader.hardware_stage = static_cast<u32>(info.hw_stage);
    shader.shader_hash = info.pgm_hash;
    shader.usage_bits = info.usage_bits;
    shader.shared_types = static_cast<u32>(info.shared_types);
    shader.patches_used = info.uses_patches;
    shader.reads_game_memory = info.uses_dma;
    shader.loads = info.loads.flags.data();
    shader.stores = info.stores.flags.data();
    shader.first_binding = binding.unified;
    shader.first_buffer = binding.buffer;
    shader.denorm_modes[0] = static_cast<u8>(runtime_info.props.fp_denorm_mode32);
    shader.denorm_modes[1] = static_cast<u8>(runtime_info.props.fp_denorm_mode16_64);
    shader.round_modes[0] = static_cast<u8>(runtime_info.props.fp_round_mode32);
    shader.round_modes[1] = static_cast<u8>(runtime_info.props.fp_round_mode16_64);
    ir_block_t* const* const blocks = IR::CBlocks(program.blocks);
    DescribeResources(shader, info, blocks[0]->pool);
    DescribeStage(shader, info, runtime_info);
    info.AddBindings(binding);

    const spirv_program_t code = {
        .nodes = IR::CNodes(program.syntax_list),
        .blocks = blocks,
        .node_count = static_cast<u32>(program.syntax_list.size()),
        .block_count = static_cast<u32>(program.blocks.size()),
    };
    // Debug names only for a shader that is dumped, where they are read
    module.names = emu_settings_get_dump_shaders() ? 1 : 0;
    size_t word_count = 0;
    const u32* const words = spirv_write_shader(&module, &profile, &shader, &code, &word_count);
    return {words, word_count};
}

} // namespace Shader::Backend::SPIRV
