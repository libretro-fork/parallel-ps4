/* SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "video_core/amdgpu/data_format.h"

/* clang-format off */
const amdgpu_data_format_t amdgpu_data_formats[AMDGPU_DATA_FORMATS] = {
    {"FormatInvalid", 0, 0, 0}, /* 0 */
    {"Format8", 1, 8, 8}, /* 1 */
    {"Format16", 1, 16, 16}, /* 2 */
    {"Format8_8", 2, 16, 16}, /* 3 */
    {"Format32", 1, 32, 32}, /* 4 */
    {"Format16_16", 2, 32, 32}, /* 5 */
    {"Format10_11_11", 3, 32, 32}, /* 6 */
    {"Format11_11_10", 3, 32, 32}, /* 7 */
    {"Format10_10_10_2", 4, 32, 32}, /* 8 */
    {"Format2_10_10_10", 4, 32, 32}, /* 9 */
    {"Format8_8_8_8", 4, 32, 32}, /* 10 */
    {"Format32_32", 2, 64, 64}, /* 11 */
    {"Format16_16_16_16", 4, 64, 64}, /* 12 */
    {"Format32_32_32", 3, 96, 96}, /* 13 */
    {"Format32_32_32_32", 4, 128, 128}, /* 14 */
    {"FormatReserved", 0, 0, 0}, /* 15 */
    {"Format5_6_5", 3, 16, 16}, /* 16 */
    {"Format1_5_5_5", 4, 16, 16}, /* 17 */
    {"Format5_5_5_1", 4, 16, 16}, /* 18 */
    {"Format4_4_4_4", 4, 16, 16}, /* 19 */
    {"Format8_24", 2, 32, 32}, /* 20 */
    {"Format24_8", 2, 32, 32}, /* 21 */
    {"FormatX24_8_32", 2, 64, 64}, /* 22 */
    {"FormatReserved", 0, 0, 0}, /* 23 */
    {"FormatReserved", 0, 0, 0}, /* 24 */
    {"FormatReserved", 0, 0, 0}, /* 25 */
    {"FormatReserved", 0, 0, 0}, /* 26 */
    {"FormatReserved", 0, 0, 0}, /* 27 */
    {"FormatReserved", 0, 0, 0}, /* 28 */
    {"FormatReserved", 0, 0, 0}, /* 29 */
    {"FormatReserved", 0, 0, 0}, /* 30 */
    {"FormatReserved", 0, 0, 0}, /* 31 */
    {"FormatGB_GR", 3, 16, 16}, /* 32 */
    {"FormatBG_RG", 3, 16, 16}, /* 33 */
    {"Format5_9_9_9", 4, 32, 32}, /* 34 */
    {"FormatBc1", 4, 64, 4}, /* 35 */
    {"FormatBc2", 4, 128, 8}, /* 36 */
    {"FormatBc3", 4, 128, 8}, /* 37 */
    {"FormatBc4", 1, 64, 4}, /* 38 */
    {"FormatBc5", 2, 128, 8}, /* 39 */
    {"FormatBc6", 3, 128, 8}, /* 40 */
    {"FormatBc7", 4, 128, 8}, /* 41 */
    {"FormatReserved", 0, 0, 0}, /* 42 */
    {"FormatReserved", 0, 0, 0}, /* 43 */
    {"FormatFmask8_S2_F1", 1, 8, 8}, /* 44 */
    {"FormatFmask8_S4_F1", 1, 8, 8}, /* 45 */
    {"FormatFmask8_S8_F1", 1, 8, 8}, /* 46 */
    {"FormatFmask8_S2_F2", 1, 8, 8}, /* 47 */
    {"FormatFmask8_S4_F2", 1, 8, 8}, /* 48 */
    {"FormatFmask8_S4_F4", 1, 8, 8}, /* 49 */
    {"FormatFmask16_S16_F1", 1, 16, 16}, /* 50 */
    {"FormatFmask16_S8_F2", 1, 16, 16}, /* 51 */
    {"FormatFmask32_S16_F2", 1, 32, 32}, /* 52 */
    {"FormatFmask32_S8_F4", 1, 32, 32}, /* 53 */
    {"FormatFmask32_S8_F8", 1, 32, 32}, /* 54 */
    {"FormatFmask64_S16_F4", 1, 64, 64}, /* 55 */
    {"FormatFmask64_S16_F8", 1, 64, 64}, /* 56 */
    {"Format4_4", 2, 8, 8}, /* 57 */
    {"Format6_5_5", 3, 16, 16}, /* 58 */
    {"Format1", 0, 0, 0}, /* 59 */
    {"Format1_Reversed", 0, 0, 0}, /* 60 */
    {"Format32_As_8", 0, 0, 0}, /* 61 */
    {"Format32_As_8_8", 0, 0, 0}, /* 62 */
    {"Format32_As_32_32_32_32", 0, 0, 0}, /* 63 */
};
/* clang-format on */

const char* const amdgpu_number_format_names[AMDGPU_NUMBER_FORMATS] = {
    "Unorm",   "Snorm",    "Uscaled",        "Sscaled",        "Uint",   "Sint",
    "SnormNz", "Float",    "NumberReserved", "Srgb",           "Ubnorm", "UbnormNz",
    "Ubint",   "Ubscaled", "NumberReserved", "NumberReserved",
};
