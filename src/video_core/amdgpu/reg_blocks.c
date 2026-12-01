/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <string.h>

#include "video_core/amdgpu/reg_blocks.h"

void reg_blocks_clear(reg_blocks_t* b) {
    memset(b->bits, 0, sizeof(b->bits));
    b->count = 0;
}

void reg_blocks_mark(reg_blocks_t* b, uint32_t first, uint32_t words) {
    uint32_t block, last;
    if (words == 0 || first >= REG_BLOCKS_NUM_REGS)
        return;
    if (words > REG_BLOCKS_NUM_REGS - first)
        words = REG_BLOCKS_NUM_REGS - first;
    last = (first + words - 1) / REG_BLOCK_WORDS;
    for (block = first / REG_BLOCK_WORDS; block <= last; block++) {
        const uint64_t bit = (uint64_t)1 << (block & 63u);
        uint64_t* const word = &b->bits[block >> 6];
        if (!(*word & bit)) {
            *word |= bit;
            b->count++;
        }
    }
}

void reg_blocks_mark_all(reg_blocks_t* b) {
    unsigned i;
    for (i = 0; i < REG_BLOCKS_BITMAP_WORDS; i++)
        b->bits[i] = ~(uint64_t)0;
    if (REG_BLOCKS_COUNT % 64u)
        b->bits[REG_BLOCKS_BITMAP_WORDS - 1] = ((uint64_t)1 << (REG_BLOCKS_COUNT % 64u)) - 1u;
    b->count = REG_BLOCKS_COUNT;
}

size_t reg_blocks_pack(reg_blocks_t* b, const uint32_t* regs, uint32_t* out, size_t out_words) {
    size_t written = 0;
    unsigned i;
    for (i = 0; i < REG_BLOCKS_BITMAP_WORDS && b->count; i++) {
        uint64_t word = b->bits[i];
        while (word) {
            unsigned bit = 0;
            uint32_t block;
            uint64_t w = word;
            while (!(w & 1u)) {
                w >>= 1;
                bit++;
            }
            if (written + REG_BLOCK_PACKED_WORDS > out_words)
                return written;
            block = i * 64u + bit;
            out[written] = block;
            memcpy(out + written + 1, regs + (size_t)block * REG_BLOCK_WORDS,
                   REG_BLOCK_WORDS * sizeof(uint32_t));
            written += REG_BLOCK_PACKED_WORDS;
            word &= word - 1u;
            b->bits[i] &= ~((uint64_t)1 << bit);
            b->count--;
        }
    }
    return written;
}

void reg_blocks_apply(uint32_t* regs, const uint32_t* packed, size_t words) {
    size_t at;
    for (at = 0; at + REG_BLOCK_PACKED_WORDS <= words; at += REG_BLOCK_PACKED_WORDS) {
        const uint32_t block = packed[at];
        if (block < REG_BLOCKS_COUNT)
            memcpy(regs + (size_t)block * REG_BLOCK_WORDS, packed + at + 1,
                   REG_BLOCK_WORDS * sizeof(uint32_t));
    }
}
