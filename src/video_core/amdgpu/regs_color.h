// SPDX-FileCopyrightText: Copyright 2025 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "video_core/amdgpu/pixel_format.h"
#include "video_core/amdgpu/targets.h"
#include "video_core/amdgpu/tiling.h"

namespace AmdGpu {

static constexpr u32 NUM_COLOR_BUFFERS = 8;

using BlendConstants = float[4];

struct BlendControl {
    enum class BlendFactor : u32 {
        Zero = 0,
        One = 1,
        SrcColor = 2,
        OneMinusSrcColor = 3,
        SrcAlpha = 4,
        OneMinusSrcAlpha = 5,
        DstAlpha = 6,
        OneMinusDstAlpha = 7,
        DstColor = 8,
        OneMinusDstColor = 9,
        SrcAlphaSaturate = 10,
        ConstantColor = 13,
        OneMinusConstantColor = 14,
        Src1Color = 15,
        InvSrc1Color = 16,
        Src1Alpha = 17,
        InvSrc1Alpha = 18,
        ConstantAlpha = 19,
        OneMinusConstantAlpha = 20,
    };

    enum class BlendFunc : u32 {
        Add = 0,
        Subtract = 1,
        Min = 2,
        Max = 3,
        ReverseSubtract = 4,
    };

    BlendFactor color_src_factor : 5;
    BlendFunc color_func : 3;
    BlendFactor color_dst_factor : 5;
    u32 : 3;
    BlendFactor alpha_src_factor : 5;
    BlendFunc alpha_func : 3;
    BlendFactor alpha_dst_factor : 5;
    u32 separate_alpha_blend : 1;
    u32 enable : 1;
    u32 disable_rop3 : 1;

    bool operator==(const BlendControl& other) const = default;
};

struct ColorControl {
    enum class OperationMode : u32 {
        Disable = 0u,
        Normal = 1u,
        EliminateFastClear = 2u,
        Resolve = 3u,
        Err = 4u,
        FmaskDecompress = 5u,
    };
    enum class LogicOp : u32 {
        Clear = 0x00,
        Nor = 0x11,
        AndInverted = 0x22,
        CopyInverted = 0x33,
        AndReverse = 0x44,
        Invert = 0x55,
        BrushXor = 0x5a,
        Xor = 0x66,
        Nand = 0x77,
        And = 0x88,
        Equiv = 0x99,
        Noop = 0xAA,
        OrInverted = 0xBB,
        Copy = 0xCC,
        OrReverse = 0xDD,
        Or = 0xEE,
        Set = 0xFF,
    };

    u32 disable_dual_quad : 1;
    u32 : 2;
    u32 degamma_enable : 1;
    OperationMode mode : 3;
    u32 : 9;
    LogicOp rop3 : 8;
};

} // namespace AmdGpu
