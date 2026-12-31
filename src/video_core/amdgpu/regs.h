// SPDX-FileCopyrightText: Copyright 2025 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "common/types.h"
#include "video_core/amdgpu/registers.h"

namespace AmdGpu {

static constexpr u32 NUM_COLOR_BUFFERS = 8;
static constexpr u32 NUM_VIEWPORTS = 16;
static constexpr u32 NUM_CLIP_PLANES = 6;
static constexpr u32 NUM_USER_DATA = 16;

/// The register file: its words, which registers.h has the numbers of and the starting values of
union Regs {
    static constexpr u32 NumRegs = AMDGPU_REGS_COUNT;
    static constexpr u32 UconfigRegWordOffset = AMDGPU_REGS_USER_CONFIG;
    static constexpr u32 ContextRegWordOffset = AMDGPU_REGS_CONTEXT;
    static constexpr u32 ConfigRegWordOffset = AMDGPU_REGS_CONFIG;
    static constexpr u32 ShRegWordOffset = AMDGPU_REGS_SHADER;

    u32 reg_array[NumRegs];

    void SetDefaults() {
        amdgpu_registers_set_defaults(reg_array);
    }
};

} // namespace AmdGpu
