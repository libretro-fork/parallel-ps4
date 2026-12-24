/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef SHADPS4_SHADER_RECOMPILER_IR_PASSES_LOWER_H
#define SHADPS4_SHADER_RECOMPILER_IR_PASSES_LOWER_H

/* The passes that make of what the console's GPU does what the host's can: its waves of 64
 * lanes that run in step, the memory a workgroup shares, doubles, and a few operations. @blocks
 * is a whole program's. */

#include "shader_recompiler/ir/ir_block.h"

RETRO_BEGIN_DECLS

/* --- lanes.c --- */

/* The console's subgroup */
#define IR_WAVE_LANES 64u

/* Puts what was written into a lane of a register in the place of a read of that lane, also
 * where it depends on the way there */
void ir_eliminate_lane_reads(ir_block_t* const* blocks, uint32_t count);

/* Makes the threads of a workgroup see what the others wrote to shared memory, which on the
 * console they do by running in step: @nodes is the whole program's structure. With
 * @is_one_wave the workgroup is one wave of the console's and the host wants real barriers;
 * else the accesses are only kept in their order. @group_size: the workgroup's, each way. */
void ir_insert_shared_barriers(const ir_syntax_node_t* nodes, uint32_t count,
                               const uint32_t* group_size, int is_one_wave);

typedef struct ir_wave_info {
    uint32_t host_lanes;         /* the host's subgroup: fewer than IR_WAVE_LANES */
    uint32_t thread_count;       /* of a workgroup */
    uint32_t shared_memory_size; /* the shader's own */
} ir_wave_info_t;

/* Reads of a lane, ballots and counts of the lanes below, of a wave of the console's, for a
 * host whose subgroups are half of one. Returns how many bytes more of shared memory the
 * program needs after its own. */
uint32_t ir_lower_waves(ir_block_t* const* blocks, uint32_t count, const ir_syntax_node_t* nodes,
                        uint32_t node_count, const ir_wave_info_t* info);

/* --- shared_memory.c --- */

/* The types shared memory is used as: IR_VALUE_U16, U32 and U64, together */
uint32_t ir_shared_memory_types(ir_block_t* const* blocks, uint32_t count);

/* Loads and stores of 16 and 64 bits made of ones of 32, where no atomic of the program's needs
 * the type */
void ir_simplify_shared_memory(ir_block_t* const* blocks, uint32_t count);

/* Makes accesses of buffer @binding of them, where each workgroup has @group_bytes */
void ir_shared_memory_to_buffer(ir_block_t* const* blocks, uint32_t count, uint32_t binding,
                                uint32_t group_bytes);

/* --- lower_ops.c --- */

/* Classes of floats, the fields of a pixel's packed register, and counts of the lanes below */
void ir_lower_intrinsics(ir_block_t* const* blocks, uint32_t count);

/* Doubles worked out as floats. Before the program has phis. */
void ir_lower_doubles(ir_block_t* const* blocks, uint32_t count);

RETRO_END_DECLS

#endif /* SHADPS4_SHADER_RECOMPILER_IR_PASSES_LOWER_H */
