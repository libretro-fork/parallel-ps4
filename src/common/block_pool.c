/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "common/block_pool.h"

#include <stdlib.h>

#define BLOCK_POOL_SMALLEST 256u

/* Before each block. Its link is read by a thread that lost a race for it even once it is
 * taken (node_pool.h), so it is no part of what the taker is given. */
typedef union block_pool_head {
    struct {
        node_pool_node_t node; /* first */
        unsigned size_class;
    } of;
    unsigned char room[16];
} block_pool_head_t;

void block_pool_init(block_pool_t* pool) {
    unsigned i;
    for (i = 0; i < BLOCK_POOL_SIZES; i++) {
        node_pool_init(&pool->free_blocks[i]);
    }
    retro_atomic_store_relaxed_int(&pool->made, 0);
}

void* block_pool_take(block_pool_t* pool, size_t size) {
    size_t room = BLOCK_POOL_SMALLEST;
    unsigned size_class = 0;
    block_pool_head_t* head = NULL;
    while (size_class < BLOCK_POOL_SIZES && room < size) {
        room *= 2;
        size_class++;
    }
    if (size_class < BLOCK_POOL_SIZES) {
        head = (block_pool_head_t*)node_pool_pop(&pool->free_blocks[size_class]);
    } else {
        room = size;
    }
    if (!head) {
        head = (block_pool_head_t*)malloc(sizeof(*head) + room);
        if (!head) {
            return NULL;
        }
        head->of.size_class = size_class;
        retro_atomic_fetch_add_int(&pool->made, 1);
    }
    return head + 1;
}

void block_pool_give(block_pool_t* pool, void* block) {
    block_pool_head_t* const head = (block_pool_head_t*)block - 1;
    if (head->of.size_class < BLOCK_POOL_SIZES) {
        node_pool_push(&pool->free_blocks[head->of.size_class], &head->of.node);
    } else {
        free(head);
    }
}
