// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "common/enum.h"
#include "common/types.h"
#include "shader_recompiler/frontend/gcn_opcodes.h"

namespace Shader::Gcn {

/// gcn_opcodes.h's
enum class Opcode : u16 {
#define GCN_OPCODE(name, map, number) name = GCN_OP_MAP_##map + number,
    GCN_OPCODES(GCN_OPCODE)
#undef GCN_OPCODE
};

/// How an instruction is laid out
enum class InstEncoding : u8 {
    SOP1 = GCN_ENC_SOP1,
    SOPC = GCN_ENC_SOPC,
    SOPP = GCN_ENC_SOPP,
    SOPK = GCN_ENC_SOPK,
    SOP2 = GCN_ENC_SOP2,
    VOP1 = GCN_ENC_VOP1,
    VOPC = GCN_ENC_VOPC,
    VOP2 = GCN_ENC_VOP2,
    SMRD = GCN_ENC_SMRD,
    VINTRP = GCN_ENC_VINTRP,
    VOP3 = GCN_ENC_VOP3,
    VOP3P = GCN_ENC_VOP3P,
    MUBUF = GCN_ENC_MUBUF,
    MTBUF = GCN_ENC_MTBUF,
    MIMG = GCN_ENC_MIMG,
    DS = GCN_ENC_DS,
    EXP = GCN_ENC_EXP,
    ILLEGAL = GCN_ENC_ILLEGAL
};

enum class InstCategory : u8 {
    Undefined = GCN_CATEGORY_UNDEFINED,
    /// Scalar ALU Operation
    ScalarALU = GCN_CATEGORY_SCALAR_ALU,
    /// Scalar Instruction Memory
    ScalarMemory = GCN_CATEGORY_SCALAR_MEMORY,
    /// Vector ALU Operation
    VectorALU = GCN_CATEGORY_VECTOR_ALU,
    /// Vector Instruction Memory Read
    VectorMemory = GCN_CATEGORY_VECTOR_MEMORY,
    /// Scalar Program Flow Control and Special Operations
    FlowControl = GCN_CATEGORY_FLOW_CONTROL,
    /// LDS and GDS
    DataShare = GCN_CATEGORY_DATA_SHARE,
    /// Vector Interpolation Operations
    VectorInterpolation = GCN_CATEGORY_VECTOR_INTERPOLATION,
    /// Export
    Export = GCN_CATEGORY_EXPORT,
    /// Debug and Profiling Operations
    DebugProfile = GCN_CATEGORY_DEBUG_PROFILE,
};

enum class OperandField : u16 {
    ScalarGPR = 0,
    VccLo = 106,
    VccHi,
    M0 = 124,
    ExecLo = 126,
    ExecHi,
    ConstZero,
    SignedConstIntPos = 129,
    SignedConstIntNeg = 193,
    ConstFloatPos_0_5 = 240,
    ConstFloatNeg_0_5,
    ConstFloatPos_1_0,
    ConstFloatNeg_1_0,
    ConstFloatPos_2_0,
    ConstFloatNeg_2_0,
    ConstFloatPos_4_0,
    ConstFloatNeg_4_0,
    Inv2Pi,
    Sdwa,
    Dpp,
    VccZ = 251,
    ExecZ = 252,
    Scc = 253,
    LdsDirect = 254,
    LiteralConst = 255,
    VectorGPR,

    Undefined = GCN_FIELD_NONE,
};

enum class MimgModifier : u32 {
    Lod,              /// LOD is used instead of TA computed LOD.
    LodBias,          /// Add this BIAS to the LOD TA computes.
    LodClamp,         /// Clamp the LOD to be no larger than this value.
    Derivative,       /// Send dx/dv, dx/dy, etc. slopes to TA for it to used in LOD computation.
    CoarseDerivative, /// Send dx/dv, dx/dy, etc. slopes to TA for it to used in LOD computation.
    Level0,           /// Force use of MIP level 0.
    Pcf,              /// Percentage closer filtering.
    Offset            /// Send X, Y, Z integer offsets (packed into 1 Dword) to offset XYZ address.
};
using MimgModifierFlags = Common::Flags<MimgModifier>;

enum class ImageResComponent : u32 { Width, Height, Depth, MipCount };
using ImageResFlags = Common::Flags<ImageResComponent>;

} // namespace Shader::Gcn
