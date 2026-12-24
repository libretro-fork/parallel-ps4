// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "shader_recompiler/ir/basic_block.h"
#include "shader_recompiler/ir/type.h"
#include "shader_recompiler/ir/value.h"

namespace Shader::IR {

bool Inst::AreAllArgsImmediates() const {
    if (GetOpcode() == Opcode::Phi) {
        UNREACHABLE_MSG("Testing for all arguments are immediates on phi instruction");
    }
    for (u32 i = 0; i < num_args; ++i) {
        if (args[i].value_type == IR_VALUE_INST) {
            return false;
        }
    }
    return true;
}

IR::Type Inst::Type() const {
    if (GetOpcode() == Opcode::Phi) {
        // The type of a phi node is stored in its flags
        return Flags<IR::Type>();
    }
    if (GetOpcode() == Opcode::GetVirtualRegister) {
        // The type of a virtual register load depends on the register id
        return Arg(0).VirtualReg().type;
    }
    return TypeOf(GetOpcode());
}

void Inst::ArgOutOfBounds(size_t index) const {
    const std::string_view name{Shader::IR::NameOf(GetOpcode())};
    UNREACHABLE_MSG("Out of bounds argument index %zu in opcode %.*s", index,
                    static_cast<int>(name.size()), name.data());
}

Block* Inst::PhiBlock(size_t index) const {
    if (GetOpcode() != Opcode::Phi) {
        const std::string_view name{Shader::IR::NameOf(GetOpcode())};
        UNREACHABLE_MSG("%.*s is not a Phi instruction", static_cast<int>(name.size()),
                        name.data());
    }
    if (index >= num_args) {
        ArgOutOfBounds(index);
    }
    return static_cast<Block*>(ir_inst_phi_blocks(this)[index]);
}

void Inst::AddPhiOperand(Block* predecessor, const Value& value) {
    ir_inst_add_phi_arg(this, predecessor, static_cast<u32>(value.Kind()), value.Bits());
}

void Inst::ReplaceOpcode(IR::Opcode opcode) {
    if (opcode == IR::Opcode::Phi) {
        UNREACHABLE_MSG("Cannot transition into Phi");
    }
    ir_inst_replace_op(this, static_cast<u32>(opcode), static_cast<u32>(NumArgsOf(opcode)));
}

} // namespace Shader::IR
