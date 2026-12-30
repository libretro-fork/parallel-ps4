// SPDX-FileCopyrightText: Copyright 2025 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "common/alignment.h"
#include "common/assert.h"
#include "common/types.h"

namespace AmdGpu {

enum class PrimitiveType : u32 {
    None = 0,
    PointList = 1,
    LineList = 2,
    LineStrip = 3,
    TriangleList = 4,
    TriangleFan = 5,
    TriangleStrip = 6,
    PatchPrimitive = 9,
    AdjLineList = 10,
    AdjLineStrip = 11,
    AdjTriangleList = 12,
    AdjTriangleStrip = 13,
    RectList = 17,
    LineLoop = 18,
    QuadList = 19,
    QuadStrip = 20,
    Polygon = 21,
};

struct IndexBufferBase {
    u32 base_addr_hi : 8;
    u32 base_addr_lo;

    template <typename T = VAddr>
    T Address() const {
        return Common::BitCast<T>((base_addr_lo & ~1U) | u64(base_addr_hi) << 32);
    }
};

enum class IndexType : u32 {
    Index16 = 0,
    Index32 = 1,
};

struct Address {
    u32 address;

    VAddr GetAddress() const {
        return u64(address) << 8;
    }
};

union ShaderStageEnable {
    enum VgtStages : u32 {
        Vs = 0u, // always enabled
        EsGs = 0xB0u,
        LsHs = 0x45u,
        LsHsEsGs = 0xAD,
    };

    VgtStages raw;
    struct {
        u32 ls_en : 2;
        u32 hs_en : 1;
        u32 es_en : 2;
        u32 gs_en : 1;
        u32 vs_en : 2;
        u32 dynamic_hs : 1;
    };
};

enum class GsOutputPrimitiveType : u32 {
    PointList = 0,
    LineStrip = 1,
    TriangleStrip = 2,
};

enum class GsScenario : u32 {
    Off = 0,
    ScenarioA = 1,
    ScenarioB = 2,
    ScenarioG = 3,
    ScenarioC = 4,
};

enum class TessellationType : u32 {
    Isoline = 0,
    Triangle = 1,
    Quad = 2,
};

enum class TessellationPartitioning : u32 {
    Integer = 0,
    Pow2 = 1,
    FracOdd = 2,
    FracEven = 3,
};

enum class TessellationTopology : u32 {
    Point = 0,
    Line = 1,
    TriangleCw = 2,
    TriangleCcw = 3,
};

} // namespace AmdGpu
