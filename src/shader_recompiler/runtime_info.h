// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "common/types.h"
#include "shader_recompiler/frontend/translate/gcn_translate.h"
#include "shader_recompiler/gcn_runtime_info.h"
#include "video_core/amdgpu/pixel_format.h"
#include "video_core/amdgpu/regs_shader.h"
#include "video_core/amdgpu/regs_vertex.h"

namespace Shader {

/// What the console runs a shader as: GCN_HARDWARE_*, under the names the C++ has for them
struct HwStage {
    enum : u32 {
        Fragment = GCN_HARDWARE_PIXEL,
        Vertex = GCN_HARDWARE_VERTEX,
        Geometry = GCN_HARDWARE_GEOMETRY,
        Export = GCN_HARDWARE_EXPORT,
        Hull = GCN_HARDWARE_HULL,
        Local = GCN_HARDWARE_LOCAL,
        Compute = GCN_HARDWARE_COMPUTE,
    };
    u32 number{};

    constexpr HwStage() = default;
    constexpr HwStage(u32 number_) : number{number_} {}
    constexpr operator u32() const {
        return number;
    }
};

/// What a shader is: GCN_STAGE_*. Vertex intentionally comes after TCS/TES due to order of
/// compilation
struct SwStage {
    enum : u32 {
        Fragment = GCN_STAGE_PIXEL,
        TessellationControl = GCN_STAGE_HULL,
        TessellationEval = GCN_STAGE_DOMAIN,
        Vertex = GCN_STAGE_VERTEX,
        Geometry = GCN_STAGE_GEOMETRY,
        Compute = GCN_STAGE_COMPUTE,
        NumLogicalStages,
    };
    u32 number{};

    constexpr SwStage() = default;
    constexpr SwStage(u32 number_) : number{number_} {}
    constexpr operator u32() const {
        return number;
    }
};

constexpr u32 MaxStageTypes = SwStage::NumLogicalStages;

/// The stage's short name: fs, vs, gs, es, hs, ls or cs
inline const char* NameOf(HwStage stage) {
    return gcn_stage_name(stage);
}

static constexpr u32 MaxColorBuffers = GCN_RUNTIME_TARGETS;

/// gcn_target_info_t with what it is of
struct PsColorBuffer {
    AmdGpu::DataFormat data_format : 6;
    AmdGpu::NumberFormat num_format : 4;
    AmdGpu::NumberConversion num_conversion : 3;
    AmdGpu::ShaderExportFormat export_format : 4;
    u32 blend_self_scale : 1;
    AmdGpu::CompMapping swizzle;

    bool operator==(const PsColorBuffer& other) const = default;
};
static_assert(sizeof(PsColorBuffer) == sizeof(gcn_target_info_t));

// The C code has the numbers of these
static_assert(u32(AmdGpu::PrimitiveType::PointList) == 1 &&
              u32(AmdGpu::PrimitiveType::LineStrip) == 3 &&
              u32(AmdGpu::PrimitiveType::TriangleStrip) == 6 &&
              u32(AmdGpu::PrimitiveType::AdjLineList) == 10 &&
              u32(AmdGpu::PrimitiveType::AdjTriangleList) == 12 &&
              u32(AmdGpu::PrimitiveType::AdjTriangleStrip) == 13 &&
              u32(AmdGpu::PrimitiveType::RectList) == 17 &&
              u32(AmdGpu::GsOutputPrimitiveType::TriangleStrip) == 2 &&
              u32(AmdGpu::TessellationType::Isoline) == 0 &&
              u32(AmdGpu::TessellationType::Quad) == 2);
static_assert(sizeof(AmdGpu::PsInput) == sizeof(u32) && GCN_COLOR_TARGETS == GCN_RUNTIME_TARGETS);

/**
 * Stores information relevant to shader compilation sourced from liverpool registers.
 * It may potentially differ with the same shader module so must be checked.
 * It's also possible to store any other custom information that needs to be part of shader key.
 */
struct RuntimeInfo : gcn_runtime_info_t {
    void Initialize(HwStage stage, SwStage l_stage) {
        gcn_runtime_begin(this, stage, l_stage);
    }

    bool operator==(const RuntimeInfo& other) const noexcept {
        return gcn_runtime_is_equal(this, &other) != 0;
    }
};

} // namespace Shader
