// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <cstring>
#include <initializer_list>
#include <span>

#include "common/concepts.h"
#include "shader_recompiler/ir/attribute.h"
#include "shader_recompiler/ir/basic_block.h"
#include "shader_recompiler/ir/condition.h"
#include "shader_recompiler/ir/debug_print.h"
#include "shader_recompiler/ir/ir_make.h"
#include "shader_recompiler/ir/passes/resources.h"
#include "shader_recompiler/ir/patch.h"
#include "shader_recompiler/ir/value.h"

namespace Shader::IR {

/// Makes instructions, each before the same place of a block. What goes by operands' types and
/// the like is ir_make.c's; here are the types the C++ holds the translator to.
class IREmitter {
public:
    explicit IREmitter() = default;
    explicit IREmitter(Block& block_, Block::iterator insertion_point)
        : place{&block_, insertion_point.Hook()} {}

    /// Where its instructions go, for C code that makes some (ir_block.h)
    [[nodiscard]] ir_place_t Place() const noexcept {
        return place;
    }

    [[nodiscard]] static U1 Imm1(bool value) {
        return Known<U1>(Value{value});
    }
    [[nodiscard]] static U32 Imm32(u32 value) {
        return Known<U32>(Value{value});
    }
    [[nodiscard]] static U32 Imm32(s32 value) {
        return Known<U32>(Value{static_cast<u32>(value)});
    }
    [[nodiscard]] static F32 Imm32(f32 value) {
        return Known<F32>(Value{value});
    }
    [[nodiscard]] static U64 Imm64(u64 value) {
        return Known<U64>(Value{value});
    }
    [[nodiscard]] static U64 Imm64(s64 value) {
        return Known<U64>(Value{static_cast<u64>(value)});
    }
    [[nodiscard]] static F64 Imm64(f64 value) {
        return Known<F64>(Value{value});
    }

    /// @number of a format the host does not have, as the shader reads it, and as it is written
    [[nodiscard]] F32 FromFormat(const F32& number, AmdGpu::NumberConversion conversion) {
        return F32{FromC(ir_convert_read(place, ToC(number), static_cast<u32>(conversion)))};
    }
    [[nodiscard]] F32 ToFormat(const F32& number, AmdGpu::NumberConversion conversion) {
        const ir_value_t written =
            ir_convert_write(place, ToC(number), static_cast<u32>(conversion));
        ASSERT_MSG(written.value_type != IR_VALUE_NONE, "Nothing is written as sRGB by a shader");
        return F32{FromC(written)};
    }

    template <typename Dest, typename Source>
    [[nodiscard]] Dest BitCast(const Source& value) {
        if constexpr (Common::IsSame<Source, U1>) {
            return Dest{Select(value, Imm32(1u), Imm32(0u))};
        } else if constexpr (Common::IsSame<Dest, U32>) {
            return Make<U32>(Opcode::BitCastU32F32, F32{value});
        } else if constexpr (Common::IsSame<Dest, F32>) {
            return Make<F32>(Opcode::BitCastF32U32, U32{value});
        } else if constexpr (Common::IsSame<Dest, U16>) {
            return Make<U16>(Opcode::BitCastU16F16, F16{value});
        } else {
            return Make<F16>(Opcode::BitCastF16U16, U16{value});
        }
    }

    template <typename T = U32>
    [[nodiscard]] T GetScalarReg(ScalarReg reg) {
        const U32 value = Make<U32>(Opcode::GetScalarRegister, reg);
        if constexpr (Common::IsSame<T, F32>) {
            return BitCast<F32>(value);
        } else {
            return value;
        }
    }
    template <typename T = U32>
    [[nodiscard]] T GetVectorReg(VectorReg reg) {
        const U32 value = Make<U32>(Opcode::GetVectorRegister, reg);
        if constexpr (Common::IsSame<T, F32>) {
            return BitCast<F32>(value);
        } else {
            return value;
        }
    }

    template <typename T = U32>
    [[nodiscard]] T SharedAtomicInc(const U32& address, bool is_gds) {
        return Make<T>(Common::IsSame<T, U32> ? Opcode::SharedAtomicInc32
                                              : Opcode::SharedAtomicInc64,
                       Flags{is_gds}, address);
    }
    template <typename T = U32>
    [[nodiscard]] T SharedAtomicDec(const U32& address, bool is_gds) {
        return Make<T>(Common::IsSame<T, U32> ? Opcode::SharedAtomicDec32
                                              : Opcode::SharedAtomicDec64,
                       Flags{is_gds}, address);
    }

    U1 ConditionRef(const U1& value) {
        return Make<U1>(Opcode::ConditionRef, value);
    }
    void Prologue() {
        Make(Opcode::Prologue);
    }
    void Discard() {
        Make(Opcode::Discard);
    }
    void Discard(const U1& cond) {
        Make(Opcode::DiscardCond, cond);
    }
    void Barrier() {
        Make(Opcode::Barrier);
    }
    void DeviceMemoryBarrier() {
        Make(Opcode::DeviceMemoryBarrier);
    }
    [[nodiscard]] U32 GetUserData(ScalarReg reg) {
        return Make<U32>(Opcode::GetUserData, reg);
    }
    void SetScalarReg(ScalarReg reg, const U32F32& value) {
        Make(Opcode::SetScalarRegister, reg, Bits(value));
    }
    void SetVectorReg(VectorReg reg, const U32F32& value) {
        Make(Opcode::SetVectorRegister, reg, Bits(value));
    }
    [[nodiscard]] U1 Condition(IR::Condition cond) {
        return U1{FromC(ir_make_branch_taken(Place(), static_cast<u32>(cond)))};
    }
    [[nodiscard]] U1 GetScc() {
        return Make<U1>(Opcode::GetScc);
    }
    [[nodiscard]] U1 GetExec() {
        return Make<U1>(Opcode::GetExec);
    }
    [[nodiscard]] U32 GetVccLo() {
        return Make<U32>(Opcode::GetVccLo);
    }
    [[nodiscard]] U32 GetVccHi() {
        return Make<U32>(Opcode::GetVccHi);
    }
    [[nodiscard]] U32 GetM0() {
        return Make<U32>(Opcode::GetM0);
    }
    void SetScc(const U1& value) {
        Make(Opcode::SetScc, value);
    }
    void SetExec(const U1& value) {
        Make(Opcode::SetExec, value);
    }
    void SetVccLo(const U32& value) {
        Make(Opcode::SetVccLo, value);
    }
    void SetVccHi(const U32& value) {
        Make(Opcode::SetVccHi, value);
    }
    void SetM0(const U32& value) {
        Make(Opcode::SetM0, value);
    }
    [[nodiscard]] F32 GetAttribute(Attribute attribute, u32 comp = 0, u32 index = 0) {
        return Make<F32>(Opcode::GetAttribute, attribute, Imm32(comp), Imm32(index));
    }
    [[nodiscard]] U1 GetAttributeU1(Attribute attribute, u32 comp = 0) {
        return Make<U1>(Opcode::GetAttributeU1, attribute, Imm32(comp));
    }
    [[nodiscard]] U32 GetAttributeU32(Attribute attribute, u32 comp = 0) {
        return Make<U32>(Opcode::GetAttributeU32, attribute, Imm32(comp));
    }
    void SetAttribute(Attribute attribute, const F32& value, u32 comp = 0) {
        Make(Opcode::SetAttribute, attribute, value, Imm32(comp));
    }
    [[nodiscard]] U32 GetPcLo(const U32& pc) {
        return Make<U32>(Opcode::GetPcLo, pc);
    }
    [[nodiscard]] Value LoadShared(int bit_size, bool is_signed, const U32& offset,
                                   bool is_gds = false) {
        if (bit_size == 16) {
            return Make(Opcode::LoadSharedU16, Flags{is_gds}, offset);
        }
        return Make(bit_size == 64 ? Opcode::LoadSharedU64 : Opcode::LoadSharedU32, Flags{is_gds},
                    offset);
    }
    void WriteShared(int bit_size, const Value& value, const U32& offset, bool is_gds = false) {
        if (bit_size == 16) {
            Make(Opcode::WriteSharedU16, Flags{is_gds}, offset, value);
        } else {
            Make(bit_size == 64 ? Opcode::WriteSharedU64 : Opcode::WriteSharedU32, Flags{is_gds},
                 offset, value);
        }
    }
    [[nodiscard]] U32U64 SharedAtomicIAdd(const U32& address, const U32U64& data, bool is_gds) {
        return Sized<U32U64>(Opcode::SharedAtomicIAdd32, Opcode::SharedAtomicIAdd64, Flags{is_gds},
                             address, data);
    }
    [[nodiscard]] U32U64 SharedAtomicIMin(const U32& address, const U32U64& data, bool is_signed,
                                          bool is_gds) {
        return Sized<U32U64>(is_signed ? Opcode::SharedAtomicSMin32 : Opcode::SharedAtomicUMin32,
                             is_signed ? Opcode::SharedAtomicSMin64 : Opcode::SharedAtomicUMin64,
                             Flags{is_gds}, address, data);
    }
    [[nodiscard]] U32U64 SharedAtomicIMax(const U32& address, const U32U64& data, bool is_signed,
                                          bool is_gds) {
        return Sized<U32U64>(is_signed ? Opcode::SharedAtomicSMax32 : Opcode::SharedAtomicUMax32,
                             is_signed ? Opcode::SharedAtomicSMax64 : Opcode::SharedAtomicUMax64,
                             Flags{is_gds}, address, data);
    }
    [[nodiscard]] U32U64 SharedAtomicAnd(const U32& address, const U32U64& data, bool is_gds) {
        return Sized<U32U64>(Opcode::SharedAtomicAnd32, Opcode::SharedAtomicAnd64, Flags{is_gds},
                             address, data);
    }
    [[nodiscard]] U32U64 SharedAtomicOr(const U32& address, const U32U64& data, bool is_gds) {
        return Sized<U32U64>(Opcode::SharedAtomicOr32, Opcode::SharedAtomicOr64, Flags{is_gds},
                             address, data);
    }
    [[nodiscard]] U32U64 SharedAtomicXor(const U32& address, const U32U64& data, bool is_gds) {
        return Sized<U32U64>(Opcode::SharedAtomicXor32, Opcode::SharedAtomicXor64, Flags{is_gds},
                             address, data);
    }
    [[nodiscard]] U32U64 SharedAtomicISub(const U32& address, const U32U64& data, bool is_gds) {
        return Sized<U32U64>(Opcode::SharedAtomicISub32, Opcode::SharedAtomicISub64, Flags{is_gds},
                             address, data);
    }
    [[nodiscard]] U32U64 SharedAtomicCmpSwap(const U32& address, const U32U64& value,
                                             const U32U64& cmp_value, bool is_gds) {
        return Sized<U32U64>(Opcode::SharedAtomicCmpSwap32, Opcode::SharedAtomicCmpSwap64,
                             Flags{is_gds}, address, value, cmp_value);
    }
    [[nodiscard]] U32 ReadConst(const Value& base, const U32& offset) {
        return Make<U32>(Opcode::ReadConst, base, offset);
    }
    [[nodiscard]] U32 ReadConstBuffer(const Value& handle, const U32& index, BufferInstInfo info) {
        return Make<U32>(Opcode::ReadConstBuffer, Flags{info}, handle, index);
    }
    [[nodiscard]] U8 LoadBufferU8(const Value& handle, const Value& address, BufferInstInfo info) {
        return Make<U8>(Opcode::LoadBufferU8, Flags{info}, handle, address);
    }
    [[nodiscard]] U16 LoadBufferU16(const Value& handle, const Value& address,
                                    BufferInstInfo info) {
        return Make<U16>(Opcode::LoadBufferU16, Flags{info}, handle, address);
    }
    [[nodiscard]] Value LoadBufferU32(int num_dwords, const Value& handle, const Value& address,
                                      BufferInstInfo info) {
        return Row(Opcode::LoadBufferU32, num_dwords, Flags{info}, handle, address);
    }
    [[nodiscard]] Value LoadBufferFormat(const Value& handle, const Value& address,
                                         BufferInstInfo info) {
        return Make(Opcode::LoadBufferFormatF32, Flags{info}, handle, address);
    }
    void StoreBufferU8(const Value& handle, const Value& address, const U8& data,
                       BufferInstInfo info) {
        Make(Opcode::StoreBufferU8, Flags{info}, handle, address, data);
    }
    void StoreBufferU16(const Value& handle, const Value& address, const U16& data,
                        BufferInstInfo info) {
        Make(Opcode::StoreBufferU16, Flags{info}, handle, address, data);
    }
    void StoreBufferU32(int num_dwords, const Value& handle, const Value& address,
                        const Value& data, BufferInstInfo info) {
        Row(Opcode::StoreBufferU32, num_dwords, Flags{info}, handle, address, data);
    }
    void StoreBufferFormat(const Value& handle, const Value& address, const Value& data,
                           BufferInstInfo info) {
        Make(Opcode::StoreBufferFormatF32, Flags{info}, handle, address, data);
    }
    [[nodiscard]] Value BufferAtomicIAdd(const Value& handle, const Value& address,
                                         const Value& value, BufferInstInfo info) {
        return Sized<Value>(Opcode::BufferAtomicIAdd32, Opcode::BufferAtomicIAdd64, Flags{info},
                            handle, address, value);
    }
    [[nodiscard]] Value BufferAtomicIMin(const Value& handle, const Value& address,
                                         const Value& value, bool is_signed, BufferInstInfo info) {
        return Sized<Value>(is_signed ? Opcode::BufferAtomicSMin32 : Opcode::BufferAtomicUMin32,
                            is_signed ? Opcode::BufferAtomicSMin64 : Opcode::BufferAtomicUMin64,
                            Flags{info}, handle, address, value);
    }
    [[nodiscard]] Value BufferAtomicFMin(const Value& handle, const Value& address,
                                         const Value& value, BufferInstInfo info) {
        return Make(Opcode::BufferAtomicFMin32, Flags{info}, handle, address, value);
    }
    [[nodiscard]] Value BufferAtomicIMax(const Value& handle, const Value& address,
                                         const Value& value, bool is_signed, BufferInstInfo info) {
        return Sized<Value>(is_signed ? Opcode::BufferAtomicSMax32 : Opcode::BufferAtomicUMax32,
                            is_signed ? Opcode::BufferAtomicSMax64 : Opcode::BufferAtomicUMax64,
                            Flags{info}, handle, address, value);
    }
    [[nodiscard]] Value BufferAtomicFMax(const Value& handle, const Value& address,
                                         const Value& value, BufferInstInfo info) {
        return Make(Opcode::BufferAtomicFMax32, Flags{info}, handle, address, value);
    }
    [[nodiscard]] Value BufferAtomicInc(const Value& handle, const Value& address,
                                        BufferInstInfo info) {
        return Make(Opcode::BufferAtomicInc32, Flags{info}, handle, address);
    }
    [[nodiscard]] Value BufferAtomicDec(const Value& handle, const Value& address,
                                        BufferInstInfo info) {
        return Make(Opcode::BufferAtomicDec32, Flags{info}, handle, address);
    }
    [[nodiscard]] Value BufferAtomicAnd(const Value& handle, const Value& address,
                                        const Value& value, BufferInstInfo info) {
        return Make(Opcode::BufferAtomicAnd32, Flags{info}, handle, address, value);
    }
    [[nodiscard]] Value BufferAtomicOr(const Value& handle, const Value& address,
                                       const Value& value, BufferInstInfo info) {
        return Make(Opcode::BufferAtomicOr32, Flags{info}, handle, address, value);
    }
    [[nodiscard]] Value BufferAtomicXor(const Value& handle, const Value& address,
                                        const Value& value, BufferInstInfo info) {
        return Make(Opcode::BufferAtomicXor32, Flags{info}, handle, address, value);
    }
    [[nodiscard]] Value BufferAtomicSwap(const Value& handle, const Value& address,
                                         const Value& value, BufferInstInfo info) {
        return Make(Opcode::BufferAtomicSwap32, Flags{info}, handle, address, value);
    }
    [[nodiscard]] Value BufferAtomicCmpSwap(const Value& handle, const Value& address,
                                            const Value& vdata, const Value& cmp_value,
                                            BufferInstInfo info) {
        return Make(Opcode::BufferAtomicCmpSwap32, Flags{info}, handle, address, vdata, cmp_value);
    }
    [[nodiscard]] Value BufferAtomicFCmpSwap(const Value& handle, const Value& address,
                                             const Value& vdata, const Value& cmp_value,
                                             BufferInstInfo info) {
        return Make(Opcode::BufferAtomicFCmpSwap32, Flags{info}, handle, address, vdata, cmp_value);
    }
    [[nodiscard]] U32 DataAppend(const U32& gds_dw_offset) {
        return Make<U32>(Opcode::DataAppend, gds_dw_offset, GetExec());
    }
    [[nodiscard]] U32 DataConsume(const U32& gds_dw_offset) {
        return Make<U32>(Opcode::DataConsume, gds_dw_offset, GetExec());
    }
    [[nodiscard]] U32 LaneId() {
        return Make<U32>(Opcode::LaneId);
    }
    [[nodiscard]] U32 QuadBroadcast(const U32& value, const U32& index) {
        return Make<U32>(Opcode::QuadBroadcast, value, index);
    }
    [[nodiscard]] U32 Shuffle(const U32& value, const U32& index) {
        return Make<U32>(Opcode::Shuffle, value, index);
    }
    [[nodiscard]] U32 ShuffleXor(const U32& value, const U32& mask) {
        return Make<U32>(Opcode::ShuffleXor, value, mask);
    }
    [[nodiscard]] U32 ReadFirstLane(const U32& value) {
        return Make<U32>(Opcode::ReadFirstLane, value);
    }
    [[nodiscard]] U32 ReadLane(const U32& value, const U32& lane) {
        return Make<U32>(Opcode::ReadLane, value, lane);
    }
    [[nodiscard]] U32 WriteLane(const U32& value, const U32& write_value, const U32& lane) {
        return Make<U32>(Opcode::WriteLane, value, write_value, lane);
    }
    [[nodiscard]] U64 Ballot(const U1& bit) {
        return Make<U64>(Opcode::Ballot, bit);
    }
    [[nodiscard]] U32 BallotFindLsb(const U64& mask) {
        return Make<U32>(Opcode::BallotFindLsb, mask);
    }
    [[nodiscard]] U1 InverseBallot(const U64& mask) {
        return Make<U1>(Opcode::InverseBallot, mask);
    }
    [[nodiscard]] F32F64 FPAdd(const F32F64& a, const F32F64& b) {
        return Sized<F32F64>(Opcode::FPAdd32, Opcode::FPAdd64, a, b);
    }
    [[nodiscard]] F32F64 FPSub(const F32F64& a, const F32F64& b) {
        return Sized<F32F64>(Opcode::FPSub32, static_cast<Opcode>(IR_OP_NONE), a, b);
    }
    [[nodiscard]] Value CompositeConstruct(std::span<const Value> elements) {
        return FromC(
            ir_make_vector(Place(), ToC(elements.data()), static_cast<u32>(elements.size())));
    }
    [[nodiscard]] Value CompositeConstruct(const Value& e1, const Value& e2) {
        const Value elements[]{e1, e2};
        return CompositeConstruct(elements);
    }
    [[nodiscard]] Value CompositeConstruct(const Value& e1, const Value& e2, const Value& e3) {
        const Value elements[]{e1, e2, e3};
        return CompositeConstruct(elements);
    }
    [[nodiscard]] Value CompositeConstruct(const Value& e1, const Value& e2, const Value& e3,
                                           const Value& e4) {
        const Value elements[]{e1, e2, e3, e4};
        return CompositeConstruct(elements);
    }
    [[nodiscard]] Value CompositeExtract(const Value& vector, size_t element) {
        return FromC(ir_make_extract(Place(), ToC(vector), static_cast<u32>(element)));
    }
    [[nodiscard]] Value Select(const U1& condition, const Value& true_value,
                               const Value& false_value) {
        return FromC(ir_make_select(Place(), ToC(condition), ToC(true_value), ToC(false_value)));
    }
    [[nodiscard]] U64 PackUint2x32(const Value& vector) {
        return Make<U64>(Opcode::PackUint2x32, vector);
    }
    [[nodiscard]] Value UnpackUint2x32(const U64& value) {
        return Make<Value>(Opcode::UnpackUint2x32, value);
    }
    [[nodiscard]] F64 PackDouble2x32(const Value& vector) {
        return Make<F64>(Opcode::PackDouble2x32, vector);
    }
    [[nodiscard]] Value UnpackDouble2x32(const F64& value) {
        return Make<Value>(Opcode::UnpackDouble2x32, value);
    }
    [[nodiscard]] U32 Pack2x16(AmdGpu::NumberFormat number_format, const Value& vector) {
        return U32{
            FromC(ir_make_pack_16_16(Place(), static_cast<u32>(number_format), ToC(vector)))};
    }
    [[nodiscard]] Value Unpack2x16(AmdGpu::NumberFormat number_format, const U32& value) {
        return FromC(ir_make_unpack_16_16(Place(), static_cast<u32>(number_format), ToC(value)));
    }
    [[nodiscard]] F32F64 FPMul(const F32F64& a, const F32F64& b) {
        return Sized<F32F64>(Opcode::FPMul32, Opcode::FPMul64, a, b);
    }
    [[nodiscard]] F32F64 FPFma(const F32F64& a, const F32F64& b, const F32F64& c) {
        return Sized<F32F64>(Opcode::FPFma32, Opcode::FPFma64, a, b, c);
    }
    [[nodiscard]] F32F64 FPAbs(const F32F64& value) {
        return Sized<F32F64>(Opcode::FPAbs32, Opcode::FPAbs64, value);
    }
    [[nodiscard]] F32F64 FPNeg(const F32F64& value) {
        return Sized<F32F64>(Opcode::FPNeg32, Opcode::FPNeg64, value);
    }
    [[nodiscard]] F32 FPCos(const F32& value) {
        return Make<F32>(Opcode::FPCos, value);
    }
    [[nodiscard]] F32 FPSin(const F32& value) {
        return Make<F32>(Opcode::FPSin, value);
    }
    [[nodiscard]] F32 FPExp2(const F32& value) {
        return Make<F32>(Opcode::FPExp2, value);
    }
    [[nodiscard]] F32 FPLdexp(const F32& value, const U32& exp) {
        return Make<F32>(Opcode::FPLdexp, value, exp);
    }
    [[nodiscard]] F32 FPLog2(const F32& value) {
        return Make<F32>(Opcode::FPLog2, value);
    }
    [[nodiscard]] F32F64 FPRecip(const F32F64& value) {
        return Sized<F32F64>(Opcode::FPRecip32, Opcode::FPRecip64, value);
    }
    [[nodiscard]] F32F64 FPRecipSqrt(const F32F64& value) {
        return Sized<F32F64>(Opcode::FPRecipSqrt32, Opcode::FPRecipSqrt64, value);
    }
    [[nodiscard]] F32 FPSqrt(const F32& value) {
        return Make<F32>(Opcode::FPSqrt, value);
    }
    [[nodiscard]] F32F64 FPSaturate(const F32F64& value) {
        return Sized<F32F64>(Opcode::FPSaturate32, Opcode::FPSaturate64, value);
    }
    [[nodiscard]] F32F64 FPClamp(const F32F64& value, const F32F64& min_value,
                                 const F32F64& max_value) {
        return Sized<F32F64>(Opcode::FPClamp32, Opcode::FPClamp64, value, min_value, max_value);
    }
    [[nodiscard]] F32F64 FPRoundEven(const F32F64& value) {
        return Sized<F32F64>(Opcode::FPRoundEven32, Opcode::FPRoundEven64, value);
    }
    [[nodiscard]] F32F64 FPFloor(const F32F64& value) {
        return Sized<F32F64>(Opcode::FPFloor32, Opcode::FPFloor64, value);
    }
    [[nodiscard]] F32F64 FPCeil(const F32F64& value) {
        return Sized<F32F64>(Opcode::FPCeil32, Opcode::FPCeil64, value);
    }
    [[nodiscard]] F32F64 FPTrunc(const F32F64& value) {
        return Sized<F32F64>(Opcode::FPTrunc32, Opcode::FPTrunc64, value);
    }
    [[nodiscard]] F32F64 FPFract(const F32F64& value) {
        return Sized<F32F64>(Opcode::FPFract32, Opcode::FPFract64, value);
    }
    [[nodiscard]] F32F64 FPFrexpSig(const F32F64& value) {
        return Sized<F32F64>(Opcode::FPFrexpSig32, Opcode::FPFrexpSig64, value);
    }
    [[nodiscard]] U32 FPFrexpExp(const F32F64& value) {
        return Sized<U32>(Opcode::FPFrexpExp32, Opcode::FPFrexpExp64, value);
    }
    [[nodiscard]] U1 FPEqual(const F32F64& lhs, const F32F64& rhs, bool ordered = true) {
        return Sized<U1>(ordered ? Opcode::FPOrdEqual32 : Opcode::FPUnordEqual32,
                         ordered ? Opcode::FPOrdEqual64 : Opcode::FPUnordEqual64, lhs, rhs);
    }
    [[nodiscard]] U1 FPNotEqual(const F32F64& lhs, const F32F64& rhs, bool ordered = true) {
        return Sized<U1>(ordered ? Opcode::FPOrdNotEqual32 : Opcode::FPUnordNotEqual32,
                         ordered ? Opcode::FPOrdNotEqual64 : Opcode::FPUnordNotEqual64, lhs, rhs);
    }
    [[nodiscard]] U1 FPLessThan(const F32F64& lhs, const F32F64& rhs, bool ordered = true) {
        return Sized<U1>(ordered ? Opcode::FPOrdLessThan32 : Opcode::FPUnordLessThan32,
                         ordered ? Opcode::FPOrdLessThan64 : Opcode::FPUnordLessThan64, lhs, rhs);
    }
    [[nodiscard]] U1 FPGreaterThan(const F32F64& lhs, const F32F64& rhs, bool ordered = true) {
        return Sized<U1>(ordered ? Opcode::FPOrdGreaterThan32 : Opcode::FPUnordGreaterThan32,
                         ordered ? Opcode::FPOrdGreaterThan64 : Opcode::FPUnordGreaterThan64, lhs,
                         rhs);
    }
    [[nodiscard]] U1 FPLessThanEqual(const F32F64& lhs, const F32F64& rhs, bool ordered = true) {
        return Sized<U1>(ordered ? Opcode::FPOrdLessThanEqual32 : Opcode::FPUnordLessThanEqual32,
                         ordered ? Opcode::FPOrdLessThanEqual64 : Opcode::FPUnordLessThanEqual64,
                         lhs, rhs);
    }
    [[nodiscard]] U1 FPGreaterThanEqual(const F32F64& lhs, const F32F64& rhs, bool ordered = true) {
        return Sized<U1>(
            ordered ? Opcode::FPOrdGreaterThanEqual32 : Opcode::FPUnordGreaterThanEqual32,
            ordered ? Opcode::FPOrdGreaterThanEqual64 : Opcode::FPUnordGreaterThanEqual64, lhs,
            rhs);
    }
    [[nodiscard]] U1 FPIsNan(const F32F64& value) {
        return Sized<U1>(Opcode::FPIsNan32, Opcode::FPIsNan64, value);
    }
    [[nodiscard]] U1 FPIsInf(const F32F64& value) {
        return Sized<U1>(Opcode::FPIsInf32, Opcode::FPIsInf64, value);
    }
    [[nodiscard]] U1 FPCmpClass32(const F32& value, const U32& op) {
        return Make<U1>(Opcode::FPCmpClass32, value, op);
    }
    [[nodiscard]] F32F64 FPMax(const F32F64& lhs, const F32F64& rhs) {
        return Sized<F32F64>(Opcode::FPMax32, Opcode::FPMax64, lhs, rhs);
    }
    [[nodiscard]] F32F64 FPMin(const F32F64& lhs, const F32F64& rhs) {
        return Sized<F32F64>(Opcode::FPMin32, Opcode::FPMin64, lhs, rhs);
    }
    [[nodiscard]] F32F64 FPMinTri(const F32F64& a, const F32F64& b, const F32F64& c) {
        return Make<F32>(Opcode::FPMinTri32, a, b, c);
    }
    [[nodiscard]] F32F64 FPMaxTri(const F32F64& a, const F32F64& b, const F32F64& c) {
        return Make<F32>(Opcode::FPMaxTri32, a, b, c);
    }
    [[nodiscard]] F32F64 FPMedTri(const F32F64& a, const F32F64& b, const F32F64& c) {
        return Make<F32>(Opcode::FPMedTri32, a, b, c);
    }
    [[nodiscard]] U32U64 IAdd(const U32U64& a, const U32U64& b) {
        return Sized<U32U64>(Opcode::IAdd32, Opcode::IAdd64, a, b);
    }
    [[nodiscard]] U32U64 ISub(const U32U64& a, const U32U64& b) {
        return Sized<U32U64>(Opcode::ISub32, Opcode::ISub64, a, b);
    }
    [[nodiscard]] U32 IMulHi(const U32& a, const U32& b, bool is_signed = false) {
        return Make<U32>(is_signed ? Opcode::SMulHi : Opcode::UMulHi, a, b);
    }
    [[nodiscard]] U32U64 IMul(const U32U64& a, const U32U64& b) {
        return Sized<U32U64>(Opcode::IMul32, Opcode::IMul64, a, b);
    }
    [[nodiscard]] U32 IDiv(const U32& a, const U32& b, bool is_signed = false) {
        return Make<U32>(is_signed ? Opcode::SDiv32 : Opcode::UDiv32, a, b);
    }
    [[nodiscard]] U32U64 INeg(const U32U64& value) {
        return Sized<U32U64>(Opcode::INeg32, Opcode::INeg64, value);
    }
    [[nodiscard]] U32 IAbs(const U32& value) {
        return Make<U32>(Opcode::IAbs32, value);
    }
    [[nodiscard]] U32U64 ShiftLeftLogical(const U32U64& base, const U32& shift) {
        return U32U64{FromC(ir_make_shift(Place(), static_cast<u32>(Opcode::ShiftLeftLogical32),
                                          static_cast<u32>(Opcode::ShiftLeftLogical64), ToC(base),
                                          ToC(shift)))};
    }
    [[nodiscard]] U32U64 ShiftRightLogical(const U32U64& base, const U32& shift) {
        return U32U64{FromC(ir_make_shift(Place(), static_cast<u32>(Opcode::ShiftRightLogical32),
                                          static_cast<u32>(Opcode::ShiftRightLogical64), ToC(base),
                                          ToC(shift)))};
    }
    [[nodiscard]] U32U64 ShiftRightArithmetic(const U32U64& base, const U32& shift) {
        return U32U64{FromC(ir_make_shift(Place(), static_cast<u32>(Opcode::ShiftRightArithmetic32),
                                          static_cast<u32>(Opcode::ShiftRightArithmetic64),
                                          ToC(base), ToC(shift)))};
    }
    [[nodiscard]] U32U64 BitwiseAnd(const U32U64& a, const U32U64& b) {
        return Sized<U32U64>(Opcode::BitwiseAnd32, Opcode::BitwiseAnd64, a, b);
    }
    [[nodiscard]] U32U64 BitwiseOr(const U32U64& a, const U32U64& b) {
        return Sized<U32U64>(Opcode::BitwiseOr32, Opcode::BitwiseOr64, a, b);
    }
    [[nodiscard]] U32U64 BitwiseXor(const U32U64& a, const U32U64& b) {
        return Sized<U32U64>(Opcode::BitwiseXor32, Opcode::BitwiseXor64, a, b);
    }
    [[nodiscard]] U32U64 BitFieldInsert(const U32U64& base, const U32U64& insert, const U32& offset,
                                        const U32& count) {
        return Sized<U32U64>(Opcode::BitFieldInsert32, Opcode::BitFieldInsert64, base, insert,
                             offset, count);
    }
    [[nodiscard]] U32 BitFieldExtract(const U32& base, const U32& offset, const U32& count,
                                      bool is_signed = false) {
        return Make<U32>(is_signed ? Opcode::BitFieldSExtract : Opcode::BitFieldUExtract, base,
                         offset, count);
    }
    [[nodiscard]] U32 BitReverse(const U32& value) {
        return Make<U32>(Opcode::BitReverse32, value);
    }
    [[nodiscard]] U32 BitCount(const U32U64& value) {
        return Sized<U32>(Opcode::BitCount32, Opcode::BitCount64, value);
    }
    [[nodiscard]] U32U64 BitwiseNot(const U32U64& value) {
        return Sized<U32U64>(Opcode::BitwiseNot32, Opcode::BitwiseNot64, value);
    }
    [[nodiscard]] U32 MaskedBitCount(const U32& value, const U32& addend, bool hi) {
        return Make<U32>(Opcode::MaskedBitCount32, value, addend, Imm1(hi));
    }
    [[nodiscard]] U32 FindSMsb(const U32& value) {
        return Make<U32>(Opcode::FindSMsb32, value);
    }
    [[nodiscard]] U32 FindUMsb(const U32U64& value) {
        return Sized<U32>(Opcode::FindUMsb32, Opcode::FindUMsb64, value);
    }
    [[nodiscard]] U32 FindILsb(const U32U64& value) {
        return Sized<U32>(Opcode::FindILsb32, Opcode::FindILsb64, value);
    }
    [[nodiscard]] U32 SMin(const U32& a, const U32& b) {
        return Make<U32>(Opcode::SMin32, a, b);
    }
    [[nodiscard]] U32 UMin(const U32& a, const U32& b) {
        return Make<U32>(Opcode::UMin32, a, b);
    }
    [[nodiscard]] U32 IMin(const U32& a, const U32& b, bool is_signed) {
        return is_signed ? SMin(a, b) : UMin(a, b);
    }
    [[nodiscard]] U32 SMax(const U32& a, const U32& b) {
        return Make<U32>(Opcode::SMax32, a, b);
    }
    [[nodiscard]] U32 UMax(const U32& a, const U32& b) {
        return Make<U32>(Opcode::UMax32, a, b);
    }
    [[nodiscard]] U32 IMax(const U32& a, const U32& b, bool is_signed) {
        return is_signed ? SMax(a, b) : UMax(a, b);
    }
    [[nodiscard]] U32 IMinTri(const U32& a, const U32& b, const U32& c, bool is_signed) {
        return Make<U32>(is_signed ? Opcode::SMinTri32 : Opcode::UMinTri32, a, b, c);
    }
    [[nodiscard]] U32 IMaxTri(const U32& a, const U32& b, const U32& c, bool is_signed) {
        return Make<U32>(is_signed ? Opcode::SMaxTri32 : Opcode::UMaxTri32, a, b, c);
    }
    [[nodiscard]] U32 IMedTri(const U32& a, const U32& b, const U32& c, bool is_signed) {
        return Make<U32>(is_signed ? Opcode::SMedTri32 : Opcode::UMedTri32, a, b, c);
    }
    [[nodiscard]] U32 SClamp(const U32& value, const U32& min, const U32& max) {
        return Make<U32>(Opcode::SClamp32, value, min, max);
    }
    [[nodiscard]] U1 ILessThan(const U32U64& lhs, const U32U64& rhs, bool is_signed) {
        return Sized<U1>(is_signed ? Opcode::SLessThan32 : Opcode::ULessThan32,
                         is_signed ? Opcode::SLessThan64 : Opcode::ULessThan64, lhs, rhs);
    }
    [[nodiscard]] U1 IEqual(const U32U64& lhs, const U32U64& rhs) {
        return Sized<U1>(Opcode::IEqual32, Opcode::IEqual64, lhs, rhs);
    }
    [[nodiscard]] U1 ILessThanEqual(const U32U64& lhs, const U32U64& rhs, bool is_signed) {
        return Sized<U1>(is_signed ? Opcode::SLessThanEqual32 : Opcode::ULessThanEqual32,
                         is_signed ? Opcode::SLessThanEqual64 : Opcode::ULessThanEqual64, lhs, rhs);
    }
    [[nodiscard]] U1 IGreaterThan(const U32U64& lhs, const U32U64& rhs, bool is_signed) {
        return Sized<U1>(is_signed ? Opcode::SGreaterThan32 : Opcode::UGreaterThan32,
                         is_signed ? Opcode::SGreaterThan64 : Opcode::UGreaterThan64, lhs, rhs);
    }
    [[nodiscard]] U1 INotEqual(const U32U64& lhs, const U32U64& rhs) {
        return Sized<U1>(Opcode::INotEqual32, Opcode::INotEqual64, lhs, rhs);
    }
    [[nodiscard]] U1 IGreaterThanEqual(const U32U64& lhs, const U32U64& rhs, bool is_signed) {
        return Sized<U1>(is_signed ? Opcode::SGreaterThanEqual32 : Opcode::UGreaterThanEqual32,
                         is_signed ? Opcode::SGreaterThanEqual64 : Opcode::UGreaterThanEqual64, lhs,
                         rhs);
    }
    [[nodiscard]] U1 LogicalOr(const U1& a, const U1& b) {
        return Make<U1>(Opcode::LogicalOr, a, b);
    }
    [[nodiscard]] U1 LogicalAnd(const U1& a, const U1& b) {
        return Make<U1>(Opcode::LogicalAnd, a, b);
    }
    [[nodiscard]] U1 LogicalNot(const U1& value) {
        return Make<U1>(Opcode::LogicalNot, value);
    }
    [[nodiscard]] U32U64 ConvertFToS(size_t bitsize, const F32F64& value) {
        return U32U64{
            FromC(ir_make_float_to_int(Place(), static_cast<u32>(bitsize), 1, ToC(value)))};
    }
    [[nodiscard]] U32U64 ConvertFToU(size_t bitsize, const F32F64& value) {
        return U32U64{
            FromC(ir_make_float_to_int(Place(), static_cast<u32>(bitsize), 0, ToC(value)))};
    }
    [[nodiscard]] U32U64 ConvertFToI(size_t bitsize, bool is_signed, const F32F64& value) {
        return is_signed ? ConvertFToS(bitsize, value) : ConvertFToU(bitsize, value);
    }
    [[nodiscard]] F32F64 ConvertSToF(size_t dest_bitsize, size_t src_bitsize, const Value& value) {
        return F32F64{FromC(ir_make_int_to_float(Place(), static_cast<u32>(dest_bitsize),
                                                 static_cast<u32>(src_bitsize), 1, ToC(value)))};
    }
    [[nodiscard]] F32F64 ConvertUToF(size_t dest_bitsize, size_t src_bitsize, const Value& value) {
        return F32F64{FromC(ir_make_int_to_float(Place(), static_cast<u32>(dest_bitsize),
                                                 static_cast<u32>(src_bitsize), 0, ToC(value)))};
    }
    [[nodiscard]] U8U16U32U64 UConvert(size_t result_bitsize, const U8U16U32U64& value) {
        return U8U16U32U64{
            FromC(ir_make_int_resized(Place(), static_cast<u32>(result_bitsize), 0, ToC(value)))};
    }
    [[nodiscard]] U8U16U32U64 SConvert(size_t result_bitsize, const U8U16U32U64& value) {
        return U8U16U32U64{
            FromC(ir_make_int_resized(Place(), static_cast<u32>(result_bitsize), 1, ToC(value)))};
    }
    [[nodiscard]] F16F32F64 FPConvert(size_t result_bitsize, const F16F32F64& value) {
        return F16F32F64{
            FromC(ir_make_float_resized(Place(), static_cast<u32>(result_bitsize), ToC(value)))};
    }
    [[nodiscard]] Value ImageAtomicIAdd(const Value& handle, const Value& coords,
                                        const Value& value, TextureInstInfo info) {
        return Make(Opcode::ImageAtomicIAdd32, Flags{info}, handle, coords, value);
    }
    [[nodiscard]] Value ImageAtomicUMin(const Value& handle, const Value& coords,
                                        const Value& value, TextureInstInfo info) {
        return Make(Opcode::ImageAtomicUMin32, Flags{info}, handle, coords, value);
    }
    [[nodiscard]] Value ImageAtomicIMin(const Value& handle, const Value& coords,
                                        const Value& value, bool is_signed, TextureInstInfo info) {
        return Make(is_signed ? Opcode::ImageAtomicSMin32 : Opcode::ImageAtomicUMin32, Flags{info},
                    handle, coords, value);
    }
    [[nodiscard]] Value ImageAtomicUMax(const Value& handle, const Value& coords,
                                        const Value& value, TextureInstInfo info) {
        return Make(Opcode::ImageAtomicUMax32, Flags{info}, handle, coords, value);
    }
    [[nodiscard]] Value ImageAtomicFMax(const Value& handle, const Value& coords,
                                        const Value& value, TextureInstInfo info) {
        return Make(Opcode::ImageAtomicFMax32, Flags{info}, handle, coords, value);
    }
    [[nodiscard]] Value ImageAtomicFMin(const Value& handle, const Value& coords,
                                        const Value& value, TextureInstInfo info) {
        return Make(Opcode::ImageAtomicFMin32, Flags{info}, handle, coords, value);
    }
    [[nodiscard]] Value ImageAtomicIMax(const Value& handle, const Value& coords,
                                        const Value& value, bool is_signed, TextureInstInfo info) {
        return Make(is_signed ? Opcode::ImageAtomicSMax32 : Opcode::ImageAtomicUMax32, Flags{info},
                    handle, coords, value);
    }
    [[nodiscard]] Value ImageAtomicInc(const Value& handle, const Value& coords, const Value& value,
                                       TextureInstInfo info) {
        return Make(Opcode::ImageAtomicInc32, Flags{info}, handle, coords, value);
    }
    [[nodiscard]] Value ImageAtomicDec(const Value& handle, const Value& coords, const Value& value,
                                       TextureInstInfo info) {
        return Make(Opcode::ImageAtomicDec32, Flags{info}, handle, coords, value);
    }
    [[nodiscard]] Value ImageAtomicAnd(const Value& handle, const Value& coords, const Value& value,
                                       TextureInstInfo info) {
        return Make(Opcode::ImageAtomicAnd32, Flags{info}, handle, coords, value);
    }
    [[nodiscard]] Value ImageAtomicOr(const Value& handle, const Value& coords, const Value& value,
                                      TextureInstInfo info) {
        return Make(Opcode::ImageAtomicOr32, Flags{info}, handle, coords, value);
    }
    [[nodiscard]] Value ImageAtomicXor(const Value& handle, const Value& coords, const Value& value,
                                       TextureInstInfo info) {
        return Make(Opcode::ImageAtomicXor32, Flags{info}, handle, coords, value);
    }
    [[nodiscard]] Value ImageAtomicExchange(const Value& handle, const Value& coords,
                                            const Value& value, TextureInstInfo info) {
        return Make(Opcode::ImageAtomicExchange32, Flags{info}, handle, coords, value);
    }
    [[nodiscard]] Value ImageAtomicCmpSwap(const Value& handle, const Value& coords,
                                           const Value& value, const Value& cmp_value,
                                           TextureInstInfo info) {
        return Make(Opcode::ImageAtomicCmpSwap32, Flags{info}, handle, coords, value, cmp_value);
    }
    [[nodiscard]] Value ImageHandle(const Value& tsharp_low, const Value& tsharp_high) {
        return Make(Opcode::ImageHandle, tsharp_low, tsharp_high);
    }
    [[nodiscard]] Value ImageSampleRaw(const Value& image_handle, const Value& sampler_handle,
                                       const Value& address1, const Value& address2,
                                       const Value& address3, const Value& address4,
                                       TextureInstInfo info) {
        return Make(Opcode::ImageSampleRaw, Flags{info}, image_handle, sampler_handle, address1,
                    address2, address3, address4);
    }
    [[nodiscard]] Value ImageQueryDimension(const Value& handle, const U32& lod,
                                            const U1& skip_mips, TextureInstInfo info) {
        return Make(Opcode::ImageQueryDimensions, Flags{info}, handle, lod, skip_mips);
    }
    [[nodiscard]] Value ImageRead(const Value& handle, const Value& coords, const U32& lod,
                                  const U32& multisampling, TextureInstInfo info) {
        return Make(Opcode::ImageRead, Flags{info}, handle, coords, lod, multisampling);
    }
    void ImageWrite(const Value& handle, const Value& coords, const U32& lod,
                    const U32& multisampling, const Value& color, TextureInstInfo info) {
        Make(Opcode::ImageWrite, Flags{info}, handle, coords, lod, multisampling, color);
    }
    [[nodiscard]] F32 CubeFaceIndex(const Value& x, const Value& y, const Value& z) {
        return Make<F32>(Opcode::CubeFaceIndex, x, y, z);
    }
    [[nodiscard]] F32 CubeFaceCoordS(const Value& x, const Value& y, const Value& z) {
        return Make<F32>(Opcode::CubeFaceCoordS, x, y, z);
    }
    [[nodiscard]] F32 CubeFaceCoordT(const Value& x, const Value& y, const Value& z) {
        return Make<F32>(Opcode::CubeFaceCoordT, x, y, z);
    }
    [[nodiscard]] F32 CubeFaceMajorAxis(const Value& x, const Value& y, const Value& z) {
        return Make<F32>(Opcode::CubeFaceMajorAxis, x, y, z);
    }
    void EmitVertex() {
        Make(Opcode::EmitVertex);
    }
    void EmitPrimitive() {
        Make(Opcode::EmitPrimitive);
    }
    [[nodiscard]] U64 Memtime() {
        return Make<U64>(Opcode::Memtime);
    }

    // Debug print maps to SPIRV's NonSemantic DebugPrintf instruction
    // Renderdoc will hook in its own implementation of the SPIRV instruction
    // Renderdoc accepts format specifiers, e.g. %u, listed here:
    // https://github.com/KhronosGroup/Vulkan-ValidationLayers/blob/main/docs/debug_printf.md
    //
    // fmt must be a string literal (pointer is shallow copied into a Value)
    // Example usage:
    //         ir.DebugPrint("invocation xyz: (%u, %u, %u)",
    //                      {ir.GetVectorReg(IR::VectorReg::V0),
    //                       ir.GetVectorReg(IR::VectorReg::V1),
    //                       ir.GetVectorReg(IR::VectorReg::V2)});
    void DebugPrint(const char* fmt, std::initializer_list<Value> format_args) {
        ASSERT_MSG(format_args.size() <= DEBUGPRINT_NUM_FORMAT_ARGS,
                   "DebugPrint only supports up to %zu format args", DEBUGPRINT_NUM_FORMAT_ARGS);
        Value args[DEBUGPRINT_NUM_FORMAT_ARGS];
        size_t count = 0;
        for (const Value& arg : format_args) {
            args[count++] = arg;
        }
        DebugPrintFlags flags;
        flags.num_args.Assign(static_cast<u32>(count));
        while (count < DEBUGPRINT_NUM_FORMAT_ARGS) {
            args[count++] = Make(Opcode::Void);
        }
        Make(Opcode::DebugPrint, Flags{flags}, fmt, args[0], args[1], args[2], args[3]);
    }

private:
    ir_place_t place{};

    static_assert(sizeof(Value) == sizeof(ir_value_t) && alignof(Value) == alignof(ir_value_t));

    static Value FromC(ir_value_t value) noexcept {
        return Value{static_cast<Type>(value.value_type), value.value_bits};
    }
    static ir_value_t ToC(const Value& value) noexcept {
        return ir_value(static_cast<u32>(value.Kind()), value.Bits());
    }
    static const ir_value_t* ToC(const Value* values) noexcept {
        return reinterpret_cast<const ir_value_t*>(values);
    }

    /// A value whose type is known to be that
    template <typename T>
    static T Known(const Value& value) noexcept {
        if constexpr (Common::IsSame<T, Value>) {
            return value;
        } else {
            return T{value, KnownType{}};
        }
    }

    U32 Bits(const U32F32& value) {
        return U32{FromC(ir_make_bits(place, ToC(value)))};
    }

    template <typename T>
        requires(sizeof(T) <= sizeof(u64) && std::is_trivially_copyable_v<T>)
    struct Flags {
        T proxy;

        u64 Raw() const noexcept {
            u64 raw{};
            std::memcpy(&raw, &proxy, sizeof(proxy));
            return raw;
        }
    };

    template <typename T = Value, typename... Args>
    T Make(Opcode op, const Args&... args) {
        return MakeWith<T>(op, 0, args...);
    }
    template <typename T = Value, typename F, typename... Args>
    T Make(Opcode op, Flags<F> flags, const Args&... args) {
        return MakeWith<T>(op, flags.Raw(), args...);
    }
    template <typename T, typename... Args>
    T MakeWith(Opcode op, u64 flags, const Args&... args) {
        const ir_value_t operands[]{ToC(Value{args})..., ir_value_t{}};
        return Known<T>(
            FromC(ir_make(place, static_cast<u32>(op), flags, operands, sizeof...(args))));
    }

    /// The one of two that is of the operands' size
    template <typename T, typename... Args>
    T Sized(Opcode op, Opcode wide_op, const Args&... args) {
        return SizedWith<T>(op, wide_op, 0, args...);
    }
    template <typename T, typename F, typename... Args>
    T Sized(Opcode op, Opcode wide_op, Flags<F> flags, const Args&... args) {
        return SizedWith<T>(op, wide_op, flags.Raw(), args...);
    }
    template <typename T, typename... Args>
    T SizedWith(Opcode op, Opcode wide_op, u64 flags, const Args&... args) {
        const ir_value_t operands[]{ToC(Value{args})...};
        return Known<T>(FromC(ir_make_sized(place, static_cast<u32>(op), static_cast<u32>(wide_op),
                                            flags, operands, sizeof...(args))));
    }

    template <typename F, typename... Args>
    Value Row(Opcode op, u32 numbers, Flags<F> flags, const Args&... args) {
        const ir_value_t operands[]{ToC(Value{args})...};
        return FromC(ir_make_row(place, static_cast<u32>(op), numbers, flags.Raw(), operands,
                                 sizeof...(args)));
    }
};

} // namespace Shader::IR
