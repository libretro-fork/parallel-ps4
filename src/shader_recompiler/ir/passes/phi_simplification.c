/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* ir_simplify_phis works as follows:
 * - All the program's phis are gathered, and Tarjan's algorithm finds the rings among them:
 *   phis that need each other, or one alone.
 * - Each ring is looked at. If all it takes from outside comes from one operation of one
 *   operand, the operation is moved to the ring's users. That can make it possible for other
 *   rings, those that take from the ring: they are looked at again.
 * - The rings are put in groups by a hash of their shape: as many phis, in the same blocks,
 *   taking from each other in the same places.
 * - Those of a group are compared, now with what they take from outside. One like another is
 *   replaced by it. That can make rings alike in the groups that use it, which are compared
 *   again. */

#include <string.h>

#include "shader_recompiler/backend/dxil/dxil_ir_opcodes.h"
#include "shader_recompiler/ir/passes/ssa.h"

#define PHI_NONE 0xFFFFFFFFu

typedef struct phi_ring {
    uint32_t first_member; /* its phis' place in phi_rings_t's members */
    uint32_t member_count;
    uint32_t group;
    uint32_t next_in_group; /* PHI_NONE after the last */
    uint32_t is_queued;
    uint32_t is_gone;
} phi_ring_t;

typedef struct phi_group {
    uint64_t shape_hash;
    uint32_t first_ring;
    uint32_t last_ring;
    uint32_t next_of_slot; /* in the hash table */
    uint32_t is_queued;
} phi_group_t;

typedef struct phi_rings {
    ir_inst_pool_t* pool;
    ir_scratch_list_t phis; /* a phi's scc_index is its place here, and in the arrays below */
    uint32_t* ring_of;
    uint32_t* place_of; /* in its ring */
    ir_inst_t** members;
    phi_ring_t* rings;
    uint32_t ring_count;
    phi_group_t* groups;
    uint32_t group_count;
    uint32_t* worklist; /* rings, then groups: each is in it once at most */
    uint32_t work_count;
} phi_rings_t;

/* What all of a ring's operands from outside are made by */
typedef struct phi_source {
    uint32_t op;
    uint32_t component; /* an extract's */
} phi_source_t;

static int is_extract(uint32_t op) {
    return op == DXIL_IR_OP_CompositeExtractU32x2 || op == DXIL_IR_OP_CompositeExtractU32x3 ||
           op == DXIL_IR_OP_CompositeExtractU32x4;
}

/* The phi's number; PHI_NONE for another instruction, or a phi that is not known */
static uint32_t phi_number(const phi_rings_t* rings, const ir_inst_t* inst) {
    if (!inst || inst->op != DXIL_IR_OP_Phi || inst->scc_index >= rings->phis.item_count ||
        rings->phis.items[inst->scc_index] != inst) {
        return PHI_NONE;
    }
    return inst->scc_index;
}

static uint32_t ring_of(const phi_rings_t* rings, const ir_inst_t* inst) {
    const uint32_t number = phi_number(rings, inst);
    return number == PHI_NONE ? PHI_NONE : rings->ring_of[number];
}

static void gather_phi(phi_rings_t* rings, ir_inst_t* phi) {
    phi->scc_index = rings->phis.item_count;
    ir_scratch_push(rings->pool, &rings->phis, phi);
}

static void gather_phis(phi_rings_t* rings, ir_block_t* const* blocks, uint32_t count) {
    uint32_t i;
    uint32_t k;

    for (i = 0; i < count; i++) {
        list_hook_t* const root = &blocks[i]->inst_list;
        list_hook_t* hook;

        for (hook = root->next; hook != root && ir_inst_of(hook)->op == DXIL_IR_OP_Phi;
             hook = hook->next) {
            gather_phi(rings, ir_inst_of(hook));
        }
    }
    /* Those that only others lead to */
    for (i = 0; i < rings->phis.item_count; i++) {
        const ir_inst_t* const phi = (const ir_inst_t*)rings->phis.items[i];

        for (k = 0; k < phi->num_args; k++) {
            ir_inst_t* const operand = ir_arg_inst(&phi->args[k]);

            if (operand && operand->op == DXIL_IR_OP_Phi &&
                phi_number(rings, operand) == PHI_NONE) {
                gather_phi(rings, operand);
            }
        }
    }
}

/* A phi on the way the search has come */
typedef struct phi_visit {
    uint32_t number;
    uint32_t next_arg;
} phi_visit_t;

static void find_rings(phi_rings_t* rings) {
    const uint32_t count = rings->phis.item_count;
    const size_t numbers = count * sizeof(uint32_t);
    ir_inst_pool_t* const pool = rings->pool;
    uint32_t* const order = (uint32_t*)ir_scratch_take(pool, numbers);
    uint32_t* const lowest = (uint32_t*)ir_scratch_take(pool, numbers);
    uint32_t* const stack = (uint32_t*)ir_scratch_take(pool, numbers);
    phi_visit_t* const way = (phi_visit_t*)ir_scratch_take(pool, count * sizeof(phi_visit_t));
    uint32_t stacked = 0;
    uint32_t visited = 0;
    uint32_t member_count = 0;
    uint32_t root;

    memset(order, 0xFF, numbers);
    memset(rings->ring_of, 0xFF, numbers); /* PHI_NONE: on the stack still, once visited */
    for (root = 0; root < count; root++) {
        uint32_t depth = 0;

        if (order[root] != PHI_NONE) {
            continue;
        }
        way[depth].number = root;
        way[depth++].next_arg = 0;
        while (depth) {
            phi_visit_t* const visit = &way[depth - 1];
            const uint32_t number = visit->number;
            const ir_inst_t* const phi = (const ir_inst_t*)rings->phis.items[number];
            uint32_t deeper = PHI_NONE;

            if (visit->next_arg == 0 && order[number] == PHI_NONE) {
                order[number] = visited;
                lowest[number] = visited++;
                stack[stacked++] = number;
            }
            while (visit->next_arg < phi->num_args && deeper == PHI_NONE) {
                const uint32_t operand =
                    phi_number(rings, ir_arg_inst(&phi->args[visit->next_arg++]));

                if (operand == PHI_NONE) {
                    continue;
                }
                if (order[operand] == PHI_NONE) {
                    deeper = operand;
                } else if (rings->ring_of[operand] == PHI_NONE && order[operand] < lowest[number]) {
                    lowest[number] = order[operand];
                }
            }
            if (deeper != PHI_NONE) {
                way[depth].number = deeper;
                way[depth++].next_arg = 0;
                continue;
            }
            if (lowest[number] == order[number]) {
                phi_ring_t* const ring = &rings->rings[rings->ring_count];
                uint32_t member;

                memset(ring, 0, sizeof(*ring));
                ring->first_member = member_count;
                do {
                    member = stack[--stacked];
                    rings->ring_of[member] = rings->ring_count;
                    rings->place_of[member] = ring->member_count++;
                    rings->members[member_count++] = (ir_inst_t*)rings->phis.items[member];
                } while (member != number);
                rings->ring_count++;
            }
            if (--depth && lowest[number] < lowest[way[depth - 1].number]) {
                lowest[way[depth - 1].number] = lowest[number];
            }
        }
    }
}

/* Whether an operation of one operand gives the same behind the phi as before it. Not where it
 * reads or changes what others may in between, asks other lanes, of which not the same run
 * there, or takes a register, a constant or the like that a phi cannot be. */
static int is_movable(uint32_t op) {
    switch (op) {
    case DXIL_IR_OP_LoadSharedU16:
    case DXIL_IR_OP_LoadSharedU32:
    case DXIL_IR_OP_LoadSharedU64:
    case DXIL_IR_OP_ReadFirstLane:
    case DXIL_IR_OP_GroupAny:
    case DXIL_IR_OP_InverseBallot:
    case DXIL_IR_OP_GetGotoVariable:
    case DXIL_IR_OP_GetPcLo:
        return 0;
    default:
        break;
    }
    /* A constant's type, that is a value's */
    return ir_op_first_operand_type(op) >= IR_VALUE_U1 && !ir_op_has_side_effects(op);
}

/* Whether all the ring takes from outside is the same operation of something */
static int has_common_source(const phi_rings_t* rings, uint32_t ring_number, phi_source_t* source) {
    const phi_ring_t* const ring = &rings->rings[ring_number];
    uint32_t i;
    uint32_t k;

    source->op = DXIL_IR_OP_Void;
    source->component = 0;
    for (i = 0; i < ring->member_count; i++) {
        const ir_inst_t* const phi = rings->members[ring->first_member + i];

        for (k = 0; k < phi->num_args; k++) {
            const ir_inst_t* const operand = ir_arg_inst(&phi->args[k]);

            if (!operand) {
                return 0;
            }
            if (operand->op == DXIL_IR_OP_Phi) {
                if (ring_of(rings, operand) != ring_number) {
                    return 0;
                }
                continue;
            }
            if (source->op == DXIL_IR_OP_Void) {
                source->op = operand->op;
                if (is_extract(operand->op)) {
                    source->component = (uint32_t)operand->args[1].value_bits;
                } else if (operand->num_args != 1 || !is_movable(operand->op)) {
                    return 0;
                }
            } else if (operand->op != source->op ||
                       (is_extract(operand->op) &&
                        (uint32_t)operand->args[1].value_bits != source->component)) {
                return 0;
            }
        }
    }
    return source->op != DXIL_IR_OP_Void;
}

static void queue_ring(phi_rings_t* rings, uint32_t ring_number) {
    if (!rings->rings[ring_number].is_queued) {
        rings->rings[ring_number].is_queued = 1;
        rings->worklist[rings->work_count++] = ring_number;
    }
}

/* Queues the rings that take from the ring */
static void queue_users(phi_rings_t* rings, uint32_t ring_number) {
    const phi_ring_t* const ring = &rings->rings[ring_number];
    uint32_t i;

    for (i = 0; i < ring->member_count; i++) {
        const ir_arg_t* use = rings->members[ring->first_member + i]->uses;

        for (; use; use = use->next_use) {
            const uint32_t user = ring_of(rings, ir_arg_user(use));

            if (user != PHI_NONE && user != ring_number) {
                queue_ring(rings, user);
            }
        }
    }
}

/* The operation is taken off what the ring takes, and done to what others take from it */
static void move_source(phi_rings_t* rings, uint32_t ring_number, const phi_source_t* source) {
    const phi_ring_t* const ring = &rings->rings[ring_number];
    const uint32_t value_type = ir_op_first_operand_type(source->op);
    uint32_t i;
    uint32_t k;

    for (i = 0; i < ring->member_count; i++) {
        ir_inst_t* const phi = rings->members[ring->first_member + i];
        ir_inst_t* moved = NULL;
        ir_arg_t* use;

        for (k = 0; k < phi->num_args; k++) {
            const ir_inst_t* const operand = ir_arg_inst(&phi->args[k]);

            if (operand->op != DXIL_IR_OP_Phi) {
                ir_inst_set_arg(phi, k, operand->args[0].value_type, operand->args[0].value_bits);
            }
        }
        phi->reg_tag[0] = IR_REG_NONE;
        phi->reg_tag[1] = 0;
        phi->reg_tag[2] = 0;
        phi->flags = value_type;
        use = phi->uses;
        while (use) {
            ir_arg_t* const changed = use;

            /* On to the next one first: this one may go */
            use = use->next_use;
            if (ring_of(rings, ir_arg_user(changed)) == ring_number) {
                continue;
            }
            if (!moved) {
                ir_block_t* const block = (ir_block_t*)phi->parent;
                const uint32_t with_component = (uint32_t)is_extract(source->op);

                moved = ir_block_insert(block, ir_block_after_phis(block), source->op,
                                        1 + with_component);
                if (with_component) {
                    ir_arg_init(&moved->args[1], IR_VALUE_U32, source->component);
                }
            }
            ir_arg_drop(changed);
            ir_arg_init(changed, IR_VALUE_INST, (uint64_t)(uintptr_t)moved);
        }
        if (moved) {
            ir_arg_init(&moved->args[0], IR_VALUE_INST, (uint64_t)(uintptr_t)phi);
        }
    }
}

static void move_common_sources(phi_rings_t* rings) {
    uint32_t i;

    for (i = 0; i < rings->ring_count; i++) {
        queue_ring(rings, i);
    }
    while (rings->work_count) {
        const uint32_t ring_number = rings->worklist[--rings->work_count];
        phi_source_t source;

        rings->rings[ring_number].is_queued = 0;
        if (!has_common_source(rings, ring_number, &source)) {
            continue;
        }
        queue_users(rings, ring_number);
        do {
            move_source(rings, ring_number, &source);
        } while (has_common_source(rings, ring_number, &source));
    }
}

static uint64_t mix(uint64_t hash, uint64_t value) {
    hash = (hash ^ value) * (((uint64_t)0x9E3779B9u << 32) | 0x7F4A7C15u);
    return hash ^ hash >> 32;
}

static uint64_t shape_of(const phi_rings_t* rings, uint32_t ring_number) {
    const phi_ring_t* const ring = &rings->rings[ring_number];
    uint64_t hash = ring->member_count;
    uint32_t i;
    uint32_t k;

    for (i = 0; i < ring->member_count; i++) {
        const ir_inst_t* const phi = rings->members[ring->first_member + i];

        hash = mix(hash, (uint64_t)(uintptr_t)phi->parent);
        for (k = 0; k < phi->num_args; k++) {
            const ir_arg_t* const arg = &phi->args[k];

            if (arg->value_type != IR_VALUE_INST) {
                hash = mix(mix(hash, arg->value_type), arg->value_bits);
            } else if (ring_of(rings, ir_arg_inst(arg)) == ring_number) {
                hash = mix(hash, 2 + rings->place_of[ir_arg_inst(arg)->scc_index]);
            } else {
                hash = mix(hash, 1);
            }
        }
    }
    return hash;
}

static int are_equal(const phi_rings_t* rings, uint32_t number_a, uint32_t number_b) {
    const phi_ring_t* const ring_a = &rings->rings[number_a];
    const phi_ring_t* const ring_b = &rings->rings[number_b];
    uint32_t i;
    uint32_t k;

    if (ring_a->member_count != ring_b->member_count) {
        return 0;
    }
    for (i = 0; i < ring_a->member_count; i++) {
        const ir_inst_t* const phi_a = rings->members[ring_a->first_member + i];
        const ir_inst_t* const phi_b = rings->members[ring_b->first_member + i];

        if (phi_a->parent != phi_b->parent || phi_a->num_args != phi_b->num_args) {
            return 0;
        }
        for (k = 0; k < phi_a->num_args; k++) {
            const ir_arg_t* const a = &phi_a->args[k];
            const ir_arg_t* const b = &phi_b->args[k];
            const ir_inst_t* const inst_a = ir_arg_inst(a);
            const ir_inst_t* const inst_b = ir_arg_inst(b);

            if (a->value_type == b->value_type && a->value_bits == b->value_bits &&
                ring_of(rings, inst_a) != number_a && ring_of(rings, inst_a) != number_b) {
                continue;
            }
            /* Else each has to be the same one of its own ring */
            if (ring_of(rings, inst_a) != number_a || ring_of(rings, inst_b) != number_b ||
                rings->place_of[inst_a->scc_index] != rings->place_of[inst_b->scc_index] ||
                (uint32_t)inst_a->flags != (uint32_t)inst_b->flags) {
                return 0;
            }
        }
    }
    return 1;
}

static void queue_group(phi_rings_t* rings, uint32_t group_number) {
    if (!rings->groups[group_number].is_queued) {
        rings->groups[group_number].is_queued = 1;
        rings->worklist[rings->work_count++] = group_number;
    }
}

/* Uses of @removed's phis become uses of @ring's. What of them a block then has twice is
 * dropped. */
static void replace_ring(phi_rings_t* rings, uint32_t ring_number, uint32_t removed) {
    const phi_ring_t* const ring = &rings->rings[ring_number];
    ir_scratch_list_t blocks;
    uint32_t i;
    uint32_t k;

    memset(&blocks, 0, sizeof(blocks));
    for (i = 0; i < ring->member_count; i++) {
        ir_inst_t* const old_phi = rings->members[rings->rings[removed].first_member + i];
        ir_inst_t* const new_phi = rings->members[ring->first_member + i];
        const uint32_t changed = ir_inst_pool_new_mark(rings->pool);
        ir_arg_t* use = old_phi->uses;

        blocks.item_count = 0;
        while (use) {
            ir_arg_t* const moved = use;
            const ir_inst_t* const user = ir_arg_user(use);
            const uint32_t user_ring = ring_of(rings, user);
            ir_block_t* const block = (ir_block_t*)user->parent;

            use = use->next_use;
            if (user_ring == removed) {
                continue;
            }
            if (user_ring != PHI_NONE) {
                queue_group(rings, rings->rings[user_ring].group);
            }
            ir_arg_drop(moved);
            ir_arg_init(moved, IR_VALUE_INST, (uint64_t)(uintptr_t)new_phi);
            if (block->visit_mark != changed) {
                block->visit_mark = changed;
                ir_scratch_push(rings->pool, &blocks, block);
            }
        }
        for (k = 0; k < blocks.item_count; k++) {
            ir_eliminate_common_in_block((ir_block_t*)blocks.items[k]);
        }
    }
    rings->rings[removed].is_gone = 1;
}

static void group_rings(phi_rings_t* rings) {
    uint32_t slot_count = 16;
    uint32_t* slots; /* the first group of each, and one */
    uint32_t i;

    while (slot_count < rings->ring_count * 2) {
        slot_count *= 2;
    }
    slots = (uint32_t*)ir_scratch_take_zeroed(rings->pool, slot_count * sizeof(uint32_t));
    for (i = 0; i < rings->ring_count; i++) {
        phi_ring_t* const ring = &rings->rings[i];
        const uint64_t shape_hash = shape_of(rings, i);
        uint32_t* const slot = &slots[shape_hash & (slot_count - 1)];
        uint32_t group_number = *slot;

        while (group_number && rings->groups[group_number - 1].shape_hash != shape_hash) {
            group_number = rings->groups[group_number - 1].next_of_slot;
        }
        ring->next_in_group = PHI_NONE;
        if (group_number) {
            phi_group_t* const group = &rings->groups[group_number - 1];

            rings->rings[group->last_ring].next_in_group = i;
            group->last_ring = i;
            ring->group = group_number - 1;
        } else {
            phi_group_t* const group = &rings->groups[rings->group_count];

            group->shape_hash = shape_hash;
            group->first_ring = i;
            group->last_ring = i;
            group->next_of_slot = *slot;
            group->is_queued = 0;
            ring->group = rings->group_count++;
            *slot = rings->group_count;
        }
    }
}

static void merge_equal_rings(phi_rings_t* rings) {
    uint32_t i;

    group_rings(rings);
    for (i = 0; i < rings->ring_count; i++) {
        const uint32_t group_number = rings->rings[i].group;

        if (rings->groups[group_number].first_ring != rings->groups[group_number].last_ring) {
            queue_group(rings, group_number);
        }
    }
    while (rings->work_count) {
        phi_group_t* const group = &rings->groups[rings->worklist[--rings->work_count]];
        uint32_t k;

        group->is_queued = 0;
        for (i = group->first_ring; i != PHI_NONE; i = rings->rings[i].next_in_group) {
            if (rings->rings[i].is_gone) {
                continue;
            }
            for (k = rings->rings[i].next_in_group; k != PHI_NONE;
                 k = rings->rings[k].next_in_group) {
                if (!rings->rings[k].is_gone && are_equal(rings, i, k)) {
                    replace_ring(rings, i, k);
                }
            }
        }
    }
}

void ir_simplify_phis(ir_block_t* const* blocks, uint32_t count) {
    phi_rings_t rings;
    ir_inst_pool_t* pool;
    uint32_t phi_count;

    if (!count) {
        return;
    }
    pool = blocks[0]->pool;
    memset(&rings, 0, sizeof(rings));
    rings.pool = pool;
    gather_phis(&rings, blocks, count);
    phi_count = rings.phis.item_count;
    if (phi_count) {
        /* There are no more rings than phis, and no more groups than rings */
        rings.ring_of = (uint32_t*)ir_scratch_take(pool, phi_count * sizeof(uint32_t));
        rings.place_of = (uint32_t*)ir_scratch_take(pool, phi_count * sizeof(uint32_t));
        rings.members = (ir_inst_t**)ir_scratch_take(pool, phi_count * sizeof(ir_inst_t*));
        rings.rings = (phi_ring_t*)ir_scratch_take(pool, phi_count * sizeof(phi_ring_t));
        rings.groups = (phi_group_t*)ir_scratch_take(pool, phi_count * sizeof(phi_group_t));
        rings.worklist = (uint32_t*)ir_scratch_take(pool, phi_count * sizeof(uint32_t));
        find_rings(&rings);
        move_common_sources(&rings);
        merge_equal_rings(&rings);
    }
    ir_scratch_reset(pool);
}
