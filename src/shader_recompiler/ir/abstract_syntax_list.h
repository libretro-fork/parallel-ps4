// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <span>
#include "shader_recompiler/ir/ir_block.h"
#include "shader_recompiler/ir/value.h"

namespace Shader::IR {

class Block;

struct AbstractSyntaxNode {
    enum class Type {
        Block,
        If,
        EndIf,
        Loop,
        Repeat,
        Break,
        Return,
        Unreachable,
    };
    union Data {
        Block* block;
        struct {
            U1 cond;
            Block* body;
            Block* merge;
        } if_node;
        struct {
            Block* merge;
        } end_if;
        struct {
            Block* body;
            Block* continue_block;
            Block* merge;
        } loop;
        struct {
            U1 cond;
            Block* loop_header;
            Block* merge;
        } repeat;
        struct {
            U1 cond;
            Block* merge;
            Block* skip;
        } break_node;
    };

    Data data{};
    Type type{};
};
/// In the pool's memory: gcn_syntax_build's nodes (ir_syntax_node_t)
using AbstractSyntaxList = std::span<const AbstractSyntaxNode>;

/// The structured program for the C code
inline const ir_syntax_node_t* CNodes(const AbstractSyntaxList& list) noexcept {
    return reinterpret_cast<const ir_syntax_node_t*>(list.data());
}

} // namespace Shader::IR
