// SPDX-FileCopyrightText: Copyright 2021 yuzu Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "common/io_file.h"
#include "common/path_util.h"
#include "common/string_util.h"
#include "core/emulator_settings.h"
#include "shader_recompiler/backend/dxil/dxil_emit.h"
#include "shader_recompiler/backend/dxil/dxil_ir_file.h"
#include "shader_recompiler/backend/dxil/dxil_shader.h"
#include "shader_recompiler/ir/basic_block.h"
#include "shader_recompiler/ir/program.h"
#include "shader_recompiler/ir/value.h"

namespace Shader::IR {

namespace {

using FlatInstIndex = std::unordered_map<const Inst*, u32>;
using FlatBlockIndex = std::unordered_map<const Block*, u32>;

/// A value as the flat view has it: an instruction's result by the instruction's number, or
/// the value's own bits
dxil_ir_value_t FlatValue(const Value& value, const FlatInstIndex& inst_index) {
    dxil_ir_value_t flat{};
    if (value.IsEmpty()) {
        return flat;
    }
    if (const Inst* const inst = value.TryInst()) {
        const auto it = inst_index.find(inst);
        flat.type = DXIL_IR_TYPE_OPAQUE;
        // An instruction in no block of the program has no number: one past every number,
        // which no backend takes
        flat.payload = it != inst_index.end() ? it->second : ~u32{};
        return flat;
    }
    flat.type = static_cast<u32>(value.Type());
    switch (value.Type()) {
    case Type::ScalarReg:
        flat.payload = static_cast<u64>(value.ScalarReg());
        break;
    case Type::Attribute:
        flat.payload = static_cast<u64>(value.Attribute());
        break;
    case Type::U1:
        flat.payload = value.U1() ? 1 : 0;
        break;
    case Type::U8:
        flat.payload = value.U8();
        break;
    case Type::U16:
        flat.payload = value.U16();
        break;
    case Type::U32:
        flat.payload = value.U32();
        break;
    case Type::U64:
        flat.payload = value.U64();
        break;
    case Type::F32: {
        const f32 number = value.F32();
        u32 bits;
        std::memcpy(&bits, &number, sizeof(bits));
        flat.payload = bits;
        break;
    }
    case Type::F64: {
        const f64 number = value.F64();
        std::memcpy(&flat.payload, &number, sizeof(flat.payload));
        break;
    }
    default:
        // Registers, patches and strings: nothing a backend translates
        break;
    }
    return flat;
}

u32 FlatBlock(const Block* block, const FlatBlockIndex& block_index) {
    const auto it = block_index.find(block);
    return it != block_index.end() ? it->second : ~u32{};
}

/// The stage as Direct3D has it. The console's export and local stages are vertex shaders
/// whose outputs go to the stage after them.
dxil_shader_kind FlatStage(HwStage stage) {
    switch (stage) {
    case HwStage::Fragment:
        return DXIL_SHADER_PIXEL;
    case HwStage::Geometry:
        return DXIL_SHADER_GEOMETRY;
    case HwStage::Hull:
        return DXIL_SHADER_HULL;
    case HwStage::Compute:
        return DXIL_SHADER_COMPUTE;
    case HwStage::Vertex:
    case HwStage::Export:
    case HwStage::Local:
    default:
        return DXIL_SHADER_VERTEX;
    }
}

/// An image as the texture bound for it: the kinds the SPIR-V backend's image types have (a
/// 1D image is a 2D one a texel high, a cube a 2D array of its faces), and what it was
dxil_ir_image_t FlatImage(const ImageResource& desc, const Info& info) {
    const AmdGpu::Image sharp = desc.GetSharp(info);
    const AmdGpu::NumberFormat nfmt = sharp.GetNumberFmt();
    dxil_ir_image_t flat{};
    flat.component = nfmt == AmdGpu::NumberFormat::Uint   ? DXIL_SIGNATURE_UINT32
                     : nfmt == AmdGpu::NumberFormat::Sint ? DXIL_SIGNATURE_SINT32
                                                          : DXIL_SIGNATURE_FLOAT32;
    flat.written = desc.is_written ? 1 : 0;
    flat.lowered = DXIL_IR_IMAGE_AS_IT_IS;
    switch (sharp.GetViewType(desc.is_array)) {
    case AmdGpu::ImageType::Color1D:
        flat.kind = DXIL_RESOURCE_KIND_TEXTURE_2D;
        flat.lowered = DXIL_IR_IMAGE_FROM_1D;
        break;
    case AmdGpu::ImageType::Color1DArray:
        flat.kind = DXIL_RESOURCE_KIND_TEXTURE_2D_ARRAY;
        flat.lowered = DXIL_IR_IMAGE_FROM_1D_ARRAY;
        break;
    case AmdGpu::ImageType::Cube:
        flat.kind = DXIL_RESOURCE_KIND_TEXTURE_2D_ARRAY;
        flat.lowered = DXIL_IR_IMAGE_FROM_CUBE;
        break;
    case AmdGpu::ImageType::Color2DArray:
        flat.kind = DXIL_RESOURCE_KIND_TEXTURE_2D_ARRAY;
        break;
    case AmdGpu::ImageType::Color2DMsaa:
        flat.kind = DXIL_RESOURCE_KIND_TEXTURE_2D_MS;
        break;
    case AmdGpu::ImageType::Color2DMsaaArray:
        flat.kind = DXIL_RESOURCE_KIND_TEXTURE_2D_MS_ARRAY;
        break;
    case AmdGpu::ImageType::Color3D:
        flat.kind = DXIL_RESOURCE_KIND_TEXTURE_3D;
        break;
    case AmdGpu::ImageType::Color2D:
    default:
        flat.kind = DXIL_RESOURCE_KIND_TEXTURE_2D;
        break;
    }
    return flat;
}

} // Anonymous namespace

void FlattenProgram(const Program& program, const Info& info, FlatProgram& flat,
                    const RuntimeInfo* runtime_info) {
    FlatInstIndex inst_index;
    FlatBlockIndex block_index;
    flat.nodes.clear();
    flat.blocks.clear();
    flat.insts.clear();
    flat.args.clear();
    flat.images.clear();

    // Every instruction's number first: a value may name one further on (a phi's does)
    u32 inst_number = 0;
    for (const Block* const block : program.blocks) {
        block_index.emplace(block, static_cast<u32>(block_index.size()));
        for (const Inst& inst : *block) {
            inst_index.emplace(&inst, inst_number++);
        }
    }
    flat.blocks.reserve(program.blocks.size());
    flat.insts.reserve(inst_number);
    flat.args.reserve(size_t{inst_number} * 3);

    for (const Block* const block : program.blocks) {
        dxil_ir_block_t flat_block{};
        flat_block.first_inst = static_cast<u32>(flat.insts.size());
        for (const Inst& inst : *block) {
            const size_t num_args = inst.NumArgs();
            const bool is_phi = inst.GetOpcode() == Opcode::Phi;
            dxil_ir_inst_t flat_inst{};
            flat_inst.opcode = static_cast<u16>(inst.GetOpcode());
            flat_inst.type = static_cast<u32>(inst.Type());
            flat_inst.first_arg = static_cast<u32>(flat.args.size());
            // A phi's type is what its flags hold: the view has it as the type alone
            flat_inst.flags = is_phi ? 0 : inst.Flags<u32>();
            for (size_t i = 0; i < num_args; ++i) {
                if (is_phi) {
                    // Where the value comes from, then the value
                    dxil_ir_value_t from{};
                    from.type = DXIL_IR_TYPE_VOID;
                    from.payload = FlatBlock(inst.PhiBlock(i), block_index);
                    flat.args.push_back(from);
                }
                flat.args.push_back(FlatValue(inst.Arg(i), inst_index));
            }
            flat_inst.arg_count = static_cast<u16>(flat.args.size() - flat_inst.first_arg);
            flat.insts.push_back(flat_inst);
        }
        flat_block.inst_count = static_cast<u32>(flat.insts.size()) - flat_block.first_inst;
        flat.blocks.push_back(flat_block);
    }

    flat.nodes.reserve(program.syntax_list.size());
    for (const AbstractSyntaxNode& node : program.syntax_list) {
        dxil_ir_node_t flat_node{};
        flat_node.type = static_cast<u32>(node.type);
        switch (node.type) {
        case AbstractSyntaxNode::Type::Block:
            flat_node.block = FlatBlock(node.data.block, block_index);
            break;
        case AbstractSyntaxNode::Type::If:
            flat_node.block = FlatBlock(node.data.if_node.body, block_index);
            flat_node.merge = FlatBlock(node.data.if_node.merge, block_index);
            flat_node.condition = FlatValue(node.data.if_node.cond, inst_index);
            break;
        case AbstractSyntaxNode::Type::EndIf:
            flat_node.merge = FlatBlock(node.data.end_if.merge, block_index);
            break;
        case AbstractSyntaxNode::Type::Loop:
            flat_node.block = FlatBlock(node.data.loop.body, block_index);
            flat_node.other = FlatBlock(node.data.loop.continue_block, block_index);
            flat_node.merge = FlatBlock(node.data.loop.merge, block_index);
            break;
        case AbstractSyntaxNode::Type::Repeat:
            flat_node.block = FlatBlock(node.data.repeat.loop_header, block_index);
            flat_node.merge = FlatBlock(node.data.repeat.merge, block_index);
            flat_node.condition = FlatValue(node.data.repeat.cond, inst_index);
            break;
        case AbstractSyntaxNode::Type::Break:
            flat_node.merge = FlatBlock(node.data.break_node.merge, block_index);
            flat_node.other = FlatBlock(node.data.break_node.skip, block_index);
            flat_node.condition = FlatValue(node.data.break_node.cond, inst_index);
            break;
        case AbstractSyntaxNode::Type::Return:
        case AbstractSyntaxNode::Type::Unreachable:
            break;
        }
        flat.nodes.push_back(flat_node);
    }

    flat.images.reserve(info.images.size());
    for (const ImageResource& desc : info.images) {
        flat.images.push_back(FlatImage(desc, info));
    }

    // The buffer the recompiler gathers the user data registers and constants in: the same
    // place among the program's buffers as the SPIR-V backend's
    flat.view.user_data_buffer = DXIL_IR_NO_BUFFER;
    for (size_t i = 0; i < info.buffers.size(); ++i) {
        if (info.buffers[i].buffer_type == BufferType::Flatbuf) {
            flat.view.user_data_buffer = static_cast<u32>(i);
        }
    }
    flat.view.geometry_input = 0;
    flat.view.geometry_output = 0;
    flat.view.geometry_max_vertices = 0;
    flat.view.geometry_instances = 0;
    if (runtime_info && info.hw_stage == HwStage::Geometry) {
        const auto& gs = runtime_info->hw.gs;
        // The same primitives the SPIR-V backend's execution modes say
        switch (gs.in_primitive) {
        case AmdGpu::PrimitiveType::PointList:
            flat.view.geometry_input = DXIL_IR_GEOMETRY_INPUT_POINT;
            break;
        case AmdGpu::PrimitiveType::LineList:
        case AmdGpu::PrimitiveType::LineStrip:
            flat.view.geometry_input = DXIL_IR_GEOMETRY_INPUT_LINE;
            break;
        case AmdGpu::PrimitiveType::TriangleList:
        case AmdGpu::PrimitiveType::TriangleStrip:
        case AmdGpu::PrimitiveType::RectList:
            flat.view.geometry_input = DXIL_IR_GEOMETRY_INPUT_TRIANGLE;
            break;
        case AmdGpu::PrimitiveType::AdjTriangleList:
            flat.view.geometry_input = DXIL_IR_GEOMETRY_INPUT_TRIANGLE_ADJACENCY;
            break;
        case AmdGpu::PrimitiveType::AdjLineList:
            flat.view.geometry_input = DXIL_IR_GEOMETRY_INPUT_LINE_ADJACENCY;
            break;
        default:
            break;
        }
        switch (gs.out_primitive[0]) {
        case AmdGpu::GsOutputPrimitiveType::PointList:
            flat.view.geometry_output = DXIL_IR_GEOMETRY_OUTPUT_POINT_LIST;
            break;
        case AmdGpu::GsOutputPrimitiveType::LineStrip:
            flat.view.geometry_output = DXIL_IR_GEOMETRY_OUTPUT_LINE_STRIP;
            break;
        case AmdGpu::GsOutputPrimitiveType::TriangleStrip:
            flat.view.geometry_output = DXIL_IR_GEOMETRY_OUTPUT_TRIANGLE_STRIP;
            break;
        default:
            break;
        }
        flat.view.geometry_max_vertices = gs.output_vertices;
        flat.view.geometry_instances = gs.num_invocations;
    }
    // What the SPIR-V backend does to the position as the shader ends (EmitEpilogue); the
    // window's scale is in a buffer after the program's own
    flat.view.position_changes = 0;
    flat.view.position_buffer = 0;
    if (runtime_info && info.hw_stage == HwStage::Vertex) {
        const HwVertexRuntimeInfo& vs = runtime_info->hw.vs;
        flat.view.position_changes =
            (vs.emulate_depth_negative_one_to_one ? DXIL_IR_POSITION_DEPTH_FROM_MINUS_W : 0u) |
            (vs.clip_disable ? DXIL_IR_POSITION_WINDOW : 0u) |
            (vs.turn_y ? DXIL_IR_POSITION_TURN_Y : 0u);
        if (vs.clip_disable) {
            flat.view.position_buffer = static_cast<u32>(info.buffers.size());
        }
    }
    // Whole numbers go to a target of them as they are (SPIR-V: the output's type)
    flat.view.target_types = 0;
    if (runtime_info && info.hw_stage == HwStage::Fragment) {
        for (u32 i = 0; i < MaxColorBuffers; ++i) {
            const AmdGpu::NumberFormat num_format = runtime_info->hw.fs.color_buffers[i].num_format;
            if (AmdGpu::IsInteger(num_format)) {
                flat.view.target_types |=
                    (num_format == AmdGpu::NumberFormat::Uint ? u32(DXIL_SIGNATURE_UINT32)
                                                              : u32(DXIL_SIGNATURE_SINT32))
                    << (i * 2);
            }
        }
    }
    flat.view.stage = FlatStage(info.hw_stage);
    for (u32 i = 0; i < 3; ++i) {
        flat.view.group_size[i] = runtime_info && info.hw_stage == HwStage::Compute
                                      ? runtime_info->hw.cs.workgroup_size[i]
                                      : 0;
    }
    flat.view.shared_memory_size =
        runtime_info && info.hw_stage == HwStage::Compute
            ? runtime_info->hw.cs.shared_memory_size + info.shared_memory_scratch_size
            : 0;
    flat.view.nodes = flat.nodes.data();
    flat.view.node_count = static_cast<u32>(flat.nodes.size());
    flat.view.blocks = flat.blocks.data();
    flat.view.block_count = static_cast<u32>(flat.blocks.size());
    flat.view.insts = flat.insts.data();
    flat.view.inst_count = static_cast<u32>(flat.insts.size());
    flat.view.args = flat.args.data();
    flat.view.arg_count = static_cast<u32>(flat.args.size());
    flat.view.images = flat.images.data();
    flat.view.image_count = static_cast<u32>(flat.images.size());
}

size_t TranslateToDxil(DxilTranslation& translation) {
    const dxil_ir_program_t* const view = &translation.flat.view;
    dxil_limits_t limits;
    dxil_emit_limits(view, &limits);
    const size_t storage_size = dxil_module_storage(&limits);
    const size_t scratch_size = dxil_emit_scratch_size(view);
    translation.storage.resize((storage_size + 7) / 8);
    translation.scratch.resize((scratch_size + 7) / 8 + 1);
    translation.container.resize(dxil_emit_container_room(view));
    if (!translation.result) {
        translation.result = std::make_unique<dxil_emit_result_t>();
    }
    dxil_module_t* const module =
        dxil_module_init(translation.storage.data(), storage_size, &limits);
    translation.module = module;
    if (!module || !dxil_emit(view, module, translation.scratch.data(), scratch_size,
                              translation.result.get())) {
        return 0;
    }
    return dxil_shader_write(translation.container.data(), translation.container.size(),
                             &translation.result->shader, module);
}

void DumpProgram(const Program& program, const Info& info, const std::string& type,
                 const RuntimeInfo* runtime_info) {
    using namespace Common::FS;

    if (!emu_settings_get_dump_shaders()) {
        return;
    }

    const std::filesystem::path dump_dir = GetUserPath(PathType::ShaderDir) / "dumps";
    if (!Common::FS::Exists(dump_dir)) {
        Common::FS::CreateDirectories(dump_dir);
    }
    const std::string ir_filename =
        Common::StringFromFormat("%s_0x%016" PRIx64 ".%sirprogram.txt",
                                 Shader::NameOf(info.hw_stage), info.pgm_hash, (type).c_str());
    const Common::FS::IOFile ir_file = IOFile{dump_dir / ir_filename, FileAccessMode::Create};

    size_t index{0};
    std::map<const IR::Inst*, size_t> inst_to_index;
    std::map<const IR::Block*, size_t> block_to_index;

    for (const IR::Block* const block : program.blocks) {
        block_to_index.emplace(block, index);
        ++index;
    }

    for (Shader::IR::Block* const& block : program.blocks) {
        std::string s = IR::DumpBlock(*block, block_to_index, inst_to_index, index) + '\n';
        ir_file.WriteString(s);
    }

    const std::string asl_filename =
        Common::StringFromFormat("%s_0x%016" PRIx64 ".%sasl.txt", Shader::NameOf(info.hw_stage),
                                 info.pgm_hash, (type).c_str());
    const Common::FS::IOFile asl_file = IOFile{dump_dir / asl_filename, FileAccessMode::Create};

    for (const Shader::IR::AbstractSyntaxNode& node : program.syntax_list) {
        std::string s = IR::DumpASLNode(node, block_to_index, inst_to_index) + '\n';
        asl_file.WriteString(s);
    }

    // The finished program as the C backends take it, with nothing rounded and its images'
    // kinds: what tools/dxil_ir_text.c reads to put a game's shaders through a backend
    // without the game. The earlier dumps are of a program not yet in its final structure.
    if (type.empty()) {
        DxilTranslation translation;
        FlatProgram& flat = translation.flat;
        FlattenProgram(program, info, flat, runtime_info);
        // 8 bytes a word, so that the file's arrays sit where they must
        std::vector<u64> bytes((dxil_ir_file_size(&flat.view) + 7) / 8);
        const size_t size =
            dxil_ir_file_write(&flat.view, bytes.data(), bytes.size() * sizeof(u64));
        if (size != 0) {
            const std::string flat_filename = Common::StringFromFormat(
                "%s_0x%016" PRIx64 ".irflat.bin", Shader::NameOf(info.hw_stage), info.pgm_hash);
            const Common::FS::IOFile flat_file =
                IOFile{dump_dir / flat_filename, FileAccessMode::Create};
            flat_file.WriteRaw<u8>(bytes.data(), size);
        }

        // And what the DXIL translator makes of it: the shader as a container, or one line
        // saying what stopped it. The translator is not used for drawing yet; a dump is
        // where it first meets a game's own programs, on every renderer.
        const bool is_program = dxil_ir_file_check(&flat.view) != 0;
        const size_t container_size = is_program ? TranslateToDxil(translation) : 0;
        const std::vector<u8>& container = translation.container;
        const dxil_module_t* const module = translation.module;
        std::string refused;
        if (!is_program) {
            // A value or a block the program's own lists do not hold
            refused = "refused NotAProgram";
        } else if (!module) {
            refused = "refused NoRoomInModule";
        } else if (container_size == 0) {
            const dxil_emit_result_t& result = *translation.result;
            if (result.refused_opcode < DXIL_IR_OP_COUNT) {
                const std::string_view name = NameOf(static_cast<Opcode>(result.refused_opcode));
                refused = Common::StringFromFormat("refused %.*s at instruction %u",
                                                   static_cast<int>(name.size()), name.data(),
                                                   result.refused_inst);
            } else if (result.refused_attribute != DXIL_EMIT_NO_ATTRIBUTE) {
                refused = Common::StringFromFormat(
                    "refused %s attribute %u", result.refused_attribute_output ? "output" : "input",
                    result.refused_attribute);
            } else if (flat.view.stage != DXIL_SHADER_VERTEX &&
                       flat.view.stage != DXIL_SHADER_PIXEL &&
                       flat.view.stage != DXIL_SHADER_COMPUTE &&
                       flat.view.stage != DXIL_SHADER_GEOMETRY) {
                refused = "refused Stage";
            } else if (flat.view.stage == DXIL_SHADER_GEOMETRY && result.refused_inst == 0 &&
                       flat.view.inst_count != 0 &&
                       (flat.view.geometry_input == 0 || flat.view.geometry_output == 0 ||
                        flat.view.geometry_max_vertices == 0 ||
                        flat.view.geometry_max_vertices > 1024 ||
                        flat.view.geometry_instances == 0 || flat.view.geometry_instances > 32)) {
                // A primitive DXIL has none for, or more vertices or runs than Direct3D's
                refused = Common::StringFromFormat(
                    "refused Geometry %u %u %u %u", flat.view.geometry_input,
                    flat.view.geometry_output, flat.view.geometry_max_vertices,
                    flat.view.geometry_instances);
            } else if (flat.view.stage == DXIL_SHADER_COMPUTE &&
                       (flat.view.group_size[0] == 0 || flat.view.group_size[1] == 0 ||
                        flat.view.group_size[2] == 0 ||
                        flat.view.group_size[0] * flat.view.group_size[1] *
                                flat.view.group_size[2] >
                            1024)) {
                // More threads a group than Direct3D runs, or none said
                refused =
                    Common::StringFromFormat("refused GroupSize %u %u %u", flat.view.group_size[0],
                                             flat.view.group_size[1], flat.view.group_size[2]);
            } else if (!dxil_module_ok(module)) {
                refused = "refused NoRoomInModule";
            } else {
                refused = "refused Structure or Container";
            }
        }
        const std::string dxil_filename = Common::StringFromFormat(
            "%s_0x%016" PRIx64 "%s", Shader::NameOf(info.hw_stage), info.pgm_hash,
            container_size != 0 ? ".dxil" : ".dxil.refused.txt");
        const Common::FS::IOFile dxil_file =
            IOFile{dump_dir / dxil_filename, FileAccessMode::Create};
        if (container_size != 0) {
            dxil_file.WriteRaw<u8>(container.data(), container_size);
        } else {
            dxil_file.WriteString(refused + '\n');
        }
    }
}

} // namespace Shader::IR
