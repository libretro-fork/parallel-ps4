/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef SHADPS4_SHADER_RECOMPILER_IR_PASSES_USER_DATA_H
#define SHADPS4_SHADER_RECOMPILER_IR_PASSES_USER_DATA_H

/* A shader reads its tables through pointers in the user data. The reads are described to the
 * walker (srt_program.h), which does them all ahead of a draw, into the flat buffer: there the
 * shader finds what it read. */

#include "shader_recompiler/ir/ir_block.h"
#include "shader_recompiler/ir/passes/srt_program.h"

RETRO_BEGIN_DECLS

/* Adds every read of the program's tables to the empty @srt, and those of constant buffers that
 * say where a resource is (IR_BUFFER_SHARP_SOURCE). @blocks is in post-order. @reads gets the
 * instructions, in the scratch memory. Gives what is wrong with the program for it, or NULL. */
const char* ir_find_table_reads(ir_block_t* const* blocks, uint32_t count, srt_program_t* srt,
                                ir_scratch_list_t* reads);

/* Tells each of these where its word is in the flat buffer, once the walker is made. The
 * scratch memory is given back. */
void ir_place_table_reads(ir_inst_pool_t* pool, const srt_program_t* srt,
                          const ir_scratch_list_t* reads);

RETRO_END_DECLS

#endif /* SHADPS4_SHADER_RECOMPILER_IR_PASSES_USER_DATA_H */
