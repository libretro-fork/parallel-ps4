// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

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

static_assert(static_cast<u32>(RegType::ScalarReg) == IR_REG_SCALAR &&
              static_cast<u32>(RegType::VectorReg) == IR_REG_VECTOR &&
              static_cast<u32>(RegType::Scc) == IR_REG_SCC &&
              static_cast<u32>(RegType::M0) == IR_REG_M0 &&
              static_cast<u32>(RegType::GotoVariable) == IR_REG_GOTO_VARIABLE &&
              static_cast<u32>(RegType::VirtualReg) == IR_REG_VIRTUAL &&
              static_cast<u32>(RegType::None) == IR_REG_NONE);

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

    bool operator==(const RegTag& other) const {
        return type == other.type && index == other.index;
    }

    explicit operator bool() const {
        return type != RegType::None;
    }
};
static constexpr RegTag EMPTY_REG_TAG{};

} // namespace Shader::IR
