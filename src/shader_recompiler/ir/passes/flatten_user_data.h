/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef SHADPS4_SHADER_RECOMPILER_IR_PASSES_FLATTEN_USER_DATA_H
#define SHADPS4_SHADER_RECOMPILER_IR_PASSES_FLATTEN_USER_DATA_H

/* Has a shader's reads of the tables its user data points to done ahead of its draws
 * (user_data.h, srt_program.h), by walkers all shaders share (srt_walkers.h). */

#include "shader_recompiler/ir/ir_block.h"
#include "shader_recompiler/ir/passes/srt_program.h"
#include "shader_recompiler/ir/passes/srt_walkers.h"

RETRO_BEGIN_DECLS

/* The walkers of the process, whose memory is made at the first one. @on_made is called once then
 * and before any is run: for what handles their faults. */
void srt_shared_walkers_setup(void (*on_made)(void));

/* srt_walkers_keep among those */
const srt_walker_t* srt_shared_walker(const void* bytes, size_t size);

/* srt_walkers_fault, and srt_is_table_load where walkers are steps */
enum srt_fault_action srt_shared_walkers_fault(void* code, srt_fault_t* fault);

/* Fills @flat from behind the user data on, with what the tables have now */
void srt_walker_run(const srt_walker_t* walker, const uint32_t* user_data, uint32_t* flat);

/* Has each read of a table take its word from the flat buffer instead. @blocks is in post-order.
 * Gives in @walker what fills that buffer, NULL if there is nothing to read, and in @flat_words
 * how large it is, with the @user_data_words it starts with. Gives what is wrong, or NULL. */
const char* ir_flatten_user_data(ir_block_t* const* blocks, uint32_t count, srt_program_t* srt,
                                 uint32_t user_data_words, const srt_walker_t** walker,
                                 uint32_t* flat_words);

/* The walker's code as text, to the file at @path */
void srt_walker_dump(const srt_walker_t* walker, const char* path);

RETRO_END_DECLS

#endif /* SHADPS4_SHADER_RECOMPILER_IR_PASSES_FLATTEN_USER_DATA_H */
