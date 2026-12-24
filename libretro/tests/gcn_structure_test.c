/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The structurizer (gcn_structure.c). Made-up shaders with branches from anywhere to anywhere
 * are run twice, as the control flow graph has them and as the ifs and loops made of it, with
 * the same made-up answers to what the branches ask: the same blocks have to be come through,
 * in the same order. And a graph with a loop nothing leads to comes without it (gcn_cfg.c):
 * the recompiler used to go round such a loop for ever. */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common/c_bridge.h"
#include "shader_recompiler/frontend/gcn_structure.h"

#define BLOCKS_MAX 24
#define TRACE_MAX 200
#define ROUNDS 20000

struct gcn_ir_block {
    int number;
};

/* A run: the blocks come through, by number */
typedef struct test_run {
    int blocks[TRACE_MAX];
    int count;
    uint32_t answers; /* the state the branches' answers are drawn from */
} test_run_t;

typedef enum test_flow { TEST_GOES_ON = 0, TEST_BREAKS, TEST_ENDS } test_flow_t;

static struct gcn_ir_block ir_blocks[1024];
static int answer; /* the last block's branch */
static int variables[1024];
static uint32_t random_state = 7;
static int failures;
static int refused;

void c_log(enum c_log_class log_class, enum c_log_level level, const char* func, const char* fmt,
           ...) {
    (void)log_class;
    (void)level;
    (void)func;
    (void)fmt;
}

void c_assert_fail(const char* file, int line, const char* func, const char* msg) {
    printf("gcn_structure_test: %s:%d: %s: %s\n", file, line, func, msg);
    refused++;
}

void c_unreachable(const char* file, int line, const char* func, const char* msg) {
    printf("gcn_structure_test: %s:%d: %s: %s\n", file, line, func, msg);
    exit(1);
}

static uint32_t next_random(void) {
    random_state = (random_state * 1103515245u + 12345u) & 0x7FFFFFFFu;
    return random_state >> 8;
}

/* Comes through @block. 0 if the run is long enough */
static int visit(test_run_t* run, const struct gcn_ir_block* block) {
    if (run->count == TRACE_MAX) {
        return 0;
    }
    run->blocks[run->count++] = block->number;
    run->answers = (run->answers * 1103515245u + 12345u) & 0x7FFFFFFFu;
    answer = (int)(run->answers >> 16 & 1u);
    return 1;
}

static void run_graph(test_run_t* run, const gcn_cfg_t* cfg) {
    const gcn_block_t* block = cfg->first;

    while (visit(run, block->ir_block) && !block->exits) {
        block = block->cond == GCN_COND_TRUE || answer ? block->branch_true : block->branch_false;
    }
}

static int evaluate(const gcn_stmt_t* expr) {
    switch (expr->type) {
    case GCN_STMT_FALSE:
        return 0;
    case GCN_STMT_TRUE:
        return 1;
    case GCN_STMT_BLOCK_COND:
        return answer;
    case GCN_STMT_NOT:
        return !evaluate(expr->op);
    case GCN_STMT_OR:
        return evaluate(expr->op) || evaluate(expr->cond);
    case GCN_STMT_VARIABLE:
        return variables[expr->id];
    default:
        printf("gcn_structure_test: a statement of type %d in an expression\n", (int)expr->type);
        failures++;
        return 0;
    }
}

static test_flow_t run_children(test_run_t* run, const gcn_stmt_t* parent) {
    const gcn_stmt_t* stmt;
    const gcn_stmt_t* prev = NULL;
    test_flow_t flow;

    for (stmt = parent->first; stmt; prev = stmt, stmt = stmt->next) {
        if (stmt->prev != prev || stmt->up != parent) {
            printf("gcn_structure_test: the tree does not hold together\n");
            failures++;
            return TEST_ENDS;
        }
        switch (stmt->type) {
        case GCN_STMT_LABEL:
            break;
        case GCN_STMT_CODE:
            if (!visit(run, stmt->block)) {
                return TEST_ENDS;
            }
            break;
        case GCN_STMT_SET_VARIABLE:
            variables[stmt->id] = evaluate(stmt->op);
            break;
        case GCN_STMT_IF:
            if (evaluate(stmt->cond)) {
                flow = run_children(run, stmt);
                if (flow != TEST_GOES_ON) {
                    return flow;
                }
            }
            break;
        case GCN_STMT_LOOP: {
            /* One that comes through no block goes round for nothing: a fault */
            int before;
            do {
                before = run->count;
                flow = run_children(run, stmt);
                if (flow == TEST_ENDS) {
                    return flow;
                }
                if (flow == TEST_BREAKS) {
                    break;
                }
            } while (evaluate(stmt->cond) && run->count != before);
            if (run->count == before) {
                printf("gcn_structure_test: a loop of nothing\n");
                failures++;
                return TEST_ENDS;
            }
            break;
        }
        case GCN_STMT_BREAK:
            if (evaluate(stmt->cond)) {
                return TEST_BREAKS;
            }
            break;
        case GCN_STMT_RETURN:
            return TEST_ENDS;
        default:
            printf("gcn_structure_test: a statement of type %d is left\n", (int)stmt->type);
            failures++;
            return TEST_ENDS;
        }
    }
    return TEST_GOES_ON;
}

/* Blocks of an s_nop and a branch, or none, to any other */
static uint32_t make_shader(uint32_t* words) {
    const uint32_t count = 2 + next_random() % (BLOCKS_MAX - 2);
    uint32_t starts[BLOCKS_MAX + 1];
    uint32_t branches[BLOCKS_MAX];
    uint32_t num_branches = 0;
    uint32_t size = 0;
    uint32_t i;

    for (i = 0; i < count; i++) {
        const uint32_t kind = next_random() % 12;
        starts[i] = size;
        words[size++] = 0xBF800000u;
        if (kind < 7) {
            branches[num_branches++] = size;
            words[size++] = 0xBF840000u | (next_random() % 6) << 16;
        } else if (kind < 9) {
            branches[num_branches++] = size;
            words[size++] = 0xBF820000u;
        } else if (kind == 9) {
            words[size++] = 0xBF810000u;
        }
    }
    starts[count] = size;
    words[size++] = 0xBF810000u;
    for (i = 0; i < num_branches; i++) {
        words[branches[i]] |= (starts[next_random() % (count + 1)] - branches[i] - 1) & 0xFFFFu;
    }
    return size;
}

static void give_blocks(gcn_cfg_t* cfg) {
    gcn_block_t* block;
    int count = 0;

    for (block = cfg->first; block; block = block->next) {
        ir_blocks[count].number = count;
        block->ir_block = &ir_blocks[count++];
    }
}

static void test_runs(gcn_inst_list_t* list, gcn_cfg_t* cfg, gcn_structure_t* structure) {
    static test_run_t graph;
    static test_run_t tree;
    long blocks = 0;
    int round;
    int go;

    for (round = 0; round < ROUNDS && !failures; round++) {
        uint32_t words[BLOCKS_MAX * 2 + 1];
        const uint32_t size = make_shader(words);

        if (!gcn_inst_list_decode(list, words, size) ||
            !gcn_cfg_build(cfg, list->insts, list->count, size)) {
            printf("gcn_structure_test: no memory\n");
            exit(1);
        }
        give_blocks(cfg);
        gcn_structure_build(structure, cfg);
        for (go = 0; go < 6 && !failures; go++) {
            graph.count = 0;
            graph.answers = next_random();
            tree.count = 0;
            tree.answers = graph.answers;
            run_graph(&graph, cfg);
            run_children(&tree, &structure->root);
            blocks += graph.count;
            if (graph.count != tree.count ||
                memcmp(graph.blocks, tree.blocks, (size_t)graph.count * sizeof(int)) != 0) {
                printf("gcn_structure_test: shader %d runs otherwise as ifs and loops\n", round);
                failures++;
            }
        }
    }
    if (blocks < ROUNDS * 10) {
        printf("gcn_structure_test: hardly a block was come through\n");
        failures++;
    }
}

static void test_out_of_reach(gcn_inst_list_t* list, gcn_cfg_t* cfg) {
    /* 0  s_branch 16
     * 4  s_nop         \ a loop that nothing leads to
     * 8  s_branch 4    /
     * 12 s_branch 16     gone past as well
     * 16 s_endpgm */
    static const uint32_t words[5] = {0xBF820003u, 0xBF800000u, 0xBF82FFFEu, 0xBF820000u,
                                      0xBF810000u};

    gcn_inst_list_decode(list, words, 5);
    gcn_cfg_build(cfg, list->insts, list->count, 5);
    if (cfg->num_blocks != 2 || cfg->first->next->begin != 16 || cfg->first->next->next ||
        cfg->first->next->num_predecessors != 1) {
        printf("gcn_structure_test: blocks nothing leads to are left\n");
        failures++;
    }
}

int main(void) {
    gcn_inst_list_t list;
    gcn_cfg_t cfg;
    gcn_structure_t structure;

    memset(&list, 0, sizeof(list));
    memset(&cfg, 0, sizeof(cfg));
    memset(&structure, 0, sizeof(structure));
    test_out_of_reach(&list, &cfg);
    test_runs(&list, &cfg, &structure);
    gcn_structure_free(&structure);
    gcn_cfg_free(&cfg);
    gcn_inst_list_free(&list);
    if (failures || refused) {
        return 1;
    }
    printf("gcn_structure_test: ok\n");
    return 0;
}
