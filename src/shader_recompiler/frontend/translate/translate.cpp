// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "common/io_file.h"
#include "common/path_util.h"
#include "common/string_util.h"
#include "core/emulator_settings.h"
#include "core/memory.h"
#include "shader_recompiler/frontend/fetch_shader.h"
#include "shader_recompiler/frontend/gcn_decode.h"
#include "shader_recompiler/frontend/translate/translate.h"
#include "shader_recompiler/info.h"
#include "shader_recompiler/ir/attribute.h"
#include "shader_recompiler/ir/condition.h"
#include "shader_recompiler/ir/passes/resources.h"
#include "shader_recompiler/ir/reg.h"
#include "shader_recompiler/profile.h"
#include "shader_recompiler/runtime_info.h"
#include "video_core/amdgpu/resource.h"

#include <algorithm>
#include "common/enum_names.h"

namespace Shader::Gcn {

static IR::VectorReg IterateBarycentrics(const RuntimeInfo& runtime_info, auto&& set_attribute) {
    if (runtime_info.hw_stage != HwStage::Fragment) {
        return IR::VectorReg::V0;
    }
    u32 dst_vreg{};
    const AmdGpu::PsInput addr_flags = runtime_info.hw.fs.addr_flags;
    if (addr_flags.persp_sample_ena) {
        set_attribute(dst_vreg++, IR::Attribute::BaryCoordSmoothSample, 0); // I
        set_attribute(dst_vreg++, IR::Attribute::BaryCoordSmoothSample, 1); // J
    }
    if (addr_flags.persp_center_ena) {
        set_attribute(dst_vreg++, IR::Attribute::BaryCoordSmooth, 0); // I
        set_attribute(dst_vreg++, IR::Attribute::BaryCoordSmooth, 1); // J
    }
    if (addr_flags.persp_centroid_ena) {
        set_attribute(dst_vreg++, IR::Attribute::BaryCoordSmoothCentroid, 0); // I
        set_attribute(dst_vreg++, IR::Attribute::BaryCoordSmoothCentroid, 1); // J
    }
    if (addr_flags.persp_pull_model_ena) {
        set_attribute(dst_vreg++, IR::Attribute::BaryCoordPullModel, 0); // I/W
        set_attribute(dst_vreg++, IR::Attribute::BaryCoordPullModel, 1); // J/W
        set_attribute(dst_vreg++, IR::Attribute::BaryCoordPullModel, 2); // 1/W
    }
    if (addr_flags.linear_sample_ena) {
        set_attribute(dst_vreg++, IR::Attribute::BaryCoordNoPerspSample, 0); // I
        set_attribute(dst_vreg++, IR::Attribute::BaryCoordNoPerspSample, 1); // J
    }
    if (addr_flags.linear_center_ena) {
        set_attribute(dst_vreg++, IR::Attribute::BaryCoordNoPersp, 0); // I
        set_attribute(dst_vreg++, IR::Attribute::BaryCoordNoPersp, 1); // J
    }
    if (addr_flags.linear_centroid_ena) {
        set_attribute(dst_vreg++, IR::Attribute::BaryCoordNoPerspCentroid, 0); // I
        set_attribute(dst_vreg++, IR::Attribute::BaryCoordNoPerspCentroid, 1); // J
    }
    if (addr_flags.line_stipple_tex_ena) {
        ++dst_vreg;
    }
    return IR::VectorReg(dst_vreg);
}

static s8 UdRegFromShOffset(u16 sgpr_offset, HwStage hw_stage) {
    static constexpr std::array indirect_sgpr_offsets{0u, 0x4cu, 0u, 0xccu, 0u, 0x14cu};
    if (sgpr_offset) {
        const u32 ud_reg = sgpr_offset - indirect_sgpr_offsets[u32(hw_stage)];
        ASSERT_MSG(ud_reg < 16, "Out of bounds indirect SGPR copy");
        return ud_reg;
    }
    return -1;
}

/// How the host is to interpolate by a register that has @attribute
static void SetQualifiers(uint8_t* qualifiers, IR::Attribute attribute) {
    switch (attribute) {
    case IR::Attribute::BaryCoordNoPersp:
    case IR::Attribute::BaryCoordNoPerspCentroid:
    case IR::Attribute::BaryCoordNoPerspSample:
        qualifiers[0] = GCN_QUALIFIER_NO_PERSPECTIVE;
        break;
    default:
        qualifiers[0] = GCN_QUALIFIER_SMOOTH;
        break;
    }
    switch (attribute) {
    case IR::Attribute::BaryCoordNoPerspCentroid:
    case IR::Attribute::BaryCoordSmoothCentroid:
        qualifiers[1] = GCN_QUALIFIER_CENTROID;
        break;
    case IR::Attribute::BaryCoordNoPerspSample:
    case IR::Attribute::BaryCoordSmoothSample:
        qualifiers[1] = GCN_QUALIFIER_SAMPLE;
        break;
    default:
        qualifiers[1] = GCN_QUALIFIER_NONE;
        break;
    }
}

/// Whether a host whose GPU rounds floats up on the way to @target needs them a little less
static bool RoundsUp(const Profile& profile, const PsColorBuffer& target) {
    using enum AmdGpu::NumberFormat;
    using enum AmdGpu::DataFormat;
    return profile.needs_unorm_fixup &&
           (target.num_format == Unorm || target.num_format == Snorm ||
            target.num_format == Srgb) &&
           (target.data_format == Format8 || target.data_format == Format8_8 ||
            target.data_format == Format8_8_8_8);
}

static_assert(sizeof(HwFragmentRuntimeInfo::PsInput) == sizeof(uint16_t) &&
              sizeof(Info::Interpolation) == 2);
static_assert(GCN_QUALIFIER_SMOOTH == u32(Qualifier::Smooth) &&
              GCN_QUALIFIER_SAMPLE == u32(Qualifier::Sample) &&
              GCN_COLOR_TARGETS == MaxColorBuffers);

Translator::Translator(Info& info_, const RuntimeInfo& runtime_info_, const Profile& profile_)
    : info{info_}, runtime_info{runtime_info_}, profile{profile_} {
    core.clamps_nan = runtime_info.props.dx10_clamp;
    // The field has 8 bits, and all 256 registers are 0 in it
    core.vector_count =
        runtime_info.props.num_allocated_vgprs ? runtime_info.props.num_allocated_vgprs : 256;
    core.has_float16 = profile.support_float16;
    core.position_outputs = reinterpret_cast<const uint8_t*>(runtime_info.hw.vs.outputs.data());
    core.is_before_tessellation =
        info.sw_stage == SwStage::Vertex && runtime_info.sw.vs.tess_emulated_primitive;
    if (info.hw_stage != HwStage::Fragment) {
        return;
    }
    const HwFragmentRuntimeInfo& fs = runtime_info.hw.fs;
    for (u32 i = 0; i < MaxColorBuffers; i++) {
        const PsColorBuffer& target = fs.color_buffers[i];
        gcn_color_target_t& out = pixel.targets[i];
        out.export_format = static_cast<u8>(target.export_format);
        out.number_conversion = static_cast<u8>(target.num_conversion);
        out.rounds_up = RoundsUp(profile, target);
        for (u32 comp = 0; comp < 4; comp++) {
            out.component_from[comp] = static_cast<u8>(target.swizzle.Map(comp));
        }
    }
    pixel.depth_format = static_cast<u32>(fs.z_export_format);
    pixel.depth_mask = fs.mrtz_mask;
    pixel.has_dual_source = fs.dual_source_blending;
    pixel.reads_vertices = profile.supports_amd_shader_explicit_vertex_parameter ||
                           profile.supports_fragment_shader_barycentric;
    pixel.is_by_hand = profile.needs_manual_interpolation;
    pixel.inputs = reinterpret_cast<const uint16_t*>(fs.inputs.data());
    pixel.input_qualifiers = reinterpret_cast<uint8_t(*)[2]>(info.fs_interpolation.data());
    pixel.target_mask = &info.mrt_mask;
    IterateBarycentrics(runtime_info, [this](u32 vreg, IR::Attribute attrib, u32) {
        SetQualifiers(pixel.register_qualifiers[vreg], attrib);
    });
    spilled.next_register = core.vector_count;
    core.pixel = &pixel;
    core.spilled = &spilled;
}

void Translator::EmitPrologue(IR::Block* first_block) {
    ir = IR::IREmitter(*first_block, first_block->begin());
    core.place = ir.Place();

    ir.Prologue();
    ir.SetExec(ir.Imm1(true));

    // Initialize user data.
    IR::ScalarReg dst_sreg = IR::ScalarReg::S0;
    for (u32 i = 0; i < runtime_info.props.num_user_data; i++) {
        ir.SetScalarReg(dst_sreg, ir.GetUserData(dst_sreg));
        ++dst_sreg;
    }

    IR::VectorReg dst_vreg = IR::VectorReg::V0;
    switch (info.sw_stage) {
    case SwStage::Vertex: {
        const s8 base_vertex_sgpr =
            UdRegFromShOffset(runtime_info.sw.vs.vertex_sgpr_offset, info.hw_stage);
        if (base_vertex_sgpr != -1) {
            ir.SetScalarReg(IR::ScalarReg(base_vertex_sgpr),
                            ir.GetAttributeU32(IR::Attribute::BaseVertex));
        }
        const s8 base_instance_sgpr =
            UdRegFromShOffset(runtime_info.sw.vs.instance_sgpr_offset, info.hw_stage);
        if (base_instance_sgpr != -1) {
            ir.SetScalarReg(IR::ScalarReg(base_instance_sgpr),
                            ir.GetAttributeU32(IR::Attribute::BaseInstance));
        }

        const bool is_indirect = runtime_info.sw.vs.is_indirect;

        IR::U32 vertex_id = ir.GetAttributeU32(IR::Attribute::VertexId);
        if (is_indirect && (fetch_data.Empty() || fetch_data.vertex_offset_sgpr == -1)) {
            vertex_id = ir.ISub(vertex_id, ir.GetAttributeU32(IR::Attribute::BaseVertex));
        } else if (base_vertex_sgpr != -1) {
            ASSERT_MSG(fetch_data.vertex_offset_sgpr == base_vertex_sgpr,
                       "Fetch shader in indirect draw uses wrong base vertex");
        }

        IR::U32 instance_id = ir.GetAttributeU32(IR::Attribute::InstanceId);
        if (profile.numbers_from_draw_start) {
            // Where the others take the draw's first off again there is nothing to take off. A
            // direct draw's first vertex is in its indices already.
            vertex_id = ir.GetAttributeU32(IR::Attribute::VertexId);
            if (is_indirect && !fetch_data.Empty() && fetch_data.vertex_offset_sgpr != -1) {
                vertex_id = ir.IAdd(vertex_id,
                                    ir.GetScalarReg(IR::ScalarReg(fetch_data.vertex_offset_sgpr)));
            }
            if (!fetch_data.Empty() && fetch_data.instance_offset_sgpr != -1) {
                instance_id = ir.IAdd(
                    instance_id, ir.GetScalarReg(IR::ScalarReg(fetch_data.instance_offset_sgpr)));
            }
        } else if (is_indirect && (fetch_data.Empty() || fetch_data.instance_offset_sgpr == -1)) {
            instance_id = ir.ISub(instance_id, ir.GetAttributeU32(IR::Attribute::BaseInstance));
        } else if (base_instance_sgpr != -1) {
            ASSERT_MSG(fetch_data.instance_offset_sgpr == base_instance_sgpr,
                       "Fetch shader in indirect draw uses wrong base instance");
        }

        // v0: vertex ID, always present
        ir.SetVectorReg(dst_vreg++, vertex_id);

        if (info.hw_stage == HwStage::Local) {
            // v1: rel patch ID
            if (runtime_info.props.num_input_vgprs > 0) {
                ir.SetVectorReg(dst_vreg++, ir.Imm32(0));
            }
            // v2: unknown
            if (runtime_info.props.num_input_vgprs > 1) {
                ++dst_vreg;
            }
        } else {
            // v1: instance ID, step rate 0
            if (runtime_info.props.num_input_vgprs > 0) {
                if (runtime_info.sw.vs.step_rate_0 != 0) {
                    ir.SetVectorReg(dst_vreg++,
                                    ir.IDiv(instance_id, ir.Imm32(runtime_info.sw.vs.step_rate_0)));
                } else {
                    ir.SetVectorReg(dst_vreg++, ir.Imm32(0));
                }
            }
            // v2: instance ID, step rate 1
            if (runtime_info.props.num_input_vgprs > 1) {
                if (runtime_info.sw.vs.step_rate_1 != 0) {
                    ir.SetVectorReg(dst_vreg++,
                                    ir.IDiv(instance_id, ir.Imm32(runtime_info.sw.vs.step_rate_1)));
                } else {
                    ir.SetVectorReg(dst_vreg++, ir.Imm32(0));
                }
            }
        }

        // v3: instance ID, plain
        if (runtime_info.props.num_input_vgprs > 2) {
            ir.SetVectorReg(dst_vreg++, instance_id);
        }
        break;
    }
    case SwStage::Fragment: {
        dst_vreg =
            IterateBarycentrics(runtime_info, [this](u32 vreg, IR::Attribute attrib, u32 comp) {
                if (profile.supports_amd_shader_explicit_vertex_parameter ||
                    profile.supports_fragment_shader_barycentric) {
                    ir.SetVectorReg(IR::VectorReg(vreg), ir.GetAttribute(attrib, comp));
                }
            });
        const AmdGpu::PsInput addr_flags = runtime_info.hw.fs.addr_flags;
        const AmdGpu::PsInput en_flags = runtime_info.hw.fs.en_flags;
        if (addr_flags.pos_x_float_ena) {
            if (en_flags.pos_x_float_ena) {
                ir.SetVectorReg(dst_vreg++, ir.GetAttribute(IR::Attribute::FragCoord, 0));
            } else {
                ir.SetVectorReg(dst_vreg++, ir.Imm32(0.0f));
            }
        }
        if (addr_flags.pos_y_float_ena) {
            if (en_flags.pos_y_float_ena) {
                ir.SetVectorReg(dst_vreg++, ir.GetAttribute(IR::Attribute::FragCoord, 1));
            } else {
                ir.SetVectorReg(dst_vreg++, ir.Imm32(0.0f));
            }
        }
        if (addr_flags.pos_z_float_ena) {
            if (en_flags.pos_z_float_ena) {
                ir.SetVectorReg(dst_vreg++, ir.GetAttribute(IR::Attribute::FragCoord, 2));
            } else {
                ir.SetVectorReg(dst_vreg++, ir.Imm32(0.0f));
            }
        }
        if (addr_flags.pos_w_float_ena) {
            if (en_flags.pos_w_float_ena) {
                ir.SetVectorReg(dst_vreg++,
                                ir.FPRecip(ir.GetAttribute(IR::Attribute::FragCoord, 3)));
            } else {
                ir.SetVectorReg(dst_vreg++, ir.Imm32(0.0f));
            }
        }
        if (addr_flags.front_face_ena) {
            if (en_flags.front_face_ena) {
                const IR::U1 front_face = ir.GetAttributeU1(IR::Attribute::IsFrontFace);
                if (runtime_info.hw.fs.front_face_all_bits) {
                    ir.SetVectorReg(dst_vreg++,
                                    IR::U32{ir.Select(front_face, ir.Imm32(1), ir.Imm32(0))});
                } else {
                    ir.SetVectorReg(dst_vreg++, IR::F32{ir.Select(front_face, ir.Imm32(1.0f),
                                                                  ir.Imm32(-1.0f))});
                }
            } else {
                ir.SetVectorReg(dst_vreg++, ir.Imm32(0));
            }
        }
        if (addr_flags.ancillary_ena) {
            if (en_flags.ancillary_ena) {
                ir.SetVectorReg(dst_vreg++, ir.GetAttributeU32(IR::Attribute::PackedAncillary));
            } else {
                ir.SetVectorReg(dst_vreg++, ir.Imm32(0));
            }
        }
        if (addr_flags.sample_coverage_ena) {
            if (en_flags.sample_coverage_ena) {
                const u32 num_samples = std::clamp<u32>(runtime_info.hw.fs.num_samples, 1U, 16U);
                IR::U32 coverage = ir.Imm32(1U);
                if (num_samples > 1) {
                    const u32 valid_samples = (1U << num_samples) - 1U;
                    coverage = ir.BitwiseAnd(ir.GetAttributeU32(IR::Attribute::SampleMask),
                                             ir.Imm32(valid_samples));
                }
                const IR::U1 is_helper = ir.GetAttributeU1(IR::Attribute::IsHelperInvocation);
                ir.SetVectorReg(dst_vreg++, IR::U32{ir.Select(is_helper, ir.Imm32(0U), coverage)});
            } else {
                ir.SetVectorReg(dst_vreg++, ir.Imm32(0));
            }
        }
        break;
    }
    case SwStage::TessellationControl: {
        ir.SetVectorReg(IR::VectorReg::V0, ir.GetAttributeU32(IR::Attribute::PrimitiveId));
        // Should be laid out like:
        // [0:8]: patch id within VGT
        // [8:12]: output control point id
        ir.SetVectorReg(IR::VectorReg::V1,
                        ir.GetAttributeU32(IR::Attribute::PackedHullInvocationInfo));

        if (runtime_info.sw.tcs.offchip_lds_enable) {
            // No off-chip tessellation has been observed yet. If this survives dead code elim,
            // revisit
            ir.SetScalarReg(dst_sreg++, ir.GetAttributeU32(IR::Attribute::OffChipLdsBase));
        }
        ir.SetScalarReg(dst_sreg++, ir.GetAttributeU32(IR::Attribute::TessFactorsBufferBase));

        break;
    }
    case SwStage::TessellationEval:
        ir.SetVectorReg(IR::VectorReg::V0,
                        ir.GetAttribute(IR::Attribute::TessellationEvaluationPointU));
        ir.SetVectorReg(IR::VectorReg::V1,
                        ir.GetAttribute(IR::Attribute::TessellationEvaluationPointV));
        // V2 is similar to PrimitiveID but not the same. It seems to only be used in
        // compiler-generated address calculations. Its probably the patch id within the
        // patches running locally on a given VGT (or CU, whichever is the granularity of LDS
        // memory)
        // Set to 0. See explanation in comment describing hull/domain passes
        ir.SetVectorReg(IR::VectorReg::V2, ir.Imm32(0u));
        // V3 is the actual PrimitiveID as intended by the shader author.
        ir.SetVectorReg(IR::VectorReg::V3, ir.GetAttributeU32(IR::Attribute::PrimitiveId));
        break;
    case SwStage::Compute:
        ir.SetVectorReg(dst_vreg++, ir.GetAttributeU32(IR::Attribute::LocalInvocationId, 0));
        ir.SetVectorReg(dst_vreg++, ir.GetAttributeU32(IR::Attribute::LocalInvocationId, 1));
        ir.SetVectorReg(dst_vreg++, ir.GetAttributeU32(IR::Attribute::LocalInvocationId, 2));

        if (runtime_info.hw.cs.tgid_enable[0]) {
            ir.SetScalarReg(dst_sreg++, ir.GetAttributeU32(IR::Attribute::WorkgroupId, 0));
        }
        if (runtime_info.hw.cs.tgid_enable[1]) {
            ir.SetScalarReg(dst_sreg++, ir.GetAttributeU32(IR::Attribute::WorkgroupId, 1));
        }
        if (runtime_info.hw.cs.tgid_enable[2]) {
            ir.SetScalarReg(dst_sreg++, ir.GetAttributeU32(IR::Attribute::WorkgroupId, 2));
        }
        break;
    case SwStage::Geometry:
        // The GS wave receives one ES vertex offset per input primitive vertex in V0-V6, with
        // the primitive id in V2. The offset count is a property of the input primitive type;
        // adjacency primitives carry up to 6 vertices.
        switch (runtime_info.hw.gs.in_primitive) {
        case AmdGpu::PrimitiveType::AdjTriangleList:
        case AmdGpu::PrimitiveType::AdjTriangleStrip:
            ir.SetVectorReg(IR::VectorReg::V6, ir.Imm32(5u)); // vertex 5
            ir.SetVectorReg(IR::VectorReg::V5, ir.Imm32(4u)); // vertex 4
            [[fallthrough]];
        case AmdGpu::PrimitiveType::AdjLineList:
        case AmdGpu::PrimitiveType::AdjLineStrip:
            ir.SetVectorReg(IR::VectorReg::V4, ir.Imm32(3u)); // vertex 3
            [[fallthrough]];
        case AmdGpu::PrimitiveType::TriangleList:
        case AmdGpu::PrimitiveType::TriangleStrip:
        case AmdGpu::PrimitiveType::RectList:
            ir.SetVectorReg(IR::VectorReg::V3, ir.Imm32(2u)); // vertex 2
            [[fallthrough]];
        case AmdGpu::PrimitiveType::LineList:
        case AmdGpu::PrimitiveType::LineStrip:
            ir.SetVectorReg(IR::VectorReg::V1, ir.Imm32(1u)); // vertex 1
            [[fallthrough]];
        default:
            ir.SetVectorReg(IR::VectorReg::V0, ir.Imm32(0u)); // vertex 0
            break;
        }
        ir.SetVectorReg(IR::VectorReg::V2, ir.GetAttributeU32(IR::Attribute::PrimitiveId));
        break;
    default:
        UNREACHABLE_MSG("Unknown shader stage");
    }
}

/// The fetch shader's code, its first @num_dwords words, by way of the memory behind the game's
/// address: this runs on the compiler thread, which must not wait for a page the GPU has written
/// (common/backing_lend.h). What is not there reads as zeros.
static void ReadFetchShaderCode(const Info& info, u32 sgpr_base, u32* out, size_t num_dwords) {
    Core::Memory::Instance()->CopySparseMemory(
        reinterpret_cast<VAddr>(GetFetchShaderCode(info, sgpr_base)), reinterpret_cast<u8*>(out),
        num_dwords * sizeof(u32));
}

void Translator::EmitFetch(const GcnInst& inst) {
    const u32 code_sgpr_base = inst.src[0].code;

    if (emu_settings_get_inline_fetch_shader()) {
        // Translate fetch shader inline using regular buffer bindings; useful for debugging.
        u32 code[GCN_FETCH_WORDS_MAX];
        ReadFetchShaderCode(info, code_sgpr_base, code, GCN_FETCH_WORDS_MAX);
        const u32* const end = code + GCN_FETCH_WORDS_MAX;
        GcnInst sub_inst;

        for (const u32* next = code; next != end;) {
            next = gcn_decode(next, end, &sub_inst);
            if (sub_inst.opcode == Opcode::S_SETPC_B64) {
                // Assume we're swapping back to the main shader.
                break;
            }
            TranslateInstruction(sub_inst);
        }
        return;
    }

    info.has_fetch_shader = true;
    info.fetch_shader_sgpr_base = code_sgpr_base;
    if (info.snapshot && info.snapshot->discover_only) {
        // Where the fetch shader is, for the drawing thread to parse: nothing more is wanted
        return;
    }
    ASSERT(ParseFetchShader(info, fetch_data));

    if (emu_settings_get_dump_shaders()) {
        using namespace Common::FS;
        const std::filesystem::path dump_dir = GetUserPath(PathType::ShaderDir) / "dumps";
        if (!Common::FS::Exists(dump_dir)) {
            Common::FS::CreateDirectories(dump_dir);
        }
        const std::string filename =
            Common::StringFromFormat("vs_0x%016" PRIx64 ".fetch.bin", info.pgm_hash);
        const Common::FS::IOFile file = IOFile{dump_dir / filename, FileAccessMode::Create};
        u32 code[GCN_FETCH_WORDS_MAX];
        ReadFetchShaderCode(info, code_sgpr_base, code, GCN_FETCH_WORDS_MAX);
        file.WriteRaw<u8>(code, std::min<size_t>(fetch_data.size, sizeof(code)));
    }

    // The registers the fetch shader sets to 1.0, in its order among the loads
    u32 one = 0;
    const auto set_ones = [&](u32 loaded) {
        for (; one < fetch_data.num_ones && fetch_data.ones[one].attributes <= loaded; ++one) {
            ir.SetVectorReg(IR::VectorReg(fetch_data.ones[one].vgpr), ir.Imm32(1.f));
        }
    };
    for (u32 semantic = 0; semantic < fetch_data.num_attributes; ++semantic) {
        Shader::Gcn::VertexAttribute const& attrib = fetch_data.Attributes()[semantic];
        set_ones(semantic);
        const IR::Attribute attr{IR::Attribute::Param0 + semantic};
        IR::VectorReg dst_reg{attrib.dest_vgpr};

        // Read the V# of the attribute to figure out component number and type.
        const AmdGpu::Buffer buffer = attrib.GetSharp(info);
        const AmdGpu::NumberConversion conversion = buffer.GetNumberConversion();
        const AmdGpu::CompMapping swizzle = buffer.DstSelect();
        for (u32 i = 0; i < attrib.num_elements; i++) {
            const u32 selector = static_cast<u32>(swizzle.array[i]);
            IR::F32 value = ir.Imm32(selector == IR_SELECT_ONE ? 1.f : 0.f);
            if (selector >= IR_SELECT_COMPONENT) {
                value = ir.FromFormat(ir.GetAttribute(attr, selector - IR_SELECT_COMPONENT),
                                      conversion);
            }
            ir.SetVectorReg(dst_reg++, value);
        }
    }
    set_ones(fetch_data.num_attributes);
}

void Translator::LogMissingOpcode(const GcnInst& inst) {
    LOG_ERROR(Render_Recompiler, "Unknown opcode %s (%u, category = %s)",
              enum_name(&enum_names_Shader_Gcn_Opcode, static_cast<s64>(inst.opcode)),
              u32(inst.opcode),
              enum_name(&enum_names_Shader_Gcn_InstCategory, static_cast<s64>(inst.category)));
    info.translation_failed = true;
}

void Translator::Translate(IR::Block* block, u32 start_pc, IR::Condition cond,
                           std::span<const GcnInst> inst_list) {
    if (inst_list.empty()) {
        return;
    }
    ir = IR::IREmitter{*block, block->begin()};
    core.place = ir.Place();
    core.next_address = start_pc;
    for (const Shader::Gcn::GcnInst& inst : inst_list) {
        core.next_address += inst.length;

        // Special case for emitting fetch shader.
        if (inst.opcode == Opcode::S_SWAPPC_B64) {
            ASSERT(info.hw_stage == HwStage::Vertex || info.hw_stage == HwStage::Export ||
                   info.hw_stage == HwStage::Local);
            EmitFetch(inst);
            continue;
        }

        TranslateInstruction(inst);
    }
    if (cond != IR::Condition::True && cond != IR::Condition::False) {
        const IR::U1 kept{ir.ConditionRef(ir.Condition(cond))};
        block->branch_cond = ir_value(static_cast<u32>(kept.Kind()), kept.Bits());
    }
}

void Translator::TranslateInstruction(const GcnInst& inst) {
    int is_known = 1;
    switch (inst.category) {
    case InstCategory::DataShare:
        is_known = gcn_translate_data_share(&core, &inst);
        break;
    case InstCategory::VectorInterpolation:
        is_known = gcn_translate_interpolation(&core, &inst);
        break;
    case InstCategory::VectorMemory:
        is_known = gcn_translate_memory(&core, &inst);
        break;
    case InstCategory::Export:
        is_known = gcn_translate_export(&core, &inst);
        break;
    case InstCategory::ScalarMemory:
    case InstCategory::FlowControl:
    case InstCategory::ScalarALU:
        is_known = gcn_translate_scalar(&core, &inst);
        break;
    case InstCategory::VectorALU:
        is_known = gcn_translate_vector(&core, &inst);
        break;
    case InstCategory::DebugProfile:
        break;
    default:
        UNREACHABLE();
    }
    if (!is_known) {
        LogMissingOpcode(inst);
    }
}

} // namespace Shader::Gcn
