// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "common/enum.h"
#include "common/types.h"
#include "shader_recompiler/ir/ir_names.h"

namespace Shader::IR {

enum class Type {
    Void = 0,
    Opaque = 1 << 0,
    ScalarReg = 1 << 1,
    VectorReg = 1 << 2,
    VirtualReg = 1 << 3,
    Attribute = 1 << 4,
    Patch = 1 << 5,
    U1 = 1 << 6,
    U8 = 1 << 7,
    U16 = 1 << 8,
    U32 = 1 << 9,
    U64 = 1 << 10,
    F16 = 1 << 11,
    F32 = 1 << 12,
    F64 = 1 << 13,
    U32x2 = 1 << 14,
    U32x3 = 1 << 15,
    U32x4 = 1 << 16,
    F16x2 = 1 << 17,
    F16x3 = 1 << 18,
    F16x4 = 1 << 19,
    F32x2 = 1 << 20,
    F32x3 = 1 << 21,
    F32x4 = 1 << 22,
    F64x2 = 1 << 23,
    F64x3 = 1 << 24,
    F64x4 = 1 << 25,
    StringLiteral = 1 << 26,
};
DECLARE_ENUM_FLAG_OPERATORS(Type)

/// What ir_names.h calls something, with the room for it
class NameText {
public:
    NameText(const char* (*name_of)(u32, char*, size_t), u32 number)
        : name{name_of(number, text, sizeof(text))} {}
    NameText(const NameText&) = delete;
    NameText& operator=(const NameText&) = delete;

    [[nodiscard]] const char* c_str() const noexcept {
        return name;
    }

private:
    char text[IR_NAME_ROOM];
    const char* name;
};

[[nodiscard]] inline NameText NameOf(Type type) {
    return NameText{ir_type_name, static_cast<u32>(type)};
}

} // namespace Shader::IR
