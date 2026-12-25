// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "common/enum_names.h"
#include "common/run_once.h"

#include "common/alignment.h"
#include "common/assert.h"
#include "common/func_traits.h"
#include "core/emulator_settings.h"
#include "shader_recompiler/backend/spirv/emit_spirv.h"
#include "shader_recompiler/backend/spirv/emit_spirv_instructions.h"
#include "shader_recompiler/backend/spirv/spirv_emit_context.h"
#include "shader_recompiler/backend/spirv/spv_positions.h"
#include "shader_recompiler/ir/program.h"
#include "shader_recompiler/runtime_info.h"

namespace Shader::Backend::SPIRV {
namespace {

static constexpr u32 GetInputPrimitiveType(AmdGpu::PrimitiveType type) {
    switch (type) {
    case AmdGpu::PrimitiveType::PointList:
        return SpvExecutionModeInputPoints;
    case AmdGpu::PrimitiveType::LineList:
    case AmdGpu::PrimitiveType::LineStrip:
        return SpvExecutionModeInputLines;
    case AmdGpu::PrimitiveType::TriangleList:
    case AmdGpu::PrimitiveType::TriangleStrip:
    case AmdGpu::PrimitiveType::RectList:
        return SpvExecutionModeTriangles;
    case AmdGpu::PrimitiveType::AdjTriangleList:
        return SpvExecutionModeInputTrianglesAdjacency;
    case AmdGpu::PrimitiveType::AdjLineList:
        return SpvExecutionModeInputLinesAdjacency;
    default:
        UNREACHABLE_MSG("Unknown input primitive type %u", u32(type));
    }
}

static constexpr u32 GetOutputPrimitiveType(AmdGpu::GsOutputPrimitiveType type) {
    switch (type) {
    case AmdGpu::GsOutputPrimitiveType::PointList:
        return SpvExecutionModeOutputVertices;
    case AmdGpu::GsOutputPrimitiveType::LineStrip:
        return SpvExecutionModeOutputLineStrip;
    case AmdGpu::GsOutputPrimitiveType::TriangleStrip:
        return SpvExecutionModeOutputTriangleStrip;
    default:
        UNREACHABLE_MSG("Unknown output primitive type %u", u32(type));
    }
}

template <typename F, F func, typename... Args>
void SetDefinition(EmitContext& ctx, IR::Inst* inst, Args... args) {
    inst->SetDefinition<Id>(func(ctx, static_cast<Args&&>(args)...));
}

template <typename ArgType>
ArgType Arg(EmitContext& ctx, const IR::Value& arg) {
    if constexpr (Common::IsSame<ArgType, Id>) {
        return ctx.Def(arg);
    } else if constexpr (Common::IsSame<ArgType, const IR::Value&>) {
        return arg;
    } else if constexpr (Common::IsSame<ArgType, Imm32>) {
        return Imm32(arg.U32());
    } else if constexpr (Common::IsSame<ArgType, u32>) {
        return arg.U32();
    } else if constexpr (Common::IsSame<ArgType, u64>) {
        return arg.U64();
    } else if constexpr (Common::IsSame<ArgType, bool>) {
        return arg.U1();
    } else if constexpr (Common::IsSame<ArgType, IR::Attribute>) {
        return arg.Attribute();
    } else if constexpr (Common::IsSame<ArgType, IR::ScalarReg>) {
        return arg.ScalarReg();
    } else if constexpr (Common::IsSame<ArgType, IR::VectorReg>) {
        return arg.VectorReg();
    } else if constexpr (Common::IsSame<ArgType, const char*>) {
        return arg.StringLiteral();
    } else if constexpr (Common::IsSame<ArgType, IR::Patch>) {
        return arg.Patch();
    }
    UNREACHABLE();
}

template <typename F, F func, bool is_first_arg_inst, size_t... I>
void Invoke(EmitContext& ctx, IR::Inst* inst, Common::IndexSequence<I...>) {
    using Traits = Common::FuncTraits<F>;
    if constexpr (Common::IsSame<typename Traits::ReturnType, Id>) {
        if constexpr (is_first_arg_inst) {
            SetDefinition<F, func>(
                ctx, inst, inst,
                Arg<typename Traits::template ArgType<I + 2>>(ctx, inst->Arg(I))...);
        } else {
            SetDefinition<F, func>(
                ctx, inst, Arg<typename Traits::template ArgType<I + 1>>(ctx, inst->Arg(I))...);
        }
    } else {
        if constexpr (is_first_arg_inst) {
            func(ctx, inst, Arg<typename Traits::template ArgType<I + 2>>(ctx, inst->Arg(I))...);
        } else {
            func(ctx, Arg<typename Traits::template ArgType<I + 1>>(ctx, inst->Arg(I))...);
        }
    }
}

template <typename F, F func, size_t num_operands>
void InvokeOpcode(EmitContext& ctx, IR::Inst* inst) {
    using Traits = Common::FuncTraits<F>;
    static_assert(Traits::NUM_ARGS >= 1, "Insufficient arguments");
    if constexpr (Traits::NUM_ARGS == 1) {
        Invoke<F, func, false>(ctx, inst, Common::MakeIndexSequence<0>{});
    } else {
        using FirstArgType = typename Traits::template ArgType<1>;
        static constexpr bool is_first_arg_inst = Common::IsSame<FirstArgType, IR::Inst*>;
        using Indices = Common::MakeIndexSequence<Traits::NUM_ARGS - (is_first_arg_inst ? 2 : 1)>;
        // An instruction has the operands its opcode has, and nothing behind them
        static_assert(Traits::NUM_ARGS - (is_first_arg_inst ? 2 : 1) <= num_operands,
                      "The function takes more operands than the opcode has");
        Invoke<F, func, is_first_arg_inst>(ctx, inst, Indices{});
    }
}

/// The instructions on the shader's buffers, images, attributes and shared memory; all others are
/// spirv_write_inst's
// clang-format off
#define EMITTED_HERE(X) \
    X(ReadConst) X(ReadConstBuffer) X(SharedAtomicIAdd32) X(SharedAtomicIAdd64) \
    X(SharedAtomicISub32) X(SharedAtomicISub64) X(SharedAtomicSMin32) X(SharedAtomicSMin64) \
    X(SharedAtomicUMin32) X(SharedAtomicUMin64) X(SharedAtomicSMax32) X(SharedAtomicSMax64) \
    X(SharedAtomicUMax32) X(SharedAtomicUMax64) X(SharedAtomicInc32) X(SharedAtomicInc64) \
    X(SharedAtomicDec32) X(SharedAtomicDec64) X(SharedAtomicAnd32) X(SharedAtomicAnd64) \
    X(SharedAtomicOr32) X(SharedAtomicOr64) X(SharedAtomicXor32) X(SharedAtomicXor64) \
    X(SharedAtomicCmpSwap32) X(SharedAtomicCmpSwap64) X(GetUserData) X(GetScalarRegister) \
    X(SetScalarRegister) X(GetVectorRegister) X(SetVectorRegister) X(GetVirtualRegister) \
    X(SetVirtualRegister) X(GetGotoVariable) X(SetGotoVariable) X(GetAttribute) X(GetAttributeU1) \
    X(GetAttributeU32) X(SetAttribute) X(GetPatch) X(SetPatch) X(GetTessGenericAttribute) \
    X(SetTcsGenericAttribute) X(ReadTcsGenericOuputAttribute) X(LoadBufferU8) X(LoadBufferU16) \
    X(LoadBufferU32) X(LoadBufferU32x2) X(LoadBufferU32x3) X(LoadBufferU32x4) X(LoadBufferU64) \
    X(LoadBufferF32) X(LoadBufferF32x2) X(LoadBufferF32x3) X(LoadBufferF32x4) \
    X(LoadBufferFormatF32) X(StoreBufferU8) X(StoreBufferU16) X(StoreBufferU32) \
    X(StoreBufferU32x2) X(StoreBufferU32x3) X(StoreBufferU32x4) X(StoreBufferU64) \
    X(StoreBufferF32) X(StoreBufferF32x2) X(StoreBufferF32x3) X(StoreBufferF32x4) \
    X(StoreBufferFormatF32) X(BufferAtomicIAdd32) X(BufferAtomicIAdd64) X(BufferAtomicISub32) \
    X(BufferAtomicSMin32) X(BufferAtomicSMin64) X(BufferAtomicUMin32) X(BufferAtomicUMin64) \
    X(BufferAtomicFMin32) X(BufferAtomicSMax32) X(BufferAtomicSMax64) X(BufferAtomicUMax32) \
    X(BufferAtomicUMax64) X(BufferAtomicFMax32) X(BufferAtomicInc32) X(BufferAtomicDec32) \
    X(BufferAtomicAnd32) X(BufferAtomicOr32) X(BufferAtomicXor32) X(BufferAtomicSwap32) \
    X(BufferAtomicCmpSwap32) X(BufferAtomicFCmpSwap32) X(ImageHandle) X(ImageSampleRaw) \
    X(ImageSampleImplicitLod) X(ImageSampleExplicitLod) X(ImageSampleDrefImplicitLod) \
    X(ImageSampleDrefExplicitLod) X(ImageGather) X(ImageGatherDref) X(ImageQueryDimensions) \
    X(ImageQueryLod) X(ImageGradient) X(ImageRead) X(ImageWrite) X(ImageAtomicIAdd32) \
    X(ImageAtomicSMin32) X(ImageAtomicUMin32) X(ImageAtomicSMax32) X(ImageAtomicUMax32) \
    X(ImageAtomicFMax32) X(ImageAtomicFMin32) X(ImageAtomicInc32) X(ImageAtomicDec32) \
    X(ImageAtomicAnd32) X(ImageAtomicOr32) X(ImageAtomicXor32) X(ImageAtomicExchange32) \
    X(ImageAtomicCmpSwap32) X(CubeFaceIndex) X(CubeFaceCoordS) X(CubeFaceCoordT) \
    X(CubeFaceMajorAxis) X(DataAppend) X(DataConsume) X(Prologue) X(Epilogue)
// clang-format on

/// spirv_writer_t's write_other
void EmitInst(spirv_writer_t* writer, ir_inst_t* c_inst) {
    EmitContext& ctx = *static_cast<EmitContext*>(writer);
    IR::Inst* const inst = reinterpret_cast<IR::Inst*>(c_inst);
    switch (inst->GetOpcode()) {
#define X(name)                                                                                    \
    case IR::Opcode::name:                                                                         \
        return InvokeOpcode<decltype(&Emit##name), &Emit##name, IR::NumArgsOf(IR::Opcode::name)>(  \
            ctx, inst);
        EMITTED_HERE(X)
#undef X
    default:
        break;
    }
    UNREACHABLE_MSG("Invalid opcode %s", Shader::IR::NameOf(inst->GetOpcode()));
}

Id DefineMain(EmitContext& ctx, const IR::Program& program) {
    const Id void_function{spv_TypeFunction0(&ctx.m, ctx.void_id)};
    const Id main{
        spv_OpFunction(&ctx.m, ctx.void_id, u32(SpvFunctionControlMaskNone), void_function)};
    ctx.write_other = EmitInst;
    spirv_write_code(&ctx, IR::CNodes(program.syntax_list),
                     static_cast<u32>(program.syntax_list.size()), IR::CBlocks(program.blocks),
                     static_cast<u32>(program.blocks.size()));
    if (ctx.loop_counter != 0) {
        ctx.interfaces.push_back(ctx.loop_counter);
    }
    spv_OpFunctionEnd(&ctx.m);
    return main;
}

u32 ExecutionMode(AmdGpu::TessellationType primitive) {
    switch (primitive) {
    case AmdGpu::TessellationType::Isoline:
        return SpvExecutionModeIsolines;
    case AmdGpu::TessellationType::Triangle:
        return SpvExecutionModeTriangles;
    case AmdGpu::TessellationType::Quad:
        return SpvExecutionModeQuads;
    }
    UNREACHABLE_MSG("Tessellation primitive %s",
                    enum_name(&enum_names_AmdGpu_TessellationType, static_cast<s64>(primitive)));
}

u32 ExecutionMode(AmdGpu::TessellationPartitioning spacing) {
    switch (spacing) {
    case AmdGpu::TessellationPartitioning::Integer:
        return SpvExecutionModeSpacingEqual;
    case AmdGpu::TessellationPartitioning::FracOdd:
        return SpvExecutionModeSpacingFractionalOdd;
    case AmdGpu::TessellationPartitioning::FracEven:
        return SpvExecutionModeSpacingFractionalEven;
    case AmdGpu::TessellationPartitioning::Pow2:
        // Pow2 rounds tessellation factors to the nearest power of 2, which has no
        // direct Vulkan equivalent. SpacingEqual (integer) is the closest match.
        LOG_WARNING(Render_Vulkan, "Tessellation partitioning Pow2 has no Vulkan equivalent, "
                                   "falling back to SpacingEqual");
        return SpvExecutionModeSpacingEqual;
    default:
        break;
    }
    UNREACHABLE_MSG(
        "Tessellation spacing %s",
        enum_name(&enum_names_AmdGpu_TessellationPartitioning, static_cast<s64>(spacing)));
}

void SetupCapabilities(const Info& info, const Profile& profile, const RuntimeInfo& runtime_info,
                       EmitContext& ctx) {
    spv_AddCapability(&ctx.m, u32(SpvCapabilityImage1D));
    spv_AddCapability(&ctx.m, u32(SpvCapabilitySampled1D));
    spv_AddCapability(&ctx.m, u32(SpvCapabilityImageQuery));
    spv_AddCapability(&ctx.m, u32(SpvCapabilityInt8));
    spv_AddCapability(&ctx.m, u32(SpvCapabilityInt16));
    spv_AddCapability(&ctx.m, u32(SpvCapabilityInt64));
    spv_AddCapability(&ctx.m, u32(SpvCapabilityStorageBuffer8BitAccess));
    spv_AddCapability(&ctx.m, u32(SpvCapabilityStorageBuffer16BitAccess));
    if (info.uses_fp16) {
        spv_AddCapability(&ctx.m, u32(SpvCapabilityFloat16));
    }
    if (info.uses_fp64) {
        spv_AddCapability(&ctx.m, u32(SpvCapabilityFloat64));
    }
    if (info.has_storage_images) {
        spv_AddCapability(&ctx.m, u32(SpvCapabilityStorageImageExtendedFormats));
        spv_AddCapability(&ctx.m, u32(SpvCapabilityStorageImageReadWithoutFormat));
        spv_AddCapability(&ctx.m, u32(SpvCapabilityStorageImageWriteWithoutFormat));
        if (profile.supports_image_load_store_lod) {
            spv_AddExtension(&ctx.m, "SPV_AMD_shader_image_load_store_lod");
            spv_AddCapability(&ctx.m, u32(SpvCapabilityImageReadWriteLodAMD));
        }
    }
    if (info.has_image_gather) {
        spv_AddCapability(&ctx.m, u32(SpvCapabilityImageGatherExtended));
    }
    if (info.has_image_query) {
        spv_AddCapability(&ctx.m, u32(SpvCapabilityImageQuery));
    }
    if ((info.uses_image_atomic_float_min_max && profile.supports_image_fp32_atomic_min_max) ||
        (info.uses_buffer_atomic_float_min_max && profile.supports_buffer_fp32_atomic_min_max)) {
        spv_AddExtension(&ctx.m, "SPV_EXT_shader_atomic_float_min_max");
        spv_AddCapability(&ctx.m, u32(SpvCapabilityAtomicFloat32MinMaxEXT));
    }
    if (info.uses_lane_id) {
        spv_AddCapability(&ctx.m, u32(SpvCapabilityGroupNonUniform));
    }
    if (info.uses_group_quad) {
        spv_AddCapability(&ctx.m, u32(SpvCapabilityGroupNonUniformQuad));
    }
    if (info.uses_group_shuffle) {
        spv_AddCapability(&ctx.m, u32(SpvCapabilityGroupNonUniformShuffle));
    }
    if (info.uses_group_ballot || info.loads.GetAny(IR::Attribute::SubgroupLtMask)) {
        spv_AddCapability(&ctx.m, u32(SpvCapabilityGroupNonUniformBallot));
    }
    if (info.uses_shader_clock) {
        if (ctx.profile.supports_shader_subgroup_clock) {
            spv_AddExtension(&ctx.m, "SPV_KHR_shader_clock");
            spv_AddCapability(&ctx.m, u32(SpvCapabilityShaderClockKHR));
        } else {
            LOG_WARNING(Render_Recompiler,
                        "Shader requires support for ShaderClockKHR capability"
                        " that your Vulkan instance does not advertise. Results may vary");
        }
    }
    const Shader::SwStage stage = info.sw_stage;
    if (stage == SwStage::Vertex) {
        spv_AddExtension(&ctx.m, "SPV_KHR_shader_draw_parameters");
        spv_AddCapability(&ctx.m, u32(SpvCapabilityDrawParameters));
    }
    if (stage == SwStage::Geometry) {
        spv_AddCapability(&ctx.m, u32(SpvCapabilityGeometry));
    }
    if (info.hw_stage == HwStage::Fragment) {
        if (profile.supports_amd_shader_explicit_vertex_parameter) {
            spv_AddExtension(&ctx.m, "SPV_AMD_shader_explicit_vertex_parameter");
        } else if (profile.supports_fragment_shader_barycentric) {
            spv_AddExtension(&ctx.m, "SPV_KHR_fragment_shader_barycentric");
            spv_AddCapability(&ctx.m, u32(SpvCapabilityFragmentBarycentricKHR));
            spv_AddCapability(&ctx.m, u32(SpvCapabilityInterpolationFunction));
        }
        if (info.loads.Get(IR::Attribute::SampleIndex) ||
            runtime_info.hw.fs.addr_flags.linear_sample_ena ||
            runtime_info.hw.fs.addr_flags.persp_sample_ena ||
            (!profile.supports_amd_shader_explicit_vertex_parameter &&
             profile.supports_fragment_shader_barycentric &&
             info.loads.Get(IR::Attribute::BaryCoordSmoothSample))) {
            spv_AddCapability(&ctx.m, u32(SpvCapabilitySampleRateShading));
        }
        if (info.loads.GetAny(IR::Attribute::RenderTargetIndex)) {
            spv_AddCapability(&ctx.m, u32(SpvCapabilityGeometry));
        }
        if (info.stores.Get(IR::Attribute::StencilRef) && profile.supports_shader_stencil_export) {
            spv_AddExtension(&ctx.m, "SPV_EXT_shader_stencil_export");
            spv_AddCapability(&ctx.m, u32(SpvCapabilityStencilExportEXT));
        }
    }
    if (stage == SwStage::TessellationControl || stage == SwStage::TessellationEval) {
        spv_AddCapability(&ctx.m, u32(SpvCapabilityTessellation));
    }
    if (stage == SwStage::Vertex || stage == SwStage::TessellationControl ||
        stage == SwStage::TessellationEval) {
        if (info.stores.GetAny(IR::Attribute::RenderTargetIndex)) {
            spv_AddCapability(&ctx.m, u32(SpvCapabilityShaderLayer));
        }
        if (info.stores.GetAny(IR::Attribute::ViewportIndex)) {
            spv_AddCapability(&ctx.m, u32(SpvCapabilityShaderViewportIndex));
        }
    } else if (stage == SwStage::Geometry && info.stores.GetAny(IR::Attribute::ViewportIndex)) {
        spv_AddCapability(&ctx.m, u32(SpvCapabilityMultiViewport));
    }
    if (info.uses_dma) {
        spv_AddCapability(&ctx.m, u32(SpvCapabilityPhysicalStorageBufferAddresses));
        spv_AddExtension(&ctx.m, "SPV_KHR_physical_storage_buffer");
    }
    if (ctx.StoresPositions()) {
        spv_positions_enable(&ctx.m);
    }
    const int shared_type_count =
        static_cast<int>(Common::PopCount(static_cast<u32>(info.shared_types)));
    if (shared_type_count > 1 && profile.supports_workgroup_explicit_memory_layout) {
        spv_AddExtension(&ctx.m, "SPV_KHR_workgroup_memory_explicit_layout");
        spv_AddCapability(&ctx.m, u32(SpvCapabilityWorkgroupMemoryExplicitLayoutKHR));
        spv_AddCapability(&ctx.m, u32(SpvCapabilityWorkgroupMemoryExplicitLayout16BitAccessKHR));
    }
    if (info.uses_buffer_int64_atomics || info.uses_shared_int64_atomics) {
        if (info.uses_buffer_int64_atomics) {
            ASSERT_MSG(ctx.profile.supports_buffer_int64_atomics,
                       "Shader requires support for atomic Int64 buffer operations that your "
                       "Vulkan instance does not advertise");
        }
        if (info.uses_shared_int64_atomics) {
            ASSERT_MSG(ctx.profile.supports_shared_int64_atomics,
                       "Shader requires support for atomic Int64 shared memory operations that "
                       "your Vulkan instance does not advertise");
        }
        spv_AddCapability(&ctx.m, u32(SpvCapabilityInt64Atomics));
    }
}

void DefineEntryPoint(const Info& info, const RuntimeInfo& runtime_info, EmitContext& ctx,
                      Id main) {
    u32 execution_model{};
    switch (info.sw_stage) {
    case SwStage::Compute: {
        const u32* const workgroup_size = &ctx.runtime_info.hw.cs.workgroup_size[0];
        execution_model = SpvExecutionModelGLCompute;
        spv_AddExecutionMode3(&ctx.m, main, u32(SpvExecutionModeLocalSize), u32(workgroup_size[0]),
                              u32(workgroup_size[1]), u32(workgroup_size[2]));
        break;
    }
    case SwStage::Vertex:
        execution_model = SpvExecutionModelVertex;
        break;
    case SwStage::TessellationControl:
        execution_model = SpvExecutionModelTessellationControl;
        spv_AddCapability(&ctx.m, u32(SpvCapabilityTessellation));
        spv_AddExecutionMode1(&ctx.m, main, u32(SpvExecutionModeOutputVertices),
                              u32(ctx.runtime_info.sw.tcs.NumOutputControlPoints()));
        break;
    case SwStage::TessellationEval: {
        execution_model = SpvExecutionModelTessellationEvaluation;
        spv_AddExecutionMode0(&ctx.m, main, u32(ExecutionMode(ctx.runtime_info.sw.tes.tess_type)));
        spv_AddExecutionMode0(&ctx.m, main,
                              u32(ExecutionMode(ctx.runtime_info.sw.tes.tess_partitioning)));
        spv_AddExecutionMode0(
            &ctx.m, main,
            u32(ctx.runtime_info.sw.tes.tess_topology == AmdGpu::TessellationTopology::TriangleCcw
                    ? SpvExecutionModeVertexOrderCcw
                    : SpvExecutionModeVertexOrderCw));
        break;
    }
    case SwStage::Fragment: {
        execution_model = SpvExecutionModelFragment;
        if (ctx.profile.lower_left_origin_mode) {
            spv_AddExecutionMode0(&ctx.m, main, u32(SpvExecutionModeOriginLowerLeft));
        } else {
            spv_AddExecutionMode0(&ctx.m, main, u32(SpvExecutionModeOriginUpperLeft));
        }
        if (info.has_discard) {
            spv_AddCapability(&ctx.m, u32(SpvCapabilityDemoteToHelperInvocation));
        }
        const bool stores_depth = info.stores.Get(IR::Attribute::Depth);
        if (stores_depth) {
            spv_AddExecutionMode0(&ctx.m, main, u32(SpvExecutionModeDepthReplacing));
        }
        if (runtime_info.hw.fs.depth_before_shader) {
            spv_AddExecutionMode0(&ctx.m, main, u32(SpvExecutionModeEarlyFragmentTests));
            ASSERT_MSG(!stores_depth, "DEPTH_BEFORE_SHADER enabled with depth exporting shader");
        } else if (runtime_info.hw.fs.early_z && info.has_storage_images && !info.has_discard &&
                   !stores_depth && !info.stores.Get(IR::Attribute::StencilRef) &&
                   !info.stores.Get(IR::Attribute::SampleMask)) {
            // Only where what the shader does besides its colour depends on it: storage writes,
            // and nothing an early test would change
            spv_AddExecutionMode0(&ctx.m, main, u32(SpvExecutionModeEarlyFragmentTests));
        }
        break;
    }
    case SwStage::Geometry:
        execution_model = SpvExecutionModelGeometry;
        spv_AddExecutionMode0(&ctx.m, main,
                              u32(GetInputPrimitiveType(ctx.runtime_info.hw.gs.in_primitive)));
        spv_AddExecutionMode0(&ctx.m, main,
                              u32(GetOutputPrimitiveType(ctx.runtime_info.hw.gs.out_primitive[0])));
        spv_AddExecutionMode1(&ctx.m, main, u32(SpvExecutionModeOutputVertices),
                              u32(ctx.runtime_info.hw.gs.output_vertices));
        spv_AddExecutionMode1(&ctx.m, main, u32(SpvExecutionModeInvocations),
                              u32(ctx.runtime_info.hw.gs.num_invocations));
        break;
    default:
        UNREACHABLE_MSG("Stage %u", u32(info.hw_stage));
    }
    spv_AddEntryPoint(&ctx.m, u32(execution_model), main, "main", ctx.interfaces.data(),
                      u32(ctx.interfaces.size()));
}

void SetupDenormFlushMode(EmitContext& ctx, const Profile& profile, const RuntimeInfo& runtime_info,
                          Id main_func) {
    const AmdGpu::FpDenormMode fp32_denorm_mode = runtime_info.props.fp_denorm_mode32;
    if (fp32_denorm_mode == AmdGpu::FpDenormMode::InOutFlush) {
        if (profile.support_fp32_denorm_flush) {
            spv_AddCapability(&ctx.m, u32(SpvCapabilityDenormFlushToZero));
            spv_AddExecutionMode1(&ctx.m, main_func, u32(SpvExecutionModeDenormFlushToZero), 32U);
        } else {
            static run_once_t logged = RUN_ONCE_INIT;
            run_once(
                &logged,
                [](void*) {
                    LOG_WARNING(Render_Vulkan,
                                "Float32 denorm flushing is not supported by the GPU");
                },
                nullptr);
        }
    } else {
        LOG_WARNING(Render_Vulkan, "Unknown FP denorm mode %u", u32(fp32_denorm_mode));
    }

    if (!ctx.info.uses_fp16 && !ctx.info.uses_fp64) {
        return;
    }

    const AmdGpu::FpDenormMode fp16_64_denorm_mode = runtime_info.props.fp_denorm_mode16_64;
    const bool same_denorm_mode = fp16_64_denorm_mode == fp32_denorm_mode;
    if (!same_denorm_mode && !profile.supports_denorm_behavior_independence) {
        static run_once_t logged = RUN_ONCE_INIT;
        run_once(
            &logged,
            [](void*) {
                LOG_WARNING(Render_Vulkan,
                            "Float32 and Float16/64 denorm modes are different but the "
                            "GPU does not support that");
            },
            nullptr);
        return;
    }

    if (fp16_64_denorm_mode == AmdGpu::FpDenormMode::InOutFlush) {
        if (profile.support_fp16_denorm_flush) {
            spv_AddCapability(&ctx.m, u32(SpvCapabilityDenormFlushToZero));
            spv_AddExecutionMode1(&ctx.m, main_func, u32(SpvExecutionModeDenormFlushToZero), 16U);
        } else {
            static run_once_t logged = RUN_ONCE_INIT;
            run_once(
                &logged,
                [](void*) {
                    LOG_WARNING(Render_Vulkan,
                                "Float16 denorm flushing is not supported by the GPU");
                },
                nullptr);
        }
        if (profile.support_fp64_denorm_flush) {
            spv_AddCapability(&ctx.m, u32(SpvCapabilityDenormFlushToZero));
            spv_AddExecutionMode1(&ctx.m, main_func, u32(SpvExecutionModeDenormFlushToZero), 64U);
        } else {
            static run_once_t logged = RUN_ONCE_INIT;
            run_once(
                &logged,
                [](void*) {
                    LOG_WARNING(Render_Vulkan,
                                "Float64 denorm flushing is not supported by the GPU");
                },
                nullptr);
        }
    } else if (fp16_64_denorm_mode == AmdGpu::FpDenormMode::InOutAllow) {
        if (profile.support_fp16_denorm_preserve) {
            spv_AddCapability(&ctx.m, u32(SpvCapabilityDenormPreserve));
            spv_AddExecutionMode1(&ctx.m, main_func, u32(SpvExecutionModeDenormPreserve), 16U);
        } else {
            static run_once_t logged = RUN_ONCE_INIT;
            run_once(
                &logged,
                [](void*) {
                    LOG_WARNING(Render_Vulkan,
                                "Float16 denorm preserving is not supported by the GPU");
                },
                nullptr);
        }
        if (profile.support_fp64_denorm_preserve) {
            spv_AddCapability(&ctx.m, u32(SpvCapabilityDenormPreserve));
            spv_AddExecutionMode1(&ctx.m, main_func, u32(SpvExecutionModeDenormPreserve), 64U);
        } else {
            static run_once_t logged = RUN_ONCE_INIT;
            run_once(
                &logged,
                [](void*) {
                    LOG_WARNING(Render_Vulkan,
                                "Float64 denorm preserving is not supported by the GPU");
                },
                nullptr);
        }
    } else {
        LOG_WARNING(Render_Vulkan, "Unknown Float16/64 denorm mode %u", u32(fp16_64_denorm_mode));
    }
}

void SetupRoundingMode(EmitContext& ctx, const Profile& profile, const RuntimeInfo& runtime_info,
                       Id main_func) {
    const AmdGpu::FpRoundMode fp_round_mode = runtime_info.props.fp_round_mode32;
    if (fp_round_mode == AmdGpu::FpRoundMode::ToZero) {
        if (profile.support_fp32_round_to_zero) {
            spv_AddCapability(&ctx.m, u32(SpvCapabilityRoundingModeRTZ));
            spv_AddExecutionMode1(&ctx.m, main_func, u32(SpvExecutionModeRoundingModeRTZ), 32U);
        } else {
            static run_once_t logged = RUN_ONCE_INIT;
            run_once(
                &logged,
                [](void*) {
                    LOG_WARNING(Render_Vulkan,
                                "Float32 rounding to zero is not supported by the GPU");
                },
                nullptr);
        }
    } else if (fp_round_mode != AmdGpu::FpRoundMode::NearestEven) {
        LOG_WARNING(Render_Vulkan, "Unimplemented FP rounding mode %s",
                    enum_name(&enum_names_AmdGpu_FpRoundMode, static_cast<s64>(fp_round_mode)));
    }

    if (ctx.info.uses_fp16 || ctx.info.uses_fp64) {
        const AmdGpu::FpRoundMode fp16_64_round_mode = runtime_info.props.fp_round_mode16_64;
        const bool same_round_mode = fp16_64_round_mode == fp_round_mode;
        if (!same_round_mode && !profile.supports_rounding_mode_independence) {
            static run_once_t logged = RUN_ONCE_INIT;
            run_once(
                &logged,
                [](void*) {
                    LOG_WARNING(Render_Vulkan,
                                "Float32 and Float16/64 rounding modes are different "
                                "but the GPU does not support that");
                },
                nullptr);
            return;
        }

        if (fp16_64_round_mode == AmdGpu::FpRoundMode::ToZero) {
            if (ctx.info.uses_fp16) {
                if (profile.support_fp16_round_to_zero) {
                    spv_AddCapability(&ctx.m, u32(SpvCapabilityRoundingModeRTZ));
                    spv_AddExecutionMode1(&ctx.m, main_func, u32(SpvExecutionModeRoundingModeRTZ),
                                          16U);
                } else {
                    static run_once_t logged = RUN_ONCE_INIT;
                    run_once(
                        &logged,
                        [](void*) {
                            LOG_WARNING(Render_Vulkan,
                                        "Float16 rounding to zero is not supported by the GPU");
                        },
                        nullptr);
                }
            }
            if (ctx.info.uses_fp64) {
                if (profile.support_fp64_round_to_zero) {
                    spv_AddCapability(&ctx.m, u32(SpvCapabilityRoundingModeRTZ));
                    spv_AddExecutionMode1(&ctx.m, main_func, u32(SpvExecutionModeRoundingModeRTZ),
                                          64U);
                } else {
                    static run_once_t logged = RUN_ONCE_INIT;
                    run_once(
                        &logged,
                        [](void*) {
                            LOG_WARNING(Render_Vulkan,
                                        "Float64 rounding to zero is not supported by the GPU");
                        },
                        nullptr);
                }
            }
        } else if (fp16_64_round_mode != AmdGpu::FpRoundMode::NearestEven) {
            LOG_WARNING(Render_Vulkan, "Unknown Float16/64 rounding mode %u",
                        u32(fp16_64_round_mode));
        }
    }
}

void SetupInfNanPreserveMode(EmitContext& ctx, const Profile& profile,
                             const RuntimeInfo& runtime_info, Id main_func) {
    if (profile.fast_shader_math) {
        return;
    }
    if (profile.support_fp16_signed_zero_inf_nan_preserve ||
        profile.support_fp32_signed_zero_inf_nan_preserve ||
        profile.support_fp64_signed_zero_inf_nan_preserve) {
        spv_AddCapability(&ctx.m, u32(SpvCapabilitySignedZeroInfNanPreserve));
    }

    if (profile.support_fp32_signed_zero_inf_nan_preserve) {
        spv_AddExecutionMode1(&ctx.m, main_func, u32(SpvExecutionModeSignedZeroInfNanPreserve),
                              32U);
    } else {
        static run_once_t logged = RUN_ONCE_INIT;
        run_once(
            &logged,
            [](void*) {
                LOG_WARNING(
                    Render_Vulkan,
                    "Float32 signed zero/inf/nan preserve mode is not supported by the GPU");
            },
            nullptr);
    }
    if (ctx.info.uses_fp16) {
        if (profile.support_fp16_signed_zero_inf_nan_preserve) {
            spv_AddExecutionMode1(&ctx.m, main_func, u32(SpvExecutionModeSignedZeroInfNanPreserve),
                                  16U);
        } else {
            static run_once_t logged = RUN_ONCE_INIT;
            run_once(
                &logged,
                [](void*) {
                    LOG_WARNING(
                        Render_Vulkan,
                        "Float16 signed zero/inf/nan preserve mode is not supported by the GPU");
                },
                nullptr);
        }
    }
    if (ctx.info.uses_fp64) {
        if (profile.support_fp64_signed_zero_inf_nan_preserve) {
            spv_AddExecutionMode1(&ctx.m, main_func, u32(SpvExecutionModeSignedZeroInfNanPreserve),
                                  64U);
        } else {
            static run_once_t logged = RUN_ONCE_INIT;
            run_once(
                &logged,
                [](void*) {
                    LOG_WARNING(
                        Render_Vulkan,
                        "Float64 signed zero/inf/nan preserve mode is not supported by the GPU");
                },
                nullptr);
        }
    }
}

void SetupFloatMode(EmitContext& ctx, const Profile& profile, const RuntimeInfo& runtime_info,
                    Id main_func) {
    spv_AddExtension(&ctx.m, "SPV_KHR_float_controls");
    SetupDenormFlushMode(ctx, profile, runtime_info, main_func);
    SetupRoundingMode(ctx, profile, runtime_info, main_func);
    SetupInfNanPreserveMode(ctx, profile, runtime_info, main_func);
}

} // Anonymous namespace

Common::Span<const u32> EmitSPIRV(spv_module_t& module, const Profile& profile,
                                  const RuntimeInfo& runtime_info, const IR::Program& program,
                                  Bindings& binding) {
    // Debug names only for a shader that is dumped, where they are read
    module.names = emu_settings_get_dump_shaders() ? 1 : 0;
    EmitContext ctx{module, profile, runtime_info, program.info, binding};
    const Id main{DefineMain(ctx, program)};
    DefineEntryPoint(program.info, runtime_info, ctx, main);
    SetupCapabilities(program.info, profile, runtime_info, ctx);
    SetupFloatMode(ctx, profile, runtime_info, main);
    return ModuleWords(&ctx.m, profile.supported_spirv);
}

} // namespace Shader::Backend::SPIRV
