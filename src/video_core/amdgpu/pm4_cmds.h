// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "common/assert.h"
#include "common/bit_field.h"
#include "common/types.h"
#include "video_core/amdgpu/pm4_opcodes.h"

namespace AmdGpu {

enum class PM4ShaderType : u32 {
    ShaderGraphics = 0,
    ShaderCompute = 1,
};

enum class PM4Predicate : u32 {
    PredDisable = 0,
    PredEnable = 1,
};

union PM4Type0Header {
    u32 raw;
    BitField<0, 16, u32> base;   ///< DWORD Memory-mapped address
    BitField<16, 14, u32> count; ///< Count of DWORDs in the *information* body (N - 1 for N dwords)
    BitField<30, 2, u32> type;   ///< Packet identifier. It should be 0 for type 0 packets.

    u32 NumWords() const {
        return count + 1;
    }
};

union PM4Type3Header {
    static constexpr u32 TYPE = 3;

    constexpr PM4Type3Header(PM4ItOpcode code, u32 num_words_min_one,
                             PM4ShaderType stype = PM4ShaderType::ShaderGraphics,
                             PM4Predicate pred = PM4Predicate::PredDisable) {
        raw = 0;
        predicate.Assign(pred);
        shader_type.Assign(stype);
        opcode.Assign(code);
        count.Assign(num_words_min_one);
        type.Assign(3);
    }

    u32 NumWords() const {
        return (count + 1) & 0x3fff;
    }

    u32 raw;
    BitField<0, 1, PM4Predicate> predicate;    ///< Predicated version of packet when set
    BitField<1, 1, PM4ShaderType> shader_type; ///< 0: Graphics, 1: Compute Shader
    BitField<8, 8, PM4ItOpcode> opcode;        ///< IT opcode
    BitField<16, 14, u32> count;               ///< Number of DWORDs - 1 in the information body.
    BitField<30, 2, u32> type; ///< Packet identifier. It should be 3 for type 3 packets
};

union PM4Header {
    u32 raw;
    PM4Type0Header type0;
    PM4Type3Header type3;
    BitField<30, 2, u32> type;
};

struct PM4CmdNop {
    PM4Type3Header header;
    u32 data_block[0];

    enum PayloadType : u32 {
        DebugMarkerPush = 0x68750001u,      ///< Begin of GPU event scope
        DebugMarkerPop = 0x68750002u,       ///< End of GPU event scope
        DebugSetMarker = 0x68750003u,       ///< Set GPU event marker
        SetVsharpInUdata = 0x68750004u,     ///< Indicates that V# will be set in the next packet
        SetTsharpInUdata = 0x68750005u,     ///< Indicates that T# will be set in the next packet
        SetSsharpInUdata = 0x68750006u,     ///< Indicates that S# will be set in the next packet
        DebugColorMarkerPush = 0x6875000eu, ///< Begin of GPU event scope with color
        PatchedFlip = 0x68750776u,          ///< Patched flip marker
        PrepareFlip = 0x68750777u,          ///< Flip marker
        PrepareFlipLabel = 0x68750778u,     ///< Flip marker with label address
        PrepareFlipInterrupt = 0x68750780u, ///< Flip marker with interrupt
        PrepareFlipInterruptLabel = 0x68750781u, ///< Flip marker with interrupt and label
    };
};

/* The names of these are printed (common/enum_names.c, written by gen_enum_names.py); the
 * packets that have them are read in memory_packets.c and event_packets.c */
enum class SourceSelect : u32 {
    BufferOffset = 0,
    VgtStrmoutBufferFilledSize = 1,
    SrcAddress = 2,
    None = 3,
};

// VGT_EVENT_INITIATOR.EVENT_TYPE
enum class EventType : u32 {
    SampleStreamoutStats1 = 1,
    SampleStreamoutStats2 = 2,
    SampleStreamoutStats3 = 3,
    CacheFlushTs = 4,
    ContextDone = 5,
    CacheFlush = 6,
    CsPartialFlush = 7,
    VgtStreamoutSync = 8,
    VgtStreamoutReset = 10,
    EndOfPipeIncrDe = 11,
    EndOfPipeIbEnd = 12,
    RstPixCnt = 13,
    VsPartialFlush = 15,
    PsPartialFlush = 16,
    FlushHsOutput = 17,
    FlushLsOutput = 18,
    CacheFlushAndInvTsEvent = 20,
    ZpassDone = 21,
    CacheFlushAndInvEvent = 22,
    PerfcounterStart = 23,
    PerfcounterStop = 24,
    PipelineStatStart = 25,
    PipelineStatStop = 26,
    PerfcounterSample = 27,
    FlushEsOutput = 28,
    FlushGsOutput = 29,
    SamplePipelineStat = 30,
    SoVgtStreamoutFlush = 31,
    SampleStreamoutStats = 32,
    ResetVtxCnt = 33,
    VgtFlush = 36,
    ScSendDbVpz = 39,
    BottomOfPipeTs = 40,
    DbCacheFlushAndInv = 42,
    FlushAndInvDbDataTs = 43,
    FlushAndInvDbMeta = 44,
    FlushAndInvCbDataTs = 45,
    FlushAndInvCbMeta = 46,
    CsDone = 47,
    PsDone = 48,
    FlushAndInvCbPixelData = 49,
    ThreadTraceStart = 51,
    ThreadTraceStop = 52,
    ThreadTraceFlush = 54,
    ThreadTraceFinish = 55,
    PixelPipeStatControl = 56,
    PixelPipeStatDump = 57,
    PixelPipeStatReset = 58,
};

enum class EventIndex : u32 {
    Other = 0,
    ZpassDone = 1,
    SamplePipelineStat = 2,
    SampleStreamoutStatSx = 3,
    CsVsPsPartialFlush = 4,
    EopReserved = 5,
    EosReserved = 6,
    CacheFlush = 7,
};

} // namespace AmdGpu
