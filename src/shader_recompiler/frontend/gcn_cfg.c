/* SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "shader_recompiler/frontend/gcn_cfg.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common/c_bridge.h"

/* What the functions below work on. label[a / 4] is 0 where nothing begins or ends at address
 * a, 1 where something does, and from 2 on the block that begins there + 2; pc[i] is where
 * instruction i is. */
typedef struct gcn_cfg_work {
    gcn_cfg_t* cfg;
    const gcn_inst_t* insts;
    size_t num_insts;
    size_t num_words;
    size_t num_labels;
    size_t num_scopes; /* instructions that open one */
    uint32_t* label;
    uint32_t* pc;
} gcn_cfg_work_t;

enum { GCN_FLOW_ON, GCN_FLOW_BRANCH, GCN_FLOW_CONDITIONAL, GCN_FLOW_END };

/* What an instruction does to the flow of the shader */
static int gcn_flow_of(const gcn_inst_t* inst) {
    switch (inst->opcode) {
    case GCN_S_BRANCH:
    case GCN_S_SETPC_B64:
        return GCN_FLOW_BRANCH;
    case GCN_S_CBRANCH_SCC0:
    case GCN_S_CBRANCH_SCC1:
    case GCN_S_CBRANCH_VCCZ:
    case GCN_S_CBRANCH_VCCNZ:
    case GCN_S_CBRANCH_EXECZ:
    case GCN_S_CBRANCH_EXECNZ:
        return GCN_FLOW_CONDITIONAL;
    case GCN_S_ENDPGM:
        return GCN_FLOW_END;
    default:
        if (inst->opcode >= GCN_S_CBRANCH_CDBGSYS &&
            inst->opcode <= GCN_S_CBRANCH_CDBGSYS_AND_USER) {
            c_unreachable(__FILE__, __LINE__, "gcn_flow_of", "branch on the debugger");
        }
        return GCN_FLOW_ON;
    }
}

/* Whether the instruction is a compare that sets EXEC too */
static int gcn_is_cmpx(unsigned op) {
    return op >= GCN_V_CMPX_F_F32 && op <= GCN_V_CMPX_T_U64 &&
           (op <= GCN_V_CMPX_T_F32 || (op >= GCN_V_CMPX_F_F64 && op <= GCN_V_CMPX_T_F64) ||
            (op >= GCN_V_CMPSX_F_F32 && op <= GCN_V_CMPSX_T_F32) ||
            (op >= GCN_V_CMPSX_F_F64 && op <= GCN_V_CMPSX_T_F64) ||
            (op >= GCN_V_CMPX_F_I32 && op <= GCN_V_CMPX_CLASS_F32) ||
            (op >= GCN_V_CMPX_F_I64 && op <= GCN_V_CMPX_CLASS_F64) ||
            (op >= GCN_V_CMPX_F_U32 && op <= GCN_V_CMPX_T_U32) || op >= GCN_V_CMPX_F_U64);
}

/* Whether the instruction does the same whatever EXEC is */
static int gcn_ignores_exec(const gcn_inst_t* inst) {
    switch (inst->category) {
    case GCN_CATEGORY_SCALAR_ALU:
    case GCN_CATEGORY_SCALAR_MEMORY:
    case GCN_CATEGORY_FLOW_CONTROL:
        return 1;
    default:
        return inst->opcode == GCN_V_READLANE_B32 || inst->opcode == GCN_V_WRITELANE_B32 ||
               inst->opcode == GCN_V_READFIRSTLANE_B32;
    }
}

/* EXEC masked by what a branch's condition was, often beside a SAVEEXEC */
static int gcn_masks_exec(const gcn_inst_t* inst) {
    return inst->opcode == GCN_S_ANDN2_B64 && inst->dst[0].field == GCN_FIELD_EXEC_LO;
}

/* Whether the instruction narrows EXEC, having kept what it was: a scope begins */
static int gcn_opens_scope(const gcn_inst_t* inst) {
    return inst->opcode == GCN_S_AND_SAVEEXEC_B64 || gcn_masks_exec(inst) ||
           gcn_is_cmpx(inst->opcode);
}

/* Whether a scope ends at the instruction: EXEC is put back, or the branch comes over what
 * the scope masks (with instructions between the SAVEEXEC and it, which belong inside) */
static int gcn_closes_scope(const gcn_inst_t* inst) {
    return inst->opcode == GCN_S_CBRANCH_EXECZ || inst->opcode == GCN_S_ENDPGM ||
           (inst->opcode == GCN_S_MOV_B64 && inst->dst[0].field == GCN_FIELD_EXEC_LO) ||
           gcn_masks_exec(inst);
}

/* Where branch @index goes */
static uint32_t gcn_branch_target(const gcn_cfg_work_t* work, size_t index) {
    const gcn_inst_t* inst = &work->insts[index];
    char message[128];

    if (inst->opcode != GCN_S_SETPC_B64) {
        const int32_t words = (int16_t)(uint16_t)(inst->control & 0xFFFFu);
        return work->pc[index] + 4u + (uint32_t)words * 4u;
    }
    /* s_getpc_b64 r; s_add_u32 / s_sub_u32 r, r, literal; one for the carry; s_setpc_b64 r */
    if (index >= 3) {
        const gcn_inst_t* getpc = inst - 3;
        const gcn_inst_t* arith = inst - 2;
        if (getpc->opcode == GCN_S_GETPC_B64 &&
            (arith->opcode == GCN_S_ADD_U32 || arith->opcode == GCN_S_SUB_U32) &&
            getpc->dst[0].code == inst->src[0].code && arith->dst[0].code == inst->src[0].code &&
            arith->src[1].field == GCN_FIELD_LITERAL) {
            const uint32_t base = work->pc[index - 3] + getpc->length;
            const uint32_t literal = arith->src[1].code;
            return (arith->opcode == GCN_S_ADD_U32 ? base + literal : base - literal) & ~3u;
        }
    }
    sprintf(message, "S_SETPC_B64 at 0x%x (instruction %u) goes where cannot be told",
            (unsigned)work->pc[index], (unsigned)index);
    c_assert_fail(__FILE__, __LINE__, "gcn_branch_target", message);
    return 0;
}

static void gcn_add_label(gcn_cfg_work_t* work, uint32_t address) {
    const uint32_t word = address / 4;

    if (word > work->num_words) {
        c_assert_fail(__FILE__, __LINE__, "gcn_add_label", "branch out of the shader");
        return;
    }
    if (!work->label[word]) {
        work->label[word] = 1;
        work->num_labels++;
    }
}

/* Where the instructions are, and which of them begin a block */
static void gcn_find_labels(gcn_cfg_work_t* work) {
    uint32_t pc = 0;
    size_t i;

    gcn_add_label(work, 0);
    for (i = 0; i < work->num_insts; i++) {
        const gcn_inst_t* inst = &work->insts[i];
        const uint32_t next = pc + inst->length;

        work->pc[i] = pc;
        if (inst->category == GCN_CATEGORY_FLOW_CONTROL) {
            switch (gcn_flow_of(inst)) {
            case GCN_FLOW_BRANCH:
                gcn_add_label(work, gcn_branch_target(work, i));
                gcn_add_label(work, next);
                break;
            case GCN_FLOW_CONDITIONAL: {
                const uint32_t target = gcn_branch_target(work, i);
                if (target != next) {
                    gcn_add_label(work, target);
                    gcn_add_label(work, next);
                }
                break;
            }
            case GCN_FLOW_END:
                gcn_add_label(work, next);
                break;
            default:
                break;
            }
        }
        work->num_scopes += (size_t)gcn_opens_scope(inst);
        pc = next;
    }
    work->pc[work->num_insts] = pc;
}

static gcn_block_t* gcn_new_block(gcn_cfg_t* cfg, uint32_t begin_index, uint32_t end_index) {
    gcn_block_t* block = &cfg->blocks[cfg->num_used++];

    memset(block, 0, sizeof(*block));
    block->begin_index = begin_index;
    block->end_index = end_index;
    cfg->num_blocks++;
    return block;
}

/* A block from each label to the next. What comes after the last one is not reached. */
static void gcn_make_blocks(gcn_cfg_work_t* work) {
    gcn_block_t* last = NULL;
    uint32_t start_index = 0;
    uint32_t start = 0;
    uint32_t index = 0;
    size_t word;

    for (word = 1; word <= work->num_words; word++) {
        gcn_block_t* block;

        if (!work->label[word]) {
            continue;
        }
        /* The first instruction there; the next one if the label is inside of one */
        while (index < work->num_insts && work->pc[index] < word * 4) {
            index++;
        }
        block = gcn_new_block(work->cfg, start_index, index - 1);
        block->begin = start;
        block->end = (uint32_t)word * 4;
        block->cond = GCN_COND_TRUE;
        if (last) {
            last->next = block;
        } else {
            work->cfg->first = block;
        }
        last = block;
        work->label[start / 4] = (uint32_t)(block - work->cfg->blocks) + 2;
        start = block->end;
        start_index = index;
    }
}

static gcn_block_t* gcn_block_at(const gcn_cfg_work_t* work, uint32_t address) {
    const uint32_t word = address / 4;
    const uint32_t label = word <= work->num_words ? work->label[word] : 0;

    if (label < 2) {
        c_assert_fail(__FILE__, __LINE__, "gcn_block_at", "branch to where no block is");
        return work->cfg->first;
    }
    return &work->cfg->blocks[label - 2];
}

static void gcn_link_blocks(gcn_cfg_work_t* work) {
    gcn_block_t* block;

    for (block = work->cfg->first; block; block = block->next) {
        const gcn_inst_t* inst = &work->insts[block->end_index];
        const int flow = gcn_flow_of(inst);
        uint32_t target = block->end;

        if (flow == GCN_FLOW_END) {
            block->exits = 1;
            continue;
        }
        if (flow == GCN_FLOW_BRANCH) {
            target = gcn_branch_target(work, block->end_index);
        } else if (flow == GCN_FLOW_CONDITIONAL) {
            target = gcn_branch_target(work, block->end_index);
            if (target != block->end) {
                block->cond = GCN_COND_SCC0 + (uint32_t)inst->opcode - GCN_S_CBRANCH_SCC0;
                block->branch_false = gcn_block_at(work, block->end);
            }
        }
        block->branch_true = gcn_block_at(work, target);
    }
}

/* Cuts the instructions of @block that EXEC masks, among those from @open + 1 to before
 * @close, into a block of their own, gone to if EXEC lets any thread through. The new blocks
 * come right after it. 0 if EXEC masks none of them. */
static int gcn_split_scope(gcn_cfg_work_t* work, gcn_block_t* block, uint32_t open,
                           uint32_t close) {
    const uint32_t old_end_index = block->end_index;
    gcn_block_t* inner;
    uint32_t first = open + 1;
    uint32_t last = close;

    while (first < close && gcn_ignores_exec(&work->insts[first])) {
        first++;
    }
    if (first >= close) {
        return 0;
    }
    do {
        last--;
    } while (gcn_ignores_exec(&work->insts[last]));

    inner = gcn_new_block(work->cfg, first, last);
    inner->begin = work->pc[first];
    inner->end = work->pc[last];
    inner->cond = GCN_COND_TRUE;
    inner->next = block->next;
    block->next = inner;

    if (last != old_end_index) {
        /* The rest of the block, where both the scope and what goes past it come out */
        gcn_block_t* rest = gcn_new_block(work->cfg, last + 1, old_end_index);
        rest->begin = work->pc[last + 1];
        rest->end = block->end;
        rest->cond = block->cond;
        rest->exits = block->exits;
        rest->branch_true = block->branch_true;
        rest->branch_false = block->branch_false;
        rest->next = inner->next;
        inner->next = rest;
        inner->branch_true = rest;
        block->branch_false = rest;
    } else {
        /* The scope ends the block: it goes where the block went */
        C_ASSERT(block->cond == GCN_COND_TRUE && block->branch_true, "gcn_split_scope");
        inner->branch_true = block->branch_true;
        block->branch_false = block->branch_true;
    }
    block->end = work->pc[first - 1];
    block->end_index = first - 1;
    block->cond = GCN_COND_EXECNZ;
    block->exits = 0;
    block->branch_true = inner;
    return 1;
}

static void gcn_split_scopes(gcn_cfg_work_t* work) {
    const uint32_t none = 0xFFFFFFFFu;
    gcn_block_t* block;

    /* The blocks a split makes come next, and are looked through in their turn */
    for (block = work->cfg->first; block; block = block->next) {
        uint32_t open = none;
        uint32_t index;

        for (index = block->begin_index; index <= block->end_index; index++) {
            const gcn_inst_t* inst = &work->insts[index];

            if (open != none) {
                const int closes = gcn_closes_scope(inst);
                if (closes || index == block->end_index) {
                    if (gcn_split_scope(work, block, open, index + !closes)) {
                        break;
                    }
                    open = none;
                }
            }
            if (gcn_opens_scope(inst)) {
                open = index;
            }
        }
    }
}

/* Leaves only the blocks the shader's start leads to. One that has predecessors can be out of
 * reach all the same, behind others that are or in a loop of such blocks: the passes after
 * this follow predecessors back, and would go round that loop for ever. */
static void gcn_remove_unreachable(gcn_cfg_t* cfg) {
    gcn_block_t* to_visit = cfg->first; /* linked by their labels, not in use yet */
    gcn_block_t* block;

    for (block = cfg->first; block; block = block->next) {
        block->num_predecessors = 0;
    }
    if (cfg->first) {
        cfg->first->num_predecessors = 1; /* the start of the shader */
    }
    while (to_visit) {
        gcn_block_t* branches[2];
        int i;

        branches[0] = to_visit->branch_true;
        branches[1] = to_visit->branch_false;
        block = to_visit;
        to_visit = (gcn_block_t*)block->label;
        block->label = NULL;
        for (i = 0; i < 2; i++) {
            if (branches[i] && branches[i]->num_predecessors++ == 0) {
                branches[i]->label = to_visit;
                to_visit = branches[i];
            }
        }
    }
    for (block = cfg->first; block && block->next;) {
        if (block->next->num_predecessors == 0) {
            c_log(C_LOG_RENDER_RECOMPILER, C_LOG_LEVEL_WARNING, "gcn_remove_unreachable",
                  "Removing unreachable block begin=0x%x", (unsigned)block->next->begin);
            block->next = block->next->next;
            cfg->num_blocks--;
        } else {
            block = block->next;
        }
    }
}

int gcn_cfg_build(gcn_cfg_t* cfg, const gcn_inst_t* insts, size_t num_insts, size_t num_words) {
    const size_t words_wanted = num_words + num_insts + 2;
    size_t blocks_wanted;
    gcn_cfg_work_t work;

    cfg->first = NULL;
    cfg->num_blocks = 0;
    cfg->num_used = 0;
    if (words_wanted > cfg->words_capacity) {
        const size_t capacity = words_wanted + words_wanted / 2;
        free(cfg->words);
        cfg->words = (uint32_t*)malloc(capacity * sizeof(*cfg->words));
        cfg->words_capacity = cfg->words ? capacity : 0;
        if (!cfg->words) {
            return 0;
        }
    }
    memset(&work, 0, sizeof(work));
    work.cfg = cfg;
    work.insts = insts;
    work.num_insts = num_insts;
    work.num_words = num_words;
    work.label = cfg->words;
    work.pc = cfg->words + num_words + 1;
    memset(work.label, 0, (num_words + 1) * sizeof(*work.label));
    gcn_find_labels(&work);

    /* A split makes two blocks at most and leaves the instruction that opened its scope
     * behind in the first part, which is not split again: all the blocks fit from the start,
     * so none ever moves */
    blocks_wanted = work.num_labels + work.num_scopes * 2;
    if (blocks_wanted > cfg->blocks_capacity) {
        const size_t capacity = blocks_wanted + blocks_wanted / 2;
        free(cfg->blocks);
        cfg->blocks = (gcn_block_t*)malloc(capacity * sizeof(*cfg->blocks));
        cfg->blocks_capacity = cfg->blocks ? capacity : 0;
        if (!cfg->blocks) {
            return 0;
        }
    }
    gcn_make_blocks(&work);
    gcn_link_blocks(&work);
    gcn_split_scopes(&work);
    gcn_remove_unreachable(cfg);
    return 1;
}

void gcn_cfg_free(gcn_cfg_t* cfg) {
    free(cfg->blocks);
    free(cfg->words);
    memset(cfg, 0, sizeof(*cfg));
}
