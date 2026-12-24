// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "common/hash.h"
#include "shader_recompiler/ir/microinstruction.h"
#include "shader_recompiler/ir/value.h"

namespace Shader::IR {

bool Value::IsPhi() const noexcept {
    return type == Type::Opaque && Inst()->GetOpcode() == Opcode::Phi;
}

IR::Type Value::Type() const noexcept {
    if (type == Type::Opaque) {
        return Inst()->Type();
    }
    return type;
}

u64 Value::Hash() const noexcept {
    if (type == Type::Opaque) {
        return bits;
    }
    const u64 h = HashCombine(static_cast<u64>(type), 0ULL);
    return type == Type::Void ? h : HashCombine(bits, h);
}

} // namespace Shader::IR
