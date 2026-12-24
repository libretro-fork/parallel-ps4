/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The structurizer (gcn_structure.c). Made-up shaders with branches from anywhere to anywhere
 * are run twice, as the control flow graph has them and as the ifs and loops made of it, with
 * the same made-up answers to what the branches ask: the same blocks have to be come through,
 * in the same order. Then the list of nodes made of that for the backends (gcn_syntax.c), with the
 * instructions put into the blocks for it, and the blocks joined as it goes through them. And a
 * graph with a loop nothing leads to comes without it (gcn_cfg.c):
 * the recompiler used to go round such a loop for ever. */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common/c_bridge.h"
#include "shader_recompiler/backend/dxil/dxil_ir.h"
#include "shader_recompiler/backend/dxil/dxil_ir_opcodes.h"
#include "shader_recompiler/frontend/gcn_syntax.h"

#define BLOCKS_MAX 24
#define TRACE_MAX 200
#define ROUNDS 20000

/* A run: the blocks come through, by number */
typedef struct test_run {
    int blocks[TRACE_MAX];
    int count;
    uint32_t answers; /* the state the branches' answers are drawn from */
} test_run_t;

typedef enum test_flow { TEST_GOES_ON = 0, TEST_BREAKS, TEST_ENDS } test_flow_t;

static ir_inst_pool_t pool;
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
static int visit(test_run_t* run, const struct ir_block* block) {
    if (run->count == TRACE_MAX) {
        return 0;
    }
    run->blocks[run->count++] = (int)block->post_order_index;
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
        ir_place_t place;

        block->ir_block = ir_block_new(&pool);
        block->ir_block->post_order_index = (uint32_t)++count; /* its number: 0 are those made */
        if (block->exits || block->cond == GCN_COND_TRUE) {
            continue;
        }
        /* What a branch asks: a register, in this test the answer */
        place.block = block->ir_block;
        place.before = &block->ir_block->inst_list;
        block->ir_block->branch_cond =
            ir_make_1(place, DXIL_IR_OP_ConditionRef, ir_make_0(place, DXIL_IR_OP_GetScc));
    }
}

/* --- The nodes --- */

static uint32_t value_of(ir_value_t value) {
    if (value.value_type == IR_VALUE_INST) {
        return ir_value_inst(value)->definition;
    }
    if (value.value_type != IR_VALUE_U1 && value.value_type != IR_VALUE_U32) {
        printf("gcn_structure_test: a value of type %lu\n", (unsigned long)value.value_type);
        failures++;
    }
    return (uint32_t)value.value_bits;
}

/* 0 if the run is long enough */
static int run_block(test_run_t* run, ir_block_t* block, ir_block_t* last, int* has_ended) {
    list_hook_t* hook;

    if (last && block != last->next[0] && (last->next_count < 2 || block != last->next[1])) {
        printf("gcn_structure_test: a block comes after one that does not lead to it\n");
        failures++;
        return 0;
    }
    if (block->post_order_index && !visit(run, block)) {
        return 0;
    }
    for (hook = block->inst_list.next; hook != &block->inst_list; hook = hook->next) {
        ir_inst_t* const inst = ir_inst_of(hook);

        switch (inst->op) {
        case DXIL_IR_OP_Void:
            break;
        case DXIL_IR_OP_GetScc:
            inst->definition = (uint32_t)answer;
            break;
        case DXIL_IR_OP_ConditionRef:
            inst->definition = value_of(ir_arg_value(inst, 0));
            break;
        case DXIL_IR_OP_LogicalNot:
            inst->definition = !value_of(ir_arg_value(inst, 0));
            break;
        case DXIL_IR_OP_LogicalOr:
            inst->definition = value_of(ir_arg_value(inst, 0)) || value_of(ir_arg_value(inst, 1));
            break;
        case DXIL_IR_OP_GetGotoVariable:
            inst->definition = (uint32_t)variables[value_of(ir_arg_value(inst, 0))];
            break;
        case DXIL_IR_OP_SetGotoVariable:
            variables[value_of(ir_arg_value(inst, 0))] = (int)value_of(ir_arg_value(inst, 1));
            break;
        case DXIL_IR_OP_Epilogue:
            *has_ended = 1;
            break;
        default:
            printf("gcn_structure_test: an instruction %lu\n", (unsigned long)inst->op);
            failures++;
            return 0;
        }
    }
    return 1;
}

/* The node behind the end of the if or the loop that has @merge, searched from @at on */
static uint32_t node_after(const gcn_syntax_t* syntax, uint32_t at, uint32_t type,
                           const ir_block_t* merge) {
    for (; at < syntax->node_count; at++) {
        const ir_syntax_node_t* const node = &syntax->syntax_nodes[at];
        if (node->type == type &&
            merge ==
                (type == DXIL_IR_NODE_END_IF ? node->data.end_if.merge : node->data.repeat.merge)) {
            return at + 1;
        }
    }
    printf("gcn_structure_test: a merge block that no node ends at\n");
    failures++;
    return 0;
}

static void run_nodes(test_run_t* run, const gcn_syntax_t* syntax) {
    ir_block_t* last = NULL;
    const ir_block_t* wanted = NULL; /* the block the node before says is next */
    int has_ended = 0;
    int rounds = 0;
    uint32_t at = 0;

    while (at < syntax->node_count && !failures && rounds++ < TRACE_MAX * 400) {
        const ir_syntax_node_t* const node = &syntax->syntax_nodes[at++];

        if (wanted && (node->type != DXIL_IR_NODE_BLOCK || node->data.block != wanted)) {
            printf("gcn_structure_test: a node is not followed by its block\n");
            failures++;
        }
        wanted = NULL;
        switch (node->type) {
        case DXIL_IR_NODE_BLOCK:
            if (!run_block(run, node->data.block, last, &has_ended)) {
                return;
            }
            last = node->data.block;
            break;
        case DXIL_IR_NODE_IF:
            if (value_of(node->data.if_node.cond)) {
                wanted = node->data.if_node.body;
            } else {
                at = node_after(syntax, at, DXIL_IR_NODE_END_IF, node->data.if_node.merge);
                wanted = node->data.if_node.merge;
            }
            break;
        case DXIL_IR_NODE_END_IF:
            wanted = node->data.end_if.merge;
            break;
        case DXIL_IR_NODE_LOOP:
            wanted = node->data.loop.body;
            break;
        case DXIL_IR_NODE_REPEAT:
            if (value_of(node->data.repeat.cond)) {
                for (at = 0; syntax->syntax_nodes[at].type != DXIL_IR_NODE_BLOCK ||
                             syntax->syntax_nodes[at].data.block != node->data.repeat.loop_header;
                     at++) {
                }
                if (syntax->syntax_nodes[at + 1].type != DXIL_IR_NODE_LOOP) {
                    printf("gcn_structure_test: a loop's header has no loop\n");
                    failures++;
                }
            } else {
                wanted = node->data.repeat.merge;
            }
            break;
        case DXIL_IR_NODE_BREAK:
            if (value_of(node->data.break_node.cond)) {
                at = node_after(syntax, at, DXIL_IR_NODE_REPEAT, node->data.break_node.merge);
                wanted = node->data.break_node.merge;
            } else {
                wanted = node->data.break_node.skip;
            }
            break;
        case DXIL_IR_NODE_RETURN:
            if (!has_ended) {
                printf("gcn_structure_test: a shader ends with no epilogue\n");
                failures++;
            }
            return;
        default:
            printf("gcn_structure_test: what is not to be reached is\n");
            failures++;
            return;
        }
    }
    printf("gcn_structure_test: the nodes do not end\n");
    failures++;
}

/* The lists agree, and no block is in them twice */
static void check_syntax(const gcn_syntax_t* syntax) {
    const uint32_t mark = ir_inst_pool_new_mark(&pool);
    uint32_t count = 0;
    uint32_t i;

    for (i = 0; i < syntax->node_count; i++) {
        ir_block_t* const block = syntax->syntax_nodes[i].data.block;

        if (syntax->syntax_nodes[i].type != DXIL_IR_NODE_BLOCK) {
            continue;
        }
        if (count == syntax->block_count || syntax->syntax_blocks[count++] != block ||
            block->visit_mark == mark) {
            printf("gcn_structure_test: the lists of blocks and nodes\n");
            failures++;
            return;
        }
        block->visit_mark = mark;
    }
    if (count != syntax->block_count) {
        printf("gcn_structure_test: more blocks than nodes of them\n");
        failures++;
    }
}

static void test_runs(gcn_inst_list_t* list, gcn_cfg_t* cfg, gcn_structure_t* structure) {
    static test_run_t graph;
    static test_run_t tree;
    static test_run_t nodes;
    gcn_syntax_t syntax;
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
        ir_inst_pool_reset(&pool);
        give_blocks(cfg);
        gcn_structure_build(structure, cfg);
        gcn_syntax_build(&syntax, structure, cfg, &pool);
        check_syntax(&syntax);
        /* Without what the list of nodes added to it */
        gcn_structure_build(structure, cfg);
        for (go = 0; go < 6 && !failures; go++) {
            graph.count = 0;
            graph.answers = next_random();
            tree.count = 0;
            tree.answers = graph.answers;
            nodes.answers = graph.answers;
            run_graph(&graph, cfg);
            run_children(&tree, &structure->root);
            nodes.count = 0;
            memset(variables, 0xFF, sizeof(variables));
            run_nodes(&nodes, &syntax);
            blocks += graph.count;
            if (graph.count != tree.count ||
                memcmp(graph.blocks, tree.blocks, (size_t)graph.count * sizeof(int)) != 0) {
                printf("gcn_structure_test: shader %d runs otherwise as ifs and loops\n", round);
                failures++;
            }
            if (graph.count != nodes.count ||
                memcmp(graph.blocks, nodes.blocks, (size_t)graph.count * sizeof(int)) != 0) {
                printf("gcn_structure_test: shader %d runs otherwise as nodes\n", round);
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
    ir_inst_pool_free(&pool);
    gcn_cfg_free(&cfg);
    gcn_inst_list_free(&list);
    if (failures || refused) {
        return 1;
    }
    printf("gcn_structure_test: ok\n");
    return 0;
}
