/* SPDX-FileCopyrightText: Copyright 2021 yuzu Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef SHADPS4_SHADER_RECOMPILER_FRONTEND_GCN_SYNTAX_H
#define SHADPS4_SHADER_RECOMPILER_FRONTEND_GCN_SYNTAX_H

/* The blocks of a shader joined up again as its structure has them (gcn_structure.h), and the
 * list of nodes both backends go through: blocks, ifs, loops and breaks in the order they are
 * written. */

#include "shader_recompiler/frontend/gcn_structure.h"
#include "shader_recompiler/ir/ir_block.h"

RETRO_BEGIN_DECLS

/* All of it in the pool's memory: good until that is reset */
typedef struct gcn_syntax {
    ir_syntax_node_t* syntax_nodes;
    uint32_t node_count;
    uint32_t node_capacity;
    ir_block_t** syntax_blocks; /* the nodes' blocks alone, in the same order */
    uint32_t block_count;
} gcn_syntax_t;

/* Builds @structure from @cfg, and @syntax from it. The blocks lead nowhere yet
 * (ir_block_clear_edges); what a block's branch asks is its branch_cond, a ConditionRef, which
 * is taken away. Blocks are made, in @pool, for where there is no code. */
void gcn_syntax_build(gcn_syntax_t* syntax, gcn_structure_t* structure, gcn_cfg_t* cfg,
                      ir_inst_pool_t* pool);

RETRO_END_DECLS

#endif /* SHADPS4_SHADER_RECOMPILER_FRONTEND_GCN_SYNTAX_H */
