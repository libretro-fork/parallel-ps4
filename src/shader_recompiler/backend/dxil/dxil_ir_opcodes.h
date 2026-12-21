/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The IR's opcodes for C: made from src/shader_recompiler/ir/opcodes.inc by
 * tools/gen_dxil_ir_opcodes.sh, not written by hand. X(name, result type), in the order of
 * their numbers; and after it the same list with each opcode's operands. */

#ifndef SHADPS4_SHADER_RECOMPILER_BACKEND_DXIL_IR_OPCODES_H
#define SHADPS4_SHADER_RECOMPILER_BACKEND_DXIL_IR_OPCODES_H

/* clang-format off */
#define DXIL_IR_OPCODES(X) \
    X(Phi, Opaque) \
    X(Void, Void) \
    X(ConditionRef, U1) \
    X(Prologue, Void) \
    X(Epilogue, Void) \
    X(Discard, Void) \
    X(DiscardCond, Void) \
    X(DebugPrint, Void) \
    X(ReadConst, U32) \
    X(ReadConstBuffer, U32) \
    X(Barrier, Void) \
    X(WorkgroupMemoryBarrier, Void) \
    X(DeviceMemoryBarrier, Void) \
    X(SubgroupBarrier, Void) \
    X(EmitVertex, Void) \
    X(EmitPrimitive, Void) \
    X(LoadSharedU16, U16) \
    X(LoadSharedU32, U32) \
    X(LoadSharedU64, U64) \
    X(WriteSharedU16, Void) \
    X(WriteSharedU32, Void) \
    X(WriteSharedU64, Void) \
    X(SharedAtomicIAdd32, U32) \
    X(SharedAtomicIAdd64, U64) \
    X(SharedAtomicISub32, U32) \
    X(SharedAtomicISub64, U64) \
    X(SharedAtomicSMin32, U32) \
    X(SharedAtomicSMin64, U64) \
    X(SharedAtomicUMin32, U32) \
    X(SharedAtomicUMin64, U64) \
    X(SharedAtomicSMax32, U32) \
    X(SharedAtomicSMax64, U64) \
    X(SharedAtomicUMax32, U32) \
    X(SharedAtomicUMax64, U64) \
    X(SharedAtomicInc32, U32) \
    X(SharedAtomicInc64, U64) \
    X(SharedAtomicDec32, U32) \
    X(SharedAtomicDec64, U64) \
    X(SharedAtomicAnd32, U32) \
    X(SharedAtomicAnd64, U64) \
    X(SharedAtomicOr32, U32) \
    X(SharedAtomicOr64, U64) \
    X(SharedAtomicXor32, U32) \
    X(SharedAtomicXor64, U64) \
    X(SharedAtomicCmpSwap32, U32) \
    X(SharedAtomicCmpSwap64, U64) \
    X(GetUserData, U32) \
    X(GetScalarRegister, U32) \
    X(SetScalarRegister, Void) \
    X(GetVectorRegister, U32) \
    X(SetVectorRegister, Void) \
    X(GetVirtualRegister, Opaque) \
    X(SetVirtualRegister, Void) \
    X(GetGotoVariable, U1) \
    X(SetGotoVariable, Void) \
    X(GetAttribute, F32) \
    X(GetAttributeU1, U1) \
    X(GetAttributeU32, U32) \
    X(SetAttribute, Void) \
    X(GetPatch, F32) \
    X(SetPatch, Void) \
    X(GetTessGenericAttribute, F32) \
    X(SetTcsGenericAttribute, Void) \
    X(ReadTcsGenericOuputAttribute, F32) \
    X(GetPcLo, U32) \
    X(GetScc, U1) \
    X(GetExec, U1) \
    X(GetVcc, U1) \
    X(GetVccLo, U32) \
    X(GetVccHi, U32) \
    X(GetM0, U32) \
    X(SetScc, Void) \
    X(SetExec, Void) \
    X(SetVcc, Void) \
    X(SetVccLo, Void) \
    X(SetVccHi, Void) \
    X(SetM0, Void) \
    X(UndefU1, U1) \
    X(UndefU8, U8) \
    X(UndefU16, U16) \
    X(UndefU32, U32) \
    X(UndefU32x2, U32x2) \
    X(UndefU32x3, U32x3) \
    X(UndefU32x4, U32x4) \
    X(UndefF32, F32) \
    X(UndefU64, U64) \
    X(LoadBufferU8, U8) \
    X(LoadBufferU16, U16) \
    X(LoadBufferU32, U32) \
    X(LoadBufferU32x2, U32x2) \
    X(LoadBufferU32x3, U32x3) \
    X(LoadBufferU32x4, U32x4) \
    X(LoadBufferU64, U64) \
    X(LoadBufferF32, F32) \
    X(LoadBufferF32x2, F32x2) \
    X(LoadBufferF32x3, F32x3) \
    X(LoadBufferF32x4, F32x4) \
    X(LoadBufferFormatF32, F32x4) \
    X(StoreBufferU8, Void) \
    X(StoreBufferU16, Void) \
    X(StoreBufferU32, Void) \
    X(StoreBufferU32x2, Void) \
    X(StoreBufferU32x3, Void) \
    X(StoreBufferU32x4, Void) \
    X(StoreBufferU64, Void) \
    X(StoreBufferF32, Void) \
    X(StoreBufferF32x2, Void) \
    X(StoreBufferF32x3, Void) \
    X(StoreBufferF32x4, Void) \
    X(StoreBufferFormatF32, Void) \
    X(BufferAtomicIAdd32, U32) \
    X(BufferAtomicIAdd64, U64) \
    X(BufferAtomicISub32, U32) \
    X(BufferAtomicSMin32, U32) \
    X(BufferAtomicSMin64, U64) \
    X(BufferAtomicUMin32, U32) \
    X(BufferAtomicUMin64, U64) \
    X(BufferAtomicFMin32, F32) \
    X(BufferAtomicSMax32, U32) \
    X(BufferAtomicSMax64, U64) \
    X(BufferAtomicUMax32, U32) \
    X(BufferAtomicUMax64, U64) \
    X(BufferAtomicFMax32, F32) \
    X(BufferAtomicInc32, U32) \
    X(BufferAtomicDec32, U32) \
    X(BufferAtomicAnd32, U32) \
    X(BufferAtomicOr32, U32) \
    X(BufferAtomicXor32, U32) \
    X(BufferAtomicSwap32, U32) \
    X(BufferAtomicCmpSwap32, U32) \
    X(BufferAtomicFCmpSwap32, F32) \
    X(CompositeConstructU32x2, U32x2) \
    X(CompositeConstructU32x3, U32x3) \
    X(CompositeConstructU32x4, U32x4) \
    X(CompositeConstructU32x2x2, U32x4) \
    X(CompositeExtractU32x2, U32) \
    X(CompositeExtractU32x3, U32) \
    X(CompositeExtractU32x4, U32) \
    X(CompositeInsertU32x2, U32x2) \
    X(CompositeInsertU32x3, U32x3) \
    X(CompositeInsertU32x4, U32x4) \
    X(CompositeShuffleU32x2, U32x2) \
    X(CompositeShuffleU32x3, U32x3) \
    X(CompositeShuffleU32x4, U32x4) \
    X(CompositeConstructF32x2, F32x2) \
    X(CompositeConstructF32x3, F32x3) \
    X(CompositeConstructF32x4, F32x4) \
    X(CompositeConstructF32x2x2, F32x4) \
    X(CompositeExtractF32x2, F32) \
    X(CompositeExtractF32x3, F32) \
    X(CompositeExtractF32x4, F32) \
    X(CompositeInsertF32x2, F32x2) \
    X(CompositeInsertF32x3, F32x3) \
    X(CompositeInsertF32x4, F32x4) \
    X(CompositeShuffleF32x2, F32x2) \
    X(CompositeShuffleF32x3, F32x3) \
    X(CompositeShuffleF32x4, F32x4) \
    X(SelectU1, U1) \
    X(SelectU32, U32) \
    X(SelectF32, F32) \
    X(SelectU64, U64) \
    X(BitCastU16F16, U16) \
    X(BitCastU32F32, U32) \
    X(BitCastF16U16, F16) \
    X(BitCastF32U32, F32) \
    X(PackUint2x32, U64) \
    X(UnpackUint2x32, U32x2) \
    X(PackDouble2x32, F64) \
    X(UnpackDouble2x32, U32x2) \
    X(PackUnorm2x16, U32) \
    X(UnpackUnorm2x16, F32x2) \
    X(PackSnorm2x16, U32) \
    X(UnpackSnorm2x16, F32x2) \
    X(PackUint2x16, U32) \
    X(UnpackUint2x16, F32x2) \
    X(PackSint2x16, U32) \
    X(UnpackSint2x16, F32x2) \
    X(PackHalf2x16, U32) \
    X(UnpackHalf2x16, F32x2) \
    X(PackUnorm4x8, U32) \
    X(UnpackUnorm4x8, F32x4) \
    X(PackSnorm4x8, U32) \
    X(UnpackSnorm4x8, F32x4) \
    X(PackUint4x8, U32) \
    X(UnpackUint4x8, F32x4) \
    X(PackSint4x8, U32) \
    X(UnpackSint4x8, F32x4) \
    X(PackUfloat10_11_11, U32) \
    X(UnpackUfloat10_11_11, F32x3) \
    X(PackUnorm2_10_10_10, U32) \
    X(UnpackUnorm2_10_10_10, F32x4) \
    X(PackSnorm2_10_10_10, U32) \
    X(UnpackSnorm2_10_10_10, F32x4) \
    X(PackUint2_10_10_10, U32) \
    X(UnpackUint2_10_10_10, F32x4) \
    X(PackSint2_10_10_10, U32) \
    X(UnpackSint2_10_10_10, F32x4) \
    X(FPAbs32, F32) \
    X(FPAbs64, F64) \
    X(FPAdd32, F32) \
    X(FPAdd64, F64) \
    X(FPSub32, F32) \
    X(FPFma32, F32) \
    X(FPFma64, F64) \
    X(FPMax32, F32) \
    X(FPMax64, F64) \
    X(FPMin32, F32) \
    X(FPMin64, F64) \
    X(FPMinTri32, F32) \
    X(FPMaxTri32, F32) \
    X(FPMedTri32, F32) \
    X(FPMul32, F32) \
    X(FPMul64, F64) \
    X(FPDiv32, F32) \
    X(FPDiv64, F64) \
    X(FPNeg32, F32) \
    X(FPNeg64, F64) \
    X(FPRecip32, F32) \
    X(FPRecip64, F64) \
    X(FPRecipSqrt32, F32) \
    X(FPRecipSqrt64, F64) \
    X(FPSqrt, F32) \
    X(FPSin, F32) \
    X(FPExp2, F32) \
    X(FPPow, F32) \
    X(FPLdexp, F32) \
    X(FPCos, F32) \
    X(FPLog2, F32) \
    X(FPSaturate32, F32) \
    X(FPSaturate64, F64) \
    X(FPClamp32, F32) \
    X(FPClamp64, F64) \
    X(FPRoundEven32, F32) \
    X(FPRoundEven64, F64) \
    X(FPFloor32, F32) \
    X(FPFloor64, F64) \
    X(FPCeil32, F32) \
    X(FPCeil64, F64) \
    X(FPTrunc32, F32) \
    X(FPTrunc64, F64) \
    X(FPFract32, F32) \
    X(FPFract64, F64) \
    X(FPFrexpSig32, F32) \
    X(FPFrexpSig64, F64) \
    X(FPFrexpExp32, U32) \
    X(FPFrexpExp64, U32) \
    X(FPOrdEqual32, U1) \
    X(FPOrdEqual64, U1) \
    X(FPUnordEqual32, U1) \
    X(FPUnordEqual64, U1) \
    X(FPOrdNotEqual32, U1) \
    X(FPOrdNotEqual64, U1) \
    X(FPUnordNotEqual32, U1) \
    X(FPUnordNotEqual64, U1) \
    X(FPOrdLessThan32, U1) \
    X(FPOrdLessThan64, U1) \
    X(FPUnordLessThan32, U1) \
    X(FPUnordLessThan64, U1) \
    X(FPOrdGreaterThan32, U1) \
    X(FPOrdGreaterThan64, U1) \
    X(FPUnordGreaterThan32, U1) \
    X(FPUnordGreaterThan64, U1) \
    X(FPOrdLessThanEqual32, U1) \
    X(FPOrdLessThanEqual64, U1) \
    X(FPUnordLessThanEqual32, U1) \
    X(FPUnordLessThanEqual64, U1) \
    X(FPOrdGreaterThanEqual32, U1) \
    X(FPOrdGreaterThanEqual64, U1) \
    X(FPUnordGreaterThanEqual32, U1) \
    X(FPUnordGreaterThanEqual64, U1) \
    X(FPIsNan32, U1) \
    X(FPIsNan64, U1) \
    X(FPIsInf32, U1) \
    X(FPIsInf64, U1) \
    X(FPCmpClass32, U1) \
    X(IAdd32, U32) \
    X(IAdd64, U64) \
    X(ISub32, U32) \
    X(ISub64, U64) \
    X(IMul32, U32) \
    X(IMul64, U64) \
    X(SMulHi, U32) \
    X(UMulHi, U32) \
    X(SDiv32, U32) \
    X(UDiv32, U32) \
    X(SMod32, U32) \
    X(UMod32, U32) \
    X(INeg32, U32) \
    X(INeg64, U64) \
    X(IAbs32, U32) \
    X(ShiftLeftLogical32, U32) \
    X(ShiftLeftLogical64, U64) \
    X(ShiftRightLogical32, U32) \
    X(ShiftRightLogical64, U64) \
    X(ShiftRightArithmetic32, U32) \
    X(ShiftRightArithmetic64, U64) \
    X(BitwiseAnd32, U32) \
    X(BitwiseAnd64, U64) \
    X(BitwiseOr32, U32) \
    X(BitwiseOr64, U64) \
    X(BitwiseXor32, U32) \
    X(BitwiseXor64, U64) \
    X(BitFieldInsert32, U32) \
    X(BitFieldInsert64, U64) \
    X(BitFieldSExtract, U32) \
    X(BitFieldUExtract, U32) \
    X(BitReverse32, U32) \
    X(BitCount32, U32) \
    X(BitCount64, U32) \
    X(BitwiseNot32, U32) \
    X(BitwiseNot64, U64) \
    X(MaskedBitCount32, U32) \
    X(FindSMsb32, U32) \
    X(FindUMsb32, U32) \
    X(FindUMsb64, U32) \
    X(FindILsb32, U32) \
    X(FindILsb64, U32) \
    X(SMin32, U32) \
    X(UMin32, U32) \
    X(SMax32, U32) \
    X(UMax32, U32) \
    X(SMinTri32, U32) \
    X(UMinTri32, U32) \
    X(SMaxTri32, U32) \
    X(UMaxTri32, U32) \
    X(SMedTri32, U32) \
    X(UMedTri32, U32) \
    X(SClamp32, U32) \
    X(UClamp32, U32) \
    X(SLessThan32, U1) \
    X(SLessThan64, U1) \
    X(ULessThan32, U1) \
    X(ULessThan64, U1) \
    X(IEqual32, U1) \
    X(IEqual64, U1) \
    X(SLessThanEqual32, U1) \
    X(SLessThanEqual64, U1) \
    X(ULessThanEqual32, U1) \
    X(ULessThanEqual64, U1) \
    X(SGreaterThan32, U1) \
    X(SGreaterThan64, U1) \
    X(UGreaterThan32, U1) \
    X(UGreaterThan64, U1) \
    X(INotEqual32, U1) \
    X(INotEqual64, U1) \
    X(SGreaterThanEqual32, U1) \
    X(SGreaterThanEqual64, U1) \
    X(UGreaterThanEqual32, U1) \
    X(UGreaterThanEqual64, U1) \
    X(LogicalOr, U1) \
    X(LogicalAnd, U1) \
    X(LogicalXor, U1) \
    X(LogicalNot, U1) \
    X(ConvertS32F32, U32) \
    X(ConvertS32F64, U32) \
    X(ConvertU32F32, U32) \
    X(ConvertF16F32, F16) \
    X(ConvertF32F16, F32) \
    X(ConvertF32F64, F32) \
    X(ConvertF64F32, F64) \
    X(ConvertF32S32, F32) \
    X(ConvertF32U32, F32) \
    X(ConvertF64S32, F64) \
    X(ConvertF64U32, F64) \
    X(ConvertF32U16, F32) \
    X(ConvertU16U32, U16) \
    X(ConvertU32U16, U32) \
    X(ConvertU64U32, U64) \
    X(ConvertU8U32, U8) \
    X(ConvertU32U8, U32) \
    X(ConvertS32S8, U32) \
    X(ConvertS32S16, U32) \
    X(ImageHandle, Opaque) \
    X(ImageSampleRaw, F32x4) \
    X(ImageSampleImplicitLod, F32x4) \
    X(ImageSampleExplicitLod, F32x4) \
    X(ImageSampleDrefImplicitLod, F32x4) \
    X(ImageSampleDrefExplicitLod, F32x4) \
    X(ImageGather, F32x4) \
    X(ImageGatherDref, F32x4) \
    X(ImageQueryDimensions, U32x4) \
    X(ImageQueryLod, F32x4) \
    X(ImageGradient, F32x4) \
    X(ImageRead, F32x4) \
    X(ImageWrite, Void) \
    X(ImageAtomicIAdd32, U32) \
    X(ImageAtomicSMin32, U32) \
    X(ImageAtomicUMin32, U32) \
    X(ImageAtomicSMax32, U32) \
    X(ImageAtomicUMax32, U32) \
    X(ImageAtomicFMax32, F32) \
    X(ImageAtomicFMin32, F32) \
    X(ImageAtomicInc32, U32) \
    X(ImageAtomicDec32, U32) \
    X(ImageAtomicAnd32, U32) \
    X(ImageAtomicOr32, U32) \
    X(ImageAtomicXor32, U32) \
    X(ImageAtomicExchange32, U32) \
    X(ImageAtomicCmpSwap32, U32) \
    X(CubeFaceIndex, F32) \
    X(CubeFaceCoordS, F32) \
    X(CubeFaceCoordT, F32) \
    X(CubeFaceMajorAxis, F32) \
    X(LaneId, U32) \
    X(WarpId, U32) \
    X(QuadBroadcast, U32) \
    X(Shuffle, U32) \
    X(ShuffleXor, U32) \
    X(ReadFirstLane, U32) \
    X(ReadLane, U32) \
    X(WriteLane, U32) \
    X(Ballot, U64) \
    X(BallotFindLsb, U32) \
    X(InverseBallot, U1) \
    X(DataAppend, U32) \
    X(DataConsume, U32) \
    X(GroupAny, U1) \
    X(Memtime, U64) \
    /* the end of the list */

/* What each takes: X(name, how many operands, their six types, Void past the last) */
#define DXIL_IR_OPCODE_OPERANDS(X) \
    X(Phi, 0, Void, Void, Void, Void, Void, Void) \
    X(Void, 0, Void, Void, Void, Void, Void, Void) \
    X(ConditionRef, 1, U1, Void, Void, Void, Void, Void) \
    X(Prologue, 0, Void, Void, Void, Void, Void, Void) \
    X(Epilogue, 0, Void, Void, Void, Void, Void, Void) \
    X(Discard, 0, Void, Void, Void, Void, Void, Void) \
    X(DiscardCond, 1, U1, Void, Void, Void, Void, Void) \
    X(DebugPrint, 5, StringLiteral, Opaque, Opaque, Opaque, Opaque, Void) \
    X(ReadConst, 2, U32x2, U32, Void, Void, Void, Void) \
    X(ReadConstBuffer, 2, Opaque, U32, Void, Void, Void, Void) \
    X(Barrier, 0, Void, Void, Void, Void, Void, Void) \
    X(WorkgroupMemoryBarrier, 0, Void, Void, Void, Void, Void, Void) \
    X(DeviceMemoryBarrier, 0, Void, Void, Void, Void, Void, Void) \
    X(SubgroupBarrier, 0, Void, Void, Void, Void, Void, Void) \
    X(EmitVertex, 0, Void, Void, Void, Void, Void, Void) \
    X(EmitPrimitive, 0, Void, Void, Void, Void, Void, Void) \
    X(LoadSharedU16, 1, U32, Void, Void, Void, Void, Void) \
    X(LoadSharedU32, 1, U32, Void, Void, Void, Void, Void) \
    X(LoadSharedU64, 1, U32, Void, Void, Void, Void, Void) \
    X(WriteSharedU16, 2, U32, U16, Void, Void, Void, Void) \
    X(WriteSharedU32, 2, U32, U32, Void, Void, Void, Void) \
    X(WriteSharedU64, 2, U32, U64, Void, Void, Void, Void) \
    X(SharedAtomicIAdd32, 2, U32, U32, Void, Void, Void, Void) \
    X(SharedAtomicIAdd64, 2, U32, U64, Void, Void, Void, Void) \
    X(SharedAtomicISub32, 2, U32, U32, Void, Void, Void, Void) \
    X(SharedAtomicISub64, 2, U32, U64, Void, Void, Void, Void) \
    X(SharedAtomicSMin32, 2, U32, U32, Void, Void, Void, Void) \
    X(SharedAtomicSMin64, 2, U32, U64, Void, Void, Void, Void) \
    X(SharedAtomicUMin32, 2, U32, U32, Void, Void, Void, Void) \
    X(SharedAtomicUMin64, 2, U32, U64, Void, Void, Void, Void) \
    X(SharedAtomicSMax32, 2, U32, U32, Void, Void, Void, Void) \
    X(SharedAtomicSMax64, 2, U32, U64, Void, Void, Void, Void) \
    X(SharedAtomicUMax32, 2, U32, U32, Void, Void, Void, Void) \
    X(SharedAtomicUMax64, 2, U32, U64, Void, Void, Void, Void) \
    X(SharedAtomicInc32, 1, U32, Void, Void, Void, Void, Void) \
    X(SharedAtomicInc64, 1, U32, Void, Void, Void, Void, Void) \
    X(SharedAtomicDec32, 1, U32, Void, Void, Void, Void, Void) \
    X(SharedAtomicDec64, 1, U32, Void, Void, Void, Void, Void) \
    X(SharedAtomicAnd32, 2, U32, U32, Void, Void, Void, Void) \
    X(SharedAtomicAnd64, 2, U32, U64, Void, Void, Void, Void) \
    X(SharedAtomicOr32, 2, U32, U32, Void, Void, Void, Void) \
    X(SharedAtomicOr64, 2, U32, U64, Void, Void, Void, Void) \
    X(SharedAtomicXor32, 2, U32, U32, Void, Void, Void, Void) \
    X(SharedAtomicXor64, 2, U32, U64, Void, Void, Void, Void) \
    X(SharedAtomicCmpSwap32, 3, U32, U32, U32, Void, Void, Void) \
    X(SharedAtomicCmpSwap64, 3, U32, U64, U64, Void, Void, Void) \
    X(GetUserData, 1, ScalarReg, Void, Void, Void, Void, Void) \
    X(GetScalarRegister, 1, ScalarReg, Void, Void, Void, Void, Void) \
    X(SetScalarRegister, 2, ScalarReg, U32, Void, Void, Void, Void) \
    X(GetVectorRegister, 1, VectorReg, Void, Void, Void, Void, Void) \
    X(SetVectorRegister, 2, VectorReg, U32, Void, Void, Void, Void) \
    X(GetVirtualRegister, 1, VirtualReg, Void, Void, Void, Void, Void) \
    X(SetVirtualRegister, 2, VirtualReg, Opaque, Void, Void, Void, Void) \
    X(GetGotoVariable, 1, U32, Void, Void, Void, Void, Void) \
    X(SetGotoVariable, 2, U32, U1, Void, Void, Void, Void) \
    X(GetAttribute, 3, Attribute, U32, U32, Void, Void, Void) \
    X(GetAttributeU1, 2, Attribute, U32, Void, Void, Void, Void) \
    X(GetAttributeU32, 2, Attribute, U32, Void, Void, Void, Void) \
    X(SetAttribute, 3, Attribute, F32, U32, Void, Void, Void) \
    X(GetPatch, 1, Patch, Void, Void, Void, Void, Void) \
    X(SetPatch, 2, Patch, F32, Void, Void, Void, Void) \
    X(GetTessGenericAttribute, 3, U32, U32, U32, Void, Void, Void) \
    X(SetTcsGenericAttribute, 3, F32, U32, U32, Void, Void, Void) \
    X(ReadTcsGenericOuputAttribute, 3, U32, U32, U32, Void, Void, Void) \
    X(GetPcLo, 1, U32, Void, Void, Void, Void, Void) \
    X(GetScc, 1, Void, Void, Void, Void, Void, Void) \
    X(GetExec, 1, Void, Void, Void, Void, Void, Void) \
    X(GetVcc, 1, Void, Void, Void, Void, Void, Void) \
    X(GetVccLo, 1, Void, Void, Void, Void, Void, Void) \
    X(GetVccHi, 1, Void, Void, Void, Void, Void, Void) \
    X(GetM0, 1, Void, Void, Void, Void, Void, Void) \
    X(SetScc, 1, U1, Void, Void, Void, Void, Void) \
    X(SetExec, 1, U1, Void, Void, Void, Void, Void) \
    X(SetVcc, 1, U1, Void, Void, Void, Void, Void) \
    X(SetVccLo, 1, U32, Void, Void, Void, Void, Void) \
    X(SetVccHi, 1, U32, Void, Void, Void, Void, Void) \
    X(SetM0, 1, U32, Void, Void, Void, Void, Void) \
    X(UndefU1, 0, Void, Void, Void, Void, Void, Void) \
    X(UndefU8, 0, Void, Void, Void, Void, Void, Void) \
    X(UndefU16, 0, Void, Void, Void, Void, Void, Void) \
    X(UndefU32, 0, Void, Void, Void, Void, Void, Void) \
    X(UndefU32x2, 0, Void, Void, Void, Void, Void, Void) \
    X(UndefU32x3, 0, Void, Void, Void, Void, Void, Void) \
    X(UndefU32x4, 0, Void, Void, Void, Void, Void, Void) \
    X(UndefF32, 0, Void, Void, Void, Void, Void, Void) \
    X(UndefU64, 0, Void, Void, Void, Void, Void, Void) \
    X(LoadBufferU8, 2, Opaque, Opaque, Void, Void, Void, Void) \
    X(LoadBufferU16, 2, Opaque, Opaque, Void, Void, Void, Void) \
    X(LoadBufferU32, 2, Opaque, Opaque, Void, Void, Void, Void) \
    X(LoadBufferU32x2, 2, Opaque, Opaque, Void, Void, Void, Void) \
    X(LoadBufferU32x3, 2, Opaque, Opaque, Void, Void, Void, Void) \
    X(LoadBufferU32x4, 2, Opaque, Opaque, Void, Void, Void, Void) \
    X(LoadBufferU64, 2, Opaque, Opaque, Void, Void, Void, Void) \
    X(LoadBufferF32, 2, Opaque, Opaque, Void, Void, Void, Void) \
    X(LoadBufferF32x2, 2, Opaque, Opaque, Void, Void, Void, Void) \
    X(LoadBufferF32x3, 2, Opaque, Opaque, Void, Void, Void, Void) \
    X(LoadBufferF32x4, 2, Opaque, Opaque, Void, Void, Void, Void) \
    X(LoadBufferFormatF32, 2, Opaque, Opaque, Void, Void, Void, Void) \
    X(StoreBufferU8, 3, Opaque, Opaque, U8, Void, Void, Void) \
    X(StoreBufferU16, 3, Opaque, Opaque, U16, Void, Void, Void) \
    X(StoreBufferU32, 3, Opaque, Opaque, U32, Void, Void, Void) \
    X(StoreBufferU32x2, 3, Opaque, Opaque, U32x2, Void, Void, Void) \
    X(StoreBufferU32x3, 3, Opaque, Opaque, U32x3, Void, Void, Void) \
    X(StoreBufferU32x4, 3, Opaque, Opaque, U32x4, Void, Void, Void) \
    X(StoreBufferU64, 3, Opaque, Opaque, U64, Void, Void, Void) \
    X(StoreBufferF32, 3, Opaque, Opaque, F32, Void, Void, Void) \
    X(StoreBufferF32x2, 3, Opaque, Opaque, F32x2, Void, Void, Void) \
    X(StoreBufferF32x3, 3, Opaque, Opaque, F32x3, Void, Void, Void) \
    X(StoreBufferF32x4, 3, Opaque, Opaque, F32x4, Void, Void, Void) \
    X(StoreBufferFormatF32, 3, Opaque, Opaque, F32x4, Void, Void, Void) \
    X(BufferAtomicIAdd32, 3, Opaque, Opaque, U32, Void, Void, Void) \
    X(BufferAtomicIAdd64, 3, Opaque, Opaque, U64, Void, Void, Void) \
    X(BufferAtomicISub32, 3, Opaque, Opaque, U32, Void, Void, Void) \
    X(BufferAtomicSMin32, 3, Opaque, Opaque, U32, Void, Void, Void) \
    X(BufferAtomicSMin64, 3, Opaque, Opaque, U64, Void, Void, Void) \
    X(BufferAtomicUMin32, 3, Opaque, Opaque, U32, Void, Void, Void) \
    X(BufferAtomicUMin64, 3, Opaque, Opaque, U64, Void, Void, Void) \
    X(BufferAtomicFMin32, 3, Opaque, Opaque, F32, Void, Void, Void) \
    X(BufferAtomicSMax32, 3, Opaque, Opaque, U32, Void, Void, Void) \
    X(BufferAtomicSMax64, 3, Opaque, Opaque, U64, Void, Void, Void) \
    X(BufferAtomicUMax32, 3, Opaque, Opaque, U32, Void, Void, Void) \
    X(BufferAtomicUMax64, 3, Opaque, Opaque, U64, Void, Void, Void) \
    X(BufferAtomicFMax32, 3, Opaque, Opaque, F32, Void, Void, Void) \
    X(BufferAtomicInc32, 2, Opaque, Opaque, Void, Void, Void, Void) \
    X(BufferAtomicDec32, 2, Opaque, Opaque, Void, Void, Void, Void) \
    X(BufferAtomicAnd32, 3, Opaque, Opaque, U32, Void, Void, Void) \
    X(BufferAtomicOr32, 3, Opaque, Opaque, U32, Void, Void, Void) \
    X(BufferAtomicXor32, 3, Opaque, Opaque, U32, Void, Void, Void) \
    X(BufferAtomicSwap32, 3, Opaque, Opaque, U32, Void, Void, Void) \
    X(BufferAtomicCmpSwap32, 4, Opaque, Opaque, U32, U32, Void, Void) \
    X(BufferAtomicFCmpSwap32, 4, Opaque, Opaque, F32, F32, Void, Void) \
    X(CompositeConstructU32x2, 2, U32, U32, Void, Void, Void, Void) \
    X(CompositeConstructU32x3, 3, U32, U32, U32, Void, Void, Void) \
    X(CompositeConstructU32x4, 4, U32, U32, U32, U32, Void, Void) \
    X(CompositeConstructU32x2x2, 2, U32x2, U32x2, Void, Void, Void, Void) \
    X(CompositeExtractU32x2, 2, U32x2, U32, Void, Void, Void, Void) \
    X(CompositeExtractU32x3, 2, U32x3, U32, Void, Void, Void, Void) \
    X(CompositeExtractU32x4, 2, U32x4, U32, Void, Void, Void, Void) \
    X(CompositeInsertU32x2, 3, U32x2, U32, U32, Void, Void, Void) \
    X(CompositeInsertU32x3, 3, U32x3, U32, U32, Void, Void, Void) \
    X(CompositeInsertU32x4, 3, U32x4, U32, U32, Void, Void, Void) \
    X(CompositeShuffleU32x2, 4, U32x2, U32x2, U32, U32, Void, Void) \
    X(CompositeShuffleU32x3, 5, U32x3, U32x3, U32, U32, U32, Void) \
    X(CompositeShuffleU32x4, 6, U32x4, U32x4, U32, U32, U32, U32) \
    X(CompositeConstructF32x2, 2, F32, F32, Void, Void, Void, Void) \
    X(CompositeConstructF32x3, 3, F32, F32, F32, Void, Void, Void) \
    X(CompositeConstructF32x4, 4, F32, F32, F32, F32, Void, Void) \
    X(CompositeConstructF32x2x2, 2, F32x2, F32x2, Void, Void, Void, Void) \
    X(CompositeExtractF32x2, 2, F32x2, U32, Void, Void, Void, Void) \
    X(CompositeExtractF32x3, 2, F32x3, U32, Void, Void, Void, Void) \
    X(CompositeExtractF32x4, 2, F32x4, U32, Void, Void, Void, Void) \
    X(CompositeInsertF32x2, 3, F32x2, F32, U32, Void, Void, Void) \
    X(CompositeInsertF32x3, 3, F32x3, F32, U32, Void, Void, Void) \
    X(CompositeInsertF32x4, 3, F32x4, F32, U32, Void, Void, Void) \
    X(CompositeShuffleF32x2, 4, F32x2, F32x2, U32, U32, Void, Void) \
    X(CompositeShuffleF32x3, 5, F32x3, F32x3, U32, U32, U32, Void) \
    X(CompositeShuffleF32x4, 6, F32x4, F32x4, U32, U32, U32, U32) \
    X(SelectU1, 3, U1, U1, U1, Void, Void, Void) \
    X(SelectU32, 3, U1, U32, U32, Void, Void, Void) \
    X(SelectF32, 3, U1, F32, F32, Void, Void, Void) \
    X(SelectU64, 3, U1, U64, U64, Void, Void, Void) \
    X(BitCastU16F16, 1, F16, Void, Void, Void, Void, Void) \
    X(BitCastU32F32, 1, F32, Void, Void, Void, Void, Void) \
    X(BitCastF16U16, 1, U16, Void, Void, Void, Void, Void) \
    X(BitCastF32U32, 1, U32, Void, Void, Void, Void, Void) \
    X(PackUint2x32, 1, U32x2, Void, Void, Void, Void, Void) \
    X(UnpackUint2x32, 1, U64, Void, Void, Void, Void, Void) \
    X(PackDouble2x32, 1, U32x2, Void, Void, Void, Void, Void) \
    X(UnpackDouble2x32, 1, F64, Void, Void, Void, Void, Void) \
    X(PackUnorm2x16, 1, F32x2, Void, Void, Void, Void, Void) \
    X(UnpackUnorm2x16, 1, U32, Void, Void, Void, Void, Void) \
    X(PackSnorm2x16, 1, F32x2, Void, Void, Void, Void, Void) \
    X(UnpackSnorm2x16, 1, U32, Void, Void, Void, Void, Void) \
    X(PackUint2x16, 1, F32x2, Void, Void, Void, Void, Void) \
    X(UnpackUint2x16, 1, U32, Void, Void, Void, Void, Void) \
    X(PackSint2x16, 1, F32x2, Void, Void, Void, Void, Void) \
    X(UnpackSint2x16, 1, U32, Void, Void, Void, Void, Void) \
    X(PackHalf2x16, 1, F32x2, Void, Void, Void, Void, Void) \
    X(UnpackHalf2x16, 1, U32, Void, Void, Void, Void, Void) \
    X(PackUnorm4x8, 1, F32x4, Void, Void, Void, Void, Void) \
    X(UnpackUnorm4x8, 1, U32, Void, Void, Void, Void, Void) \
    X(PackSnorm4x8, 1, F32x4, Void, Void, Void, Void, Void) \
    X(UnpackSnorm4x8, 1, U32, Void, Void, Void, Void, Void) \
    X(PackUint4x8, 1, F32x4, Void, Void, Void, Void, Void) \
    X(UnpackUint4x8, 1, U32, Void, Void, Void, Void, Void) \
    X(PackSint4x8, 1, F32x4, Void, Void, Void, Void, Void) \
    X(UnpackSint4x8, 1, U32, Void, Void, Void, Void, Void) \
    X(PackUfloat10_11_11, 1, F32x3, Void, Void, Void, Void, Void) \
    X(UnpackUfloat10_11_11, 1, U32, Void, Void, Void, Void, Void) \
    X(PackUnorm2_10_10_10, 1, F32x4, Void, Void, Void, Void, Void) \
    X(UnpackUnorm2_10_10_10, 1, U32, Void, Void, Void, Void, Void) \
    X(PackSnorm2_10_10_10, 1, F32x4, Void, Void, Void, Void, Void) \
    X(UnpackSnorm2_10_10_10, 1, U32, Void, Void, Void, Void, Void) \
    X(PackUint2_10_10_10, 1, F32x4, Void, Void, Void, Void, Void) \
    X(UnpackUint2_10_10_10, 1, U32, Void, Void, Void, Void, Void) \
    X(PackSint2_10_10_10, 1, F32x4, Void, Void, Void, Void, Void) \
    X(UnpackSint2_10_10_10, 1, U32, Void, Void, Void, Void, Void) \
    X(FPAbs32, 1, F32, Void, Void, Void, Void, Void) \
    X(FPAbs64, 1, F64, Void, Void, Void, Void, Void) \
    X(FPAdd32, 2, F32, F32, Void, Void, Void, Void) \
    X(FPAdd64, 2, F64, F64, Void, Void, Void, Void) \
    X(FPSub32, 2, F32, F32, Void, Void, Void, Void) \
    X(FPFma32, 3, F32, F32, F32, Void, Void, Void) \
    X(FPFma64, 3, F64, F64, F64, Void, Void, Void) \
    X(FPMax32, 2, F32, F32, Void, Void, Void, Void) \
    X(FPMax64, 2, F64, F64, Void, Void, Void, Void) \
    X(FPMin32, 2, F32, F32, Void, Void, Void, Void) \
    X(FPMin64, 2, F64, F64, Void, Void, Void, Void) \
    X(FPMinTri32, 3, F32, F32, F32, Void, Void, Void) \
    X(FPMaxTri32, 3, F32, F32, F32, Void, Void, Void) \
    X(FPMedTri32, 3, F32, F32, F32, Void, Void, Void) \
    X(FPMul32, 2, F32, F32, Void, Void, Void, Void) \
    X(FPMul64, 2, F64, F64, Void, Void, Void, Void) \
    X(FPDiv32, 2, F32, F32, Void, Void, Void, Void) \
    X(FPDiv64, 2, F64, F64, Void, Void, Void, Void) \
    X(FPNeg32, 1, F32, Void, Void, Void, Void, Void) \
    X(FPNeg64, 1, F64, Void, Void, Void, Void, Void) \
    X(FPRecip32, 1, F32, Void, Void, Void, Void, Void) \
    X(FPRecip64, 1, F64, Void, Void, Void, Void, Void) \
    X(FPRecipSqrt32, 1, F32, Void, Void, Void, Void, Void) \
    X(FPRecipSqrt64, 1, F64, Void, Void, Void, Void, Void) \
    X(FPSqrt, 1, F32, Void, Void, Void, Void, Void) \
    X(FPSin, 1, F32, Void, Void, Void, Void, Void) \
    X(FPExp2, 1, F32, Void, Void, Void, Void, Void) \
    X(FPPow, 2, F32, F32, Void, Void, Void, Void) \
    X(FPLdexp, 2, F32, U32, Void, Void, Void, Void) \
    X(FPCos, 1, F32, Void, Void, Void, Void, Void) \
    X(FPLog2, 1, F32, Void, Void, Void, Void, Void) \
    X(FPSaturate32, 1, F32, Void, Void, Void, Void, Void) \
    X(FPSaturate64, 1, F64, Void, Void, Void, Void, Void) \
    X(FPClamp32, 3, F32, F32, F32, Void, Void, Void) \
    X(FPClamp64, 3, F64, F64, F64, Void, Void, Void) \
    X(FPRoundEven32, 1, F32, Void, Void, Void, Void, Void) \
    X(FPRoundEven64, 1, F64, Void, Void, Void, Void, Void) \
    X(FPFloor32, 1, F32, Void, Void, Void, Void, Void) \
    X(FPFloor64, 1, F64, Void, Void, Void, Void, Void) \
    X(FPCeil32, 1, F32, Void, Void, Void, Void, Void) \
    X(FPCeil64, 1, F64, Void, Void, Void, Void, Void) \
    X(FPTrunc32, 1, F32, Void, Void, Void, Void, Void) \
    X(FPTrunc64, 1, F64, Void, Void, Void, Void, Void) \
    X(FPFract32, 1, F32, Void, Void, Void, Void, Void) \
    X(FPFract64, 1, F64, Void, Void, Void, Void, Void) \
    X(FPFrexpSig32, 1, F32, Void, Void, Void, Void, Void) \
    X(FPFrexpSig64, 1, F64, Void, Void, Void, Void, Void) \
    X(FPFrexpExp32, 1, F32, Void, Void, Void, Void, Void) \
    X(FPFrexpExp64, 1, F64, Void, Void, Void, Void, Void) \
    X(FPOrdEqual32, 2, F32, F32, Void, Void, Void, Void) \
    X(FPOrdEqual64, 2, F64, F64, Void, Void, Void, Void) \
    X(FPUnordEqual32, 2, F32, F32, Void, Void, Void, Void) \
    X(FPUnordEqual64, 2, F64, F64, Void, Void, Void, Void) \
    X(FPOrdNotEqual32, 2, F32, F32, Void, Void, Void, Void) \
    X(FPOrdNotEqual64, 2, F64, F64, Void, Void, Void, Void) \
    X(FPUnordNotEqual32, 2, F32, F32, Void, Void, Void, Void) \
    X(FPUnordNotEqual64, 2, F64, F64, Void, Void, Void, Void) \
    X(FPOrdLessThan32, 2, F32, F32, Void, Void, Void, Void) \
    X(FPOrdLessThan64, 2, F64, F64, Void, Void, Void, Void) \
    X(FPUnordLessThan32, 2, F32, F32, Void, Void, Void, Void) \
    X(FPUnordLessThan64, 2, F64, F64, Void, Void, Void, Void) \
    X(FPOrdGreaterThan32, 2, F32, F32, Void, Void, Void, Void) \
    X(FPOrdGreaterThan64, 2, F64, F64, Void, Void, Void, Void) \
    X(FPUnordGreaterThan32, 2, F32, F32, Void, Void, Void, Void) \
    X(FPUnordGreaterThan64, 2, F64, F64, Void, Void, Void, Void) \
    X(FPOrdLessThanEqual32, 2, F32, F32, Void, Void, Void, Void) \
    X(FPOrdLessThanEqual64, 2, F64, F64, Void, Void, Void, Void) \
    X(FPUnordLessThanEqual32, 2, F32, F32, Void, Void, Void, Void) \
    X(FPUnordLessThanEqual64, 2, F64, F64, Void, Void, Void, Void) \
    X(FPOrdGreaterThanEqual32, 2, F32, F32, Void, Void, Void, Void) \
    X(FPOrdGreaterThanEqual64, 2, F64, F64, Void, Void, Void, Void) \
    X(FPUnordGreaterThanEqual32, 2, F32, F32, Void, Void, Void, Void) \
    X(FPUnordGreaterThanEqual64, 2, F64, F64, Void, Void, Void, Void) \
    X(FPIsNan32, 1, F32, Void, Void, Void, Void, Void) \
    X(FPIsNan64, 1, F64, Void, Void, Void, Void, Void) \
    X(FPIsInf32, 1, F32, Void, Void, Void, Void, Void) \
    X(FPIsInf64, 1, F64, Void, Void, Void, Void, Void) \
    X(FPCmpClass32, 2, F32, U32, Void, Void, Void, Void) \
    X(IAdd32, 2, U32, U32, Void, Void, Void, Void) \
    X(IAdd64, 2, U64, U64, Void, Void, Void, Void) \
    X(ISub32, 2, U32, U32, Void, Void, Void, Void) \
    X(ISub64, 2, U64, U64, Void, Void, Void, Void) \
    X(IMul32, 2, U32, U32, Void, Void, Void, Void) \
    X(IMul64, 2, U64, U64, Void, Void, Void, Void) \
    X(SMulHi, 2, U32, U32, Void, Void, Void, Void) \
    X(UMulHi, 2, U32, U32, Void, Void, Void, Void) \
    X(SDiv32, 2, U32, U32, Void, Void, Void, Void) \
    X(UDiv32, 2, U32, U32, Void, Void, Void, Void) \
    X(SMod32, 2, U32, U32, Void, Void, Void, Void) \
    X(UMod32, 2, U32, U32, Void, Void, Void, Void) \
    X(INeg32, 1, U32, Void, Void, Void, Void, Void) \
    X(INeg64, 1, U64, Void, Void, Void, Void, Void) \
    X(IAbs32, 1, U32, Void, Void, Void, Void, Void) \
    X(ShiftLeftLogical32, 2, U32, U32, Void, Void, Void, Void) \
    X(ShiftLeftLogical64, 2, U64, U32, Void, Void, Void, Void) \
    X(ShiftRightLogical32, 2, U32, U32, Void, Void, Void, Void) \
    X(ShiftRightLogical64, 2, U64, U32, Void, Void, Void, Void) \
    X(ShiftRightArithmetic32, 2, U32, U32, Void, Void, Void, Void) \
    X(ShiftRightArithmetic64, 2, U64, U32, Void, Void, Void, Void) \
    X(BitwiseAnd32, 2, U32, U32, Void, Void, Void, Void) \
    X(BitwiseAnd64, 2, U64, U64, Void, Void, Void, Void) \
    X(BitwiseOr32, 2, U32, U32, Void, Void, Void, Void) \
    X(BitwiseOr64, 2, U64, U64, Void, Void, Void, Void) \
    X(BitwiseXor32, 2, U32, U32, Void, Void, Void, Void) \
    X(BitwiseXor64, 2, U64, U64, Void, Void, Void, Void) \
    X(BitFieldInsert32, 4, U32, U32, U32, U32, Void, Void) \
    X(BitFieldInsert64, 4, U64, U64, U32, U32, Void, Void) \
    X(BitFieldSExtract, 3, U32, U32, U32, Void, Void, Void) \
    X(BitFieldUExtract, 3, U32, U32, U32, Void, Void, Void) \
    X(BitReverse32, 1, U32, Void, Void, Void, Void, Void) \
    X(BitCount32, 1, U32, Void, Void, Void, Void, Void) \
    X(BitCount64, 1, U64, Void, Void, Void, Void, Void) \
    X(BitwiseNot32, 1, U32, Void, Void, Void, Void, Void) \
    X(BitwiseNot64, 1, U64, Void, Void, Void, Void, Void) \
    X(MaskedBitCount32, 3, U32, U32, U1, Void, Void, Void) \
    X(FindSMsb32, 1, U32, Void, Void, Void, Void, Void) \
    X(FindUMsb32, 1, U32, Void, Void, Void, Void, Void) \
    X(FindUMsb64, 1, U64, Void, Void, Void, Void, Void) \
    X(FindILsb32, 1, U32, Void, Void, Void, Void, Void) \
    X(FindILsb64, 1, U64, Void, Void, Void, Void, Void) \
    X(SMin32, 2, U32, U32, Void, Void, Void, Void) \
    X(UMin32, 2, U32, U32, Void, Void, Void, Void) \
    X(SMax32, 2, U32, U32, Void, Void, Void, Void) \
    X(UMax32, 2, U32, U32, Void, Void, Void, Void) \
    X(SMinTri32, 3, U32, U32, U32, Void, Void, Void) \
    X(UMinTri32, 3, U32, U32, U32, Void, Void, Void) \
    X(SMaxTri32, 3, U32, U32, U32, Void, Void, Void) \
    X(UMaxTri32, 3, U32, U32, U32, Void, Void, Void) \
    X(SMedTri32, 3, U32, U32, U32, Void, Void, Void) \
    X(UMedTri32, 3, U32, U32, U32, Void, Void, Void) \
    X(SClamp32, 3, U32, U32, U32, Void, Void, Void) \
    X(UClamp32, 3, U32, U32, U32, Void, Void, Void) \
    X(SLessThan32, 2, U32, U32, Void, Void, Void, Void) \
    X(SLessThan64, 2, U64, U64, Void, Void, Void, Void) \
    X(ULessThan32, 2, U32, U32, Void, Void, Void, Void) \
    X(ULessThan64, 2, U64, U64, Void, Void, Void, Void) \
    X(IEqual32, 2, U32, U32, Void, Void, Void, Void) \
    X(IEqual64, 2, U64, U64, Void, Void, Void, Void) \
    X(SLessThanEqual32, 2, U32, U32, Void, Void, Void, Void) \
    X(SLessThanEqual64, 2, U64, U64, Void, Void, Void, Void) \
    X(ULessThanEqual32, 2, U32, U32, Void, Void, Void, Void) \
    X(ULessThanEqual64, 2, U64, U64, Void, Void, Void, Void) \
    X(SGreaterThan32, 2, U32, U32, Void, Void, Void, Void) \
    X(SGreaterThan64, 2, U64, U64, Void, Void, Void, Void) \
    X(UGreaterThan32, 2, U32, U32, Void, Void, Void, Void) \
    X(UGreaterThan64, 2, U64, U64, Void, Void, Void, Void) \
    X(INotEqual32, 2, U32, U32, Void, Void, Void, Void) \
    X(INotEqual64, 2, U64, U64, Void, Void, Void, Void) \
    X(SGreaterThanEqual32, 2, U32, U32, Void, Void, Void, Void) \
    X(SGreaterThanEqual64, 2, U64, U64, Void, Void, Void, Void) \
    X(UGreaterThanEqual32, 2, U32, U32, Void, Void, Void, Void) \
    X(UGreaterThanEqual64, 2, U64, U64, Void, Void, Void, Void) \
    X(LogicalOr, 2, U1, U1, Void, Void, Void, Void) \
    X(LogicalAnd, 2, U1, U1, Void, Void, Void, Void) \
    X(LogicalXor, 2, U1, U1, Void, Void, Void, Void) \
    X(LogicalNot, 1, U1, Void, Void, Void, Void, Void) \
    X(ConvertS32F32, 1, F32, Void, Void, Void, Void, Void) \
    X(ConvertS32F64, 1, F64, Void, Void, Void, Void, Void) \
    X(ConvertU32F32, 1, F32, Void, Void, Void, Void, Void) \
    X(ConvertF16F32, 1, F32, Void, Void, Void, Void, Void) \
    X(ConvertF32F16, 1, F16, Void, Void, Void, Void, Void) \
    X(ConvertF32F64, 1, F64, Void, Void, Void, Void, Void) \
    X(ConvertF64F32, 1, F32, Void, Void, Void, Void, Void) \
    X(ConvertF32S32, 1, U32, Void, Void, Void, Void, Void) \
    X(ConvertF32U32, 1, U32, Void, Void, Void, Void, Void) \
    X(ConvertF64S32, 1, U32, Void, Void, Void, Void, Void) \
    X(ConvertF64U32, 1, U32, Void, Void, Void, Void, Void) \
    X(ConvertF32U16, 1, U16, Void, Void, Void, Void, Void) \
    X(ConvertU16U32, 1, U32, Void, Void, Void, Void, Void) \
    X(ConvertU32U16, 1, U16, Void, Void, Void, Void, Void) \
    X(ConvertU64U32, 1, U32, Void, Void, Void, Void, Void) \
    X(ConvertU8U32, 1, U32, Void, Void, Void, Void, Void) \
    X(ConvertU32U8, 1, U8, Void, Void, Void, Void, Void) \
    X(ConvertS32S8, 1, U8, Void, Void, Void, Void, Void) \
    X(ConvertS32S16, 1, U16, Void, Void, Void, Void, Void) \
    X(ImageHandle, 2, U32x4, U32x4, Void, Void, Void, Void) \
    X(ImageSampleRaw, 6, Opaque, Opaque, F32x4, F32x4, F32x4, F32) \
    X(ImageSampleImplicitLod, 4, Opaque, F32x4, F32, Opaque, Void, Void) \
    X(ImageSampleExplicitLod, 4, Opaque, Opaque, F32, Opaque, Void, Void) \
    X(ImageSampleDrefImplicitLod, 5, Opaque, Opaque, F32, F32, Opaque, Void) \
    X(ImageSampleDrefExplicitLod, 5, Opaque, Opaque, F32, F32, Opaque, Void) \
    X(ImageGather, 3, Opaque, Opaque, Opaque, Void, Void, Void) \
    X(ImageGatherDref, 4, Opaque, Opaque, Opaque, F32, Void, Void) \
    X(ImageQueryDimensions, 3, Opaque, U32, U1, Void, Void, Void) \
    X(ImageQueryLod, 2, Opaque, Opaque, Void, Void, Void, Void) \
    X(ImageGradient, 6, Opaque, Opaque, Opaque, Opaque, Opaque, F32) \
    X(ImageRead, 4, Opaque, Opaque, U32, U32, Void, Void) \
    X(ImageWrite, 5, Opaque, Opaque, U32, U32, F32x4, Void) \
    X(ImageAtomicIAdd32, 3, Opaque, Opaque, U32, Void, Void, Void) \
    X(ImageAtomicSMin32, 3, Opaque, Opaque, U32, Void, Void, Void) \
    X(ImageAtomicUMin32, 3, Opaque, Opaque, U32, Void, Void, Void) \
    X(ImageAtomicSMax32, 3, Opaque, Opaque, U32, Void, Void, Void) \
    X(ImageAtomicUMax32, 3, Opaque, Opaque, U32, Void, Void, Void) \
    X(ImageAtomicFMax32, 3, Opaque, Opaque, F32, Void, Void, Void) \
    X(ImageAtomicFMin32, 3, Opaque, Opaque, F32, Void, Void, Void) \
    X(ImageAtomicInc32, 3, Opaque, Opaque, U32, Void, Void, Void) \
    X(ImageAtomicDec32, 3, Opaque, Opaque, U32, Void, Void, Void) \
    X(ImageAtomicAnd32, 3, Opaque, Opaque, U32, Void, Void, Void) \
    X(ImageAtomicOr32, 3, Opaque, Opaque, U32, Void, Void, Void) \
    X(ImageAtomicXor32, 3, Opaque, Opaque, U32, Void, Void, Void) \
    X(ImageAtomicExchange32, 3, Opaque, Opaque, U32, Void, Void, Void) \
    X(ImageAtomicCmpSwap32, 4, Opaque, Opaque, U32, U32, Void, Void) \
    X(CubeFaceIndex, 3, F32, F32, F32, Void, Void, Void) \
    X(CubeFaceCoordS, 3, F32, F32, F32, Void, Void, Void) \
    X(CubeFaceCoordT, 3, F32, F32, F32, Void, Void, Void) \
    X(CubeFaceMajorAxis, 3, F32, F32, F32, Void, Void, Void) \
    X(LaneId, 0, Void, Void, Void, Void, Void, Void) \
    X(WarpId, 0, Void, Void, Void, Void, Void, Void) \
    X(QuadBroadcast, 2, U32, U32, Void, Void, Void, Void) \
    X(Shuffle, 2, U32, U32, Void, Void, Void, Void) \
    X(ShuffleXor, 2, U32, U32, Void, Void, Void, Void) \
    X(ReadFirstLane, 1, U32, Void, Void, Void, Void, Void) \
    X(ReadLane, 2, U32, U32, Void, Void, Void, Void) \
    X(WriteLane, 3, U32, U32, U32, Void, Void, Void) \
    X(Ballot, 1, U1, Void, Void, Void, Void, Void) \
    X(BallotFindLsb, 1, U64, Void, Void, Void, Void, Void) \
    X(InverseBallot, 1, U64, Void, Void, Void, Void, Void) \
    X(DataAppend, 2, U32, U1, Void, Void, Void, Void) \
    X(DataConsume, 2, U32, U1, Void, Void, Void, Void) \
    X(GroupAny, 1, U1, Void, Void, Void, Void, Void) \
    X(Memtime, 0, Void, Void, Void, Void, Void, Void) \
    /* the end of the list */
/* clang-format on */

enum dxil_ir_opcode {
#define DXIL_IR_OPCODE_NUMBER(name, type) DXIL_IR_OP_##name,
    DXIL_IR_OPCODES(DXIL_IR_OPCODE_NUMBER)
#undef DXIL_IR_OPCODE_NUMBER
    DXIL_IR_OP_COUNT
};

#endif
