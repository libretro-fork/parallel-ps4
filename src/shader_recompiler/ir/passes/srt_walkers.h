/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef SHADPS4_SHADER_RECOMPILER_IR_PASSES_SRT_WALKERS_H
#define SHADPS4_SHADER_RECOMPILER_IR_PASSES_SRT_WALKERS_H

/* The walkers there are (srt_program.h), and how one is run where x86-64 code is not.
 *
 * The permutations of a program have the same walker, and a material's shader may get hundreds
 * of them. A walker is straight-line code with nothing in it that depends on where it is, so
 * one copy serves them all. Any thread may keep one while others do, and none waits for
 * another; nothing is ever given back. */

#include <stddef.h>
#include <stdint.h>

#include <retro_atomic.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

#define SRT_WALKERS_MAX 16384u /* a power of two */

typedef struct srt_walkers {
    unsigned char* walker_memory;
    size_t walker_memory_size;
    retro_atomic_size_t walker_memory_used;
    retro_atomic_ptr_t walker_slots[SRT_WALKERS_MAX];
} srt_walkers_t;

/* Empties @walkers, whose walkers will lie in @memory, 16-aligned, zeroed and theirs for good */
void srt_walkers_init(srt_walkers_t* walkers, void* memory, size_t memory_size);

/* The walker that is these @size bytes: one kept before, or a copy of them. NULL if there is no
 * room. One whose code was changed since (a fault handler's doing) is not that walker. */
const void* srt_walkers_keep(srt_walkers_t* walkers, const void* bytes, size_t size);

/* Whether @address is in the memory walkers were kept in */
int srt_walkers_contain(srt_walkers_t* walkers, const void* address);

/* Where a walker's x86-64 code faulted, at @code, that is a read of a table through a pointer that
 * is bad: makes the read one of 0, there, for good. For the handler of the fault, which goes on
 * from @code again. Another thread may be at the same instruction, or have come here first. 0 if
 * no walker reads a table so. */
int srt_walker_read_zero(uint8_t* code);

/* --- Without x86-64 --- */

/* An instruction of a walker's. They are always made as x86-64, so that a cache's are good on
 * any machine, and made these once for another. */
typedef struct srt_step {
    uint8_t step_op;
    uint8_t is_wide; /* 64 bits */
    uint8_t to;      /* registers */
    uint8_t from;
    int32_t offset; /* bytes from a table, or in the flat buffer */
    uint64_t number;
} srt_step_t;

/* Makes steps of the walker at @code. Gives how many, or 0: it has an instruction walkers have
 * not, or there are more than @max_steps. */
size_t srt_steps_decode(const uint8_t* code, size_t size, srt_step_t* steps, size_t max_steps);

/* Runs a walker. What it reads where nothing is, is 0 (srt_is_table_load). */
void srt_steps_run(const srt_step_t* steps, const uint32_t* user_data, uint32_t* flat,
                   const uint32_t* zeroes);

/* Whether the instruction at @address reads a walker's table. For the handler of a fault there:
 * it has to return from it with 0 for a result. */
int srt_is_table_load(uint64_t address);

RETRO_END_DECLS

#endif /* SHADPS4_SHADER_RECOMPILER_IR_PASSES_SRT_WALKERS_H */
