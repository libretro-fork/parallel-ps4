/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef SHADPS4_SHADER_RECOMPILER_IR_IR_TEXT_H
#define SHADPS4_SHADER_RECOMPILER_IR_IR_TEXT_H

/* A program written out, to be read by people and by tools/dxil_ir_text.c */

#include "shader_recompiler/ir/ir_block.h"

RETRO_BEGIN_DECLS

/* In the pool's scratch memory. All zeroes but for the pool is an empty one. */
typedef struct ir_text {
    ir_inst_pool_t* pool;
    char* characters;
    size_t text_size;
    size_t text_capacity;
} ir_text_t;

/* Writes the @count blocks into @text, instruction by instruction, and the program's structure,
 * a line for each node, into @structure. Instructions have the numbers after the blocks', in the
 * order they are met. */
void ir_write_program(ir_text_t* text, ir_text_t* structure, ir_block_t* const* blocks,
                      uint32_t count, const ir_syntax_node_t* nodes, uint32_t node_count);

RETRO_END_DECLS

#endif /* SHADPS4_SHADER_RECOMPILER_IR_IR_TEXT_H */
