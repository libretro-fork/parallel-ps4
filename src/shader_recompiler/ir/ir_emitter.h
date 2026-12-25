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

    /// @number of a format the host does not have, as the shader reads it, and as it is written
    [[nodiscard]] F32 FromFormat(const F32& number, AmdGpu::NumberConversion conversion) {
        return F32{FromC(ir_convert_read(place, ToC(number), static_cast<u32>(conversion)))};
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

    U1 ConditionRef(const U1& value) {
        return Make<U1>(Opcode::ConditionRef, value);
    }
    void Prologue() {
        Make(Opcode::Prologue);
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
    void SetExec(const U1& value) {
        Make(Opcode::SetExec, value);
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
    [[nodiscard]] Value Select(const U1& condition, const Value& true_value,
                               const Value& false_value) {
        return FromC(ir_make_select(Place(), ToC(condition), ToC(true_value), ToC(false_value)));
    }
    [[nodiscard]] F32F64 FPRecip(const F32F64& value) {
        return Sized<F32F64>(Opcode::FPRecip32, Opcode::FPRecip64, value);
    }
    [[nodiscard]] U32U64 IAdd(const U32U64& a, const U32U64& b) {
        return Sized<U32U64>(Opcode::IAdd32, Opcode::IAdd64, a, b);
    }
    [[nodiscard]] U32U64 ISub(const U32U64& a, const U32U64& b) {
        return Sized<U32U64>(Opcode::ISub32, Opcode::ISub64, a, b);
    }
    [[nodiscard]] U32 IDiv(const U32& a, const U32& b, bool is_signed = false) {
        return Make<U32>(is_signed ? Opcode::SDiv32 : Opcode::UDiv32, a, b);
    }
    [[nodiscard]] U32U64 BitwiseAnd(const U32U64& a, const U32U64& b) {
        return Sized<U32U64>(Opcode::BitwiseAnd32, Opcode::BitwiseAnd64, a, b);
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
        return Value{value};
    }
    static ir_value_t ToC(const Value& value) noexcept {
        return value.ToC();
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
};

} // namespace Shader::IR
