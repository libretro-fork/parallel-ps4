/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef SHADPS4_SHADER_RECOMPILER_IR_PASSES_SSA_H
#define SHADPS4_SHADER_RECOMPILER_IR_PASSES_SSA_H

/* The passes that put a program into the form where every value is made once, take it out of it,
 * and drop what of it is not needed. @blocks is a whole program's, in post-order where it says
 * so. */

#include "shader_recompiler/ir/ir_block.h"

RETRO_BEGIN_DECLS

/* Puts what a register holds in the place of each read of one, with phis where it depends on
 * the way there. Post-order. */
void ir_ssa_rewrite(ir_block_t* const* blocks, uint32_t count);

/* Stores each value that is used where its block is not always gone through before in a virtual
 * register, and loads it there. Post-order. @next_register: the number the next virtual register
 * gets, here and below. */
void ir_ssa_repair(ir_block_t* const* blocks, uint32_t count, uint32_t* next_register);

/* Makes loads of registers of the phis: of the one each stands for, or, with a store at the end
 * of every block it takes a value from, of a virtual one. Post-order. */
void ir_lower_phis(ir_block_t* const* blocks, uint32_t count, uint32_t* next_register);

/* Folds phis that are all the same operation of something into that operation of a phi, and
 * phis that are always equal into one */
void ir_simplify_phis(ir_block_t* const* blocks, uint32_t count);

/* Finds the lane's own bit of a mask of lanes put together by logic on the bits it was made of,
 * without the mask */
void ir_eliminate_inverse_ballots(ir_block_t* const* blocks, uint32_t count);

/* Takes out those of the phis on the list that are always the one value. That can make others
 * such, which go too. The list is empty after it. */
void ir_drop_trivial_phis(ir_inst_pool_t* pool, ir_scratch_list_t* phis);

/* Drops the instructions whose results nothing needs */
void ir_eliminate_dead_code(ir_block_t* const* blocks, uint32_t count);

/* Drops those of a few common operations of one operand that the block has twice. Its lists are
 * in the scratch memory. */
void ir_eliminate_common_in_block(ir_block_t* block);

RETRO_END_DECLS

#endif /* SHADPS4_SHADER_RECOMPILER_IR_PASSES_SSA_H */
