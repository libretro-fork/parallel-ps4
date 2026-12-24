// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <cstring>

#include "common/assert.h"
#include "shader_recompiler/ir/reg.h"
#include "shader_recompiler/ir/value.h"

namespace Shader::IR {

enum class RegType {
    ScalarReg,
    VectorReg = ScalarReg + NumScalarRegs,
    Scc = VectorReg + NumVectorRegs,
    Exec,
    VccLo,
    VccHi,
    M0,
    IntrusiveEnd,
    GotoVariable,
    VirtualReg,
    None,
};

/// What each register holds at the end of a block, as far as is known. Few of them are ever
/// set in one, so it is noted which are, and the rest of the values are left as they lie.
struct SsaState {
    static constexpr size_t NumValues = static_cast<size_t>(RegType::IntrusiveEnd);

    SsaState() noexcept {
        Reset();
    }

    [[nodiscard]] Value Get(size_t index) const noexcept {
        return (defined[index / 64] >> (index % 64)) & 1 ? values[index] : Value{};
    }
    void Set(size_t index, const Value& value) noexcept {
        defined[index / 64] |= 1ull << (index % 64);
        values[index] = value;
    }
    void Reset() noexcept {
        std::memset(defined, 0, sizeof(defined));
    }

private:
    u64 defined[(NumValues + 63) / 64];
    union {
        Value values[NumValues];
    };
};

struct RegTag {
    RegType type{RegType::None};
    union {
        u32 index{};
        IR::ScalarReg sreg;
        IR::VectorReg vreg;
        IR::VirtualReg reg;
    };

    RegTag() = default;
    RegTag(IR::ScalarReg reg) : type{RegType::ScalarReg}, sreg{reg} {}
    RegTag(IR::VectorReg reg) : type{RegType::VectorReg}, vreg{reg} {}
    RegTag(IR::VirtualReg reg_) : type{RegType::VirtualReg}, reg{reg_} {}
    RegTag(RegType type_, u32 index_ = 0) : type{type_}, index{index_} {}

    bool IsIntrusive() const {
        return type < RegType::IntrusiveEnd;
    }

    u32 Index() const {
        DEBUG_ASSERT(IsIntrusive());
        return static_cast<u32>(type) + index;
    }

    bool operator==(const RegTag& other) const {
        return type == other.type && index == other.index;
    }

    explicit operator bool() const {
        return type != RegType::None;
    }
};
static constexpr RegTag EMPTY_REG_TAG{};

} // namespace Shader::IR
