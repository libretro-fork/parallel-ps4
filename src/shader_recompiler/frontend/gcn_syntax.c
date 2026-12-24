/* SPDX-FileCopyrightText: Copyright 2021 yuzu Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "shader_recompiler/frontend/gcn_syntax.h"

#include <string.h>

#include "common/c_bridge.h"
#include "shader_recompiler/backend/dxil/dxil_ir.h"
#include "shader_recompiler/backend/dxil/dxil_ir_opcodes.h"

/* What the visits have in common */
typedef struct syntax_builder {
    gcn_syntax_t* syntax;
    gcn_structure_t* structure;
    ir_inst_pool_t* pool;
} syntax_builder_t;

/* A new last node, zeroed. Gives its index: the nodes may move as others are added. */
static uint32_t add_node(syntax_builder_t* builder, uint32_t type) {
    gcn_syntax_t* const syntax = builder->syntax;
    ir_syntax_node_t* node;

    if (syntax->node_count == syntax->node_capacity) {
        const uint32_t capacity = syntax->node_capacity * 2;
        ir_syntax_node_t* const nodes =
            (ir_syntax_node_t*)ir_inst_pool_take(builder->pool, capacity * sizeof(*nodes));

        memcpy(nodes, syntax->syntax_nodes, syntax->node_count * sizeof(*nodes));
        syntax->syntax_nodes = nodes;
        syntax->node_capacity = capacity;
    }
    node = &syntax->syntax_nodes[syntax->node_count];
    memset(node, 0, sizeof(*node));
    node->type = type;
    return syntax->node_count++;
}

static void add_block_node(syntax_builder_t* builder, ir_block_t* block) {
    const uint32_t index = add_node(builder, DXIL_IR_NODE_BLOCK);

    builder->syntax->syntax_nodes[index].data.block = block;
    builder->syntax->block_count++;
}

static ir_value_t make_expression(ir_place_t place, const gcn_stmt_t* stmt) {
    ir_value_t first;

    switch (stmt->type) {
    case GCN_STMT_FALSE:
    case GCN_STMT_TRUE:
        return ir_value(IR_VALUE_U1, stmt->type == GCN_STMT_TRUE);
    case GCN_STMT_BLOCK_COND:
        return stmt->block->branch_cond;
    case GCN_STMT_NOT:
        return ir_make_1(place, DXIL_IR_OP_LogicalNot, make_expression(place, stmt->op));
    case GCN_STMT_OR:
        first = make_expression(place, stmt->op);
        return ir_make_2(place, DXIL_IR_OP_LogicalOr, first, make_expression(place, stmt->cond));
    case GCN_STMT_VARIABLE:
        return ir_make_1(place, DXIL_IR_OP_GetGotoVariable, ir_value_u32(stmt->id));
    default:
        c_unreachable(__FILE__, __LINE__, "make_expression", "a statement in an expression");
        return ir_value(IR_VALUE_NONE, 0);
    }
}

/* What an if, a loop or a break goes by: kept alive, and seen by the backends as made here */
static ir_value_t make_condition(ir_place_t place, const gcn_stmt_t* stmt) {
    return ir_make_1(place, DXIL_IR_OP_ConditionRef, make_expression(place, stmt->cond));
}

static ir_place_t place_at_start(ir_block_t* block) {
    ir_place_t place;

    place.block = block;
    place.before = block->inst_list.next;
    return place;
}

static ir_place_t place_at_end(ir_block_t* block) {
    ir_place_t place;

    place.block = block;
    place.before = &block->inst_list;
    return place;
}

/* The block gone on to after an if, a loop or a break. One made here is come to later, as the
 * code behind the statement. */
static ir_block_t* merge_block_of(syntax_builder_t* builder, gcn_stmt_t* stmt) {
    const gcn_stmt_t* merge = gcn_structure_next_code(stmt->next);

    if (!merge) {
        merge = gcn_structure_insert_code(builder->structure, stmt, ir_block_new(builder->pool));
    }
    return merge->block;
}

static void visit(syntax_builder_t* builder, const gcn_stmt_t* parent, ir_block_t* break_block,
                  ir_block_t* next_block);

static ir_block_t* visit_if(syntax_builder_t* builder, ir_place_t place, gcn_stmt_t* stmt,
                            ir_block_t* break_block) {
    ir_block_t* const merge = merge_block_of(builder, stmt);
    const ir_value_t cond = make_condition(place, stmt);
    const uint32_t index = add_node(builder, DXIL_IR_NODE_IF);
    ir_syntax_node_t* node;
    ir_block_t* body;
    uint32_t end;

    visit(builder, stmt, break_block, merge);
    body = builder->syntax->syntax_nodes[index + 1].data.block;
    ir_block_add_next(place.block, body);
    ir_block_add_next(place.block, merge);
    end = add_node(builder, DXIL_IR_NODE_END_IF);
    builder->syntax->syntax_nodes[end].data.end_if.merge = merge;
    node = &builder->syntax->syntax_nodes[index];
    node->data.if_node.cond = cond;
    node->data.if_node.body = body;
    node->data.if_node.merge = merge;
    return merge;
}

static ir_block_t* visit_loop(syntax_builder_t* builder, ir_block_t* block, gcn_stmt_t* stmt) {
    ir_block_t* const header = ir_block_new(builder->pool);
    ir_block_t* const continue_block = ir_block_new(builder->pool);
    ir_block_t* const merge = merge_block_of(builder, stmt);
    ir_syntax_node_t* node;
    ir_value_t cond;
    ir_block_t* body;
    uint32_t index;

    if (block) {
        ir_block_add_next(block, header);
    }
    add_block_node(builder, header);
    index = add_node(builder, DXIL_IR_NODE_LOOP);
    visit(builder, stmt, merge, continue_block);
    cond = make_condition(place_at_end(continue_block), stmt);
    body = builder->syntax->syntax_nodes[index + 1].data.block;
    ir_block_add_next(header, body);
    ir_block_add_next(continue_block, header);
    ir_block_add_next(continue_block, merge);
    node = &builder->syntax->syntax_nodes[index];
    node->data.loop.body = body;
    node->data.loop.continue_block = continue_block;
    node->data.loop.merge = merge;
    add_block_node(builder, continue_block);
    index = add_node(builder, DXIL_IR_NODE_REPEAT);
    node = &builder->syntax->syntax_nodes[index];
    node->data.repeat.cond = cond;
    node->data.repeat.loop_header = header;
    node->data.repeat.merge = merge;
    return merge;
}

static ir_block_t* visit_break(syntax_builder_t* builder, ir_place_t place, gcn_stmt_t* stmt,
                               ir_block_t* break_block) {
    ir_block_t* const skip = merge_block_of(builder, stmt);
    const ir_value_t cond = make_condition(place, stmt);
    ir_syntax_node_t* node;
    uint32_t index;

    ir_block_add_next(place.block, break_block);
    ir_block_add_next(place.block, skip);
    index = add_node(builder, DXIL_IR_NODE_BREAK);
    node = &builder->syntax->syntax_nodes[index];
    node->data.break_node.cond = cond;
    node->data.break_node.merge = break_block;
    node->data.break_node.skip = skip;
    return skip;
}

/* The children of @parent. A break among them goes to @break_block, and what is after them is
 * @next_block, or nothing. */
static void visit(syntax_builder_t* builder, const gcn_stmt_t* parent, ir_block_t* break_block,
                  ir_block_t* next_block) {
    /* What comes before the first code goes to the start of it */
    const gcn_stmt_t* const code = gcn_structure_next_code(parent->first);
    ir_block_t* block = code ? code->block : ir_block_new(builder->pool);
    ir_place_t place = place_at_start(block);
    gcn_stmt_t* stmt;

    if (!code) {
        add_block_node(builder, block);
    }
    for (stmt = parent->first; stmt; stmt = stmt->next) {
        if (!block && stmt->type != GCN_STMT_LABEL && stmt->type != GCN_STMT_CODE &&
            stmt->type != GCN_STMT_LOOP) {
            c_unreachable(__FILE__, __LINE__, "visit", "a statement behind the shader's end");
        }
        switch (stmt->type) {
        case GCN_STMT_LABEL:
            break;
        case GCN_STMT_CODE:
            if (block && block != stmt->block) {
                ir_block_add_next(block, stmt->block);
            }
            block = stmt->block;
            place = place_at_end(block);
            add_block_node(builder, block);
            break;
        case GCN_STMT_SET_VARIABLE: {
            const ir_value_t value = make_expression(place, stmt->op);

            ir_make_2(place, DXIL_IR_OP_SetGotoVariable, ir_value_u32(stmt->id), value);
            break;
        }
        case GCN_STMT_IF:
            block = visit_if(builder, place, stmt, break_block);
            place = place_at_start(block);
            break;
        case GCN_STMT_LOOP:
            block = visit_loop(builder, block, stmt);
            place = place_at_start(block);
            break;
        case GCN_STMT_BREAK:
            block = visit_break(builder, place, stmt, break_block);
            place = place_at_end(block);
            break;
        case GCN_STMT_RETURN: {
            ir_block_t* const end = ir_block_new(builder->pool);

            ir_make_0(place_at_end(end), DXIL_IR_OP_Epilogue);
            ir_block_add_next(block, end);
            add_block_node(builder, end);
            add_node(builder, DXIL_IR_NODE_RETURN);
            block = NULL;
            break;
        }
        default:
            c_unreachable(__FILE__, __LINE__, "visit", "a statement of another kind");
        }
    }
    if (block && next_block) {
        ir_block_add_next(block, next_block);
    } else if (block) {
        add_node(builder, DXIL_IR_NODE_UNREACHABLE);
    }
}

void gcn_syntax_build(gcn_syntax_t* syntax, gcn_structure_t* structure, gcn_cfg_t* cfg,
                      ir_inst_pool_t* pool) {
    const gcn_block_t* block;
    syntax_builder_t builder;
    uint32_t count = 0;
    uint32_t i;

    /* What each branch asks for, in place of the instruction that kept it alive until now */
    for (block = cfg->first; block; block = block->next) {
        if (!block->exits && block->cond != GCN_COND_TRUE) {
            ir_inst_t* const kept = ir_value_inst(block->ir_block->branch_cond);

            if (!kept) {
                c_unreachable(__FILE__, __LINE__, "gcn_syntax_build", "a branch of no condition");
            }
            block->ir_block->branch_cond = ir_arg_value(kept, 0);
            ir_inst_replace_op(kept, DXIL_IR_OP_Void, 0);
        }
    }
    gcn_structure_build(structure, cfg);

    syntax->node_count = 0;
    syntax->block_count = 0;
    syntax->node_capacity = (uint32_t)cfg->num_blocks * 4 + 16;
    syntax->syntax_nodes = (ir_syntax_node_t*)ir_inst_pool_take(
        pool, syntax->node_capacity * sizeof(*syntax->syntax_nodes));
    builder.syntax = syntax;
    builder.structure = structure;
    builder.pool = pool;
    visit(&builder, &structure->root, NULL, NULL);

    syntax->syntax_blocks =
        (ir_block_t**)ir_inst_pool_take(pool, syntax->block_count * sizeof(ir_block_t*));
    for (i = 0; i < syntax->node_count; i++) {
        if (syntax->syntax_nodes[i].type == DXIL_IR_NODE_BLOCK) {
            syntax->syntax_blocks[count++] = syntax->syntax_nodes[i].data.block;
        }
    }
}
