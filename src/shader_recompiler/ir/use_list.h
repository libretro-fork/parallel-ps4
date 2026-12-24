/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef SHADPS4_SHADER_RECOMPILER_IR_USE_LIST_H
#define SHADPS4_SHADER_RECOMPILER_IR_USE_LIST_H

/* Who uses an instruction's result. A translation makes and drops thousands of uses, one for
 * each operand set or replaced: their nodes come from a pool that is given back whole with
 * the instructions, not from the heap one by one. */

#include <stddef.h>
#include <stdint.h>

#include <retro_common_api.h>
#include <retro_inline.h>

RETRO_BEGIN_DECLS

typedef struct ir_use_node {
    struct ir_use_node* next;
    void* user;       /* the instruction */
    uint32_t operand; /* which of its operands */
} ir_use_node_t;

typedef struct ir_use_chunk ir_use_chunk_t;

/* Not thread-safe: a pool belongs to the instructions of one translation */
typedef struct ir_use_pool {
    ir_use_node_t* free_nodes;
    ir_use_chunk_t* chunks;  /* all of them, kept from one translation to the next */
    ir_use_chunk_t* current; /* nodes are taken from here when none is free */
    size_t current_used;
    uint32_t mark; /* ir_use_pool_new_mark's */
} ir_use_pool_t;

/* The latest use comes first */
typedef struct ir_use_list {
    ir_use_node_t* head;
    ir_use_pool_t* pool;
    uint32_t count;
} ir_use_list_t;

/* A zeroed pool is an empty one */
void ir_use_pool_free(ir_use_pool_t* pool);

/* Gives back every node at once. Lists that had some must not be looked at again. */
void ir_use_pool_reset(ir_use_pool_t* pool);

/* A number no instruction of the pool is marked with yet, never 0: to mark those a pass has
 * been to */
uint32_t ir_use_pool_new_mark(ir_use_pool_t* pool);

/* A node when none is free: from the current chunk, or from another. Out of memory stops the
 * emulator. */
ir_use_node_t* ir_use_pool_more(ir_use_pool_t* pool);

static INLINE void ir_use_list_push(ir_use_list_t* list, void* user, uint32_t operand) {
    ir_use_pool_t* pool = list->pool;
    ir_use_node_t* node = pool->free_nodes;

    if (node) {
        pool->free_nodes = node->next;
    } else {
        node = ir_use_pool_more(pool);
    }
    node->user = user;
    node->operand = operand;
    node->next = list->head;
    list->head = node;
    list->count++;
}

/* Drops the use of operand @operand of @user, if it is there */
static INLINE void ir_use_list_remove(ir_use_list_t* list, const void* user, uint32_t operand) {
    ir_use_node_t** link = &list->head;
    ir_use_node_t* node;

    for (node = *link; node; link = &node->next, node = *link) {
        if (node->user == user && node->operand == operand) {
            *link = node->next;
            node->next = list->pool->free_nodes;
            list->pool->free_nodes = node;
            list->count--;
            return;
        }
    }
}

RETRO_END_DECLS

#endif /* SHADPS4_SHADER_RECOMPILER_IR_USE_LIST_H */
