/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Where the description worked out from a texture's T# is kept, by the T#: a draw binds
 * the same textures as the draws before it, and working the description out again (its
 * size and every mip's place in the game's memory, by its tiling) is done once per T#.
 * The description itself is the caller's, in an array of INFO_MEMO_SLOTS it keeps beside
 * this; here are the keys and which slot each is in.
 *
 * Two ways in each of INFO_MEMO_SETS sets, the one used longer ago replaced. A fixed
 * table, no allocation. One thread uses it. */

#ifndef SHADPS4_TEXTURE_CACHE_INFO_MEMO_H
#define SHADPS4_TEXTURE_CACHE_INFO_MEMO_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define INFO_MEMO_SETS 1024
#define INFO_MEMO_SLOTS (INFO_MEMO_SETS * 2)
/* The T#'s eight words and one of the caller's (what else the description depends on) */
#define INFO_MEMO_KEY_WORDS 9

typedef struct info_memo {
    uint32_t keys[INFO_MEMO_SLOTS][INFO_MEMO_KEY_WORDS];
    unsigned char valid[INFO_MEMO_SLOTS];
    /* The way of each set used last */
    unsigned char last[INFO_MEMO_SETS];
} info_memo_t;

/* Empty */
void info_memo_init(info_memo_t* m);

/* 1 when @key is kept, its slot in *@slot; 0 when not, *@slot then the slot to keep it
 * in (the way of its set used longer ago), with info_memo_store once the caller has put
 * the description there */
int info_memo_find(info_memo_t* m, const uint32_t key[INFO_MEMO_KEY_WORDS], unsigned* slot);

/* @key is kept in @slot (from info_memo_find) */
void info_memo_store(info_memo_t* m, unsigned slot, const uint32_t key[INFO_MEMO_KEY_WORDS]);

#ifdef __cplusplus
}
#endif

#endif
