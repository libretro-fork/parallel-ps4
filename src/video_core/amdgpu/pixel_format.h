// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "common/assert.h"
#include "common/types.h"
#include "shader_recompiler/gcn_sharp.h"
#include "video_core/amdgpu/data_format.h"

namespace AmdGpu {

// Table 8.13 Data and Image Formats [Sea Islands Series Instruction Set Architecture]
enum class DataFormat : u32 {
    FormatInvalid = 0,
    Format8 = 1,
    Format16 = 2,
    Format8_8 = 3,
    Format32 = 4,
    Format16_16 = 5,
    Format10_11_11 = 6,
    Format11_11_10 = 7,
    Format10_10_10_2 = 8,
    Format2_10_10_10 = 9,
    Format8_8_8_8 = 10,
    Format32_32 = 11,
    Format16_16_16_16 = 12,
    Format32_32_32 = 13,
    Format32_32_32_32 = 14,
    Format5_6_5 = 16,
    Format1_5_5_5 = 17,
    Format5_5_5_1 = 18,
    Format4_4_4_4 = 19,
    Format8_24 = 20,
    Format24_8 = 21,
    FormatX24_8_32 = 22,
    FormatGB_GR = 32,
    FormatBG_RG = 33,
    Format5_9_9_9 = 34,
    FormatBc1 = 35,
    FormatBc2 = 36,
    FormatBc3 = 37,
    FormatBc4 = 38,
    FormatBc5 = 39,
    FormatBc6 = 40,
    FormatBc7 = 41,
    FormatFmask8_S2_F1 = 44,
    FormatFmask8_S4_F1 = 45,
    FormatFmask8_S8_F1 = 46,
    FormatFmask8_S2_F2 = 47,
    FormatFmask8_S4_F2 = 48,
    FormatFmask8_S4_F4 = 49,
    FormatFmask16_S16_F1 = 50,
    FormatFmask16_S8_F2 = 51,
    FormatFmask32_S16_F2 = 52,
    FormatFmask32_S8_F4 = 53,
    FormatFmask32_S8_F8 = 54,
    FormatFmask64_S16_F4 = 55,
    FormatFmask64_S16_F8 = 56,
    Format4_4 = 57,
    Format6_5_5 = 58,
    Format1 = 59,
    Format1_Reversed = 60,
    Format32_As_8 = 61,
    Format32_As_8_8 = 62,
    Format32_As_32_32_32_32 = 63,
};
constexpr u32 NUM_DATA_FMTS = static_cast<u32>(DataFormat::Format32_As_32_32_32_32) + 1;

enum class NumberFormat : u32 {
    Unorm = 0,
    Snorm = 1,
    Uscaled = 2,
    Sscaled = 3,
    Uint = 4,
    Sint = 5,
    SnormNz = 6,
    Float = 7,
    Srgb = 9,
    Ubnorm = 10,
    UbnormNz = 11,
    Ubint = 12,
    Ubscaled = 13,
};
constexpr u32 NUM_NUMBER_FMTS = static_cast<u32>(NumberFormat::Ubscaled) + 1;

enum class NumberClass : u8 {
    Float = 0,
    Sint = 1,
    Uint = 2,
};

enum class CompSwizzle : u8 {
    Zero = 0,
    One = 1,
    Red = 4,
    Green = 5,
    Blue = 6,
    Alpha = 7,
};

enum class NumberConversion : u32 {
    None = 0,
    UintToUscaled = 1,
    SintToSscaled = 2,
    UnormToUbnorm = 3,
    Sint8ToSnormNz = 4,
    Sint16ToSnormNz = 5,
    Uint32ToUnorm = 6,
    SrgbToNorm = 7,
};

union CompMapping {
    struct {
        CompSwizzle r;
        CompSwizzle g;
        CompSwizzle b;
        CompSwizzle a;
    };
    CompSwizzle array[4];

    bool operator==(const CompMapping& other) const {
        return r == other.r && g == other.g && b == other.b && a == other.a;
    }

    /// The four components of @data swizzled, in place
    template <typename T>
    void Apply(T (&data)[4]) const {
        const T in[4] = {data[0], data[1], data[2], data[3]};
        data[0] = ApplySingle(in, r);
        data[1] = ApplySingle(in, g);
        data[2] = ApplySingle(in, b);
        data[3] = ApplySingle(in, a);
    }

    /// Which components of a target whose components are these of the shader's are written, where
    /// @mask says which of the shader's are
    [[nodiscard]] u32 ApplyMask(u32 mask) const {
        u32 swizzled_mask{};
        for (u32 i = 0; i < 4; ++i) {
            swizzled_mask |= ((mask >> Map(i)) & 1) << i;
        }
        return swizzled_mask;
    }

    [[nodiscard]] CompMapping Inverse() const {
        CompMapping result{};
        InverseSingle(result.r, CompSwizzle::Red);
        InverseSingle(result.g, CompSwizzle::Green);
        InverseSingle(result.b, CompSwizzle::Blue);
        InverseSingle(result.a, CompSwizzle::Alpha);
        return result;
    }

    [[nodiscard]] u32 Map(u32 comp) const {
        const u32 swizzled_comp = u32(array[comp]);
        constexpr u32 min_comp = u32(AmdGpu::CompSwizzle::Red);
        return swizzled_comp >= min_comp ? swizzled_comp - min_comp : comp;
    }

private:
    template <typename T>
    T ApplySingle(const T* data, const CompSwizzle swizzle) const {
        switch (swizzle) {
        case CompSwizzle::Zero:
            return T(0);
        case CompSwizzle::One:
            return T(1);
        case CompSwizzle::Red:
            return data[0];
        case CompSwizzle::Green:
            return data[1];
        case CompSwizzle::Blue:
            return data[2];
        case CompSwizzle::Alpha:
            return data[3];
        default:
            UNREACHABLE();
        }
    }

    void InverseSingle(CompSwizzle& dst, const CompSwizzle target) const {
        if (r == target) {
            dst = CompSwizzle::Red;
        } else if (g == target) {
            dst = CompSwizzle::Green;
        } else if (b == target) {
            dst = CompSwizzle::Blue;
        } else if (a == target) {
            dst = CompSwizzle::Alpha;
        } else {
            dst = CompSwizzle::Zero;
        }
    }
};

static constexpr CompMapping IdentityMapping = {
    .r = CompSwizzle::Red,
    .g = CompSwizzle::Green,
    .b = CompSwizzle::Blue,
    .a = CompSwizzle::Alpha,
};

// The host's formats for the console's: gcn_sharp.h has them

inline DataFormat RemapDataFormat(const DataFormat format) {
    return static_cast<DataFormat>(gcn_map_data_format(static_cast<u32>(format)));
}

inline NumberFormat RemapNumberFormat(const NumberFormat format, const DataFormat data_format) {
    return static_cast<NumberFormat>(
        gcn_map_number_format(static_cast<u32>(format), static_cast<u32>(data_format)));
}

inline CompMapping RemapSwizzle(const DataFormat format, const CompMapping swizzle) {
    const u32 selectors =
        gcn_map_selectors(static_cast<u32>(format),
                          static_cast<u32>(swizzle.r) | static_cast<u32>(swizzle.g) << 3 |
                              static_cast<u32>(swizzle.b) << 6 | static_cast<u32>(swizzle.a) << 9);
    CompMapping result;
    result.r = static_cast<CompSwizzle>(selectors & 7);
    result.g = static_cast<CompSwizzle>(selectors >> 3 & 7);
    result.b = static_cast<CompSwizzle>(selectors >> 6 & 7);
    result.a = static_cast<CompSwizzle>(selectors >> 9 & 7);
    return result;
}

/// What the shader has to make of a number, as the host has no such format
inline NumberConversion MapNumberConversion(const NumberFormat num_fmt, const DataFormat data_fmt) {
    return static_cast<NumberConversion>(
        gcn_map_conversion(static_cast<u32>(num_fmt), static_cast<u32>(data_fmt)));
}

// gcn_sharp.h and resources.h have the numbers of these
static_assert(u32(DataFormat::Format2_10_10_10) == IR_FORMAT_2_10_10_10 &&
              u32(DataFormat::Format32_32_32_32) == IR_FORMAT_32_32_32_32 &&
              u32(DataFormat::FormatBc4) == GCN_FORMAT_BC4 &&
              u32(DataFormat::FormatBc6) == GCN_FORMAT_BC6 && u32(DataFormat::Format5_6_5) == 16 &&
              u32(DataFormat::Format1_5_5_5) == 17 && u32(DataFormat::Format5_5_5_1) == 18 &&
              u32(DataFormat::Format4_4_4_4) == 19 && u32(DataFormat::Format8_24) == 20 &&
              u32(DataFormat::Format24_8) == 21 && u32(DataFormat::Format5_9_9_9) == 34 &&
              u32(DataFormat::FormatFmask8_S2_F1) == 44 &&
              u32(DataFormat::FormatFmask64_S16_F8) == 56);
static_assert(u32(NumberFormat::Uscaled) == GCN_NUMBER_USCALED &&
              u32(NumberFormat::Sscaled) == GCN_NUMBER_SSCALED &&
              u32(NumberFormat::Uint) == IR_NUMBER_UINT &&
              u32(NumberFormat::Sint) == IR_NUMBER_SINT &&
              u32(NumberFormat::SnormNz) == GCN_NUMBER_SNORM_NZ &&
              u32(NumberFormat::Float) == IR_NUMBER_FLOAT &&
              u32(NumberFormat::Srgb) == GCN_NUMBER_SRGB &&
              u32(NumberFormat::Ubnorm) == GCN_NUMBER_UBNORM);
static_assert(u32(NumberConversion::UintToUscaled) == IR_CONVERT_UINT_TO_USCALED &&
              u32(NumberConversion::SrgbToNorm) == IR_CONVERT_SRGB_TO_NORM);

constexpr NumberClass GetNumberClass(const NumberFormat nfmt) {
    switch (nfmt) {
    case NumberFormat::Sint:
        return NumberClass::Sint;
    case NumberFormat::Uint:
        return NumberClass::Uint;
    default:
        return NumberClass::Float;
    }
}

constexpr bool IsRgb(CompSwizzle swizzle) {
    return swizzle == CompSwizzle::Red || swizzle == CompSwizzle::Green ||
           swizzle == CompSwizzle::Blue;
}

constexpr bool IsInteger(const NumberFormat nfmt) {
    return nfmt == NumberFormat::Sint || nfmt == NumberFormat::Uint;
}

constexpr bool IsBlockCoded(DataFormat format) {
    return format >= DataFormat::FormatBc1 && format <= DataFormat::FormatBc7;
}

constexpr bool IsFmask(DataFormat format) {
    return format >= DataFormat::FormatFmask8_S2_F1 && format <= DataFormat::FormatFmask64_S16_F8;
}

inline const char* NameOf(DataFormat format) {
    return amdgpu_data_formats[u32(format) % AMDGPU_DATA_FORMATS].name;
}

inline const char* NameOf(NumberFormat format) {
    return amdgpu_number_format_names[u32(format) % AMDGPU_NUMBER_FORMATS];
}

inline u32 NumComponents(DataFormat format) noexcept {
    return amdgpu_data_formats[u32(format) % AMDGPU_DATA_FORMATS].components;
}

inline u32 NumBitsPerBlock(DataFormat format) noexcept {
    return amdgpu_data_formats[u32(format) % AMDGPU_DATA_FORMATS].block_bits;
}

inline u32 NumBitsPerElement(DataFormat format) noexcept {
    return amdgpu_data_formats[u32(format) % AMDGPU_DATA_FORMATS].texel_bits;
}

} // namespace AmdGpu
