// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "common/assert.h"
#include "shader_recompiler/backend/spirv/emit_spirv_instructions.h"
#include "shader_recompiler/backend/spirv/spirv_emit_context.h"
#include "shader_recompiler/ir/attribute.h"
#include "shader_recompiler/ir/microinstruction.h"
#include "shader_recompiler/ir/patch.h"
#include "shader_recompiler/runtime_info.h"

namespace Shader::Backend::SPIRV {

/// An output attribute's component type, and whether it is an integer one
struct AttrComponent {
    Id type;
    bool is_integer;
};

static AttrComponent OutputAttrComponentType(EmitContext& ctx, IR::Attribute attr) {
    if (IR::IsParam(attr)) {
        const u32 index{u32(attr) - u32(IR::Attribute::Param0)};
        const Shader::Backend::SPIRV::EmitContext::SpirvAttribute& info{ctx.output_params[index]};
        return {info.component_type, info.is_integer};
    }
    if (IR::IsMrt(attr)) {
        const u32 index{u32(attr) - u32(IR::Attribute::RenderTarget0)};
        const Shader::Backend::SPIRV::EmitContext::SpirvAttribute& info{ctx.frag_outputs[index]};
        return {info.component_type, info.is_integer};
    }
    switch (attr) {
    case IR::Attribute::Position0:
    case IR::Attribute::ClipDistance:
    case IR::Attribute::CullDistance:
    case IR::Attribute::Depth:
    case IR::Attribute::PointSize:
        return {ctx.F32[1], false};
    case IR::Attribute::RenderTargetIndex:
    case IR::Attribute::ViewportIndex:
    case IR::Attribute::SampleMask:
        return {ctx.U32[1], true};
    case IR::Attribute::StencilRef:
        return {ctx.S32[1], true};
    default:
        UNREACHABLE_MSG("Write attribute %s", Shader::IR::NameOf(attr).c_str());
    }
}

Id EmitGetAttribute(EmitContext& ctx, IR::Attribute attr, Imm32 comp_imm, Imm32 index_imm) {
    u32 comp = comp_imm;
    u32 index = index_imm;
    if (IR::IsParam(attr)) {
        const u32 param_index{u32(attr) - u32(IR::Attribute::Param0)};
        const Shader::Backend::SPIRV::EmitContext::SpirvAttribute& param{
            ctx.input_params[param_index]};
        const Id value = [&] {
            if (param.is_array) {
                ASSERT(param.num_components > 1);
                if (param.is_loaded) {
                    return spv_OpCompositeExtract1(&ctx.m, param.component_type,
                                                   param.id_array[index], u32(comp));
                } else {
                    return spv_OpLoad(&ctx.m, param.component_type,
                                      spv_OpAccessChain2(&ctx.m, param.pointer_type, param.id,
                                                         ctx.ConstU32(index), ctx.ConstU32(comp)));
                }
            } else {
                ASSERT(!param.is_loaded);
                if (param.num_components > 1) {
                    return spv_OpLoad(&ctx.m, param.component_type,
                                      spv_OpAccessChain1(&ctx.m, param.pointer_type, param.id,
                                                         ctx.ConstU32(comp)));
                } else {
                    return spv_OpLoad(&ctx.m, param.component_type, param.id);
                }
            }
        }();
        return param.is_integer ? spv_OpBitcast(&ctx.m, ctx.F32[1], value) : value;
    }
    if (IR::IsBarycentricCoord(attr) && attr != IR::Attribute::BaryCoordPullModel &&
        ctx.profile.supports_fragment_shader_barycentric) {
        ++comp;
    }
    switch (attr) {
    case IR::Attribute::Position0:
        ASSERT(ctx.sw_stage == SwStage::Geometry);
        return spv_OpLoad(&ctx.m, ctx.F32[1],
                          spv_OpAccessChain3(&ctx.m, ctx.input_f32, ctx.gl_in, ctx.ConstU32(index),
                                             ctx.ConstU32(0U), ctx.ConstU32(comp)));
    case IR::Attribute::FragCoord:
        return spv_OpLoad(
            &ctx.m, ctx.F32[1],
            spv_OpAccessChain1(&ctx.m, ctx.input_f32, ctx.frag_coord, ctx.ConstU32(comp)));
    case IR::Attribute::TessellationEvaluationPointU:
        return spv_OpLoad(
            &ctx.m, ctx.F32[1],
            spv_OpAccessChain1(&ctx.m, ctx.input_f32, ctx.tess_coord, ctx.u32_zero_value));
    case IR::Attribute::TessellationEvaluationPointV:
        return spv_OpLoad(
            &ctx.m, ctx.F32[1],
            spv_OpAccessChain1(&ctx.m, ctx.input_f32, ctx.tess_coord, ctx.ConstU32(1U)));
    case IR::Attribute::BaryCoordSmooth:
        if (ctx.profile.supports_amd_shader_explicit_vertex_parameter) {
            return spv_OpLoad(&ctx.m, ctx.F32[1],
                              spv_OpAccessChain1(&ctx.m, ctx.input_f32, ctx.bary_coord_smooth,
                                                 ctx.ConstU32(comp)));
        } else {
            return spv_OpCompositeExtract1(
                &ctx.m, ctx.F32[1], spv_OpLoad(&ctx.m, ctx.F32[3], ctx.bary_coord), u32(comp));
        }
    case IR::Attribute::BaryCoordSmoothCentroid:
        if (ctx.profile.supports_amd_shader_explicit_vertex_parameter) {
            return spv_OpLoad(&ctx.m, ctx.F32[1],
                              spv_OpAccessChain1(&ctx.m, ctx.input_f32,
                                                 ctx.bary_coord_smooth_centroid,
                                                 ctx.ConstU32(comp)));
        } else {
            return spv_OpCompositeExtract1(
                &ctx.m, ctx.F32[1], spv_OpInterpolateAtCentroid(&ctx.m, ctx.F32[3], ctx.bary_coord),
                u32(comp));
        }
    case IR::Attribute::BaryCoordSmoothSample:
        if (ctx.profile.supports_amd_shader_explicit_vertex_parameter) {
            return spv_OpLoad(&ctx.m, ctx.F32[1],
                              spv_OpAccessChain1(&ctx.m, ctx.input_f32,
                                                 ctx.bary_coord_smooth_sample, ctx.ConstU32(comp)));
        } else {
            return spv_OpCompositeExtract1(
                &ctx.m, ctx.F32[1],
                spv_OpInterpolateAtSample(&ctx.m, ctx.F32[3], ctx.bary_coord,
                                          spv_OpLoad(&ctx.m, ctx.U32[1], ctx.sample_index)),
                u32(comp));
        }
    case IR::Attribute::BaryCoordNoPersp:
        return spv_OpLoad(
            &ctx.m, ctx.F32[1],
            spv_OpAccessChain1(&ctx.m, ctx.input_f32, ctx.bary_coord_nopersp, ctx.ConstU32(comp)));
    case IR::Attribute::BaryCoordNoPerspSample:
        return spv_OpLoad(&ctx.m, ctx.F32[1],
                          spv_OpAccessChain1(&ctx.m, ctx.input_f32, ctx.bary_coord_nopersp_sample,
                                             ctx.ConstU32(comp)));
    case IR::Attribute::BaryCoordPullModel: {
        ASSERT_MSG(comp < 3, "Invalid BaryCoordPullModel component %u", comp);

        if (ctx.profile.supports_amd_shader_explicit_vertex_parameter) {
            return spv_OpLoad(&ctx.m, ctx.F32[1],
                              spv_OpAccessChain1(&ctx.m, ctx.input_f32, ctx.bary_coord_pull_model,
                                                 ctx.ConstU32(comp)));
        }

        // FragCoord.w is reciprocal clip W at the fragment center. Perspective barycentrics
        // are (I/W)/(1/W) and (J/W)/(1/W), so multiplying by FragCoord.w recovers the
        // pull-model values expected by the guest.
        const Id inv_w =
            spv_OpLoad(&ctx.m, ctx.F32[1],
                       spv_OpAccessChain1(&ctx.m, ctx.input_f32, ctx.frag_coord, ctx.ConstU32(3U)));
        if (comp == 2) {
            return inv_w;
        }
        const Id ij = spv_OpCompositeExtract1(
            &ctx.m, ctx.F32[1], spv_OpLoad(&ctx.m, ctx.F32[3], ctx.bary_coord), u32(comp + 1));
        return spv_OpFMul(&ctx.m, ctx.F32[1], ij, inv_w);
    }
    default:
        UNREACHABLE_MSG("Read attribute %s", Shader::IR::NameOf(attr).c_str());
    }
}

Id EmitGetAttributeU1(EmitContext& ctx, IR::Attribute attr, Imm32 comp_imm) {
    u32 comp = comp_imm;
    ASSERT(comp == 0);
    switch (attr) {
    case IR::Attribute::IsFrontFace:
        return spv_OpLoad(&ctx.m, ctx.U1[1], ctx.front_facing);
    case IR::Attribute::IsHelperInvocation:
        return spv_OpLoad(&ctx.m, ctx.U1[1], ctx.helper_invocation);
    default:
        UNREACHABLE_MSG("Unsupported U1 attribute %s", Shader::IR::NameOf(attr).c_str());
    }
}

Id EmitGetAttributeU32(EmitContext& ctx, IR::Attribute attr, Imm32 comp_imm) {
    u32 comp = comp_imm;
    switch (attr) {
    case IR::Attribute::VertexId:
        return spv_OpLoad(&ctx.m, ctx.U32[1], ctx.vertex_index);
    case IR::Attribute::InstanceId:
        return spv_OpLoad(&ctx.m, ctx.U32[1], ctx.instance_id);
    case IR::Attribute::BaseVertex:
        return spv_OpLoad(&ctx.m, ctx.U32[1], ctx.base_vertex);
    case IR::Attribute::BaseInstance:
        return spv_OpLoad(&ctx.m, ctx.U32[1], ctx.base_instance);
    case IR::Attribute::WorkgroupIndex:
        return ctx.workgroup_index_id;
    case IR::Attribute::WorkgroupId:
        return spv_OpCompositeExtract1(&ctx.m, ctx.U32[1],
                                       spv_OpLoad(&ctx.m, ctx.U32[3], ctx.workgroup_id), u32(comp));
    case IR::Attribute::LocalInvocationId:
        return spv_OpCompositeExtract1(
            &ctx.m, ctx.U32[1], spv_OpLoad(&ctx.m, ctx.U32[3], ctx.local_invocation_id), u32(comp));
    case IR::Attribute::LocalInvocationIndex:
        return spv_OpLoad(&ctx.m, ctx.U32[1], ctx.local_invocation_index);
    case IR::Attribute::SampleIndex:
        return spv_OpLoad(&ctx.m, ctx.U32[1], ctx.sample_index);
    case IR::Attribute::SampleMask:
        return spv_OpLoad(
            &ctx.m, ctx.U32[1],
            spv_OpAccessChain1(&ctx.m, ctx.input_u32, ctx.sample_mask_in, ctx.u32_zero_value));
    case IR::Attribute::RenderTargetIndex:
        return spv_OpLoad(&ctx.m, ctx.U32[1], ctx.output_layer);
    case IR::Attribute::PrimitiveId:
        return spv_OpLoad(&ctx.m, ctx.U32[1], ctx.primitive_id);
    case IR::Attribute::InvocationId:
        ASSERT(ctx.info.sw_stage == SwStage::Geometry ||
               ctx.info.sw_stage == SwStage::TessellationControl);
        return spv_OpLoad(&ctx.m, ctx.U32[1], ctx.invocation_id);
    case IR::Attribute::SubgroupLtMask:
        return spv_OpLoad(
            &ctx.m, ctx.U32[1],
            spv_OpAccessChain1(&ctx.m, ctx.input_u32, ctx.subgroup_lt_mask, ctx.ConstU32(comp)));
    case IR::Attribute::PatchVertices:
        ASSERT(ctx.info.sw_stage == SwStage::TessellationControl);
        return spv_OpLoad(&ctx.m, ctx.U32[1], ctx.patch_vertices);
    case IR::Attribute::PackedHullInvocationInfo: {
        ASSERT(ctx.info.sw_stage == SwStage::TessellationControl);
        // [0:8]: patch id within VGT
        // [8:12]: output control point id
        // But 0:8 should be treated as 0 for attribute addressing purposes
        if (ctx.runtime_info.sw.tcs.IsPassthrough()) {
            // Gcn shader would run with 1 thread, but we need to run a thread for
            // each output control point.
            // If Gcn shader uses this value, we should make sure all threads in the
            // Vulkan shader use 0
            return ctx.u32_zero_value;
        } else {
            const Id invocation_id = spv_OpLoad(&ctx.m, ctx.U32[1], ctx.invocation_id);
            return spv_OpShiftLeftLogical(&ctx.m, ctx.U32[1], invocation_id, ctx.ConstU32(8u));
        }
    }
    default:
        UNREACHABLE_MSG("Read U32 attribute %s", Shader::IR::NameOf(attr).c_str());
    }
}

/// Stores @value at @pointer, an output of @attr, cast to the output's integer type if it has one
static void StoreOutput(EmitContext& ctx, IR::Attribute attr, Id value, Id pointer) {
    const AttrComponent component = OutputAttrComponentType(ctx, attr);
    if (component.is_integer) {
        spv_OpStore(&ctx.m, pointer, spv_OpBitcast(&ctx.m, component.type, value));
    } else {
        spv_OpStore(&ctx.m, pointer, value);
    }
}

void EmitSetAttribute(EmitContext& ctx, IR::Attribute attr, Id value, Imm32 element_imm) {
    u32 element = element_imm;
    if (IR::IsParam(attr)) {
        const u32 attr_index{u32(attr) - u32(IR::Attribute::Param0)};
        if (ctx.hw_stage == HwStage::Local) {
            const uint32_t component_ptr =
                spv_TypePointer(&ctx.m, u32(SpvStorageClassOutput), ctx.F32[1]);
            return StoreOutput(ctx, attr, value,
                               spv_OpAccessChain2(&ctx.m, component_ptr, ctx.output_attr_array,
                                                  ctx.ConstU32(attr_index), ctx.ConstU32(element)));
        } else {
            const Shader::Backend::SPIRV::EmitContext::SpirvAttribute& info{
                ctx.output_params[attr_index]};
            ASSERT(info.num_components > 0);
            if (info.num_components == 1) {
                return StoreOutput(ctx, attr, value, info.id);
            } else {
                return StoreOutput(
                    ctx, attr, value,
                    spv_OpAccessChain1(&ctx.m, info.pointer_type, info.id, ctx.ConstU32(element)));
            }
        }
    }
    if (IR::IsMrt(attr)) {
        const u32 index{u32(attr) - u32(IR::Attribute::RenderTarget0)};
        const Shader::Backend::SPIRV::EmitContext::SpirvAttribute& info{ctx.frag_outputs[index]};
        if (element < 3 && ctx.runtime_info.hw.fs.color_buffers[index].blend_self_scale) {
            // Emulates GCN's factor-scaled min/max blend: min/max(src*src, dst*dst).
            value = spv_OpFMul(&ctx.m, ctx.F32[1], value, value);
        }
        if (info.num_components == 1) {
            return StoreOutput(ctx, attr, value, info.id);
        } else {
            return StoreOutput(
                ctx, attr, value,
                spv_OpAccessChain1(&ctx.m, info.pointer_type, info.id, ctx.ConstU32(element)));
        }
    }
    switch (attr) {
    case IR::Attribute::Position0:
        return StoreOutput(
            ctx, attr, value,
            spv_OpAccessChain1(&ctx.m, ctx.output_f32, ctx.output_position, ctx.ConstU32(element)));
    case IR::Attribute::ClipDistance:
        return StoreOutput(
            ctx, attr, value,
            spv_OpAccessChain1(&ctx.m, ctx.output_f32, ctx.clip_distances, ctx.ConstU32(element)));
    case IR::Attribute::CullDistance:
        return StoreOutput(
            ctx, attr, value,
            spv_OpAccessChain1(&ctx.m, ctx.output_f32, ctx.cull_distances, ctx.ConstU32(element)));
    case IR::Attribute::PointSize:
        return StoreOutput(ctx, attr, value, ctx.output_point_size);
    case IR::Attribute::RenderTargetIndex:
        return StoreOutput(ctx, attr, value, ctx.output_layer);
    case IR::Attribute::ViewportIndex:
        return StoreOutput(ctx, attr, value, ctx.output_viewport_index);
    case IR::Attribute::Depth:
        return StoreOutput(ctx, attr, value, ctx.frag_depth);
    case IR::Attribute::SampleMask:
        return StoreOutput(
            ctx, attr, value,
            spv_OpAccessChain1(&ctx.m, ctx.output_u32, ctx.sample_mask, ctx.u32_zero_value));
    case IR::Attribute::StencilRef:
        if (ctx.profile.supports_shader_stencil_export) {
            return StoreOutput(ctx, attr, value, ctx.stencil_ref);
        }
        return;
    default:
        UNREACHABLE_MSG("Write attribute %s", Shader::IR::NameOf(attr).c_str());
    }
}

Id EmitGetTessGenericAttribute(EmitContext& ctx, Id vertex_index, Id attr_index, Id comp_index) {
    const uint32_t attr_comp_ptr = spv_TypePointer(&ctx.m, u32(SpvStorageClassInput), ctx.F32[1]);
    return spv_OpLoad(&ctx.m, ctx.F32[1],
                      spv_OpAccessChain3(&ctx.m, attr_comp_ptr, ctx.input_attr_array, vertex_index,
                                         attr_index, comp_index));
}

Id EmitReadTcsGenericOuputAttribute(EmitContext& ctx, Id vertex_index, Id attr_index,
                                    Id comp_index) {
    const uint32_t attr_comp_ptr = spv_TypePointer(&ctx.m, u32(SpvStorageClassOutput), ctx.F32[1]);
    return spv_OpLoad(&ctx.m, ctx.F32[1],
                      spv_OpAccessChain3(&ctx.m, attr_comp_ptr, ctx.output_attr_array, vertex_index,
                                         attr_index, comp_index));
}

void EmitSetTcsGenericAttribute(EmitContext& ctx, Id value, Id attr_index, Id comp_index) {
    // Implied vertex index is invocation_id
    const uint32_t component_ptr = spv_TypePointer(&ctx.m, u32(SpvStorageClassOutput), ctx.F32[1]);
    Id pointer = spv_OpAccessChain3(&ctx.m, component_ptr, ctx.output_attr_array,
                                    spv_OpLoad(&ctx.m, ctx.U32[1], ctx.invocation_id), attr_index,
                                    comp_index);
    spv_OpStore(&ctx.m, pointer, value);
}

Id EmitGetPatch(EmitContext& ctx, IR::Patch patch) {
    const u32 index{IR::GenericPatchIndex(patch)};
    const Id element{ctx.ConstU32(IR::GenericPatchElement(patch))};
    const Id type{ctx.sw_stage == SwStage::TessellationControl ? ctx.output_f32 : ctx.input_f32};
    const Id pointer{spv_OpAccessChain1(&ctx.m, type, ctx.patches[index], element)};
    return spv_OpLoad(&ctx.m, ctx.F32[1], pointer);
}

void EmitSetPatch(EmitContext& ctx, IR::Patch patch, Id value) {
    const Id pointer{[&] {
        if (IR::IsGeneric(patch)) {
            const u32 index{IR::GenericPatchIndex(patch)};
            const Id element{ctx.ConstU32(IR::GenericPatchElement(patch))};
            return spv_OpAccessChain1(&ctx.m, ctx.output_f32, ctx.patches[index], element);
        }
        switch (patch) {
        case IR::Patch::TessellationLodLeft:
        case IR::Patch::TessellationLodRight:
        case IR::Patch::TessellationLodTop:
        case IR::Patch::TessellationLodBottom: {
            const u32 index{static_cast<u32>(patch) - u32(IR::Patch::TessellationLodLeft)};
            const Id index_id{ctx.ConstU32(index)};
            return spv_OpAccessChain1(&ctx.m, ctx.output_f32, ctx.output_tess_level_outer,
                                      index_id);
        }
        case IR::Patch::TessellationLodInteriorU:
            return spv_OpAccessChain1(&ctx.m, ctx.output_f32, ctx.output_tess_level_inner,
                                      ctx.u32_zero_value);
        case IR::Patch::TessellationLodInteriorV:
            return spv_OpAccessChain1(&ctx.m, ctx.output_f32, ctx.output_tess_level_inner,
                                      ctx.ConstU32(1u));
        default:
            UNREACHABLE_MSG("Patch %u", u32(patch));
        }
    }()};
    spv_OpStore(&ctx.m, pointer, value);
}

} // namespace Shader::Backend::SPIRV
