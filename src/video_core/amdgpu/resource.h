// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <cstring>
#include "common/alignment.h"
#include "common/assert.h"
#include "common/bit_field.h"
#include "video_core/amdgpu/pixel_format.h"
#include "video_core/amdgpu/tiling.h"

namespace AmdGpu {

enum class ImageType : u64 {
    Invalid = 0,
    Color1D = 8,
    Color2D = 9,
    Color3D = 10,
    Cube = 11,
    Color1DArray = 12,
    Color2DArray = 13,
    Color2DMsaa = 14,
    Color2DMsaaArray = 15,
};

constexpr const char* NameOf(ImageType type) {
    switch (type) {
    case ImageType::Invalid:
        return "Invalid";
    case ImageType::Color1D:
        return "Color1D";
    case ImageType::Color2D:
        return "Color2D";
    case ImageType::Color3D:
        return "Color3D";
    case ImageType::Cube:
        return "Cube";
    case ImageType::Color1DArray:
        return "Color1DArray";
    case ImageType::Color2DArray:
        return "Color2DArray";
    case ImageType::Color2DMsaa:
        return "Color2DMsaa";
    case ImageType::Color2DMsaaArray:
        return "Color2DMsaaArray";
    default:
        return "Unknown";
    }
}

struct Image {
    u64 base_address : 38;
    u64 mtype_l2 : 2;
    u64 min_lod : 12;
    u64 data_format : 6;
    u64 num_format : 4;
    u64 mtype : 2;

    u64 width : 14;
    u64 height : 14;
    u64 perf_modulation : 3;
    u64 interlaced : 1;
    u64 dst_sel_x : 3;
    u64 dst_sel_y : 3;
    u64 dst_sel_z : 3;
    u64 dst_sel_w : 3;
    u64 base_level : 4;
    u64 last_level : 4;
    u64 tiling_index : 5;
    u64 pow2pad : 1;
    u64 mtype2 : 1;
    u64 atc : 1;
    u64 type : 4; // overlaps with V# type, so shouldn't be 0 for buffer

    u64 depth : 13;
    u64 pitch : 14;
    u64 : 5;
    u64 base_array : 13;
    u64 last_array : 13;
    u64 : 6;
    u64 min_lod_warn : 12;
    u64 counter_bank_id : 8;
    u64 lod_hw_cnt_en : 1;
    /// Neo-mode only
    u64 compression_en : 1;
    /// Neo-mode only
    u64 alpha_is_on_msb : 1;
    /// Neo-mode only
    u64 color_transform : 1;
    /// Neo-mode only
    u64 alt_tile_mode : 1;
    u64 : 39;

    static constexpr Image Null(bool is_depth) {
        Image image{};
        image.data_format = u64(is_depth ? DataFormat::Format32 : DataFormat::Format8_8_8_8);
        image.num_format = u64(is_depth ? NumberFormat::Float : NumberFormat::Unorm);
        image.dst_sel_x = u64(CompSwizzle::Red);
        image.dst_sel_y = u64(CompSwizzle::Green);
        image.dst_sel_z = u64(CompSwizzle::Blue);
        image.dst_sel_w = u64(CompSwizzle::Alpha);
        image.tiling_index = AMDGPU_TILE_THIN_1D_THIN;
        image.type = u64(ImageType::Color2D);
        return image;
    }

    bool Valid() const {
        return (type & 0x8u) != 0;
    }

    VAddr Address() const {
        return base_address << 8;
    }

    operator bool() const noexcept {
        return base_address != 0;
    }

    CompMapping DstSelect() const {
        const CompMapping dst_sel{
            .r = CompSwizzle(dst_sel_x),
            .g = CompSwizzle(dst_sel_y),
            .b = CompSwizzle(dst_sel_z),
            .a = CompSwizzle(dst_sel_w),
        };
        return RemapSwizzle(DataFormat(data_format), dst_sel);
    }

    u32 Pitch() const {
        return pitch + 1;
    }

    [[nodiscard]] u32 NumLayers() const noexcept {
        // Depth is the number of layers for Array images.
        u32 slices = depth + 1;
        const ImageType image_type = GetType();
        if (image_type == ImageType::Color3D) {
            // Depth is the actual texture depth for 3D images.
            slices = 1;
        } else if (image_type == ImageType::Cube) {
            // Depth is the number of full cubes for Cube images.
            slices *= 6;
        }
        if (pow2pad) {
            slices = Common::BitCeil(slices);
        }
        return slices;
    }

    u32 NumLevels() const {
        if (GetType() == ImageType::Color2DMsaa || GetType() == ImageType::Color2DMsaaArray) {
            return 1;
        }
        return last_level + 1;
    }

    u32 NumSamples() const {
        if (GetType() == ImageType::Color2DMsaa || GetType() == ImageType::Color2DMsaaArray) {
            return 1u << last_level;
        }
        return 1;
    }

    ImageType GetType() const noexcept {
        return static_cast<ImageType>(type);
    }

    DataFormat GetDataFmt() const noexcept {
        return RemapDataFormat(DataFormat(data_format));
    }

    NumberFormat GetNumberFmt() const noexcept {
        return RemapNumberFormat(NumberFormat(num_format), DataFormat(data_format));
    }

    NumberConversion GetNumberConversion() const noexcept {
        return MapNumberConversion(NumberFormat(num_format), DataFormat(data_format));
    }

    u32 GetTileMode() const {
        return static_cast<u32>(tiling_index);
    }

    bool IsTiled() const {
        return GetTileMode() != AMDGPU_TILE_DISPLAY_LINEAR_ALIGNED &&
               GetTileMode() != AMDGPU_TILE_DISPLAY_LINEAR_GENERAL;
    }

    u8 GetBankSwizzle() const {
        const u32 tile_mode = GetTileMode();
        const DataFormat dfmt = GetDataFmt();
        if (!alt_tile_mode || dfmt == DataFormat::FormatInvalid ||
            !amdgpu_tile_mode(tile_mode)->is_macro) {
            return 0;
        }
        const u32 bpp = NumBitsPerElement(dfmt);
        const u32 banks = amdgpu_macro_mode(tile_mode, bpp, NumSamples())->alt_banks;
        return (((banks - 1) << 4) & base_address) >> 4;
    }
};
static_assert(sizeof(Image) == 32); // 256bits

} // namespace AmdGpu
