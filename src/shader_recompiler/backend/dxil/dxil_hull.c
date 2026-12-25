/* SPDX-FileCopyrightText: Copyright 2026 parallel-ps4 contributors
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "shader_recompiler/backend/dxil/dxil_hull.h"

#include <string.h>

#include "shader_recompiler/backend/dxil/dxil_ir_opcodes.h"

/* How deep a program's branches and loops may lie in each other */
#define HULL_DEPTH 64u

#define HULL_NONE 0xffffffffu

/* What is known of a value in one of the runs */
typedef struct hull_known {
    uint32_t value;
    uint32_t is_known;
} hull_known_t;

enum hull_block_state {
    HULL_BLOCK_NOT_YET = 0,
    HULL_BLOCK_RUN = 1, /* or it may be */
    HULL_BLOCK_SKIPPED = 2
};

/* A block, as one run goes through the program */
typedef struct hull_block {
    uint32_t state;    /* enum hull_block_state */
    uint32_t not_from; /* the block before a branch always taken, which does not lead here */
} hull_block_t;

typedef struct hull_scratch {
    hull_known_t* known;  /* one an instruction */
    hull_block_t* blocks; /* one a block */
    uint32_t* opened_by;  /* the node that opened the IF or LOOP a node closes or leaves */
} hull_scratch_t;

size_t dxil_hull_scratch_size(const dxil_ir_program_t* program) {
    return (size_t)program->inst_count * sizeof(hull_known_t) +
           (size_t)program->block_count * sizeof(hull_block_t) +
           (size_t)program->node_count * sizeof(uint32_t);
}

static void hull_scratch_parts(const dxil_ir_program_t* program, void* scratch,
                               hull_scratch_t* parts) {
    parts->known = (hull_known_t*)scratch;
    parts->blocks = (hull_block_t*)(parts->known + program->inst_count);
    parts->opened_by = (uint32_t*)(parts->blocks + program->block_count);
}

/* --- What each function takes --- */

/* The functions an instruction is for whatever becomes of its value */
static unsigned hull_purpose(uint32_t opcode) {
    switch (opcode) {
    case DXIL_IR_OP_SetTcsGenericAttribute:
    case DXIL_IR_OP_StoreBufferU8:
    case DXIL_IR_OP_StoreBufferU16:
    case DXIL_IR_OP_StoreBufferU32:
    case DXIL_IR_OP_StoreBufferU32x2:
    case DXIL_IR_OP_StoreBufferU32x3:
    case DXIL_IR_OP_StoreBufferU32x4:
    case DXIL_IR_OP_StoreBufferU64:
    case DXIL_IR_OP_StoreBufferF32:
    case DXIL_IR_OP_StoreBufferF32x2:
    case DXIL_IR_OP_StoreBufferF32x3:
    case DXIL_IR_OP_StoreBufferF32x4:
    case DXIL_IR_OP_ImageWrite:
        /* What is written to memory is written once: with the points */
        return DXIL_HULL_POINT;
    case DXIL_IR_OP_SetPatch:
        return DXIL_HULL_PATCH;
    default:
        return 0;
    }
}

/* The node each node closes or leaves. 0 if they do not lie in each other as they should. */
static int hull_match(const dxil_ir_program_t* program, uint32_t* opened_by) {
    uint32_t open[HULL_DEPTH];
    unsigned depth = 0;
    uint32_t n;
    for (n = 0; n < program->node_count; n++) {
        const dxil_ir_node_t* const node = &program->nodes[n];
        unsigned i;
        opened_by[n] = HULL_NONE;
        switch (node->type) {
        case DXIL_IR_NODE_IF:
        case DXIL_IR_NODE_LOOP:
            if (depth == HULL_DEPTH) {
                return 0;
            }
            open[depth++] = n;
            break;
        case DXIL_IR_NODE_END_IF:
        case DXIL_IR_NODE_REPEAT:
            if (depth == 0 ||
                program->nodes[open[depth - 1]].type != (uint32_t)(node->type == DXIL_IR_NODE_END_IF
                                                                       ? DXIL_IR_NODE_IF
                                                                       : DXIL_IR_NODE_LOOP)) {
                return 0;
            }
            opened_by[n] = open[--depth];
            break;
        case DXIL_IR_NODE_BREAK:
            for (i = depth; i != 0 && opened_by[n] == HULL_NONE; i--) {
                const dxil_ir_node_t* const outer = &program->nodes[open[i - 1]];
                if (outer->type == DXIL_IR_NODE_LOOP && outer->merge == node->merge) {
                    opened_by[n] = open[i - 1];
                }
            }
            if (opened_by[n] == HULL_NONE) {
                return 0;
            }
            break;
        default:
            break;
        }
    }
    return depth == 0;
}

/* @functions take a value as well. Whether that is news. */
static int hull_take(const dxil_ir_value_t* value, uint8_t* insts, unsigned functions) {
    if (value->type != DXIL_IR_TYPE_OPAQUE || (insts[value->payload] & functions) == functions) {
        return 0;
    }
    insts[value->payload] |= (uint8_t)functions;
    return 1;
}

static int hull_take_operands(const dxil_ir_program_t* program, uint32_t index, uint8_t* insts) {
    const dxil_ir_inst_t* const inst = &program->insts[index];
    int news = 0;
    uint32_t i;
    for (i = 0; i < inst->arg_count && insts[index] != 0; i++) {
        news |= hull_take(&program->args[inst->first_arg + i], insts, insts[index]);
    }
    return news;
}

/* The functions that take anything in a block; only of its phis if @phis */
static unsigned hull_block_uses(const dxil_ir_program_t* program, uint32_t block,
                                const uint8_t* insts, int phis) {
    const dxil_ir_block_t* const of = &program->blocks[block];
    unsigned functions = 0;
    uint32_t i;
    for (i = 0; i < of->inst_count; i++) {
        if (!phis || program->insts[of->first_inst + i].opcode == DXIL_IR_OP_Phi) {
            functions |= insts[of->first_inst + i];
        }
    }
    return functions;
}

/* One way back through the nodes: what lies in a branch or loop, or in the choice after it, takes
 * the branch's condition. Whether anything is taken that was not. */
static int hull_take_conditions(const dxil_ir_program_t* program, uint8_t* insts, uint8_t* nodes,
                                const uint32_t* opened_by) {
    unsigned inside[HULL_DEPTH + 1];
    unsigned depth = 0;
    int news = 0;
    uint32_t n;
    inside[0] = 0;
    for (n = program->node_count; n-- != 0;) {
        const dxil_ir_node_t* const node = &program->nodes[n];
        unsigned functions = 0;
        switch (node->type) {
        case DXIL_IR_NODE_BLOCK:
            functions = hull_block_uses(program, node->block, insts, 0);
            break;
        case DXIL_IR_NODE_RETURN:
        case DXIL_IR_NODE_UNREACHABLE:
            /* What follows is not run */
            functions = depth != 0 ? DXIL_HULL_POINT | DXIL_HULL_PATCH : 0u;
            break;
        case DXIL_IR_NODE_END_IF:
        case DXIL_IR_NODE_REPEAT:
            inside[++depth] = hull_block_uses(program, node->merge, insts, 1) | nodes[opened_by[n]];
            if (node->type == DXIL_IR_NODE_REPEAT) {
                functions = nodes[opened_by[n]];
            }
            break;
        case DXIL_IR_NODE_BREAK:
            functions = nodes[opened_by[n]];
            break;
        case DXIL_IR_NODE_IF:
        case DXIL_IR_NODE_LOOP:
            functions = inside[depth--];
            break;
        default:
            break;
        }
        inside[depth] |= functions;
        if (node->type != DXIL_IR_NODE_BLOCK && (nodes[n] | functions) != nodes[n]) {
            nodes[n] |= (uint8_t)functions;
            news = 1;
        }
        if (nodes[n] != 0) {
            news |= hull_take(&node->condition, insts, nodes[n]);
        }
    }
    return news;
}

int dxil_hull_split(const dxil_ir_program_t* program, uint8_t* insts, uint8_t* nodes,
                    void* scratch) {
    hull_scratch_t parts;
    int news = 1;
    uint32_t i;
    hull_scratch_parts(program, scratch, &parts);
    if (!hull_match(program, parts.opened_by)) {
        return 0;
    }
    memset(nodes, 0, program->node_count);
    for (i = 0; i < program->inst_count; i++) {
        insts[i] = (uint8_t)hull_purpose(program->insts[i].opcode);
    }
    /* A value is mostly made before it is used, so one way back takes nearly all; the values
     * loops hand round take another */
    while (news) {
        news = hull_take_conditions(program, insts, nodes, parts.opened_by);
        for (i = program->inst_count; i-- != 0;) {
            news |= hull_take_operands(program, i, insts);
        }
    }
    return 1;
}

/* --- Which runs write for the patch --- */

static hull_known_t hull_value(const dxil_ir_value_t* value, const hull_known_t* known) {
    hull_known_t result;
    result.value = (uint32_t)value->payload;
    result.is_known = value->type == DXIL_IR_TYPE_U32 || value->type == DXIL_IR_TYPE_U1;
    return value->type == DXIL_IR_TYPE_OPAQUE ? known[value->payload] : result;
}

/* A value known whatever way led to its block: from every block that may have, the same */
static hull_known_t hull_phi(const dxil_ir_program_t* program, const dxil_ir_inst_t* inst,
                             uint32_t block, const hull_known_t* known,
                             const hull_block_t* blocks) {
    const dxil_ir_value_t* const args = program->args + inst->first_arg;
    hull_known_t result;
    int any = 0;
    uint32_t i;
    result.value = 0;
    result.is_known = 0;
    for (i = 0; i + 1 < inst->arg_count; i += 2) {
        const uint32_t from = (uint32_t)args[i].payload;
        hull_known_t given;
        if (blocks[from].state == HULL_BLOCK_SKIPPED || blocks[block].not_from == from) {
            continue;
        }
        given = hull_value(&args[i + 1], known);
        if (blocks[from].state == HULL_BLOCK_NOT_YET || !given.is_known ||
            (any && given.value != result.value)) {
            result.is_known = 0;
            return result;
        }
        result = given;
        any = 1;
    }
    return result;
}

/* The number instruction @index gives in the run that is point @thread */
static hull_known_t hull_known_of(const dxil_ir_program_t* program, uint32_t index, uint32_t block,
                                  uint32_t thread, const hull_known_t* known,
                                  const hull_block_t* blocks) {
    const dxil_ir_inst_t* const inst = &program->insts[index];
    const dxil_ir_value_t* const args = program->args + inst->first_arg;
    hull_known_t x[3];
    hull_known_t result;
    uint32_t a;
    uint32_t b;
    uint32_t c;
    unsigned i;
    result.value = 0;
    result.is_known = 0;
    if (inst->opcode == DXIL_IR_OP_Phi) {
        return hull_phi(program, inst, block, known, blocks);
    }
    if (inst->opcode == DXIL_IR_OP_GetAttributeU32) {
        if (inst->arg_count != 0 && args[0].payload == DXIL_IR_ATTRIBUTE_INVOCATION_ID) {
            result.value = thread;
            result.is_known = 1;
        } else if (inst->arg_count != 0 &&
                   args[0].payload == DXIL_IR_ATTRIBUTE_PACKED_HULL_INVOCATION) {
            result.value = program->tess_one_thread ? 0 : thread << 8;
            result.is_known = 1;
        }
        return result;
    }
    if (inst->arg_count == 0 || inst->arg_count > 3) {
        return result;
    }
    for (i = 0; i < 3; i++) {
        x[i].value = 0;
        x[i].is_known = 1;
        if (i < inst->arg_count) {
            x[i] = hull_value(&args[i], known);
        }
    }
    a = x[0].value;
    b = x[1].value;
    c = x[2].value;
    switch (inst->opcode) {
    /* One side can be enough */
    case DXIL_IR_OP_LogicalAnd:
    case DXIL_IR_OP_BitwiseAnd32:
        result.value = a & b;
        result.is_known = (x[0].is_known && x[1].is_known) || (x[0].is_known && a == 0) ||
                          (x[1].is_known && b == 0);
        if (!result.is_known || !x[0].is_known || !x[1].is_known) {
            result.value = 0;
        }
        return result;
    case DXIL_IR_OP_LogicalOr:
        result.value = 1;
        if (x[0].is_known && x[1].is_known) {
            result.value = a | b;
        }
        result.is_known = (x[0].is_known && x[1].is_known) || (x[0].is_known && a != 0) ||
                          (x[1].is_known && b != 0);
        return result;
    case DXIL_IR_OP_SelectU1:
    case DXIL_IR_OP_SelectU32:
        return x[0].is_known ? x[a != 0 ? 1 : 2] : result;
    default:
        break;
    }
    if (!x[0].is_known || !x[1].is_known || !x[2].is_known) {
        return result;
    }
    result.is_known = 1;
    switch (inst->opcode) {
    case DXIL_IR_OP_ConditionRef:
        result.value = a;
        break;
    case DXIL_IR_OP_LogicalNot:
        result.value = a == 0;
        break;
    case DXIL_IR_OP_LogicalXor:
    case DXIL_IR_OP_BitwiseXor32:
        result.value = a ^ b;
        break;
    case DXIL_IR_OP_BitwiseOr32:
        result.value = a | b;
        break;
    case DXIL_IR_OP_BitwiseNot32:
        result.value = ~a;
        break;
    case DXIL_IR_OP_IAdd32:
        result.value = a + b;
        break;
    case DXIL_IR_OP_ISub32:
        result.value = a - b;
        break;
    case DXIL_IR_OP_IMul32:
        result.value = a * b;
        break;
    case DXIL_IR_OP_ShiftLeftLogical32:
        result.value = a << (b & 31u);
        break;
    case DXIL_IR_OP_ShiftRightLogical32:
        result.value = a >> (b & 31u);
        break;
    case DXIL_IR_OP_BitFieldUExtract:
        result.is_known = b < 32 && c < 32;
        result.value = result.is_known ? a >> b & (((uint32_t)1 << c) - 1u) : 0;
        break;
    case DXIL_IR_OP_IEqual32:
        result.value = a == b;
        break;
    case DXIL_IR_OP_INotEqual32:
        result.value = a != b;
        break;
    case DXIL_IR_OP_ULessThan32:
        result.value = a < b;
        break;
    case DXIL_IR_OP_ULessThanEqual32:
        result.value = a <= b;
        break;
    case DXIL_IR_OP_UGreaterThan32:
        result.value = a > b;
        break;
    case DXIL_IR_OP_UGreaterThanEqual32:
        result.value = a >= b;
        break;
    case DXIL_IR_OP_SLessThan32:
        result.value = (int32_t)a < (int32_t)b;
        break;
    case DXIL_IR_OP_SLessThanEqual32:
        result.value = (int32_t)a <= (int32_t)b;
        break;
    case DXIL_IR_OP_SGreaterThan32:
        result.value = (int32_t)a > (int32_t)b;
        break;
    case DXIL_IR_OP_SGreaterThanEqual32:
        result.value = (int32_t)a >= (int32_t)b;
        break;
    default:
        result.is_known = 0;
        break;
    }
    return result;
}

/* Goes through the program once as one of the runs. Whether it may write for the patch. */
static int hull_writes(const dxil_ir_program_t* program, const uint8_t* insts, uint32_t thread,
                       const hull_scratch_t* parts) {
    uint32_t last = HULL_NONE; /* the block before */
    unsigned skipped = 0;      /* how many branches not taken this lies in */
    uint32_t n;
    uint32_t i;
    for (i = 0; i < program->block_count; i++) {
        parts->blocks[i].state = HULL_BLOCK_NOT_YET;
        parts->blocks[i].not_from = HULL_NONE;
    }
    for (n = 0; n < program->node_count; n++) {
        const dxil_ir_node_t* const node = &program->nodes[n];
        if (node->type == DXIL_IR_NODE_IF) {
            const hull_known_t condition = hull_value(&node->condition, parts->known);
            if (skipped != 0 || (condition.is_known && condition.value == 0)) {
                skipped++;
            } else if (condition.is_known) {
                parts->blocks[node->merge].not_from = last;
            }
        } else if (node->type == DXIL_IR_NODE_END_IF) {
            skipped -= skipped != 0;
        } else if (node->type == DXIL_IR_NODE_BLOCK) {
            const dxil_ir_block_t* const block = &program->blocks[node->block];
            parts->blocks[node->block].state = skipped ? HULL_BLOCK_SKIPPED : HULL_BLOCK_RUN;
            last = node->block;
            for (i = block->first_inst; !skipped && i < block->first_inst + block->inst_count;
                 i++) {
                if (program->insts[i].opcode == DXIL_IR_OP_SetPatch) {
                    return 1;
                }
                parts->known[i].is_known = 0;
                if (insts[i] & DXIL_HULL_PATCH) {
                    parts->known[i] =
                        hull_known_of(program, i, node->block, thread, parts->known, parts->blocks);
                }
            }
        }
    }
    return 0;
}

uint32_t dxil_hull_writers(const dxil_ir_program_t* program, const uint8_t* insts, uint32_t threads,
                           void* scratch) {
    hull_scratch_t parts;
    uint32_t writers = 0;
    uint32_t thread;
    hull_scratch_parts(program, scratch, &parts);
    for (thread = 0; thread < threads && thread < DXIL_HULL_POINTS_MAX; thread++) {
        if (hull_writes(program, insts, thread, &parts)) {
            writers |= (uint32_t)1 << thread;
        }
    }
    return writers;
}
