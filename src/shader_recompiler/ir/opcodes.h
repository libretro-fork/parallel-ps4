// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "common/types.h"
#include "shader_recompiler/backend/dxil/dxil_ir_opcodes.h"
#include "shader_recompiler/ir/ir_names.h"

namespace Shader::IR {

enum class Opcode {
#define OPCODE(name, ...) name,
#include "opcodes.inc"
#undef OPCODE
};

namespace Detail {
constexpr u8 NUM_ARGS[]{
#define NUM_ARGS_OF(name, count, ...) count,
    DXIL_IR_OPCODE_OPERANDS(NUM_ARGS_OF)
#undef NUM_ARGS_OF
};
} // namespace Detail

/// Get the number of arguments an opcode accepts
[[nodiscard]] constexpr size_t NumArgsOf(Opcode op) noexcept {
    return Detail::NUM_ARGS[static_cast<size_t>(op)];
}

/// Get the name of an opcode
[[nodiscard]] inline const char* NameOf(Opcode op) {
    return ir_op_name(static_cast<u32>(op));
}

} // namespace Shader::IR
