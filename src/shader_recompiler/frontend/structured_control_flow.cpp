// SPDX-FileCopyrightText: Copyright 2021 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "shader_recompiler/frontend/structured_control_flow.h"
#include "shader_recompiler/ir/ir_emitter.h"
#include "shader_recompiler/recompiler.h"

namespace Shader::Gcn {

namespace {

[[nodiscard]] IR::U1 VisitExpr(IR::IREmitter& ir, const gcn_stmt_t& stmt) {
    switch (stmt.type) {
    case GCN_STMT_FALSE:
        return ir.Imm1(false);
    case GCN_STMT_TRUE:
        return ir.Imm1(true);
    case GCN_STMT_BLOCK_COND:
        return stmt.block->branch_cond;
    case GCN_STMT_NOT:
        return ir.LogicalNot(VisitExpr(ir, *stmt.op));
    case GCN_STMT_OR:
        return ir.LogicalOr(VisitExpr(ir, *stmt.op), VisitExpr(ir, *stmt.cond));
    case GCN_STMT_VARIABLE:
        return ir.GetGotoVariable(stmt.id);
    default:
        UNREACHABLE_MSG("Statement type %u", u32(stmt.type));
    }
}

class TranslatePass {
public:
    TranslatePass(Pools& pools, IR::AbstractSyntaxList& syntax_list_)
        : structure{pools.gcn_structure}, inst_pool{pools.inst_pool}, block_pool{pools.block_pool},
          syntax_list{syntax_list_} {
        Visit(structure.root, nullptr, nullptr);
    }

private:
    void Visit(const gcn_stmt_t& parent, IR::Block* break_block, IR::Block* fallthrough_block) {
        IR::Block* current_block{};
        IR::Block::iterator insert_point{};
        // Try to find the first code block for insertion
        const gcn_stmt_t* code_stmt{gcn_structure_next_code(parent.first)};
        if (!code_stmt) {
            current_block = block_pool.Create(inst_pool);
            insert_point = current_block->end();
            Shader::IR::AbstractSyntaxNode& node{syntax_list.emplace_back()};
            node.type = IR::AbstractSyntaxNode::Type::Block;
            node.data.block = current_block;
        } else {
            current_block = code_stmt->block;
            insert_point = current_block->begin();
        }
        for (gcn_stmt_t* child = parent.first; child; child = child->next) {
            gcn_stmt_t& stmt{*child};
            switch (stmt.type) {
            case GCN_STMT_LABEL:
                // Labels can be ignored
                break;
            case GCN_STMT_CODE: {
                if (current_block && current_block != stmt.block) {
                    current_block->AddBranch(stmt.block);
                }
                current_block = stmt.block;
                insert_point = current_block->end();
                Shader::IR::AbstractSyntaxNode& node{syntax_list.emplace_back()};
                node.type = IR::AbstractSyntaxNode::Type::Block;
                node.data.block = current_block;
                break;
            }
            case GCN_STMT_SET_VARIABLE: {
                IR::IREmitter ir{*current_block, insert_point};
                ir.SetGotoVariable(stmt.id, VisitExpr(ir, *stmt.op));
                break;
            }
            case GCN_STMT_IF: {
                IR::Block* const merge_block{MergeBlock(stmt)};

                // Implement if header block
                IR::IREmitter ir{*current_block, insert_point};
                const IR::U1 cond{ir.ConditionRef(VisitExpr(ir, *stmt.cond))};

                const size_t if_node_index{syntax_list.size()};
                syntax_list.emplace_back();

                // Visit children
                const size_t then_block_index{syntax_list.size()};
                Visit(stmt, break_block, merge_block);

                IR::Block* const then_block{syntax_list.at(then_block_index).data.block};
                current_block->AddBranch(then_block);
                current_block->AddBranch(merge_block);
                current_block = merge_block;
                insert_point = current_block->begin();

                Shader::IR::AbstractSyntaxNode& if_node{syntax_list[if_node_index]};
                if_node.type = IR::AbstractSyntaxNode::Type::If;
                if_node.data.if_node.cond = cond;
                if_node.data.if_node.body = then_block;
                if_node.data.if_node.merge = merge_block;

                Shader::IR::AbstractSyntaxNode& endif_node{syntax_list.emplace_back()};
                endif_node.type = IR::AbstractSyntaxNode::Type::EndIf;
                endif_node.data.end_if.merge = merge_block;
                break;
            }
            case GCN_STMT_LOOP: {
                IR::Block* const loop_header_block{block_pool.Create(inst_pool)};
                if (current_block) {
                    current_block->AddBranch(loop_header_block);
                }
                Shader::IR::AbstractSyntaxNode& header_node{syntax_list.emplace_back()};
                header_node.type = IR::AbstractSyntaxNode::Type::Block;
                header_node.data.block = loop_header_block;

                IR::Block* const continue_block{block_pool.Create(inst_pool)};
                IR::Block* const merge_block{MergeBlock(stmt)};

                const size_t loop_node_index{syntax_list.size()};
                syntax_list.emplace_back();

                // Visit children
                const size_t body_block_index{syntax_list.size()};
                Visit(stmt, merge_block, continue_block);

                // The continue block is located at the end of the loop
                IR::IREmitter ir{*continue_block};
                const IR::U1 cond{ir.ConditionRef(VisitExpr(ir, *stmt.cond))};

                IR::Block* const body_block{syntax_list.at(body_block_index).data.block};
                loop_header_block->AddBranch(body_block);

                continue_block->AddBranch(loop_header_block);
                continue_block->AddBranch(merge_block);

                current_block = merge_block;
                insert_point = current_block->begin();

                Shader::IR::AbstractSyntaxNode& loop{syntax_list[loop_node_index]};
                loop.type = IR::AbstractSyntaxNode::Type::Loop;
                loop.data.loop.body = body_block;
                loop.data.loop.continue_block = continue_block;
                loop.data.loop.merge = merge_block;

                Shader::IR::AbstractSyntaxNode& continue_block_node{syntax_list.emplace_back()};
                continue_block_node.type = IR::AbstractSyntaxNode::Type::Block;
                continue_block_node.data.block = continue_block;

                Shader::IR::AbstractSyntaxNode& repeat{syntax_list.emplace_back()};
                repeat.type = IR::AbstractSyntaxNode::Type::Repeat;
                repeat.data.repeat.cond = cond;
                repeat.data.repeat.loop_header = loop_header_block;
                repeat.data.repeat.merge = merge_block;
                break;
            }
            case GCN_STMT_BREAK: {
                IR::Block* const skip_block{MergeBlock(stmt)};

                IR::IREmitter ir{*current_block, insert_point};
                const IR::U1 cond{ir.ConditionRef(VisitExpr(ir, *stmt.cond))};
                current_block->AddBranch(break_block);
                current_block->AddBranch(skip_block);
                current_block = skip_block;
                insert_point = current_block->end();

                Shader::IR::AbstractSyntaxNode& break_node{syntax_list.emplace_back()};
                break_node.type = IR::AbstractSyntaxNode::Type::Break;
                break_node.data.break_node.cond = cond;
                break_node.data.break_node.merge = break_block;
                break_node.data.break_node.skip = skip_block;
                break;
            }
            case GCN_STMT_RETURN: {
                IR::Block* return_block{block_pool.Create(inst_pool)};
                IR::IREmitter{*return_block}.Epilogue();
                current_block->AddBranch(return_block);

                Shader::IR::AbstractSyntaxNode& merge{syntax_list.emplace_back()};
                merge.type = IR::AbstractSyntaxNode::Type::Block;
                merge.data.block = return_block;

                current_block = nullptr;
                insert_point = {};
                syntax_list.emplace_back().type = IR::AbstractSyntaxNode::Type::Return;
                break;
            }
            default:
                UNREACHABLE_MSG("Statement type %u", u32(stmt.type));
            }
        }
        if (current_block) {
            if (fallthrough_block) {
                current_block->AddBranch(fallthrough_block);
            } else {
                syntax_list.emplace_back().type = IR::AbstractSyntaxNode::Type::Unreachable;
            }
        }
    }

    // The block gone on to after an if, a loop or a break
    IR::Block* MergeBlock(gcn_stmt_t& stmt) const {
        const gcn_stmt_t* merge_stmt{gcn_structure_next_code(stmt.next)};
        if (!merge_stmt) {
            // Create a merge block we can visit later
            merge_stmt = gcn_structure_insert_code(&structure, &stmt, block_pool.Create(inst_pool));
        }
        return merge_stmt->block;
    }

    gcn_structure_t& structure;
    IR::InstPool& inst_pool;
    Common::ObjectPool<IR::Block>& block_pool;
    IR::AbstractSyntaxList& syntax_list;
};

} // Anonymous namespace

IR::AbstractSyntaxList BuildASL(Pools& pools) {
    // What each branch asks for, in place of the instruction that kept it alive until now
    for (const gcn_block_t* block = pools.gcn_cfg.first; block; block = block->next) {
        if (block->exits || block->cond == GCN_COND_TRUE) {
            continue;
        }
        IR::Value cond{block->ir_block->branch_cond};
        ASSERT(!cond.IsEmpty());
        IR::Inst* const cond_ref = cond.Inst();
        block->ir_block->branch_cond = IR::U1{cond_ref->Arg(0)};
        cond_ref->Invalidate();
    }
    gcn_structure_build(&pools.gcn_structure, &pools.gcn_cfg);

    IR::AbstractSyntaxList syntax_list;
    syntax_list.reserve(pools.gcn_cfg.num_blocks * 4 + 16);
    TranslatePass{pools, syntax_list};
    return syntax_list;
}

} // namespace Shader::Gcn
