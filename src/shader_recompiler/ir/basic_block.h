// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <initializer_list>
#include <map>
#include <span>
#include <type_traits>
#include "common/intrusive_list_cpp.h"

#include "common/types.h"
#include "shader_recompiler/ir/ir_block.h"
#include "shader_recompiler/ir/microinstruction.h"
#include "shader_recompiler/ir/reg.h"
#include "shader_recompiler/ir/value.h"

namespace Shader::IR {

/// The C block (ir_block.h) as the C++ uses it: the same, made by ir_block_new
class Block : public ir_block_t {
public:
    using InstructionList = Common::IntrusiveList<Inst>;
    using size_type = InstructionList::size_type;
    using iterator = InstructionList::iterator;
    using const_iterator = InstructionList::const_iterator;
    using reverse_iterator = InstructionList::reverse_iterator;
    using const_reverse_iterator = InstructionList::const_reverse_iterator;

    Block() = delete;
    Block(const Block&) = delete;
    Block& operator=(const Block&) = delete;

    void AppendNewInst(Opcode op, std::initializer_list<Value> args);

    iterator PrependNewInst(iterator insertion_point, const Inst& base_inst);
    iterator PrependNewInst(iterator insertion_point, Opcode op,
                            std::initializer_list<Value> args = {}, u32 flags = 0);

    void AddBranch(Block* block) {
        ir_block_add_next(this, block);
    }

    /// The list is its root alone, which is what the C block has
    [[nodiscard]] InstructionList& Instructions() noexcept {
        return *reinterpret_cast<InstructionList*>(&inst_list);
    }
    [[nodiscard]] const InstructionList& Instructions() const noexcept {
        return *reinterpret_cast<const InstructionList*>(&inst_list);
    }

    template <typename T>
    void SetDefinition(T def) {
        block_definition = std::bit_cast<u32>(def);
    }

    template <typename T>
    [[nodiscard]] T Definition() const noexcept {
        return std::bit_cast<T>(block_definition);
    }

    [[nodiscard]] bool empty() const {
        return Instructions().empty();
    }
    [[nodiscard]] size_type size() const {
        return Instructions().size();
    }

    [[nodiscard]] Inst& front() {
        return Instructions().front();
    }
    [[nodiscard]] const Inst& front() const {
        return Instructions().front();
    }

    [[nodiscard]] Inst& back() {
        return Instructions().back();
    }
    [[nodiscard]] const Inst& back() const {
        return Instructions().back();
    }

    [[nodiscard]] iterator begin() {
        return Instructions().begin();
    }
    [[nodiscard]] const_iterator begin() const {
        return Instructions().cbegin();
    }
    [[nodiscard]] iterator end() {
        return Instructions().end();
    }
    [[nodiscard]] const_iterator end() const {
        return Instructions().cend();
    }

    [[nodiscard]] reverse_iterator rbegin() {
        return Instructions().rbegin();
    }
    [[nodiscard]] const_reverse_iterator rbegin() const {
        return Instructions().rbegin();
    }
    [[nodiscard]] reverse_iterator rend() {
        return Instructions().rend();
    }
    [[nodiscard]] const_reverse_iterator rend() const {
        return Instructions().rend();
    }

    [[nodiscard]] const_iterator cbegin() const {
        return Instructions().cbegin();
    }
    [[nodiscard]] const_iterator cend() const {
        return Instructions().cend();
    }

    [[nodiscard]] const_reverse_iterator crbegin() const {
        return Instructions().crbegin();
    }
    [[nodiscard]] const_reverse_iterator crend() const {
        return Instructions().crend();
    }
};

static_assert(sizeof(Block) == sizeof(ir_block_t) &&
              sizeof(Block::InstructionList) == sizeof(list_hook_t) &&
              std::is_standard_layout_v<Block::InstructionList> &&
              std::is_trivially_destructible_v<Block>);

/// A program's blocks, in the pool's memory
using BlockList = std::span<Block* const>;

/// The blocks for the C passes: a C block is the first thing in a Block, at its address
inline ir_block_t* const* CBlocks(const BlockList& blocks) noexcept {
    return reinterpret_cast<ir_block_t* const*>(blocks.data());
}

/// And theirs for the C++
inline BlockList CppBlocks(ir_block_t* const* blocks, u32 count) noexcept {
    return {reinterpret_cast<Block* const*>(blocks), count};
}

[[nodiscard]] std::string DumpBlock(const Block& block);

[[nodiscard]] std::string DumpBlock(const Block& block,
                                    const std::map<const Block*, size_t>& block_to_index,
                                    std::map<const Inst*, size_t>& inst_to_index,
                                    size_t& inst_index);

} // namespace Shader::IR
