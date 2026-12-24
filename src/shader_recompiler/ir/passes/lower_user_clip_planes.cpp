// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <array>

#include "common/logging/log.h"
#include "shader_recompiler/info.h"
#include "shader_recompiler/ir/basic_block.h"
#include "shader_recompiler/ir/ir_emitter.h"
#include "shader_recompiler/ir/program.h"
#include "shader_recompiler/profile.h"

namespace Shader::Optimization {

static constexpr u32 NumUserClipPlanes = 6;

// Lowers the fixed-function user clip planes in PA_CL_UCP_*, enabled by the UCP_ENA bits of
// PA_CL_CLIP_CNTL, to clip distances. Planes apply to the post-transform position and change per
// draw, so they are supplied through a per-draw uniform buffer.
void LowerUserClipPlanes(IR::Program& program, const RuntimeInfo& runtime_info) {
    Info& info = program.info;
    if (info.hw_stage != HwStage::Vertex) {
        return;
    }

    const u32 binding = static_cast<u32>(info.buffers.size());
    info.buffers.push_back(BufferResource{
        .used_types = IR::Type::F32,
        .buffer_type = BufferType::ClipPlanes,
    });

    const u32 enabled_mask = runtime_info.hw.vs.user_clip_plane_mask;
    if (enabled_mask == 0) {
        return;
    }

    // GCN clips against user planes and shader-exported distances independently, but both share
    // the eight ClipDistance slots here, and the guest's exports own their indices. Lowering is
    // skipped for such shaders, which restores the previous behavior of clipping by the exported
    // distances alone.
    for (u32 i = 0; i < runtime_info.hw.vs.num_outputs; ++i) {
        for (const Shader::Output output : runtime_info.hw.vs.outputs[i]) {
            if (output >= Output::ClipDist0 && output <= Output::ClipDist7) {
                LOG_WARNING(Render_Vulkan,
                            "Skipping user clip plane lowering: shader 0x%" PRIx64
                            " exports its own clip "
                            "distances",
                            info.pgm_hash);
                return;
            }
        }
    }

    // Clip distances are computed from the final exported position.
    std::array<IR::Value, 4> position{};
    IR::Block* target_block{};
    IR::Block::iterator target_it{};
    for (IR::Block* const block : program.blocks) {
        for (auto inst = block->begin(); inst != block->end(); ++inst) {
            if (inst->GetOpcode() != IR::Opcode::SetAttribute ||
                inst->Arg(0).Attribute() != IR::Attribute::Position0) {
                continue;
            }
            position[inst->Arg(2).U32()] = inst->Arg(1);
            target_block = block;
            target_it = std::next(inst);
        }
    }
    if (std::ranges::any_of(position, [](const IR::Value& v) { return v.IsEmpty(); })) {
        return;
    }

    IR::IREmitter ir{*target_block, target_it};
    const IR::U32 handle = ir.Imm32(binding);
    for (u32 plane = 0; plane < NumUserClipPlanes; ++plane) {
        if (((enabled_mask >> plane) & 1) == 0) {
            continue;
        }
        // Each plane equation is four consecutive dwords, matching the upload in BindBuffers.
        const IR::Value equation = ir.LoadBufferF32(4, handle, ir.Imm32(plane * 4), {});
        IR::F32 distance{ir.FPMul(IR::F32{position[0]}, IR::F32{ir.CompositeExtract(equation, 0)})};
        for (u32 comp = 1; comp < 4; ++comp) {
            distance = IR::F32{ir.FPFma(IR::F32{position[comp]},
                                        IR::F32{ir.CompositeExtract(equation, comp)}, distance)};
        }
        ir.SetAttribute(IR::Attribute::ClipDistance, distance, plane);
    }
}

// An indirect draw's first vertex and instance, read from the draw's own arguments where the
// device does not tell the shader what they are
void LowerDrawStart(IR::Program& program, const Profile& profile) {
    Info& info = program.info;
    if (!profile.numbers_from_draw_start || info.sw_stage != SwStage::Vertex) {
        return;
    }
    u32 binding = ~0u;
    for (IR::Block* const block : program.blocks) {
        for (auto inst = block->begin(); inst != block->end(); ++inst) {
            if (inst->GetOpcode() != IR::Opcode::GetAttributeU32) {
                continue;
            }
            const IR::Attribute attribute = inst->Arg(0).Attribute();
            if (attribute != IR::Attribute::BaseVertex &&
                attribute != IR::Attribute::BaseInstance) {
                continue;
            }
            if (binding == ~0u) {
                binding = static_cast<u32>(info.buffers.size());
                info.buffers.push_back(BufferResource{
                    .used_types = IR::Type::U32,
                    .buffer_type = BufferType::DrawStart,
                });
            }
            IR::IREmitter ir{*block, inst};
            inst->ReplaceUsesWithAndRemove(
                ir.LoadBufferU32(1, ir.Imm32(binding),
                                 ir.Imm32(attribute == IR::Attribute::BaseVertex ? 0u : 1u), {}));
        }
    }
}

} // namespace Shader::Optimization
