// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <bit>
#include <cstring>
#include <type_traits>

#include "common/intrusive_list_cpp.h"
#include "common/small_vector.h"

#include "common/assert.h"
#include "shader_recompiler/ir/ir_inst.h"
#include "shader_recompiler/ir/opcodes.h"
#include "shader_recompiler/ir/ssa.h"
#include "shader_recompiler/ir/value.h"

namespace Shader::IR {

struct Use {
    Inst* user;
    u32 operand;

    Use() = default;
    Use(Inst* user_, u32 operand_) : user(user_), operand(operand_) {}
    Use(const Use&) = default;
    bool operator==(const Use&) const noexcept = default;
};

/// An instruction's uses, the latest first. Those that change them as they go through them
/// go on to the next before they do, or take a copy first (UseCopy).
class UseRange {
public:
    class iterator {
    public:
        using value_type = Use;
        using difference_type = ptrdiff_t;

        iterator() = default;
        explicit iterator(const ir_arg_t* use_) : use{use_} {}

        inline Use operator*() const noexcept;
        iterator& operator++() noexcept {
            use = use->next_use;
            return *this;
        }
        iterator operator++(int) noexcept {
            const iterator old{use};
            use = use->next_use;
            return old;
        }
        bool operator==(const iterator&) const noexcept = default;

    private:
        const ir_arg_t* use{};
    };

    explicit UseRange(const ir_inst_t& inst_) : inst{inst_} {}

    [[nodiscard]] iterator begin() const noexcept {
        return iterator{inst.uses};
    }
    [[nodiscard]] iterator end() const noexcept {
        return iterator{};
    }
    [[nodiscard]] size_t size() const noexcept {
        return inst.num_uses;
    }

private:
    const ir_inst_t& inst;
};

using UseCopy = Common::SmallVector<Use, 16>;

/// The C instruction (ir_inst.h) as the C++ uses it: it adds nothing to it. Only a pool makes
/// one (InstPool).
class Inst : public ir_inst_t {
public:
    Inst() = delete;
    Inst(const Inst&) = delete;
    Inst& operator=(const Inst&) = delete;

    IR::Block* GetParent() const {
        ASSERT(parent);
        return static_cast<IR::Block*>(parent);
    }
    void SetParent(IR::Block* block) {
        parent = block;
    }

    int UseCount() const noexcept {
        return static_cast<int>(num_uses);
    }

    bool HasUses() const noexcept {
        return uses != nullptr;
    }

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

    void ReplaceUsesWithAndRemove(Value replacement) {
        ir_inst_replace_uses(this, static_cast<u32>(replacement.Kind()), replacement.Bits());
        Invalidate();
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

    UseRange Uses() const {
        return UseRange{*this};
    }

    UseCopy CopyUses() const {
        UseCopy copy;
        copy.reserve(num_uses);
        for (const IR::Use& use : Uses()) {
            copy.push_back(use);
        }
        return copy;
    }

    /// Marks the instruction as one a pass has been to. False if it was already
    /// (InstPool::NewMark).
    bool Mark(u32 new_mark) noexcept {
        if (mark == new_mark) {
            return false;
        }
        mark = new_mark;
        return true;
    }

    bool IsMarked(u32 wanted) const noexcept {
        return mark == wanted;
    }

    void SetRegTag(RegTag new_tag) {
        std::memcpy(reg_tag, &new_tag, sizeof(reg_tag));
    }

    RegTag GetRegTag() const {
        return std::bit_cast<RegTag>(reg_tag);
    }

    bool MayHaveSideEffects() const noexcept {
        return ir_op_has_side_effects(op) != 0;
    }
    bool AreAllArgsImmediates() const;

    IR::Type Type() const;

    /// Operands the new opcode does not have are dropped
    void ReplaceOpcode(IR::Opcode opcode);

    void SetArg(size_t index, Value value) {
        if (index >= num_args) [[unlikely]] {
            ArgOutOfBounds(index);
        }
        ir_inst_set_arg(this, static_cast<u32>(index), static_cast<u32>(value.Kind()),
                        value.Bits());
    }

    Block* PhiBlock(size_t index) const;
    void AddPhiOperand(Block* predecessor, const Value& value);
    /// Room for the operands about to be added
    void ReservePhiOperands(size_t count) {
        ir_inst_reserve_args(this, static_cast<u32>(count));
    }

    void Invalidate() {
        ir_inst_replace_op(this, static_cast<u32>(Opcode::Void), 0);
    }
    void ClearArgs() {
        ir_inst_clear_args(this);
    }

private:
    [[noreturn]] void ArgOutOfBounds(size_t index) const;
};
static_assert(sizeof(Inst) == sizeof(ir_inst_t) && std::is_standard_layout_v<Inst> &&
              std::is_trivially_destructible_v<Inst>);
static_assert(sizeof(RegTag) == sizeof(ir_inst_t::reg_tag));

inline Use UseRange::iterator::operator*() const noexcept {
    return Use{static_cast<Inst*>(ir_arg_user(use)), use->operand};
}

/// An instruction in no block (ir_inst_new)
[[nodiscard]] inline Inst* CreateInst(ir_inst_pool_t* pool, IR::Opcode op, u64 flags) {
    return static_cast<Inst*>(
        ir_inst_new(pool, static_cast<u32>(op), static_cast<u32>(NumArgsOf(op)), flags));
}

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

    /// For Inst::Mark
    [[nodiscard]] u32 NewMark() {
        return ir_inst_pool_new_mark(&pool);
    }

    void ReleaseContents() {
        ir_inst_pool_reset(&pool);
    }

private:
    ir_inst_pool_t pool{};
};

[[nodiscard]] inline bool IsPhi(const Inst& inst) {
    return inst.GetOpcode() == Opcode::Phi;
}

} // namespace Shader::IR
