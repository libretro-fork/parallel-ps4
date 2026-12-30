// SPDX-FileCopyrightText: Copyright 2025 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "video_core/amdgpu/registers.h"
#include "video_core/amdgpu/regs_color.h"
#include "video_core/amdgpu/regs_depth.h"
#include "video_core/amdgpu/regs_primitive.h"
#include "video_core/amdgpu/regs_shader.h"
#include "video_core/amdgpu/regs_texture.h"
#include "video_core/amdgpu/regs_vertex.h"

struct amdgpu_viewport_regs; // video_core/amdgpu/viewports.h
struct amdgpu_viewport;
struct amdgpu_area;

namespace AmdGpu {

/// The register file: its words, which registers.h has the numbers of. (It was a union of them
/// with a structure that named each register; nothing reads through names any more.)
union Regs {
    static constexpr u32 NumRegs = 0xD000;
    static constexpr u32 UconfigRegWordOffset = 0xC000;
    static constexpr u32 ContextRegWordOffset = 0xA000;
    static constexpr u32 ConfigRegWordOffset = 0x2000;
    static constexpr u32 ShRegWordOffset = 0x2C00;

    u32 reg_array[NumRegs];

    /// Whether what is drawn is not clipped: the registers say so (PA_CL_CLIP_CNTL's bit 16), or
    /// it is rectangles
    bool IsClipDisabled() const {
        return (reg_array[AMDGPU_REG_CLIPPER_CONTROL] >> 16 & 1u) != 0 ||
               reg_array[AMDGPU_REG_PRIMITIVE_TYPE] == u32(PrimitiveType::RectList);
    }

    void SetDefaults();
};

} // namespace AmdGpu
