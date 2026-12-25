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
    uint32_t block_definition;       /* a backend's name for it */
    uint32_t block_last_label;       /* that of the last block it became there */
    ir_block_t* immediate_dominator; /* ir_dominators */
    ir_value_t branch_cond;          /* what the branch at its end asks, until the blocks are
                                        joined up as ifs and loops (gcn_syntax.h) */
};

void ir_block_init(ir_block_t* block, ir_inst_pool_t* pool);

/* One in the pool's memory */
ir_block_t* ir_block_new(ir_inst_pool_t* pool);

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

/* A node of the program's structure: IR::AbstractSyntaxNode as the C code sees it, whose type is
 * one of DXIL_IR_NODE_* */
typedef struct ir_syntax_node {
    union {
        ir_block_t* block;
        struct {
            ir_value_t cond;
            ir_block_t* body;
            ir_block_t* merge;
        } if_node;
        struct {
            ir_block_t* merge;
        } end_if;
        struct {
            ir_block_t* body;
            ir_block_t* continue_block;
            ir_block_t* merge;
        } loop;
        struct {
            ir_value_t cond;
            ir_block_t* loop_header;
            ir_block_t* merge;
        } repeat;
        struct {
            ir_value_t cond;
            ir_block_t* merge;
            ir_block_t* skip;
        } break_node;
    } data;
    uint32_t type;
} ir_syntax_node_t;

/* --- Instructions made --- */

/* Where: before @before, of @block */
typedef struct ir_place {
    ir_block_t* block;
    list_hook_t* before;
} ir_place_t;

/* Instructions of so many operands, their flags 0; what is given back is their result */
ir_value_t ir_make_0(ir_place_t place, uint32_t op);
ir_value_t ir_make_1(ir_place_t place, uint32_t op, ir_value_t a);
ir_value_t ir_make_2(ir_place_t place, uint32_t op, ir_value_t a, ir_value_t b);
ir_value_t ir_make_3(ir_place_t place, uint32_t op, ir_value_t a, ir_value_t b, ir_value_t c);
ir_value_t ir_make_4(ir_place_t place, uint32_t op, ir_value_t a, ir_value_t b, ir_value_t c,
                     ir_value_t d);
/* Component @component of an attribute of whole numbers (IR::Attribute's number) */
ir_value_t ir_make_attribute_u32(ir_place_t place, uint32_t attribute, uint32_t component);

static INLINE ir_value_t ir_value(uint32_t value_type, uint64_t value_bits) {
    ir_value_t value;
    value.value_type = value_type;
    value.value_unused = 0;
    value.value_bits = value_bits;
    return value;
}

static INLINE ir_value_t ir_value_u32(uint32_t number) {
    return ir_value(IR_VALUE_U32, number);
}

static INLINE ir_value_t ir_value_u64(uint64_t number) {
    return ir_value(IR_VALUE_U64, number);
}

static INLINE ir_value_t ir_value_of(const ir_inst_t* inst) {
    return ir_value(IR_VALUE_INST, (uint64_t)(uintptr_t)inst);
}

static INLINE ir_value_t ir_arg_value(const ir_inst_t* inst, uint32_t index) {
    return ir_value(inst->args[index].value_type, inst->args[index].value_bits);
}

/* The instruction whose result the value is, or NULL */
static INLINE ir_inst_t* ir_value_inst(ir_value_t value) {
    return value.value_type == IR_VALUE_INST ? (ir_inst_t*)(uintptr_t)value.value_bits : NULL;
}

static INLINE void ir_inst_replace_with_value(ir_inst_t* inst, ir_value_t value) {
    ir_inst_replace_with(inst, value.value_type, value.value_bits);
}

static INLINE ir_place_t ir_place_before(ir_inst_t* inst) {
    ir_place_t place;
    place.block = (ir_block_t*)inst->parent;
    place.before = &inst->hook;
    return place;
}

static INLINE ir_inst_t* ir_inst_of(list_hook_t* hook) {
    return (ir_inst_t*)(void*)hook;
}

RETRO_END_DECLS

#endif /* SHADPS4_SHADER_RECOMPILER_IR_IR_BLOCK_H */
