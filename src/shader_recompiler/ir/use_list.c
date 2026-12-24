/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "shader_recompiler/ir/use_list.h"

#include <stdlib.h>

#include "common/c_bridge.h"

#define IR_USE_CHUNK_NODES 2048

struct ir_use_chunk {
    ir_use_chunk_t* next;
    ir_use_node_t nodes[IR_USE_CHUNK_NODES];
};

void ir_use_pool_free(ir_use_pool_t* pool) {
    ir_use_chunk_t* chunk = pool->chunks;

    while (chunk) {
        ir_use_chunk_t* next = chunk->next;
        free(chunk);
        chunk = next;
    }
    pool->chunks = NULL;
    ir_use_pool_reset(pool);
}

void ir_use_pool_reset(ir_use_pool_t* pool) {
    pool->free_nodes = NULL;
    pool->current = pool->chunks;
    pool->current_used = 0;
}

uint32_t ir_use_pool_new_mark(ir_use_pool_t* pool) {
    if (++pool->mark == 0) {
        /* Four billion passes on, what an instruction is marked with is long gone */
        pool->mark = 1;
    }
    return pool->mark;
}

ir_use_node_t* ir_use_pool_more(ir_use_pool_t* pool) {
    if (!pool->current || pool->current_used == IR_USE_CHUNK_NODES) {
        ir_use_chunk_t* next = pool->current ? pool->current->next : NULL;
        if (!next) {
            next = (ir_use_chunk_t*)malloc(sizeof(*next));
            if (!next) {
                c_unreachable(__FILE__, __LINE__, "ir_use_pool_more", "out of memory");
            }
            next->next = NULL;
            if (pool->current) {
                pool->current->next = next;
            } else {
                pool->chunks = next;
            }
        }
        pool->current = next;
        pool->current_used = 0;
    }
    return &pool->current->nodes[pool->current_used++];
}
