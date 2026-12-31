/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The GPU registers written since the last time they were taken, by blocks of
 * REG_BLOCK_WORDS words: the draw pipe (docs/draw_pipe.md) hands the blocks Liverpool wrote
 * since the packet before to the thread that records the draws, which keeps a register file
 * of its own.
 *
 * A bitmap of blocks, marked as registers are written (reg_blocks_mark); reg_blocks_pack
 * copies the marked blocks out of a register file into a packet and clears the marks, and
 * reg_blocks_apply writes a packet's blocks into another register file. No allocation. */

#ifndef SHADPS4_AMDGPU_REG_BLOCKS_H
#define SHADPS4_AMDGPU_REG_BLOCKS_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Words in the register file (registers.h's AMDGPU_REGS_COUNT) */
#define REG_BLOCKS_NUM_REGS 0xD000u
#define REG_BLOCK_WORDS 32u
#define REG_BLOCKS_COUNT (REG_BLOCKS_NUM_REGS / REG_BLOCK_WORDS)
#define REG_BLOCKS_BITMAP_WORDS ((REG_BLOCKS_COUNT + 63u) / 64u)
/* A block in a packet: its index, then its words */
#define REG_BLOCK_PACKED_WORDS (1u + REG_BLOCK_WORDS)

typedef struct reg_blocks {
    uint64_t bits[REG_BLOCKS_BITMAP_WORDS];
    /* How many are marked */
    unsigned count;
} reg_blocks_t;

/* None marked */
void reg_blocks_clear(reg_blocks_t* b);

/* The @words registers from @first on were written (those past the file are left out) */
void reg_blocks_mark(reg_blocks_t* b, uint32_t first, uint32_t words);

/* Every block marked (the whole file was written: a clear state) */
void reg_blocks_mark_all(reg_blocks_t* b);

/* The marked blocks of @regs (REG_BLOCKS_NUM_REGS words) into @out, at most @out_words words
 * (REG_BLOCK_PACKED_WORDS a block), lowest block first; those packed are cleared. Returns the
 * words written: fewer blocks than marked when @out is too small (the rest stay marked). */
size_t reg_blocks_pack(reg_blocks_t* b, const uint32_t* regs, uint32_t* out, size_t out_words);

/* A packet's blocks (@words words from reg_blocks_pack) written into @regs */
void reg_blocks_apply(uint32_t* regs, const uint32_t* packed, size_t words);

#ifdef __cplusplus
}
#endif

#endif
