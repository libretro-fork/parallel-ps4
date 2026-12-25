// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <bit>
#include <cstring>
#include <type_traits>

#include "common/intrusive_list_cpp.h"

#include "common/assert.h"
#include "shader_recompiler/ir/ir_inst.h"
#include "shader_recompiler/ir/opcodes.h"
#include "shader_recompiler/ir/value.h"

namespace Shader::IR {

/// The C instruction (ir_inst.h) as the C++ uses it: it adds nothing to it. Only a pool makes
/// one (InstPool).
class Inst : public ir_inst_t {
public:
    Inst() = delete;
    Inst(const Inst&) = delete;
    Inst& operator=(const Inst&) = delete;

    IR::Opcode GetOpcode() const noexcept {
        return static_cast<IR::Opcode>(op);
    }

    size_t NumArgs() const noexcept {
        return num_args;
    }

    Value Arg(size_t index) const noexcept {
        DEBUG_ASSERT(index < num_args);
        return Value{static_cast<IR::Type>(args[index].value_type), args[index].value_bits};
    }

    template <typename FlagsType>
        requires(sizeof(FlagsType) <= sizeof(u64) && std::is_trivially_copyable_v<FlagsType>)
    [[nodiscard]] FlagsType Flags() const noexcept {
        FlagsType ret;
        std::memcpy(reinterpret_cast<char*>(&ret), &flags, sizeof(ret));
        return ret;
    }

    template <typename FlagsType>
        requires(sizeof(FlagsType) <= sizeof(u64) && std::is_trivially_copyable_v<FlagsType>)
    void SetFlags(FlagsType value) noexcept {
        std::memcpy(&flags, &value, sizeof(value));
    }

    template <typename DefinitionType>
    void SetDefinition(DefinitionType def) {
        definition = std::bit_cast<u32>(def);
    }

    template <typename DefinitionType>
    [[nodiscard]] DefinitionType Definition() const noexcept {
        return std::bit_cast<DefinitionType>(definition);
    }

    bool AreAllArgsImmediates() const {
        for (u32 i = 0; i < num_args; ++i) {
            if (args[i].value_type == IR_VALUE_INST) {
                return false;
            }
        }
        return true;
    }

    IR::Type Type() const {
        return static_cast<IR::Type>(ir_inst_result_type(this));
    }

    void SetArg(size_t index, Value value) {
        ASSERT(index < num_args);
        ir_inst_set_arg(this, static_cast<u32>(index), static_cast<u32>(value.Kind()),
                        value.Bits());
    }

    Block* PhiBlock(size_t index) const {
        ASSERT(op == static_cast<u32>(Opcode::Phi) && index < num_args);
        return static_cast<Block*>(ir_inst_phi_blocks(this)[index]);
    }
};
static_assert(sizeof(Inst) == sizeof(ir_inst_t) && std::is_standard_layout_v<Inst> &&
              std::is_trivially_destructible_v<Inst>);

/// What a translation makes its instructions in
class InstPool {
public:
    InstPool() = default;
    ~InstPool() {
        ir_inst_pool_free(&pool);
    }
    InstPool(const InstPool&) = delete;
    InstPool& operator=(const InstPool&) = delete;

    [[nodiscard]] ir_inst_pool_t* Pool() noexcept {
        return &pool;
    }

    void ReleaseContents() {
        ir_inst_pool_reset(&pool);
    }

private:
    ir_inst_pool_t pool{};
};

} // namespace Shader::IR
