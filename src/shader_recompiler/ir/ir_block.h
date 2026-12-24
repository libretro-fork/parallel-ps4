/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef SHADPS4_SHADER_RECOMPILER_IR_IR_BLOCK_H
#define SHADPS4_SHADER_RECOMPILER_IR_IR_BLOCK_H

/* The recompiler's blocks: a list of instructions, and the blocks before and after it. The C++
 * sees them as IR::Block (basic_block.h). */

#include "shader_recompiler/ir/ir_inst.h"

RETRO_BEGIN_DECLS

#define IR_BLOCK_NEXT_MAX 2

typedef struct ir_block ir_block_t;

struct ir_block {
    list_hook_t inst_list;
    ir_inst_pool_t* pool;
    ir_block_t** previous; /* those that lead here, in the pool */
    ir_block_t* next[IR_BLOCK_NEXT_MAX];
    uint32_t previous_count;
    uint32_t previous_capacity;
    uint32_t next_count;
    /* Its place in the post-order: a block has a lower one than those that lead to it, but for
     * loops */
    uint32_t post_order_index;
    uint32_t visit_mark;             /* the last walk that was here (ir_inst_pool_new_mark) */
    ir_block_t* immediate_dominator; /* ir_dominators */
};

void ir_block_init(ir_block_t* block, ir_inst_pool_t* pool);

/* Control can go from @block to @next, which it could not before. More than two ways on, or one
 * twice, stops the emulator. */
void ir_block_add_next(ir_block_t* block, ir_block_t* next);

/* Takes the block out of the graph, its instructions left as they are */
void ir_block_clear_edges(ir_block_t* block);

/* Puts a new instruction, its operands not set yet, before @place: an instruction of the block,
 * or the list itself for the end */
ir_inst_t* ir_block_insert(ir_block_t* block, list_hook_t* place, uint32_t op, uint32_t num_args);

/* The block's first instruction that is no phi; the list itself if there is none */
list_hook_t* ir_block_after_phis(ir_block_t* block);

/* The blocks @first leads to, @first with them, each after those it leads to, but for loops.
 * They are in the scratch memory, and numbered so (post_order_index). */
void ir_post_order(ir_block_t* first, ir_scratch_list_t* blocks);

/* Finds the immediate dominator of each of these, a whole graph in post-order */
void ir_dominators(ir_block_t* const* blocks, uint32_t count);

/* Whether every way to @block goes through @other. After ir_dominators. */
int ir_block_dominates(const ir_block_t* other, const ir_block_t* block);

static INLINE ir_inst_t* ir_inst_of(list_hook_t* hook) {
    return (ir_inst_t*)(void*)hook;
}

RETRO_END_DECLS

#endif /* SHADPS4_SHADER_RECOMPILER_IR_IR_BLOCK_H */
