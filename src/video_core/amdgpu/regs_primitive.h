// SPDX-FileCopyrightText: Copyright 2025 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "common/alignment.h"
#include "common/types.h"

namespace AmdGpu {

static constexpr u32 NUM_VIEWPORTS = 16;
static constexpr u32 NUM_CLIP_PLANES = 6;

enum class ClipSpace : u32 {
    MinusWToW = 0,
    ZeroToW = 1,
};

enum class PolygonMode : u32 {
    Point = 0,
    Line = 1,
    Fill = 2,
};

enum class CullMode : u32 {
    None = 0,
    Front = 1,
    Back = 2,
    FrontAndBack = 3,
};

enum class FrontFace : u32 {
    CounterClockwise = 0,
    Clockwise = 1,
};

} // namespace AmdGpu
