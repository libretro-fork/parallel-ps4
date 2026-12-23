/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef SHADPS4_COMMON_BLOCK_POOL_H
#define SHADPS4_COMMON_BLOCK_POOL_H

/* Memory for things made and ended all the time, of a few sizes, by any thread: a block given
 * back is kept for the next that wants one of its size, so that once a game has been running
 * for a moment nothing is allocated for them. Lock-free (common/node_pool.h). Blocks are kept
 * until the program ends. */

#include <stddef.h>

#include "common/node_pool.h"

RETRO_BEGIN_DECLS

#define BLOCK_POOL_SIZES 8 /* 256 bytes, and each twice the one before: 32 KiB */

typedef struct block_pool {
    node_pool_t free_blocks[BLOCK_POOL_SIZES];
    retro_atomic_int_t made; /* blocks allocated so far */
} block_pool_t;

void block_pool_init(block_pool_t* pool);
/* @size bytes, at a multiple of 16; NULL if out of memory. More than the largest size is
 * allocated each time. */
void* block_pool_take(block_pool_t* pool, size_t size);
void block_pool_give(block_pool_t* pool, void* block);

RETRO_END_DECLS

#endif
