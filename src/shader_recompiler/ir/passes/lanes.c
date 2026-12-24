/* SPDX-FileCopyrightText: Copyright 2025 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* ir_eliminate_lane_reads, ir_insert_shared_barriers and ir_lower_waves */

#include <string.h>

#include "common/c_bridge.h"
#include "shader_recompiler/backend/dxil/dxil_ir.h"
#include "shader_recompiler/backend/dxil/dxil_ir_opcodes.h"
#include "shader_recompiler/ir/passes/lower.h"
#include "shader_recompiler/ir/passes/ssa.h"

static int is_constant(const ir_arg_t* arg) {
    return arg->value_type != IR_VALUE_INST;
}

/* A read of a lane that is known */
static int is_lane_read(const ir_inst_t* inst) {
    return inst->op == DXIL_IR_OP_ReadLane && is_constant(&inst->args[1]);
}

/* --- Reads of lanes written before --- */

/* What is in lane @lane of @value, when that is a constant or was written there; otherwise what
 * the register was before the other lanes of it were. @is_found: which of the two. */
static ir_value_t find_in_lane(ir_value_t value, uint32_t lane, int* is_found) {
    const ir_inst_t* inst = ir_value_inst(value);

    while (inst && inst->op == DXIL_IR_OP_WriteLane && is_constant(&inst->args[2])) {
        if ((uint32_t)inst->args[2].value_bits == lane) {
            *is_found = 1;
            return ir_arg_value(inst, 1);
        }
        value = ir_arg_value(inst, 0);
        inst = ir_value_inst(value);
    }
    /* The result of a read is the same in every lane */
    *is_found = !inst || inst->op == DXIL_IR_OP_ReadLane || inst->op == DXIL_IR_OP_UndefU32;
    return value;
}

/* The phis that lane @lane of @phi comes through, @phi the first, on the list. Returns 0 if
 * some of it comes from what is no write to the lane. */
static int gather_lane_phis(ir_inst_pool_t* pool, ir_scratch_list_t* phis, ir_inst_t* phi,
                            uint32_t lane) {
    const uint32_t gathered = ir_inst_pool_new_mark(pool);
    uint32_t i;
    uint32_t k;

    phis->item_count = 0;
    phi->mark = gathered;
    ir_scratch_push(pool, phis, phi);
    for (i = 0; i < phis->item_count; i++) {
        const ir_inst_t* const from = (const ir_inst_t*)phis->items[i];

        for (k = 0; k < from->num_args; k++) {
            int is_found;
            ir_inst_t* const inst =
                ir_value_inst(find_in_lane(ir_arg_value(from, k), lane, &is_found));

            if (is_found) {
                continue;
            }
            if (inst->op != DXIL_IR_OP_Phi) {
                return 0;
            }
            if (inst->mark != gathered) {
                inst->mark = gathered;
                ir_scratch_push(pool, phis, inst);
            }
        }
    }
    return 1;
}

/* A phi of the lane alone for each of the phis, before it. Returns the first's. All of them go
 * on @made. */
static ir_inst_t* make_lane_phis(ir_inst_pool_t* pool, const ir_scratch_list_t* phis,
                                 ir_scratch_list_t* made, uint32_t lane) {
    const uint32_t first = made->item_count;
    uint32_t i;
    uint32_t k;

    for (i = 0; i < phis->item_count; i++) {
        ir_inst_t* const phi = (ir_inst_t*)phis->items[i];
        ir_inst_t* const lane_phi =
            ir_block_insert((ir_block_t*)phi->parent, &phi->hook, DXIL_IR_OP_Phi, 0);

        lane_phi->flags = IR_VALUE_U32;
        phi->scc_index = first + i;
        ir_scratch_push(pool, made, lane_phi);
    }
    for (i = 0; i < phis->item_count; i++) {
        const ir_inst_t* const phi = (const ir_inst_t*)phis->items[i];
        ir_inst_t* const lane_phi = (ir_inst_t*)made->items[first + i];

        ir_inst_reserve_args(lane_phi, phi->num_args);
        for (k = 0; k < phi->num_args; k++) {
            int is_found;
            ir_value_t value = find_in_lane(ir_arg_value(phi, k), lane, &is_found);

            if (!is_found) {
                value = ir_value_of((const ir_inst_t*)made->items[ir_value_inst(value)->scc_index]);
            }
            ir_inst_add_phi_arg(lane_phi, ir_inst_phi_blocks(phi)[k], value.value_type,
                                value.value_bits);
        }
    }
    return (ir_inst_t*)made->items[first];
}

void ir_eliminate_lane_reads(ir_block_t* const* blocks, uint32_t count) {
    ir_scratch_list_t phis;
    ir_scratch_list_t changed;
    ir_inst_pool_t* pool;
    list_hook_t* hook;
    uint32_t i;

    if (!count) {
        return;
    }
    pool = blocks[0]->pool;
    memset(&phis, 0, sizeof(phis));
    memset(&changed, 0, sizeof(changed));
    for (i = 0; i < count; i++) {
        list_for_each(hook, &blocks[i]->inst_list) {
            ir_inst_t* const inst = ir_inst_of(hook);
            const ir_arg_t* use;
            ir_value_t value;
            uint32_t lane;
            int is_found;

            if (!is_lane_read(inst)) {
                continue;
            }
            lane = (uint32_t)inst->args[1].value_bits;
            value = find_in_lane(ir_arg_value(inst, 0), lane, &is_found);
            if (!is_found) {
                ir_inst_t* const phi = ir_value_inst(value);

                if (phi->op != DXIL_IR_OP_Phi || !gather_lane_phis(pool, &phis, phi, lane)) {
                    continue;
                }
                value = ir_value_of(make_lane_phis(pool, &phis, &changed, lane));
            }
            for (use = inst->uses; use; use = use->next_use) {
                if (ir_arg_user(use)->op == DXIL_IR_OP_Phi) {
                    ir_scratch_push(pool, &changed, ir_arg_user(use));
                }
            }
            ir_inst_replace_with_value(inst, value);
        }
    }
    ir_drop_trivial_phis(pool, &changed);
    ir_scratch_reset(pool);
}

/* --- What is the same in a whole workgroup --- */

/* Whether the instruction's result can differ between the threads of a workgroup whatever its
 * operands are */
static int is_per_lane(const ir_inst_t* inst) {
    const uint32_t op = inst->op;

    /* What an atomic returns differs from one thread to the next */
    if ((op >= DXIL_IR_OP_SharedAtomicIAdd32 && op <= DXIL_IR_OP_SharedAtomicCmpSwap64) ||
        (op >= DXIL_IR_OP_BufferAtomicIAdd32 && op <= DXIL_IR_OP_BufferAtomicFCmpSwap32) ||
        (op >= DXIL_IR_OP_ImageAtomicIAdd32 && op <= DXIL_IR_OP_ImageAtomicCmpSwap32)) {
        return 1;
    }
    switch (op) {
    case DXIL_IR_OP_LaneId:
    case DXIL_IR_OP_MaskedBitCount32:
    case DXIL_IR_OP_WriteLane:
    case DXIL_IR_OP_InverseBallot:
    /* A host subgroup's own: a workgroup of a wave of 64 is two subgroups of 32 there, and a
     * ballot of the same condition differs between the two. (A lane read, a shuffle or an any
     * of a value the same everywhere is that value: the search goes on to the value.) */
    case DXIL_IR_OP_Ballot:
    /* Each host subgroup appends, or consumes, for itself */
    case DXIL_IR_OP_DataAppend:
    case DXIL_IR_OP_DataConsume:
        return 1;
    case DXIL_IR_OP_GetAttributeU32:
        return inst->args[0].value_bits == DXIL_IR_ATTRIBUTE_LOCAL_INVOCATION_ID ||
               inst->args[0].value_bits == DXIL_IR_ATTRIBUTE_LOCAL_INVOCATION_INDEX ||
               inst->args[0].value_bits == DXIL_IR_ATTRIBUTE_GLOBAL_INVOCATION_ID;
    default:
        return 0;
    }
}

/* A read of a known lane, or a ballot whose mask is taken apart: ir_lower_waves passes these
 * through shared memory, so the whole wave gets the same */
static int is_passed_on(const ir_inst_t* inst) {
    const ir_arg_t* use;

    if (inst->op != DXIL_IR_OP_Ballot) {
        return is_lane_read(inst);
    }
    for (use = inst->uses; use; use = use->next_use) {
        if (ir_arg_user(use)->op == DXIL_IR_OP_UnpackUint2x32) {
            return 1;
        }
    }
    return 0;
}

typedef struct lanes_search {
    ir_inst_pool_t* pool;
    ir_scratch_list_t to_visit;
    ir_scratch_list_t scopes;
    /* The mark (ir_block_t's visit_mark) of the blocks that all threads go through together, and
     * whether the search ends at what is passed on in them */
    uint32_t uniform_mark;
    int ends_at_passed_on;
    int ends_at_lane_reads;     /* alone */
    const uint32_t* group_size; /* a way of one thread has the same number in all; or NULL */
} lanes_search_t;

static void begin_search(lanes_search_t* search, ir_inst_pool_t* pool) {
    memset(search, 0, sizeof(*search));
    search->pool = pool;
    search->uniform_mark = ir_inst_pool_new_mark(pool);
}

static int is_end(const lanes_search_t* search, const ir_inst_t* inst) {
    return ((search->ends_at_passed_on && is_passed_on(inst)) ||
            (search->ends_at_lane_reads && is_lane_read(inst))) &&
           ((const ir_block_t*)inst->parent)->visit_mark == search->uniform_mark;
}

/* Whether a branch on the condition can go different ways in one workgroup */
static int is_divergent(lanes_search_t* search, const ir_value_t* cond) {
    const uint32_t visited = ir_inst_pool_new_mark(search->pool);
    ir_inst_t* inst = ir_value_inst(*cond);
    uint32_t i;

    if (!inst) {
        return 0;
    }
    search->to_visit.item_count = 0;
    inst->mark = visited;
    ir_scratch_push(search->pool, &search->to_visit, inst);
    while (search->to_visit.item_count) {
        inst = (ir_inst_t*)ir_scratch_pop(&search->to_visit);
        if (is_end(search, inst)) {
            continue;
        }
        if (search->group_size && inst->op == DXIL_IR_OP_GetAttributeU32 &&
            inst->args[0].value_bits == DXIL_IR_ATTRIBUTE_LOCAL_INVOCATION_ID) {
            if (search->group_size[inst->args[1].value_bits] > 1) {
                return 1;
            }
        } else if (is_per_lane(inst)) {
            return 1;
        }
        for (i = 0; i < inst->num_args; i++) {
            ir_inst_t* const operand = ir_arg_inst(&inst->args[i]);

            if (operand && operand->mark != visited) {
                operand->mark = visited;
                ir_scratch_push(search->pool, &search->to_visit, operand);
            }
        }
    }
    return 0;
}

/* Marks the blocks that all threads of a workgroup go through together, and once: those in no
 * loop, and behind no branch that can go different ways. Returns how many were not marked
 * before. A structure that does not end what it begins has none. */
static uint32_t mark_uniform_blocks(lanes_search_t* search, const ir_syntax_node_t* nodes,
                                    uint32_t count) {
    ir_scratch_list_t* const scopes = &search->scopes; /* where each ends, and if it diverges */
    uint32_t loop_depth = 0;
    uint32_t divergence = 0;
    uint32_t added = 0;
    uint32_t i;

    scopes->item_count = 0;
    for (i = 0; i < count; i++) {
        const ir_syntax_node_t* const node = &nodes[i];

        switch (node->type) {
        case DXIL_IR_NODE_IF: {
            const int diverges = is_divergent(search, &node->data.if_node.cond);

            divergence += diverges ? 1u : 0u;
            ir_scratch_push(search->pool, scopes, node->data.if_node.merge);
            ir_scratch_push(search->pool, scopes, diverges ? search : NULL);
            break;
        }
        case DXIL_IR_NODE_LOOP:
            loop_depth++;
            ir_scratch_push(search->pool, scopes, node->data.loop.merge);
            ir_scratch_push(search->pool, scopes, NULL);
            break;
        case DXIL_IR_NODE_END_IF:
        case DXIL_IR_NODE_REPEAT: {
            const int is_loop = node->type == DXIL_IR_NODE_REPEAT;
            const ir_block_t* const merge =
                is_loop ? node->data.repeat.merge : node->data.end_if.merge;

            if (scopes->item_count < 2 || scopes->items[scopes->item_count - 2] != merge) {
                search->uniform_mark = ir_inst_pool_new_mark(search->pool);
                return 0;
            }
            divergence -= ir_scratch_pop(scopes) ? 1u : 0u;
            loop_depth -= is_loop ? 1u : 0u;
            scopes->item_count--;
            break;
        }
        case DXIL_IR_NODE_BLOCK:
            if (!divergence && !loop_depth &&
                node->data.block->visit_mark != search->uniform_mark) {
                node->data.block->visit_mark = search->uniform_mark;
                added++;
            }
            break;
        default:
            break;
        }
    }
    if (scopes->item_count) {
        search->uniform_mark = ir_inst_pool_new_mark(search->pool);
        return 0;
    }
    return added;
}

/* --- Barriers --- */

static int is_shared_load(uint32_t op) {
    return op == DXIL_IR_OP_LoadSharedU16 || op == DXIL_IR_OP_LoadSharedU32 ||
           op == DXIL_IR_OP_LoadSharedU64;
}

static int is_shared_write(const ir_inst_t* inst) {
    if (inst->op >= DXIL_IR_OP_SharedAtomicIAdd32 && inst->op <= DXIL_IR_OP_SharedAtomicCmpSwap64) {
        /* The flag: of the data store of the whole GPU */
        return !(inst->flags & 0xFF);
    }
    return inst->op == DXIL_IR_OP_WriteSharedU16 || inst->op == DXIL_IR_OP_WriteSharedU32 ||
           inst->op == DXIL_IR_OP_WriteSharedU64;
}

/* A barrier wherever the block goes over from writing shared memory to reading it, or back, and
 * one before its end if it did either */
static void insert_barriers(ir_block_t* block, uint32_t barrier_op) {
    enum { NEITHER, READ, WROTE } last = NEITHER;
    list_hook_t* hook;

    list_for_each(hook, &block->inst_list) {
        const ir_inst_t* const inst = ir_inst_of(hook);

        if (is_shared_load(inst->op)) {
            if (last == WROTE) {
                ir_block_insert(block, hook, barrier_op, 0);
            }
            last = READ;
        } else if (is_shared_write(inst)) {
            if (last == READ) {
                ir_block_insert(block, hook, barrier_op, 0);
            }
            last = WROTE;
        }
    }
    if (last != NEITHER) {
        ir_block_insert(block, block->inst_list.prev, barrier_op, 0);
    }
}

static void insert_barrier_first(ir_block_t* block) {
    ir_block_insert(block, ir_block_after_phis(block), DXIL_IR_OP_Barrier, 0);
}

/* Whether the threads can leave the loop that begins at @nodes in different rounds. In such a
 * loop a barrier would wait for threads that are gone. */
static int is_divergent_loop(lanes_search_t* search, const ir_syntax_node_t* nodes,
                             uint32_t count) {
    const ir_block_t* const merge = nodes[0].data.loop.merge;
    uint32_t i;

    for (i = 1; i < count; i++) {
        if (nodes[i].type == DXIL_IR_NODE_BREAK && nodes[i].data.break_node.merge == merge &&
            is_divergent(search, &nodes[i].data.break_node.cond)) {
            return 1;
        }
        if (nodes[i].type == DXIL_IR_NODE_REPEAT && nodes[i].data.repeat.merge == merge) {
            return is_divergent(search, &nodes[i].data.repeat.cond);
        }
    }
    return 0;
}

void ir_insert_shared_barriers(const ir_syntax_node_t* nodes, uint32_t count,
                               const uint32_t* group_size, int is_one_wave) {
    lanes_search_t search;
    ir_scratch_list_t scopes;
    ir_inst_pool_t* pool = NULL;
    uint32_t divergence = 0;
    uint32_t i;

    for (i = 0; i < count; i++) {
        if (nodes[i].type == DXIL_IR_NODE_BLOCK) {
            pool = nodes[i].data.block->pool;
            if (!is_one_wave) {
                insert_barriers(nodes[i].data.block, DXIL_IR_OP_SubgroupBarrier);
            }
        }
    }
    if (!pool || !is_one_wave) {
        return;
    }
    begin_search(&search, pool);
    mark_uniform_blocks(&search, nodes, count);
    /* What a whole wave was brought down to, like a tile's nearest and farthest depth, is the
     * same in every thread though what went into it is not */
    search.ends_at_lane_reads = 1;
    search.group_size = group_size;
    memset(&scopes, 0, sizeof(scopes));
    for (i = 0; i < count; i++) {
        const ir_syntax_node_t* const node = &nodes[i];
        int diverges;

        switch (node->type) {
        case DXIL_IR_NODE_IF:
            diverges = is_divergent(&search, &node->data.if_node.cond);
            if (diverges && divergence++ == 0) {
                insert_barrier_first(node->data.if_node.merge);
            }
            ir_scratch_push(pool, &scopes, diverges ? &search : NULL);
            break;
        case DXIL_IR_NODE_LOOP:
            diverges = is_divergent_loop(&search, node, count - i);
            divergence += diverges ? 1u : 0u;
            ir_scratch_push(pool, &scopes, diverges ? &search : NULL);
            break;
        case DXIL_IR_NODE_END_IF:
        case DXIL_IR_NODE_REPEAT:
            if (scopes.item_count && ir_scratch_pop(&scopes) && --divergence == 0 &&
                node->type == DXIL_IR_NODE_REPEAT) {
                insert_barrier_first(node->data.repeat.merge);
            }
            break;
        case DXIL_IR_NODE_BLOCK:
            if (!divergence) {
                insert_barriers(node->data.block, DXIL_IR_OP_Barrier);
            }
            break;
        default:
            break;
        }
    }
    ir_scratch_reset(pool);
}

/* --- Waves of 64 on subgroups of 32 --- */

static const ir_inst_t* skip_bit_casts(const ir_arg_t* arg) {
    const ir_inst_t* inst = ir_arg_inst(arg);

    while (inst && (inst->op == DXIL_IR_OP_BitCastU32F32 || inst->op == DXIL_IR_OP_BitCastF32U32)) {
        inst = ir_arg_inst(&inst->args[0]);
    }
    return inst;
}

/* The value that changes nothing in the step of a reduction that made @arg, when that is
 * op(x, ShuffleXor(x, k)). Returns 0 if it is no such step. */
static int reduction_identity(const ir_arg_t* arg, uint32_t* identity) {
    const ir_inst_t* const step = skip_bit_casts(arg);
    int is_step = 0;
    uint32_t i;

    if (!step || step->num_args != 2) {
        return 0;
    }
    for (i = 0; i < 2; i++) {
        const ir_inst_t* const shuffle = skip_bit_casts(&step->args[i]);
        const ir_inst_t* const other = skip_bit_casts(&step->args[1 - i]);

        is_step |= shuffle && other && shuffle->op == DXIL_IR_OP_ShuffleXor &&
                   skip_bit_casts(&shuffle->args[0]) == other;
    }
    if (!is_step) {
        return 0;
    }
    switch (step->op) {
    case DXIL_IR_OP_FPMin32:
        *identity = 0x7F800000u; /* infinity */
        return 1;
    case DXIL_IR_OP_FPMax32:
        *identity = 0xFF800000u;
        return 1;
    case DXIL_IR_OP_FPMul32:
        *identity = 0x3F800000u;
        return 1;
    case DXIL_IR_OP_UMin32:
    case DXIL_IR_OP_BitwiseAnd32:
        *identity = 0xFFFFFFFFu;
        return 1;
    case DXIL_IR_OP_SMin32:
        *identity = 0x7FFFFFFFu;
        return 1;
    case DXIL_IR_OP_SMax32:
        *identity = 0x80000000u;
        return 1;
    case DXIL_IR_OP_IMul32:
        *identity = 1;
        return 1;
    case DXIL_IR_OP_FPAdd32:
    case DXIL_IR_OP_IAdd32:
    case DXIL_IR_OP_UMax32:
    case DXIL_IR_OP_BitwiseOr32:
    case DXIL_IR_OP_BitwiseXor32:
        *identity = 0;
        return 1;
    default:
        return 0;
    }
}

/* The whole workgroup fits in one host subgroup, but the game's code was written for a wave of
 * 64 whose upper half is idle. A read of a lane in that half, like the "readlane 32" that joins
 * the two halves of a reduction, reaches past the host's subgroup, and its result is undefined.
 * When what is read is a step of a reduction, the missing half gives the value that changes
 * nothing: the lower half in its place would count the lower lanes twice. Other reads are
 * folded onto it, so that they are valid. */
static void lower_idle_half(ir_block_t* const* blocks, uint32_t count, uint32_t host_lanes) {
    list_hook_t* hook;
    uint32_t i;

    for (i = 0; i < count; i++) {
        list_for_each(hook, &blocks[i]->inst_list) {
            ir_inst_t* const inst = ir_inst_of(hook);
            uint32_t identity;

            if (!is_lane_read(inst) || inst->args[1].value_bits < host_lanes) {
                continue;
            }
            if (reduction_identity(&inst->args[0], &identity)) {
                ir_inst_replace_with(inst, IR_VALUE_U32, identity);
            } else {
                ir_inst_set_arg(inst, 1, IR_VALUE_U32, inst->args[1].value_bits % host_lanes);
            }
        }
    }
}

/* The ballot whose mask a count of the lanes below is of, or NULL */
static const ir_inst_t* ballot_of_count(const ir_inst_t* count_inst) {
    const ir_inst_t* inst = ir_arg_inst(&count_inst->args[0]);

    if (!inst || inst->op != DXIL_IR_OP_CompositeExtractU32x2) {
        return NULL;
    }
    inst = ir_arg_inst(&inst->args[0]);
    if (!inst || inst->op != DXIL_IR_OP_UnpackUint2x32) {
        return NULL;
    }
    inst = ir_arg_inst(&inst->args[0]);
    return inst && inst->op == DXIL_IR_OP_Ballot ? inst : NULL;
}

static ir_value_t half_of(ir_place_t place, ir_value_t pair, uint32_t half) {
    return ir_make_2(place, DXIL_IR_OP_CompositeExtractU32x2,
                     ir_make_1(place, DXIL_IR_OP_UnpackUint2x32, pair), ir_value_u32(half));
}

/* Each of a wave's two subgroups puts a word at its place in shared memory, a pair for each
 * wave from @scratch_base on. Returns where the wave's pair is. */
static ir_value_t exchange(ir_place_t place, ir_value_t subgroup, ir_value_t word,
                           uint32_t scratch_base) {
    const ir_value_t offset =
        ir_make_2(place, DXIL_IR_OP_IAdd32, ir_value_u32(scratch_base),
                  ir_make_2(place, DXIL_IR_OP_ShiftLeftLogical32, subgroup, ir_value_u32(2)));

    ir_make_2(place, DXIL_IR_OP_WriteSharedU32, offset, word);
    ir_make_0(place, DXIL_IR_OP_Barrier);
    return ir_make_2(place, DXIL_IR_OP_BitwiseAnd32, offset, ir_value_u32(~(uint32_t)7));
}

static ir_value_t load_half_of_wave(ir_place_t place, ir_value_t pair, uint32_t half) {
    return ir_make_1(place, DXIL_IR_OP_LoadSharedU32,
                     ir_make_2(place, DXIL_IR_OP_IAdd32, pair, ir_value_u32(half * 4)));
}

static void lower_wave_op(ir_inst_t* inst, uint32_t scratch_base) {
    const ir_place_t place = ir_place_before(inst);
    const ir_value_t thread =
        ir_make_attribute_u32(place, DXIL_IR_ATTRIBUTE_LOCAL_INVOCATION_INDEX, 0);
    ir_value_t subgroup;
    ir_value_t result;
    ir_value_t pair;

    if (inst->op == DXIL_IR_OP_MaskedBitCount32) {
        const ir_value_t lane =
            ir_make_2(place, DXIL_IR_OP_BitwiseAnd32, thread, ir_value_u32(IR_WAVE_LANES - 1));
        const ir_value_t own_bit =
            ir_make_2(place, DXIL_IR_OP_ShiftLeftLogical64, ir_value_u64(1), lane);
        const ir_value_t lanes_below =
            half_of(place, ir_make_2(place, DXIL_IR_OP_ISub64, own_bit, ir_value_u64(1)),
                    inst->args[2].value_bits ? 1u : 0u);
        const ir_value_t masked =
            ir_make_2(place, DXIL_IR_OP_BitwiseAnd32, ir_arg_value(inst, 0), lanes_below);

        ir_inst_replace_with_value(inst, ir_make_2(place, DXIL_IR_OP_IAdd32,
                                                   ir_make_1(place, DXIL_IR_OP_BitCount32, masked),
                                                   ir_arg_value(inst, 1)));
        return;
    }
    subgroup = ir_make_2(place, DXIL_IR_OP_ShiftRightLogical32, thread, ir_value_u32(5));
    if (inst->op == DXIL_IR_OP_Ballot) {
        ir_value_t high;

        result = ir_make_1(place, DXIL_IR_OP_Ballot, ir_arg_value(inst, 0));
        pair = exchange(place, subgroup, half_of(place, result, 0), scratch_base);
        result = load_half_of_wave(place, pair, 0);
        high = load_half_of_wave(place, pair, 1);
        result = ir_make_2(place, DXIL_IR_OP_CompositeConstructU32x2, result, high);
        result = ir_make_1(place, DXIL_IR_OP_PackUint2x32, result);
    } else {
        const uint32_t lane = (uint32_t)inst->args[1].value_bits;

        result =
            ir_make_2(place, DXIL_IR_OP_ReadLane, ir_arg_value(inst, 0), ir_value_u32(lane & 31));
        pair = exchange(place, subgroup, result, scratch_base);
        result = load_half_of_wave(place, pair, lane >> 5 & 1);
    }
    /* The next exchange writes there again */
    ir_make_0(place, DXIL_IR_OP_Barrier);
    ir_inst_replace_with_value(inst, result);
}

uint32_t ir_lower_waves(ir_block_t* const* blocks, uint32_t count, const ir_syntax_node_t* nodes,
                        uint32_t node_count, const ir_wave_info_t* info) {
    const uint32_t scratch_base = (info->shared_memory_size + 7) & ~(uint32_t)7;
    lanes_search_t search;
    ir_scratch_list_t found;
    ir_inst_pool_t* pool;
    list_hook_t* hook;
    uint32_t left_out = 0;
    uint32_t wave_count;
    uint32_t i;

    if (!count) {
        return 0;
    }
    if (info->thread_count <= info->host_lanes) {
        lower_idle_half(blocks, count, info->host_lanes);
        return 0;
    }
    pool = blocks[0]->pool;
    begin_search(&search, pool);
    memset(&found, 0, sizeof(found));
    /* In a workgroup of one wave a branch on what is passed on goes the same way in every
     * thread, so what is behind such a branch can be passed on too, and so on */
    search.ends_at_passed_on = info->thread_count <= IR_WAVE_LANES;
    while (mark_uniform_blocks(&search, nodes, node_count) && search.ends_at_passed_on) {
    }
    for (i = 0; i < count; i++) {
        const int is_uniform = blocks[i]->visit_mark == search.uniform_mark;

        list_for_each(hook, &blocks[i]->inst_list) {
            ir_inst_t* const inst = ir_inst_of(hook);

            if (is_passed_on(inst)) {
                if (is_uniform) {
                    ir_scratch_push(pool, &found, inst);
                } else {
                    left_out++;
                }
            } else if (inst->op == DXIL_IR_OP_MaskedBitCount32) {
                const ir_inst_t* const ballot = ballot_of_count(inst);

                if (!ballot ||
                    ((const ir_block_t*)ballot->parent)->visit_mark == search.uniform_mark) {
                    ir_scratch_push(pool, &found, inst);
                }
            }
        }
    }
    if (left_out) {
        c_log(C_LOG_RENDER_RECOMPILER, C_LOG_LEVEL_WARNING, "ir_lower_waves",
              "%u operations across a wave are where not all threads come", (unsigned)left_out);
    }
    for (i = 0; i < found.item_count; i++) {
        lower_wave_op((ir_inst_t*)found.items[i], scratch_base);
    }
    i = found.item_count;
    ir_scratch_reset(pool);
    wave_count = (info->thread_count + IR_WAVE_LANES - 1) / IR_WAVE_LANES;
    return i ? scratch_base + wave_count * 8 - info->shared_memory_size : 0;
}
