// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <bit>
#include <type_traits>
#include <utility>

#include "common/assert.h"
#include "shader_recompiler/ir/attribute.h"
#include "shader_recompiler/ir/ir_inst.h"
#include "shader_recompiler/ir/patch.h"
#include "shader_recompiler/ir/reg.h"
#include "shader_recompiler/ir/type.h"

namespace Shader::IR {

class Block;
class Inst;

struct AssociatedInsts;

class Value {
public:
    Value() noexcept = default;
    explicit Value(IR::Inst* value) noexcept : Value{Type::Opaque, reinterpret_cast<u64>(value)} {}
    explicit Value(IR::ScalarReg reg) noexcept : Value{Type::ScalarReg, static_cast<u64>(reg)} {}
    explicit Value(IR::VectorReg reg) noexcept : Value{Type::VectorReg, static_cast<u64>(reg)} {}
    explicit Value(IR::VirtualReg reg_) noexcept
        : Value{Type::VirtualReg, std::bit_cast<u64>(reg_)} {}
    explicit Value(IR::Attribute value) noexcept
        : Value{Type::Attribute, static_cast<u64>(value)} {}
    explicit Value(IR::Patch patch) noexcept : Value{Type::Patch, static_cast<u64>(patch)} {}
    explicit Value(bool value) noexcept : Value{Type::U1, static_cast<u64>(value)} {}
    explicit Value(u8 value) noexcept : Value{Type::U8, value} {}
    explicit Value(u16 value) noexcept : Value{Type::U16, value} {}
    explicit Value(u32 value) noexcept : Value{Type::U32, value} {}
    explicit Value(f32 value) noexcept : Value{Type::F32, std::bit_cast<u32>(value)} {}
    explicit Value(u64 value) noexcept : Value{Type::U64, value} {}
    explicit Value(f64 value) noexcept : Value{Type::F64, std::bit_cast<u64>(value)} {}
    explicit Value(const char* value) noexcept
        : Value{Type::StringLiteral, reinterpret_cast<u64>(value)} {}
    /// @bits_: an instruction's address, or a constant with zeroes above it (ir_inst.h)
    explicit Value(IR::Type type_, u64 bits_) noexcept : type{type_}, bits{bits_} {}
    /// The C code's
    explicit Value(const ir_value_t& value) noexcept
        : type{static_cast<IR::Type>(value.value_type)}, bits{value.value_bits} {}

    [[nodiscard]] ir_value_t ToC() const noexcept {
        return {static_cast<u32>(type), 0, bits};
    }

    IR::Type Type() const noexcept {
        return type == Type::Opaque ? static_cast<IR::Type>(ir_inst_result_type(
                                          reinterpret_cast<const ir_inst_t*>(bits)))
                                    : type;
    }

    inline bool IsEmpty() const noexcept {
        return type == Type::Void;
    }

    inline bool IsImmediate() const noexcept {
        return type != Type::Opaque;
    }

    inline IR::Inst* Inst() const {
        DEBUG_ASSERT(type == Type::Opaque);
        return reinterpret_cast<IR::Inst*>(bits);
    }

    inline IR::Inst* TryInst() const {
        return type == Type::Opaque ? reinterpret_cast<IR::Inst*>(bits) : nullptr;
    }

    inline IR::ScalarReg ScalarReg() const {
        DEBUG_ASSERT(type == Type::ScalarReg);
        return static_cast<IR::ScalarReg>(bits);
    }

    inline IR::VectorReg VectorReg() const {
        DEBUG_ASSERT(type == Type::VectorReg);
        return static_cast<IR::VectorReg>(bits);
    }

    inline IR::VirtualReg VirtualReg() const {
        DEBUG_ASSERT(type == Type::VirtualReg);
        return std::bit_cast<IR::VirtualReg>(bits);
    }

    inline IR::Attribute Attribute() const {
        DEBUG_ASSERT(type == Type::Attribute);
        return static_cast<IR::Attribute>(bits);
    }

    inline IR::Patch Patch() const {
        DEBUG_ASSERT(type == Type::Patch);
        return static_cast<IR::Patch>(bits);
    }

    inline bool U1() const {
        DEBUG_ASSERT(type == Type::U1);
        return bits != 0;
    }

    inline u8 U8() const {
        DEBUG_ASSERT(type == Type::U8);
        return static_cast<u8>(bits);
    }

    inline u16 U16() const {
        DEBUG_ASSERT(type == Type::U16);
        return static_cast<u16>(bits);
    }

    inline u32 U32() const {
        DEBUG_ASSERT(type == Type::U32);
        return static_cast<u32>(bits);
    }

    inline f32 F32() const {
        DEBUG_ASSERT(type == Type::F32);
        return std::bit_cast<f32>(static_cast<u32>(bits));
    }

    inline u64 U64() const {
        DEBUG_ASSERT(type == Type::U64);
        return bits;
    }

    inline f64 F64() const {
        DEBUG_ASSERT(type == Type::F64);
        return std::bit_cast<f64>(bits);
    }

    inline const char* StringLiteral() const {
        DEBUG_ASSERT(type == Type::StringLiteral);
        return reinterpret_cast<const char*>(bits);
    }

    /// The kind of value alone: an instruction's result is Opaque, whatever its type
    inline IR::Type Kind() const noexcept {
        return type;
    }

    inline u64 Bits() const noexcept {
        return bits;
    }

    [[nodiscard]] bool operator==(const Value& other) const noexcept {
        return type == other.type && bits == other.bits;
    }

private:
    IR::Type type{};
    u64 bits{};
};
static_assert(sizeof(VirtualReg) == sizeof(u64) && sizeof(void*) == sizeof(u64));
static_assert(static_cast<u32>(IR::Type::Void) == IR_VALUE_NONE &&
              static_cast<u32>(IR::Type::Opaque) == IR_VALUE_INST &&
              static_cast<u32>(IR::Type::ScalarReg) == IR_VALUE_SCALAR_REG &&
              static_cast<u32>(IR::Type::VectorReg) == IR_VALUE_VECTOR_REG &&
              static_cast<u32>(IR::Type::VirtualReg) == IR_VALUE_VIRTUAL_REG &&
              static_cast<u32>(IR::Type::U1) == IR_VALUE_U1 &&
              static_cast<u32>(IR::Type::U32) == IR_VALUE_U32 &&
              static_cast<u32>(IR::Type::U64) == IR_VALUE_U64 &&
              static_cast<u32>(IR::Type::F32) == IR_VALUE_F32 &&
              static_cast<u32>(IR::Type::F64) == IR_VALUE_F64 &&
              static_cast<u32>(IR::Type::U32x2) == IR_VALUE_U32X2 &&
              static_cast<u32>(IR::Type::F32x4) == IR_VALUE_F32X4);
static_assert(std::is_trivially_copyable_v<Value>);

/// For a value whose type is known: that is not looked at again
struct KnownType {};

template <IR::Type type_>
class TypedValue : public Value {
public:
    static constexpr u32 ValueType = static_cast<u32>(type_);

    TypedValue() = default;

    template <IR::Type other_type>
        requires((other_type & type_) != IR::Type::Void)
    TypedValue(const TypedValue<other_type>& value) : Value(value) {}

    explicit TypedValue(const Value& value) : Value(value) {
        ASSERT_MSG((value.Type() & type_) != IR::Type::Void, "Incompatible types %s and %s",
                   Shader::IR::NameOf(type_).c_str(), Shader::IR::NameOf(value.Type()).c_str());
    }

    TypedValue(const Value& value, KnownType) noexcept : Value(value) {
        DEBUG_ASSERT((value.Type() & type_) != IR::Type::Void);
    }

    explicit TypedValue(IR::Inst* inst_) : TypedValue(Value(inst_)) {}
};

using U1 = TypedValue<Type::U1>;
using U8 = TypedValue<Type::U8>;
using U16 = TypedValue<Type::U16>;
using U32 = TypedValue<Type::U32>;
using U64 = TypedValue<Type::U64>;
using F16 = TypedValue<Type::F16>;
using F32 = TypedValue<Type::F32>;
using F64 = TypedValue<Type::F64>;
using U32F32 = TypedValue<Type::U32 | Type::F32>;
using U64F64 = TypedValue<Type::U64 | Type::F64>;
using U32U64 = TypedValue<Type::U32 | Type::U64>;
using U16U32U64 = TypedValue<Type::U16 | Type::U32 | Type::U64>;
using U8U16U32U64 = TypedValue<Type::U8 | Type::U16 | Type::U32 | Type::U64>;
using F32F64 = TypedValue<Type::F32 | Type::F64>;
using F16F32F64 = TypedValue<Type::F16 | Type::F32 | Type::F64>;
using UAny = TypedValue<Type::U8 | Type::U16 | Type::U32 | Type::U64>;

} // namespace Shader::IR
