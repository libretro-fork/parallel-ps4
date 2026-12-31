// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "common/types.h"
#include "shader_recompiler/gcn_sharp.h"
#include "video_core/amdgpu/data_format.h"

namespace AmdGpu {

// The console's formats, whose names are printed (common/enum_names.c, written by
// gen_enum_names.py). The C code has their numbers (gcn_sharp.h, resources.h) and what they
// are of (data_format.h).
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
} // namespace AmdGpu
