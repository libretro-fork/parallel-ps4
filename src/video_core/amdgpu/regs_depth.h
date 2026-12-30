// SPDX-FileCopyrightText: Copyright 2025 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "common/assert.h"
#include "common/types.h"
#include "video_core/amdgpu/targets.h"
#include "video_core/amdgpu/tiling.h"

namespace AmdGpu {

enum class CompareFunc : u32 {
    Never = 0,
    Less = 1,
    Equal = 2,
    LessEqual = 3,
    Greater = 4,
    NotEqual = 5,
    GreaterEqual = 6,
    Always = 7,
};

struct DepthControl {
    u32 stencil_enable : 1;
    u32 depth_enable : 1;
    u32 depth_write_enable : 1;
    u32 depth_bounds_enable : 1;
    CompareFunc depth_func : 3;
    u32 backface_enable : 1;
    CompareFunc stencil_ref_func : 3;
    u32 : 9;
    CompareFunc stencil_bf_func : 3;
    u32 : 7;
    u32 enable_color_writes_on_depth_fail : 1;
    u32 disable_color_writes_on_depth_pass : 1;
};

enum class StencilFunc : u32 {
    Keep = 0,
    Zero = 1,
    Ones = 2,
    ReplaceTest = 3,
    ReplaceOp = 4,
    AddClamp = 5,
    SubClamp = 6,
    Invert = 7,
    AddWrap = 8,
    SubWrap = 9,
    And = 10,
    Or = 11,
    Xor = 12,
    Nand = 13,
    Nor = 14,
    Xnor = 15,
};

struct StencilControl {
    StencilFunc stencil_fail_front : 4;
    StencilFunc stencil_zpass_front : 4;
    StencilFunc stencil_zfail_front : 4;
    StencilFunc stencil_fail_back : 4;
    StencilFunc stencil_zpass_back : 4;
    StencilFunc stencil_zfail_back : 4;
};

struct StencilRefMask {
    u8 stencil_test_val;
    u8 stencil_mask;
    u8 stencil_write_mask;
    u8 stencil_op_val;
};

struct DepthRenderControl {
    u32 depth_clear_enable : 1;
    u32 stencil_clear_enable : 1;
    u32 depth_copy : 1;
    u32 stencil_copy : 1;
    u32 resummarize_enable : 1;
    u32 stencil_compress_disable : 1;
    u32 depth_compress_disable : 1;
    u32 copy_centroid : 1;
    u32 copy_sample : 4;
    u32 decompress_enable : 1;
};

struct DepthView {
    u32 slice_start : 11;
    u32 : 2;
    u32 slice_max : 11;
    u32 z_read_only : 1;
    u32 stencil_read_only : 1;

    u32 NumSlices() const {
        return slice_max + 1u;
    }
};

struct DepthBuffer {
    enum class ZFormat : u32 {
        Invalid = 0,
        Z16 = 1,
        Z32Float = 3,
    };

    enum class StencilFormat : u32 {
        Invalid = 0,
        Stencil8 = 1,
    };

    struct ZInfo {
        ZFormat format : 2;
        u32 num_samples : 2;
        u32 : 9;
        u32 tile_split : 3;
        u32 : 4;
        u32 tile_mode_index : 3;
        u32 decompress_on_n_zplanes : 4;
        u32 allow_expclear : 1;
        u32 read_size : 1;
        u32 tile_surface_enable : 1;
        u32 clear_disallowed : 1;
        u32 zrange_precision : 1;
    } z_info;
    struct {
        StencilFormat format : 1;
    } stencil_info;
    u32 z_read_base;
    u32 stencil_read_base;
    u32 z_write_base;
    u32 stencil_write_base;
    struct {
        u32 pitch_tile_max : 11;
        u32 height_tile_max : 11;
    } depth_size;
    struct {
        u32 tile_max : 22;
    } depth_slice;

    /// The registers as words (targets.h)
    const u32* Words() const {
        return reinterpret_cast<const u32*>(this);
    }

    bool DepthValid() const {
        return DepthAddress() != 0 && z_info.format != ZFormat::Invalid;
    }

    bool StencilValid() const {
        return StencilAddress() != 0 && stencil_info.format != StencilFormat::Invalid;
    }

    bool DepthWriteValid() const {
        return DepthWriteAddress() != 0 && z_info.format != ZFormat::Invalid;
    }

    bool StencilWriteValid() const {
        return StencilWriteAddress() != 0 && stencil_info.format != StencilFormat::Invalid;
    }

    u32 Pitch() const {
        return (depth_size.pitch_tile_max + 1) << 3;
    }

    u32 Height() const {
        return (depth_size.height_tile_max + 1) << 3;
    }

    u64 DepthAddress() const {
        return u64(z_read_base) << 8;
    }

    u64 StencilAddress() const {
        return u64(stencil_read_base) << 8;
    }

    u64 DepthWriteAddress() const {
        return u64(z_write_base) << 8;
    }

    u64 StencilWriteAddress() const {
        return u64(stencil_write_base) << 8;
    }

    u32 NumSamples() const {
        return 1u << z_info.num_samples; // spec doesn't say it is a log2
    }

    u32 NumBits() const {
        switch (z_info.format) {
        case ZFormat::Z32Float:
            return 32;
        case ZFormat::Z16:
            return 16;
        default:
            return 0;
        }
    }

    u32 GetDepthSliceSize() const {
        if (z_info.format == ZFormat::Invalid) {
            return 0;
        }
        const u32 bpe = NumBits() >> 3; // in bytes
        return (depth_slice.tile_max + 1) * 64 * bpe * NumSamples();
    }

    u32 GetStencilSliceSize() const {
        if (stencil_info.format == StencilFormat::Invalid) {
            return 0;
        }
        return (depth_slice.tile_max + 1) * 64 * 1 * NumSamples();
    }

    u32 GetTileMode() const {
        return z_info.tile_mode_index;
    }

    bool IsTiled() const {
        return GetTileMode() != AMDGPU_TILE_DISPLAY_LINEAR_ALIGNED &&
               GetTileMode() != AMDGPU_TILE_DISPLAY_LINEAR_GENERAL;
    }
};
static_assert(sizeof(DepthBuffer) == AMDGPU_DEPTH_WORDS * sizeof(u32));

} // namespace AmdGpu
