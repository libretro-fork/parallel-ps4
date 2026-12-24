/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The uses of the recompiler's instructions (use_list.c): random pushes and removals on some
 * lists of one pool, held against plain arrays (the latest use comes first), and a pool that
 * is reset takes no more memory for the same work. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common/c_bridge.h"
#include "shader_recompiler/ir/use_list.h"

#define LISTS 8
#define USES_MAX 3000

typedef struct model_use {
    void* user;
    uint32_t operand;
} model_use_t;

static model_use_t model[LISTS][USES_MAX];
static uint32_t model_count[LISTS];
static char users[64];
static uint32_t random_state = 1;
static int failures;

void c_unreachable(const char* file, int line, const char* func, const char* msg) {
    printf("ir_use_list_test: %s:%d: %s: %s\n", file, line, func, msg);
    exit(1);
}

static uint32_t next_random(void) {
    random_state = (random_state * 1103515245u + 12345u) & 0x7FFFFFFFu;
    return random_state >> 8;
}

static void compare(const ir_use_list_t* list, uint32_t which) {
    const ir_use_node_t* node = list->head;
    uint32_t left = model_count[which];

    if (list->count != left) {
        printf("ir_use_list_test: list %u counts %u uses, not %u\n", (unsigned)which,
               (unsigned)list->count, (unsigned)left);
        failures++;
        return;
    }
    for (; node && left; node = node->next) {
        const model_use_t* use = &model[which][--left];
        if (node->user != use->user || node->operand != use->operand) {
            break;
        }
    }
    if (node || left) {
        printf("ir_use_list_test: list %u is not what was put in it\n", (unsigned)which);
        failures++;
    }
}

static size_t work(ir_use_pool_t* pool) {
    ir_use_list_t lists[LISTS];
    size_t nodes = 0;
    uint32_t step;
    uint32_t i;

    memset(lists, 0, sizeof(lists));
    memset(model_count, 0, sizeof(model_count));
    for (i = 0; i < LISTS; i++) {
        lists[i].pool = pool;
    }
    for (step = 0; step < 40000; step++) {
        const uint32_t which = next_random() % LISTS;
        const uint32_t count = model_count[which];
        model_use_t* uses = model[which];

        /* More pushes than removals first, then the other way around */
        if (next_random() % 10 < (step < 20000 ? 6u : 4u) && count < USES_MAX) {
            uses[count].user = &users[next_random() % sizeof(users)];
            uses[count].operand = step; /* no use is there twice */
            ir_use_list_push(&lists[which], uses[count].user, uses[count].operand);
            model_count[which]++;
        } else if (count) {
            const uint32_t at = next_random() % count;
            ir_use_list_remove(&lists[which], uses[at].user, uses[at].operand);
            memmove(&uses[at], &uses[at + 1], (count - at - 1) * sizeof(*uses));
            model_count[which]--;
        }
        /* One that is not there */
        ir_use_list_remove(&lists[which], &users[0], 0xFFFFFFFFu);
        if (step % 997 == 0) {
            compare(&lists[which], which);
        }
    }
    for (i = 0; i < LISTS; i++) {
        compare(&lists[i], i);
        nodes += lists[i].count;
    }
    return nodes;
}

int main(void) {
    ir_use_pool_t pool;
    const void* chunks;
    const void* last;
    uint32_t mark;
    int round;

    memset(&pool, 0, sizeof(pool));
    if (!work(&pool)) {
        printf("ir_use_list_test: nothing was left to look at\n");
        failures++;
    }
    chunks = pool.chunks;
    last = pool.current;
    if (chunks == last) {
        printf("ir_use_list_test: one chunk was enough: not much of a test\n");
        failures++;
    }
    for (round = 0; round < 5; round++) {
        random_state = 1;
        ir_use_pool_reset(&pool);
        work(&pool);
        if (pool.chunks != chunks || pool.current != last) {
            printf("ir_use_list_test: the same work took more memory\n");
            failures++;
        }
    }
    mark = ir_use_pool_new_mark(&pool);
    pool.mark = 0xFFFFFFFFu;
    if (!mark || !ir_use_pool_new_mark(&pool)) {
        printf("ir_use_list_test: a mark is 0\n");
        failures++;
    }
    ir_use_pool_free(&pool);
    if (failures) {
        return 1;
    }
    printf("ir_use_list_test: ok\n");
    return 0;
}
