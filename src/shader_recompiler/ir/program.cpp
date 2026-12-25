// SPDX-FileCopyrightText: Copyright 2021 yuzu Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <cstdio>
#include <cstring>

#include "common/io_file.h"
#include "common/path_util.h"
#include "core/emulator_settings.h"
#include "shader_recompiler/backend/dxil/dxil_flatten.h"
#include "shader_recompiler/backend/dxil/dxil_ir_file.h"
#include "shader_recompiler/ir/ir_text.h"
#include "shader_recompiler/ir/program.h"

namespace Shader::IR {

namespace {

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

void FlattenProgram(const Program& program, const Info& info, dxil_ir_program_t& flat,
                    const RuntimeInfo* runtime_info) {
    flat = {};
    dxil_flatten(&flat, CBlocks(program.blocks), static_cast<u32>(program.blocks.size()),
                 CNodes(program.syntax_list), static_cast<u32>(program.syntax_list.size()));
    auto* const images = static_cast<dxil_ir_image_t*>(ir_scratch_take(
        program.blocks.front()->pool, info.images.size() * sizeof(dxil_ir_image_t)));
    for (const ImageResource& desc : info.images) {
        images[flat.image_count++] = FlatImage(desc, info);
    }
    flat.images = images;

    // The buffer the recompiler gathers the user data registers and constants in: the same
    // place among the program's buffers as the SPIR-V backend's
    flat.user_data_buffer = DXIL_IR_NO_BUFFER;
    for (size_t i = 0; i < info.buffers.size(); ++i) {
        if (info.buffers[i].buffer_kind == GCN_BUFFER_USER_DATA) {
            flat.user_data_buffer = static_cast<u32>(i);
        }
    }
    if (runtime_info && info.hw_stage == HwStage::Geometry) {
        const auto& gs = runtime_info->hw.gs;
        // The same primitives the SPIR-V backend's execution modes say
        switch (gs.in_primitive) {
        case AmdGpu::PrimitiveType::PointList:
            flat.geometry_input = DXIL_IR_GEOMETRY_INPUT_POINT;
            break;
        case AmdGpu::PrimitiveType::LineList:
        case AmdGpu::PrimitiveType::LineStrip:
            flat.geometry_input = DXIL_IR_GEOMETRY_INPUT_LINE;
            break;
        case AmdGpu::PrimitiveType::TriangleList:
        case AmdGpu::PrimitiveType::TriangleStrip:
        case AmdGpu::PrimitiveType::RectList:
            flat.geometry_input = DXIL_IR_GEOMETRY_INPUT_TRIANGLE;
            break;
        case AmdGpu::PrimitiveType::AdjTriangleList:
            flat.geometry_input = DXIL_IR_GEOMETRY_INPUT_TRIANGLE_ADJACENCY;
            break;
        case AmdGpu::PrimitiveType::AdjLineList:
            flat.geometry_input = DXIL_IR_GEOMETRY_INPUT_LINE_ADJACENCY;
            break;
        default:
            break;
        }
        switch (gs.out_primitive[0]) {
        case AmdGpu::GsOutputPrimitiveType::PointList:
            flat.geometry_output = DXIL_IR_GEOMETRY_OUTPUT_POINT_LIST;
            break;
        case AmdGpu::GsOutputPrimitiveType::LineStrip:
            flat.geometry_output = DXIL_IR_GEOMETRY_OUTPUT_LINE_STRIP;
            break;
        case AmdGpu::GsOutputPrimitiveType::TriangleStrip:
            flat.geometry_output = DXIL_IR_GEOMETRY_OUTPUT_TRIANGLE_STRIP;
            break;
        default:
            break;
        }
        flat.geometry_max_vertices = gs.output_vertices;
        flat.geometry_instances = gs.num_invocations;
    }
    // What the SPIR-V backend does to the position as the shader ends (EmitEpilogue); the
    // window's scale is in a buffer after the program's own
    if (runtime_info && info.hw_stage == HwStage::Vertex) {
        const HwVertexRuntimeInfo& vs = runtime_info->hw.vs;
        flat.position_changes =
            (vs.emulate_depth_negative_one_to_one ? DXIL_IR_POSITION_DEPTH_FROM_MINUS_W : 0u) |
            (vs.clip_disable ? DXIL_IR_POSITION_WINDOW : 0u) |
            (vs.turn_y ? DXIL_IR_POSITION_TURN_Y : 0u);
        if (vs.clip_disable) {
            flat.position_buffer = static_cast<u32>(info.buffers.size());
        }
    }
    // Whole numbers go to a target of them as they are (SPIR-V: the output's type)
    if (runtime_info && info.hw_stage == HwStage::Fragment) {
        for (u32 i = 0; i < MaxColorBuffers; ++i) {
            const AmdGpu::NumberFormat num_format = runtime_info->hw.fs.color_buffers[i].num_format;
            if (AmdGpu::IsInteger(num_format)) {
                flat.target_types |=
                    (num_format == AmdGpu::NumberFormat::Uint ? u32(DXIL_SIGNATURE_UINT32)
                                                              : u32(DXIL_SIGNATURE_SINT32))
                    << (i * 2);
            }
        }
    }
    flat.stage = FlatStage(info.hw_stage);
    for (u32 i = 0; i < 3; ++i) {
        flat.group_size[i] = runtime_info && info.hw_stage == HwStage::Compute
                                 ? runtime_info->hw.cs.workgroup_size[i]
                                 : 0;
    }
    flat.shared_memory_size =
        runtime_info && info.hw_stage == HwStage::Compute
            ? runtime_info->hw.cs.shared_memory_size + info.shared_memory_scratch_size
            : 0;
}

/// A dump of @info's shader: a file of @size bytes, named after it with @suffix behind
static void DumpFile(const Info& info, const char* kind, const char* suffix, const void* bytes,
                     size_t size) {
    using namespace Common::FS;
    const std::filesystem::path dump_dir = GetUserPath(PathType::ShaderDir) / "dumps";
    if (!Common::FS::Exists(dump_dir)) {
        Common::FS::CreateDirectories(dump_dir);
    }
    char name[128];
    snprintf(name, sizeof(name), "%s_0x%016" PRIx64 ".%s%s", Shader::NameOf(info.hw_stage),
             info.pgm_hash, kind, suffix);
    const Common::FS::IOFile file = IOFile{dump_dir / name, FileAccessMode::Create};
    file.WriteRaw<u8>(bytes, size);
}

/// The finished program as the C backends take it, with nothing rounded and its images' kinds:
/// what tools/dxil_ir_text.c reads to put a game's shaders through a backend without the game.
/// And what the DXIL translator makes of it: the shader as a container, or one line saying what
/// stopped it. A dump is where the translator meets a game's own programs on every renderer.
static void DumpFlat(const Program& program, const Info& info, const RuntimeInfo* runtime_info) {
    ir_inst_pool_t* const pool = program.blocks.front()->pool;
    dxil_ir_program_t flat;
    FlattenProgram(program, info, flat, runtime_info);
    const size_t room = dxil_ir_file_size(&flat);
    void* const bytes = ir_scratch_take(pool, room);
    if (const size_t size = dxil_ir_file_write(&flat, bytes, room); size != 0) {
        DumpFile(info, "", "irflat.bin", bytes, size);
    }
    char reason[DXIL_REASON_ROOM + 1] = "refused NotAProgram";
    // One whose lists do not hold a value or a block it names is not the translator's to take
    if (dxil_ir_file_check(&flat) != 0) {
        dxil_translation_t translation;
        if (dxil_translate(&translation, &flat, pool)) {
            DumpFile(info, "", "dxil", translation.container, translation.container_size);
            return;
        }
        dxil_translation_refusal(&translation, &flat, reason);
    }
    std::strcat(reason, "\n");
    DumpFile(info, "", "dxil.refused.txt", reason, std::strlen(reason));
}

void DumpProgram(const Program& program, const Info& info, const char* type,
                 const RuntimeInfo* runtime_info) {
    if (!emu_settings_get_dump_shaders()) {
        return;
    }
    ir_inst_pool_t* const pool = program.blocks.front()->pool;
    ir_text_t text{.pool = pool};
    ir_text_t structure{.pool = pool};
    ir_write_program(&text, &structure, CBlocks(program.blocks),
                     static_cast<u32>(program.blocks.size()), CNodes(program.syntax_list),
                     static_cast<u32>(program.syntax_list.size()));
    DumpFile(info, type, "irprogram.txt", text.characters, text.text_size);
    DumpFile(info, type, "asl.txt", structure.characters, structure.text_size);
    // The earlier dumps are of a program not yet in its final structure
    if (*type == '\0') {
        DumpFlat(program, info, runtime_info);
        ir_scratch_reset(pool);
    }
}

} // namespace Shader::IR
