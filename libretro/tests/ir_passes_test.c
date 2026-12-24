/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The recompiler's passes around values made once (ssa.h).
 *
 * Made-up programs, of blocks that lead anywhere and of instructions that go through a few
 * registers, are run by this file's own interpreter before the passes and after each of them:
 * along the same way, what they write out has to be the same. What nothing was written to reads
 * as 0 here. The dominators are held against their definition: without the one block, the other
 * cannot be reached. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common/c_bridge.h"
#include "shader_recompiler/backend/dxil/dxil_ir_opcodes.h"
#include "shader_recompiler/ir/passes/ssa.h"

#define BLOCKS_MAX 80
#define VALUES_MAX 60000
#define REGISTERS_MAX 20000
#define STEPS 200
#define OUTPUTS_MAX 4000
#define LANE 5
#define PROGRAMS 4000

static ir_inst_pool_t pool;
static ir_block_t block_storage[BLOCKS_MAX];
static ir_block_t* all_blocks[BLOCKS_MAX];
static uint32_t block_total;
static uint64_t values[VALUES_MAX];
static uint64_t scalar_registers[8];
static uint64_t scc;
static uint64_t virtual_registers[REGISTERS_MAX];
static uint64_t outputs[OUTPUTS_MAX];
static uint64_t wanted[OUTPUTS_MAX];
static uint32_t random_state = 1;
static int failures;

void c_unreachable(const char* file, int line, const char* func, const char* msg) {
    printf("ir_passes_test: %s:%d: %s: %s\n", file, line, func, msg);
    exit(1);
}

static uint32_t next_random(void) {
    random_state ^= random_state << 13;
    random_state ^= random_state >> 17;
    random_state ^= random_state << 5;
    return random_state >> 4;
}

static void fail(const char* what, uint32_t program) {
    if (failures++ < 10) {
        printf("ir_passes_test: %s (program %lu)\n", what, (unsigned long)program);
    }
}

/* --- Programs --- */

/* Registers of the programs: scalar ones, and virtual ones of floats and of masks */
#define SCALARS 5
#define FLOATS 2
#define MASKS 3

static uint64_t virtual_register(uint32_t number, uint32_t type) {
    return (uint64_t)type << 32 | number;
}

static ir_inst_t* emit(ir_block_t* block, uint32_t op, uint32_t num_args) {
    return ir_block_insert(block, &block->inst_list, op, num_args);
}

static void use(ir_inst_t* inst, uint32_t index, const ir_inst_t* operand) {
    ir_arg_init(&inst->args[index], IR_VALUE_INST, (uint64_t)(uintptr_t)operand);
}

static ir_inst_t* emit_1(ir_block_t* block, uint32_t op, const ir_inst_t* a) {
    ir_inst_t* const inst = emit(block, op, 1);
    use(inst, 0, a);
    return inst;
}

static ir_inst_t* emit_2(ir_block_t* block, uint32_t op, const ir_inst_t* a, const ir_inst_t* b) {
    ir_inst_t* const inst = emit(block, op, 2);
    use(inst, 0, a);
    use(inst, 1, b);
    return inst;
}

static ir_inst_t* get_scalar(ir_block_t* block) {
    ir_inst_t* const inst = emit(block, DXIL_IR_OP_GetScalarRegister, 1);
    ir_arg_init(&inst->args[0], IR_VALUE_SCALAR_REG, next_random() % SCALARS);
    return inst;
}

static ir_inst_t* get_virtual(ir_block_t* block, uint32_t number, uint32_t type) {
    ir_inst_t* const inst = emit(block, DXIL_IR_OP_GetVirtualRegister, 1);
    ir_arg_init(&inst->args[0], IR_VALUE_VIRTUAL_REG, virtual_register(number, type));
    return inst;
}

static ir_inst_t* get_mask(ir_block_t* block) {
    return get_virtual(block, FLOATS + next_random() % MASKS, IR_VALUE_U64);
}

static void set_scalar(ir_block_t* block, const ir_inst_t* value) {
    ir_inst_t* const inst = emit(block, DXIL_IR_OP_SetScalarRegister, 2);
    ir_arg_init(&inst->args[0], IR_VALUE_SCALAR_REG, next_random() % SCALARS);
    if (next_random() % 8) {
        use(inst, 1, value);
    } else {
        ir_arg_init(&inst->args[1], IR_VALUE_U32, next_random() % 3);
    }
}

static void set_virtual(ir_block_t* block, uint32_t number, uint32_t type, const ir_inst_t* value) {
    ir_inst_t* const inst = emit(block, DXIL_IR_OP_SetVirtualRegister, 2);
    ir_arg_init(&inst->args[0], IR_VALUE_VIRTUAL_REG, virtual_register(number, type));
    use(inst, 1, value);
}

static void set_mask(ir_block_t* block, const ir_inst_t* value) {
    set_virtual(block, FLOATS + next_random() % MASKS, IR_VALUE_U64, value);
}

static ir_inst_t* extract(ir_block_t* block, const ir_inst_t* pair, uint32_t component) {
    ir_inst_t* const inst = emit(block, DXIL_IR_OP_CompositeExtractU32x2, 2);
    use(inst, 0, pair);
    ir_arg_init(&inst->args[1], IR_VALUE_U32, component);
    return inst;
}

static void emit_random(ir_block_t* block) {
    static const uint32_t mask_ops[3] = {DXIL_IR_OP_BitwiseAnd64, DXIL_IR_OP_BitwiseOr64,
                                         DXIL_IR_OP_BitwiseXor64};
    ir_inst_t* a;
    ir_inst_t* b;

    switch (next_random() % 14) {
    case 0:
    case 1:
        a = get_scalar(block);
        set_scalar(block, emit_2(block, DXIL_IR_OP_IAdd32, a, get_scalar(block)));
        break;
    case 2:
        set_scalar(block, get_scalar(block));
        break;
    case 3:
        a = emit_1(block, DXIL_IR_OP_BitCastF32U32, get_scalar(block));
        set_virtual(block, next_random() % FLOATS, IR_VALUE_F32, a);
        break;
    case 4:
        a = get_virtual(block, next_random() % FLOATS, IR_VALUE_F32);
        set_scalar(block, emit_1(block, DXIL_IR_OP_BitCastU32F32, a));
        break;
    case 5:
        a = get_scalar(block);
        a = emit_2(block, DXIL_IR_OP_INotEqual32, a, get_scalar(block));
        emit_1(block, DXIL_IR_OP_SetScc, a);
        break;
    case 6:
    case 7:
        set_mask(block, emit_1(block, DXIL_IR_OP_Ballot, emit(block, DXIL_IR_OP_GetScc, 0)));
        break;
    case 8:
        a = get_mask(block);
        set_mask(block, emit_2(block, mask_ops[next_random() % 3], a, get_mask(block)));
        break;
    case 9:
        set_mask(block, emit_1(block, DXIL_IR_OP_BitwiseNot64, get_mask(block)));
        break;
    case 10:
        a = emit(block, DXIL_IR_OP_SelectU64, 3);
        list_hook_unlink(&a->hook);
        use(a, 0, emit(block, DXIL_IR_OP_GetScc, 0));
        use(a, 1, get_mask(block));
        use(a, 2, get_mask(block));
        list_hook_link_before(&a->hook, &block->inst_list);
        set_mask(block, a);
        break;
    case 11:
        a = emit_1(block, DXIL_IR_OP_InverseBallot, get_mask(block));
        emit_1(block, DXIL_IR_OP_SetScc, a);
        break;
    case 12:
        a = emit_1(block, DXIL_IR_OP_UnpackUint2x32, get_mask(block));
        set_scalar(block, extract(block, a, next_random() % 2));
        a = extract(block, a, 0);
        b = emit_1(block, DXIL_IR_OP_UnpackUint2x32, get_mask(block));
        a = emit_2(block, DXIL_IR_OP_CompositeConstructU32x2, a, extract(block, b, 1));
        set_mask(block, emit_1(block, DXIL_IR_OP_PackUint2x32, a));
        break;
    default:
        a = get_scalar(block);
        b = emit(block, DXIL_IR_OP_SetAttribute, 3);
        ir_arg_init(&b->args[0], IR_VALUE_U32, next_random() % 4);
        use(b, 1, a);
        ir_arg_init(&b->args[2], IR_VALUE_U32, 0);
        break;
    }
}

/* Blocks nothing leads to are among them, and some lead on to the others */
static void make_program(void) {
    uint32_t i;
    uint32_t k;

    ir_inst_pool_reset(&pool);
    block_total = 1 + next_random() % (next_random() % 4 ? 12 : BLOCKS_MAX);
    for (i = 0; i < block_total; i++) {
        all_blocks[i] = &block_storage[i];
        ir_block_init(all_blocks[i], &pool);
    }
    for (i = 0; i < block_total; i++) {
        const uint32_t ways = block_total < 2 ? 0 : (next_random() % 8 + 5) / 5;
        const uint32_t insts = next_random() % 7;

        for (k = 0; k < insts; k++) {
            emit_random(all_blocks[i]);
        }
        for (k = 0; k < ways; k++) {
            uint32_t next = 1 + next_random() % (block_total - 1);

            if (next_random() % 3) {
                next = i + 1 + next_random() % 3; /* on, as most do */
            }
            if (next < block_total &&
                (all_blocks[i]->next_count == 0 || all_blocks[i]->next[0] != all_blocks[next])) {
                ir_block_add_next(all_blocks[i], all_blocks[next]);
            }
        }
    }
}

/* --- Running one --- */

static uint64_t operand(const ir_inst_t* inst, uint32_t index) {
    const ir_inst_t* const from = ir_arg_inst(&inst->args[index]);
    return from ? values[from->definition] : inst->args[index].value_bits;
}

static uint64_t* virtual_of(const ir_inst_t* inst) {
    const uint32_t number = (uint32_t)inst->args[0].value_bits;

    if (number >= REGISTERS_MAX) {
        c_unreachable(__FILE__, __LINE__, "virtual_of", "too many registers");
    }
    return &virtual_registers[number];
}

static uint64_t evaluate(const ir_inst_t* inst) {
    switch (inst->op) {
    case DXIL_IR_OP_GetScalarRegister:
        return scalar_registers[inst->args[0].value_bits];
    case DXIL_IR_OP_SetScalarRegister:
        scalar_registers[inst->args[0].value_bits] = operand(inst, 1);
        return 0;
    case DXIL_IR_OP_GetScc:
        return scc;
    case DXIL_IR_OP_SetScc:
        scc = operand(inst, 0);
        return 0;
    case DXIL_IR_OP_GetVirtualRegister:
        return *virtual_of(inst);
    case DXIL_IR_OP_SetVirtualRegister:
        *virtual_of(inst) = operand(inst, 1);
        return 0;
    case DXIL_IR_OP_Void:
    case DXIL_IR_OP_SetAttribute:
    case DXIL_IR_OP_UndefU1:
    case DXIL_IR_OP_UndefU32:
    case DXIL_IR_OP_UndefU64:
    case DXIL_IR_OP_UndefU32x2:
    case DXIL_IR_OP_UndefF32:
        return 0;
    case DXIL_IR_OP_IAdd32:
        return (uint32_t)(operand(inst, 0) + operand(inst, 1) + 1);
    case DXIL_IR_OP_INotEqual32:
        return operand(inst, 0) != operand(inst, 1);
    case DXIL_IR_OP_BitCastF32U32:
        return operand(inst, 0) ^ 0x1234;
    case DXIL_IR_OP_BitCastU32F32:
        return operand(inst, 0) ^ 0x4321;
    case DXIL_IR_OP_Ballot:
        return operand(inst, 0) << LANE;
    case DXIL_IR_OP_InverseBallot:
        return operand(inst, 0) >> LANE & 1;
    case DXIL_IR_OP_BitwiseAnd64:
    case DXIL_IR_OP_LogicalAnd:
        return operand(inst, 0) & operand(inst, 1);
    case DXIL_IR_OP_BitwiseOr64:
    case DXIL_IR_OP_LogicalOr:
        return operand(inst, 0) | operand(inst, 1);
    case DXIL_IR_OP_BitwiseXor64:
    case DXIL_IR_OP_LogicalXor:
        return operand(inst, 0) ^ operand(inst, 1);
    case DXIL_IR_OP_BitwiseNot64:
        return ~operand(inst, 0);
    case DXIL_IR_OP_LogicalNot:
        return !operand(inst, 0);
    case DXIL_IR_OP_SelectU64:
    case DXIL_IR_OP_SelectU1:
        return operand(inst, 0) ? operand(inst, 1) : operand(inst, 2);
    case DXIL_IR_OP_UnpackUint2x32:
    case DXIL_IR_OP_PackUint2x32:
        return operand(inst, 0);
    case DXIL_IR_OP_CompositeExtractU32x2:
        return (uint32_t)(operand(inst, 0) >> (operand(inst, 1) * 32));
    case DXIL_IR_OP_CompositeConstructU32x2:
        return operand(inst, 0) | operand(inst, 1) << 32;
    default:
        c_unreachable(__FILE__, __LINE__, "evaluate", "an operation the test does not know");
        return 0;
    }
}

/* What the program writes out along a way that @way alone decides; how much of it there is */
static uint32_t run(uint32_t way, uint64_t* out) {
    uint64_t of_phis[4096];
    const ir_block_t* block = all_blocks[0];
    const ir_block_t* before = NULL;
    list_hook_t* hook;
    uint32_t count = 0;
    uint32_t step;
    uint32_t i;

    values[0] = 0;
    for (i = 0, step = 1; i < block_total; i++) {
        list_for_each(hook, &all_blocks[i]->inst_list) {
            if (step == VALUES_MAX) {
                c_unreachable(__FILE__, __LINE__, "run", "too many instructions");
            }
            values[step] = 0;
            ir_inst_of(hook)->definition = step++;
        }
    }
    memset(scalar_registers, 0, sizeof(scalar_registers));
    memset(virtual_registers, 0, sizeof(virtual_registers));
    scc = 0;
    for (step = 0; step < STEPS && block; step++) {
        uint32_t phis = 0;

        list_for_each(hook, &block->inst_list) {
            const ir_inst_t* const inst = ir_inst_of(hook);

            if (inst->op != DXIL_IR_OP_Phi) {
                continue;
            }
            for (i = 0; i < inst->num_args && ir_inst_phi_blocks(inst)[i] != before; i++) {
            }
            if (i == inst->num_args || phis == 4096) {
                c_unreachable(__FILE__, __LINE__, "run", "a phi does not know the way here");
            }
            of_phis[phis++] = operand(inst, i);
        }
        phis = 0;
        list_for_each(hook, &block->inst_list) {
            const ir_inst_t* const inst = ir_inst_of(hook);

            if (inst->op == DXIL_IR_OP_Phi) {
                values[inst->definition] = of_phis[phis++];
                continue;
            }
            values[inst->definition] = evaluate(inst);
            if (inst->op == DXIL_IR_OP_SetAttribute && count + 2 <= OUTPUTS_MAX) {
                out[count++] = operand(inst, 0);
                out[count++] = operand(inst, 1);
            }
        }
        way = way * 1103515245u + 12345u;
        before = block;
        block = block->next_count ? block->next[(way >> 16) % block->next_count] : NULL;
    }
    return count;
}

static void check_run(uint32_t program, uint32_t way, uint32_t wanted_count, const char* what) {
    const uint32_t count = run(way, outputs);

    if (count != wanted_count || memcmp(outputs, wanted, count * sizeof(outputs[0])) != 0) {
        fail(what, program);
    }
}

/* --- The checks --- */

static uint32_t count_ops(uint32_t first, uint32_t last) {
    uint32_t count = 0;
    uint32_t i;

    for (i = 0; i < block_total; i++) {
        list_hook_t* hook;

        list_for_each(hook, &all_blocks[i]->inst_list) {
            count += ir_inst_of(hook)->op >= first && ir_inst_of(hook)->op <= last;
        }
    }
    return count;
}

static int can_reach_without(const ir_block_t* from, const ir_block_t* to,
                             const ir_block_t* without, uint32_t visited) {
    uint32_t i;

    if (from == without) {
        return 0;
    }
    if (from == to) {
        return 1;
    }
    for (i = 0; i < from->next_count; i++) {
        if (from->next[i]->visit_mark != visited) {
            from->next[i]->visit_mark = visited;
            if (can_reach_without(from->next[i], to, without, visited)) {
                return 1;
            }
        }
    }
    return 0;
}

static void check_dominators(uint32_t program, ir_block_t* const* order, uint32_t count) {
    uint32_t i;
    uint32_t k;

    ir_dominators(order, count);
    for (i = 0; i < count; i++) {
        for (k = 0; k < count; k++) {
            const int is_free = can_reach_without(order[count - 1], order[k], order[i],
                                                  ir_inst_pool_new_mark(&pool));

            if (ir_block_dominates(order[i], order[k]) == is_free) {
                fail("a dominator is wrong", program);
                return;
            }
        }
    }
}

/* Values used in blocks that need not come after theirs */
static void misuse_values(ir_block_t* const* order, uint32_t count) {
    uint32_t i;

    for (i = 0; i < 4; i++) {
        ir_block_t* const from = order[next_random() % count];
        ir_block_t* const to = order[next_random() % count];
        list_hook_t* hook;

        list_for_each(hook, &from->inst_list) {
            if (ir_inst_of(hook)->op == DXIL_IR_OP_IAdd32) {
                ir_inst_t* const out =
                    ir_block_insert(to, ir_block_after_phis(to), DXIL_IR_OP_SetAttribute, 3);

                ir_arg_init(&out->args[0], IR_VALUE_U32, 9);
                use(out, 1, ir_inst_of(hook));
                ir_arg_init(&out->args[2], IR_VALUE_U32, 0);
                break;
            }
        }
    }
}

/* Two branches with the same operation: it is done once behind them, where that is the same */
static void test_common_operation(uint32_t op, uint64_t operand_type, int is_moved) {
    ir_block_t* diamond[4];
    ir_value_t results[2];
    ir_inst_t* phi;
    ir_inst_t* user;
    uint32_t i;

    ir_inst_pool_reset(&pool);
    for (i = 0; i < 4; i++) {
        diamond[i] = &block_storage[i];
        ir_block_init(diamond[i], &pool);
    }
    ir_block_add_next(diamond[0], diamond[1]);
    ir_block_add_next(diamond[0], diamond[2]);
    ir_block_add_next(diamond[1], diamond[3]);
    ir_block_add_next(diamond[2], diamond[3]);
    phi = ir_block_insert(diamond[3], &diamond[3]->inst_list, DXIL_IR_OP_Phi, 0);
    for (i = 0; i < 2; i++) {
        ir_inst_t* const branch =
            ir_block_insert(diamond[1 + i], &diamond[1 + i]->inst_list, op, 1);

        ir_arg_init(&branch->args[0], (uint32_t)operand_type, 8 + i * 4);
        results[i] = ir_value_of(branch);
        phi->flags = ir_inst_result_type(branch);
        ir_inst_add_phi_arg(phi, diamond[1 + i], results[i].value_type, results[i].value_bits);
    }
    user = ir_block_insert(diamond[3], &diamond[3]->inst_list, DXIL_IR_OP_SetM0, 1);
    ir_arg_init(&user->args[0], IR_VALUE_INST, (uint64_t)(uintptr_t)phi);
    ir_simplify_phis(diamond, 4);
    if ((ir_arg_inst(&user->args[0])->op == op) != is_moved) {
        fail("an operation of two branches", op);
    }
}

static void test_common_operations(void) {
    test_common_operation(DXIL_IR_OP_BitCastU32F32, IR_VALUE_F32, 1);
    test_common_operation(DXIL_IR_OP_ConvertF32U32, IR_VALUE_U32, 1);
    test_common_operation(DXIL_IR_OP_LoadSharedU32, IR_VALUE_U32, 0);
    test_common_operation(DXIL_IR_OP_SharedAtomicInc32, IR_VALUE_U32, 0);
    test_common_operation(DXIL_IR_OP_ReadFirstLane, IR_VALUE_U32, 0);
    test_common_operation(DXIL_IR_OP_GetPatch, IR_VALUE_PATCH, 0);
    test_common_operation(DXIL_IR_OP_GetUserData, IR_VALUE_SCALAR_REG, 0);
}

int main(void) {
    static ir_block_t* order[BLOCKS_MAX];
    ir_scratch_list_t found;
    uint32_t moved = 0;
    uint32_t phis_before = 0;
    uint32_t phis_after = 0;
    uint32_t ballots_before = 0;
    uint32_t ballots_after = 0;
    uint32_t program;

    memset(&found, 0, sizeof(found));
    for (program = 0; program < PROGRAMS; program++) {
        const uint32_t way = program * 7919u + 3u;
        uint32_t next_register = FLOATS + MASKS;
        uint32_t wanted_count;
        uint32_t count;

        random_state = program * 2654435761u + 1u;
        make_program();
        memset(&found, 0, sizeof(found));
        ir_post_order(all_blocks[0], &found);
        count = found.item_count;
        memcpy(order, found.items, count * sizeof(order[0]));
        ir_scratch_reset(&pool);
        if (order[count - 1] != all_blocks[0]) {
            fail("the first block is not the last in the post-order", program);
        }
        if (block_total <= 40) {
            check_dominators(program, order, count);
        }

        wanted_count = run(way, wanted);
        ir_ssa_rewrite(order, count);
        check_run(program, way, wanted_count, "registers made values");
        phis_before += count_ops(DXIL_IR_OP_Phi, DXIL_IR_OP_Phi);
        ir_simplify_phis(all_blocks, block_total);
        check_run(program, way, wanted_count, "phis simplified");
        ballots_before += count_ops(DXIL_IR_OP_InverseBallot, DXIL_IR_OP_InverseBallot);
        ir_eliminate_inverse_ballots(all_blocks, block_total);
        check_run(program, way, wanted_count, "ballots undone");
        ballots_after += count_ops(DXIL_IR_OP_InverseBallot, DXIL_IR_OP_InverseBallot);
        ir_lower_phis(order, count, &next_register);
        check_run(program, way, wanted_count, "phis made registers");
        if (program % 2) {
            const uint32_t before =
                count_ops(DXIL_IR_OP_SetVirtualRegister, DXIL_IR_OP_SetVirtualRegister);

            misuse_values(order, count);
            wanted_count = run(way, wanted);
            ir_ssa_repair(order, count, &next_register);
            moved +=
                count_ops(DXIL_IR_OP_SetVirtualRegister, DXIL_IR_OP_SetVirtualRegister) - before;
            check_run(program, way, wanted_count, "values used elsewhere");
        }
        ir_ssa_rewrite(order, count);
        check_run(program, way, wanted_count, "registers made values again");
        ir_eliminate_dead_code(order, count);
        check_run(program, way, wanted_count, "dead code dropped");
        ir_simplify_phis(all_blocks, block_total);
        ir_eliminate_dead_code(order, count);
        check_run(program, way, wanted_count, "and phis simplified again");
        phis_after += count_ops(DXIL_IR_OP_Phi, DXIL_IR_OP_Phi);
    }
    if (!moved || phis_after >= phis_before || ballots_after >= ballots_before / 3 * 2) {
        printf("ir_passes_test: the passes did nothing: %lu moved, %lu phis of %lu, "
               "%lu ballots of %lu\n",
               (unsigned long)moved, (unsigned long)phis_after, (unsigned long)phis_before,
               (unsigned long)ballots_after, (unsigned long)ballots_before);
        failures++;
    }
    test_common_operations();
    ir_inst_pool_free(&pool);
    if (failures) {
        return 1;
    }
    printf("ir_passes_test: ok, %d programs the same after each pass; %lu phis became %lu, "
           "%lu ballots %lu\n",
           PROGRAMS, (unsigned long)phis_before, (unsigned long)phis_after,
           (unsigned long)ballots_before, (unsigned long)ballots_after);
    return 0;
}
