// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <bit>
#include <cstring>
#include <type_traits>

#include "common/intrusive_list_cpp.h"
#include "common/object_pool.h"
#include "common/small_vector.h"

#include "common/assert.h"
#include "shader_recompiler/ir/opcodes.h"
#include "shader_recompiler/ir/ssa.h"
#include "shader_recompiler/ir/use_list.h"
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
/// take a copy first (UseCopy).
class UseRange {
public:
    class iterator {
    public:
        using value_type = Use;
        using difference_type = ptrdiff_t;

        iterator() = default;
        explicit iterator(const ir_use_node_t* node_) : node{node_} {}

        Use operator*() const noexcept {
            return Use{static_cast<Inst*>(node->user), node->operand};
        }
        iterator& operator++() noexcept {
            node = node->next;
            return *this;
        }
        iterator operator++(int) noexcept {
            const iterator old{node};
            node = node->next;
            return old;
        }
        bool operator==(const iterator&) const noexcept = default;

    private:
        const ir_use_node_t* node{};
    };

    explicit UseRange(const ir_use_list_t& list_) : list{list_} {}

    [[nodiscard]] iterator begin() const noexcept {
        return iterator{list.head};
    }
    [[nodiscard]] iterator end() const noexcept {
        return iterator{};
    }
    [[nodiscard]] size_t size() const noexcept {
        return list.count;
    }

private:
    const ir_use_list_t& list;
};

using UseCopy = Common::SmallVector<Use, 16>;

class Inst : public Common::ListHook {
public:
    explicit Inst(ir_use_pool_t* use_pool, IR::Opcode op_, u32 flags_) noexcept;
    explicit Inst(ir_use_pool_t* use_pool, const Inst& base);
    ~Inst();

    Inst& operator=(const Inst&) = delete;

    Inst& operator=(Inst&&) = delete;
    Inst(Inst&&) = delete;

    IR::Block* GetParent() const {
        ASSERT(parent);
        return parent;
    }
    void SetParent(IR::Block* block) {
        parent = block;
    }

    int UseCount() const noexcept {
        return static_cast<int>(uses.count);
    }

    bool HasUses() const noexcept {
        return uses.count != 0;
    }

    IR::Opcode GetOpcode() const noexcept {
        return op;
    }

    size_t NumArgs() const {
        return op == IR::Opcode::Phi ? phi_args.size() : NumArgsOf(op);
    }

    Value Arg(size_t index) const noexcept {
        if (op == IR::Opcode::Phi) {
            return phi_args[index].second;
        } else {
            return args[index];
        }
    }

    void ReplaceUsesWithAndRemove(Value replacement) {
        ReplaceUsesWith(replacement, false);
    }

    void ReplaceUsesWith(Value replacement) {
        ReplaceUsesWith(replacement, true);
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
        return UseRange{uses};
    }

    UseCopy CopyUses() const {
        UseCopy copy;
        copy.reserve(uses.count);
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
        reg_tag = new_tag;
    }

    RegTag GetRegTag() const {
        return reg_tag;
    }

    bool MayHaveSideEffects() const noexcept;
    bool AreAllArgsImmediates() const;

    IR::Type Type() const;
    void ReplaceOpcode(IR::Opcode opcode);
    void SetArg(size_t index, Value value);

    Block* PhiBlock(size_t index) const;
    void AddPhiOperand(Block* predecessor, const Value& value);

    void Invalidate();
    void ClearArgs();

    /// What a pass numbers an instruction with: good within the pass
    u32 scc_index{};

private:
    struct NonTriviallyDummy {
        NonTriviallyDummy() noexcept {}
    };

    void Use(Inst* used, u32 operand);
    void UndoUse(Inst* used, u32 operand);
    void ReplaceUsesWith(Value replacement, bool preserve);

    IR::Opcode op{};
    u32 definition{};
    u32 mark{};
    u64 flags{};
    IR::Block* parent{};
    RegTag reg_tag{};
    union {
        NonTriviallyDummy dummy{};
        Common::SmallVector<std::pair<Block*, Value>, 2> phi_args;
        std::array<Value, 6> args;
    };

    ir_use_list_t uses{};
};
static_assert(sizeof(Inst) <= 184, "Inst size unintentionally increased");

/// What a translation makes its instructions in, and their uses
class InstPool {
public:
    explicit InstPool(size_t chunk_size) : insts{chunk_size} {}
    ~InstPool() {
        ir_use_pool_free(&uses);
    }
    InstPool(const InstPool&) = delete;
    InstPool& operator=(const InstPool&) = delete;

    [[nodiscard]] Inst* Create(IR::Opcode op, u32 flags) {
        return insts.Create(&uses, op, flags);
    }
    [[nodiscard]] Inst* Create(const Inst& base) {
        return insts.Create(&uses, base);
    }

    /// For Inst::Mark
    [[nodiscard]] u32 NewMark() {
        return ir_use_pool_new_mark(&uses);
    }

    void ReleaseContents() {
        insts.ReleaseContents();
        ir_use_pool_reset(&uses);
    }

private:
    Common::ObjectPool<Inst> insts;
    ir_use_pool_t uses{};
};

[[nodiscard]] inline bool IsPhi(const Inst& inst) {
    return inst.GetOpcode() == Opcode::Phi;
}

} // namespace Shader::IR
