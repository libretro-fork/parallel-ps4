/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The recompiler's passes that make of the console's waves, shared memory, doubles and classes
 * of floats what a host has (lower.h).
 *
 * Made-up compute shaders of 64 threads are run by this file's own interpreter, all threads in
 * step, before a pass and after it: on subgroups of 64 before the waves are lowered and of 32
 * after it, and with shared memory the others only see after a barrier once those are put in.
 * What the threads write out, and what is left in memory, has to be the same. A barrier not all
 * threads come to is a failure. The classes and the conversions are held against the C
 * compiler's floats. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common/c_bridge.h"
#include "shader_recompiler/backend/dxil/dxil_ir.h"
#include "shader_recompiler/backend/dxil/dxil_ir_opcodes.h"
#include "shader_recompiler/ir/passes/lower.h"

#define THREADS 64u
#define BLOCKS_MAX 200
#define NODES_MAX 400
#define VALUES_MAX 4000
#define MEMORY_BYTES 1024u
#define GROUP_BYTES 512u /* of the shader's own */
#define LOG_MAX 400000
#define PROGRAMS 1200

static ir_inst_pool_t pool;
static ir_block_t block_storage[BLOCKS_MAX];
static ir_block_t* blocks[BLOCKS_MAX];
static uint32_t block_count;
static ir_syntax_node_t nodes[NODES_MAX];
static uint32_t node_count;
static uint32_t random_state;
static int failures;

typedef struct pending_write {
    uint32_t thread;
    uint32_t offset;
    uint8_t byte;
} pending_write_t;

static uint64_t values[VALUES_MAX][THREADS];
static uint8_t memory[MEMORY_BYTES];
static uint8_t buffer[MEMORY_BYTES * 4];
static pending_write_t pending[LOG_MAX];
static uint32_t pending_count;
static uint32_t host_lanes;
static int memory_is_weak;
static uint64_t trace;

void c_unreachable(const char* file, int line, const char* func, const char* msg) {
    printf("ir_lower_test: %s:%d: %s: %s\n", file, line, func, msg);
    exit(1);
}

void c_log(enum c_log_class log_class, enum c_log_level level, const char* func, const char* fmt,
           ...) {
    (void)log_class;
    (void)level;
    (void)func;
    (void)fmt;
}

static uint32_t next_random(void) {
    random_state ^= random_state << 13;
    random_state ^= random_state >> 17;
    random_state ^= random_state << 5;
    return random_state >> 4;
}

static void fail(const char* what, unsigned long which) {
    if (failures++ < 10) {
        printf("ir_lower_test: %s (%lu)\n", what, which);
    }
}

/* --- Running a program --- */

static uint8_t load_byte(uint32_t thread, uint32_t offset) {
    uint32_t i;

    if (offset >= MEMORY_BYTES) {
        c_unreachable(__FILE__, __LINE__, "load_byte", "past the end of shared memory");
    }
    for (i = pending_count; i-- > 0;) {
        if (pending[i].thread == thread && pending[i].offset == offset) {
            return pending[i].byte;
        }
    }
    return memory[offset];
}

static uint64_t load_shared(uint32_t thread, uint32_t offset, uint32_t bytes) {
    uint64_t value = 0;
    uint32_t i;

    for (i = 0; i < bytes; i++) {
        value |= (uint64_t)load_byte(thread, offset + i) << (8 * i);
    }
    return value;
}

static void store_shared(uint32_t thread, uint32_t offset, uint32_t bytes, uint64_t value) {
    uint32_t i;

    for (i = 0; i < bytes; i++) {
        if (offset + i >= MEMORY_BYTES || pending_count == LOG_MAX) {
            c_unreachable(__FILE__, __LINE__, "store_shared", "no room for a write");
        }
        if (memory_is_weak) {
            pending[pending_count].thread = thread;
            pending[pending_count].offset = offset + i;
            pending[pending_count++].byte = (uint8_t)(value >> (8 * i));
        } else {
            memory[offset + i] = (uint8_t)(value >> (8 * i));
        }
    }
}

static void barrier(uint64_t active, int is_real) {
    uint32_t i;

    if (is_real && active != ~(uint64_t)0) {
        fail("a barrier not all threads come to", 0);
    }
    for (i = 0; i < pending_count; i++) {
        memory[pending[i].offset] = pending[i].byte;
    }
    pending_count = 0;
}

static uint64_t* buffer_word(uint64_t offset, uint32_t bytes) {
    static uint64_t word;

    if (offset + bytes > sizeof(buffer)) {
        c_unreachable(__FILE__, __LINE__, "buffer_word", "past the end of the buffer");
    }
    word = 0;
    memcpy(&word, buffer + offset, bytes);
    return &word;
}

static uint64_t operand(const ir_inst_t* inst, uint32_t index, uint32_t thread) {
    const ir_inst_t* const from = ir_arg_inst(&inst->args[index]);
    return from ? values[from->definition][thread] : inst->args[index].value_bits;
}

static void note(uint64_t value) {
    trace = (trace ^ value) * (((uint64_t)0x9E3779B9u << 32) | 0x7F4A7C15u);
    trace ^= trace >> 29;
}

/* What the instruction gives in one thread; @active: those that come to it */
static uint64_t evaluate(const ir_inst_t* inst, uint32_t thread, uint64_t active) {
    const uint32_t first_lane = thread / host_lanes * host_lanes;
    const uint64_t a = inst->num_args > 0 ? operand(inst, 0, thread) : 0;
    const uint64_t b = inst->num_args > 1 ? operand(inst, 1, thread) : 0;
    const uint64_t c = inst->num_args > 2 ? operand(inst, 2, thread) : 0;
    uint64_t result = 0;
    uint32_t i;

    switch (inst->op) {
    case DXIL_IR_OP_Void:
    case DXIL_IR_OP_UndefU32:
    case DXIL_IR_OP_Barrier:
    case DXIL_IR_OP_SubgroupBarrier:
        return 0;
    case DXIL_IR_OP_GetUserData:
        return a * 2654435761u >> 7 & 0xFF;
    case DXIL_IR_OP_GetAttributeU32:
        switch (a) {
        case DXIL_IR_ATTRIBUTE_LOCAL_INVOCATION_INDEX:
            return thread;
        case DXIL_IR_ATTRIBUTE_LOCAL_INVOCATION_ID:
            return b == 0 ? thread : 0; /* a group of 64 by 1 by 1 */
        case DXIL_IR_ATTRIBUTE_WORKGROUP_INDEX:
            return 3;
        case DXIL_IR_ATTRIBUTE_SUBGROUP_LT_MASK:
            return (uint32_t)((((uint64_t)1 << thread % host_lanes) - 1) >> (b ? 32 : 0));
        default:
            break;
        }
        break;
    case DXIL_IR_OP_SetAttribute:
        note(thread + (a << 8));
        note(b);
        return 0;
    case DXIL_IR_OP_IAdd32:
        return (uint32_t)(a + b);
    case DXIL_IR_OP_ISub64:
        return a - b;
    case DXIL_IR_OP_ISub32:
        return (uint32_t)(a - b);
    case DXIL_IR_OP_IMul32:
        return (uint32_t)(a * b);
    case DXIL_IR_OP_BitwiseAnd32:
        return a & b;
    case DXIL_IR_OP_BitwiseOr32:
        return a | b;
    case DXIL_IR_OP_ShiftLeftLogical32:
        return (uint32_t)(a << (b & 31));
    case DXIL_IR_OP_ShiftLeftLogical64:
        return a << (b & 63);
    case DXIL_IR_OP_ShiftRightLogical32:
        return a >> (b & 31);
    case DXIL_IR_OP_BitCount32:
        for (i = 0; i < 32; i++) {
            result += a >> i & 1;
        }
        return result;
    case DXIL_IR_OP_BitFieldUExtract:
        return (uint32_t)(a >> b) & (uint32_t)(((uint64_t)1 << c) - 1);
    case DXIL_IR_OP_BitFieldInsert32: {
        const uint32_t mask = (uint32_t)((((uint64_t)1 << operand(inst, 3, thread)) - 1) << c);
        return ((uint32_t)a & ~mask) | ((uint32_t)(b << c) & mask);
    }
    case DXIL_IR_OP_ConvertU16U32:
        return a & 0xFFFF;
    case DXIL_IR_OP_ConvertU32U16:
    case DXIL_IR_OP_PackUint2x32:
    case DXIL_IR_OP_UnpackUint2x32:
    case DXIL_IR_OP_BitCastU32F32:
    case DXIL_IR_OP_BitCastF32U32:
        return a;
    case DXIL_IR_OP_CompositeConstructU32x2:
        return a | b << 32;
    case DXIL_IR_OP_CompositeExtractU32x2:
        return (uint32_t)(a >> (32 * b));
    case DXIL_IR_OP_ULessThan32:
        return a < b;
    case DXIL_IR_OP_IEqual32:
        return a == b;
    case DXIL_IR_OP_INotEqual32:
        return a != b;
    case DXIL_IR_OP_LogicalNot:
        return !a;
    case DXIL_IR_OP_LogicalOr:
        return a | b;
    case DXIL_IR_OP_LogicalAnd:
        return a & b;
    case DXIL_IR_OP_SelectU32:
        return a ? b : c;
    case DXIL_IR_OP_FPIsNan32:
        return (a & 0x7FFFFFFFu) > 0x7F800000u;
    case DXIL_IR_OP_FPIsInf32:
        return (a & 0x7FFFFFFFu) == 0x7F800000u;
    case DXIL_IR_OP_Ballot:
        for (i = 0; i < host_lanes; i++) {
            if (active >> (first_lane + i) & 1) {
                result |= (operand(inst, 0, first_lane + i) & 1) << i;
            }
        }
        return result;
    case DXIL_IR_OP_InverseBallot:
        return a >> (thread % host_lanes) & 1;
    case DXIL_IR_OP_ReadLane:
        if (b >= host_lanes) {
            fail("a read of a lane the subgroup has not", (unsigned long)b);
            return 0;
        }
        return operand(inst, 0, first_lane + (uint32_t)b);
    case DXIL_IR_OP_WriteLane:
        return thread % host_lanes == c ? b : a;
    case DXIL_IR_OP_MaskedBitCount32: {
        const uint64_t below = ((uint64_t)1 << thread % host_lanes) - 1;
        uint32_t masked = (uint32_t)a & (uint32_t)(below >> (c ? 32 : 0));
        for (; masked; masked &= masked - 1) {
            result++;
        }
        return (uint32_t)(result + b);
    }
    case DXIL_IR_OP_LoadSharedU16:
        return load_shared(thread, (uint32_t)a, 2);
    case DXIL_IR_OP_LoadSharedU32:
        return load_shared(thread, (uint32_t)a, 4);
    case DXIL_IR_OP_LoadSharedU64:
        return load_shared(thread, (uint32_t)a, 8);
    case DXIL_IR_OP_WriteSharedU16:
        store_shared(thread, (uint32_t)a, 2, b);
        return 0;
    case DXIL_IR_OP_WriteSharedU32:
        store_shared(thread, (uint32_t)a, 4, b);
        return 0;
    case DXIL_IR_OP_WriteSharedU64:
        store_shared(thread, (uint32_t)a, 8, b);
        return 0;
    case DXIL_IR_OP_SharedAtomicIAdd32:
        result = load_shared(thread, (uint32_t)a, 4);
        store_shared(thread, (uint32_t)a, 4, result + b);
        return result;
    case DXIL_IR_OP_SharedAtomicIAdd64:
        result = load_shared(thread, (uint32_t)a, 8);
        store_shared(thread, (uint32_t)a, 8, result + b);
        return result;
    case DXIL_IR_OP_LoadBufferU16:
        return *buffer_word(b, 2);
    case DXIL_IR_OP_LoadBufferU32:
        return *buffer_word(b, 4);
    case DXIL_IR_OP_LoadBufferU64:
        return *buffer_word(b, 8);
    case DXIL_IR_OP_StoreBufferU16:
        buffer_word(b, 2);
        memcpy(buffer + b, &c, 2);
        return 0;
    case DXIL_IR_OP_StoreBufferU32:
        buffer_word(b, 4);
        memcpy(buffer + b, &c, 4);
        return 0;
    case DXIL_IR_OP_StoreBufferU64:
        buffer_word(b, 8);
        memcpy(buffer + b, &c, 8);
        return 0;
    case DXIL_IR_OP_BufferAtomicIAdd32:
    case DXIL_IR_OP_BufferAtomicIAdd64: {
        const uint32_t bytes = inst->op == DXIL_IR_OP_BufferAtomicIAdd32 ? 4 : 8;
        uint64_t sum;
        result = *buffer_word(b, bytes);
        sum = result + c;
        memcpy(buffer + b, &sum, bytes);
        return result;
    }
    default:
        break;
    }
    printf("ir_lower_test: operation %u\n", (unsigned)inst->op);
    c_unreachable(__FILE__, __LINE__, "evaluate", "an operation the test does not know");
    return 0;
}

static uint64_t threads_where(const ir_value_t* cond, uint64_t active) {
    const ir_inst_t* const inst = ir_value_inst(*cond);
    uint64_t result = 0;
    uint32_t i;

    for (i = 0; i < THREADS; i++) {
        if (active >> i & 1 && (inst ? values[inst->definition][i] : cond->value_bits) & 1) {
            result |= (uint64_t)1 << i;
        }
    }
    return result;
}

static void run_block(ir_block_t* block, const ir_block_t* before, uint64_t active) {
    static uint64_t results[THREADS];
    list_hook_t* hook;
    uint32_t i;

    list_for_each(hook, &block->inst_list) {
        const ir_inst_t* const inst = ir_inst_of(hook);
        uint32_t from = 0;

        if (inst->op == DXIL_IR_OP_Phi) {
            while (from < inst->num_args && ir_inst_phi_blocks(inst)[from] != before) {
                from++;
            }
            if (from == inst->num_args) {
                c_unreachable(__FILE__, __LINE__, "run_block", "a phi does not know the way here");
            }
        }
        for (i = 0; i < THREADS; i++) {
            if (active >> i & 1) {
                results[i] =
                    inst->op == DXIL_IR_OP_Phi ? operand(inst, from, i) : evaluate(inst, i, active);
            }
        }
        /* (The phis of these programs do not read each other) */
        for (i = 0; i < THREADS; i++) {
            if (active >> i & 1) {
                values[inst->definition][i] = results[i];
            }
        }
        if (inst->op == DXIL_IR_OP_Barrier || inst->op == DXIL_IR_OP_SubgroupBarrier) {
            barrier(active, inst->op == DXIL_IR_OP_Barrier);
        }
    }
}

/* Runs the program; what it wrote out, and what it left in the shader's own memory, as one
 * number */
static uint64_t run(uint32_t lanes, int is_weak) {
    static uint64_t scopes[NODES_MAX];
    const ir_block_t* before = NULL;
    uint64_t active = ~(uint64_t)0;
    list_hook_t* hook;
    uint32_t depth = 0;
    uint32_t count = 0;
    uint32_t i;

    host_lanes = lanes;
    memory_is_weak = is_weak;
    pending_count = 0;
    trace = 1;
    memset(memory, 0, sizeof(memory));
    memset(buffer, 0, sizeof(buffer));
    memset(values, 0, sizeof(values));
    for (i = 0; i < block_count; i++) {
        list_for_each(hook, &blocks[i]->inst_list) {
            if (count == VALUES_MAX) {
                c_unreachable(__FILE__, __LINE__, "run", "too many instructions");
            }
            ir_inst_of(hook)->definition = count++;
        }
    }
    for (i = 0; i < node_count; i++) {
        const ir_syntax_node_t* const node = &nodes[i];

        switch (node->type) {
        case DXIL_IR_NODE_BLOCK:
            if (active) {
                run_block(node->data.block, before, active);
            }
            before = node->data.block;
            break;
        case DXIL_IR_NODE_IF:
            scopes[depth++] = active;
            active = threads_where(&node->data.if_node.cond, active);
            break;
        case DXIL_IR_NODE_END_IF:
            active = scopes[--depth];
            break;
        case DXIL_IR_NODE_REPEAT: {
            const uint64_t again = threads_where(&node->data.repeat.cond, active);

            if (again) {
                active = again;
                while (nodes[i].type != DXIL_IR_NODE_BLOCK ||
                       nodes[i].data.block != node->data.repeat.loop_header) {
                    i--;
                }
                i--;
            } else {
                /* The loops of these programs are at the outside: all come out */
                active = ~(uint64_t)0;
            }
            break;
        }
        default:
            break;
        }
    }
    barrier(~(uint64_t)0, 0);
    for (i = 0; i < GROUP_BYTES; i++) {
        note(memory[i] | buffer[i + 3 * GROUP_BYTES]);
    }
    return trace;
}

/* --- Making one --- */

/* What instructions can take, by type: those of the scopes around */
#define KINDS 4
enum { WORD, BIT, MASK, HALF };
static ir_value_t known[KINDS][2000];
static uint32_t known_count[KINDS];
static ir_block_t* current;

/* What programs are made of */
#define USE_LANES 1u  /* reads and writes of lanes, ballots, counts */
#define USE_HALVES 2u /* 16 and 64 bits */
#define USE_ATOMICS 4u
#define USE_OTHERS 8u /* reads of what other threads wrote */

static ir_block_t* add_block(void) {
    ir_syntax_node_t* const node = &nodes[node_count++];

    if (block_count == BLOCKS_MAX || node_count >= NODES_MAX - 4) {
        c_unreachable(__FILE__, __LINE__, "add_block", "too large a program");
    }
    current = blocks[block_count] = &block_storage[block_count];
    block_count++;
    ir_block_init(current, &pool);
    memset(node, 0, sizeof(*node));
    node->type = DXIL_IR_NODE_BLOCK;
    node->data.block = current;
    return current;
}

static ir_syntax_node_t* add_node(uint32_t type) {
    ir_syntax_node_t* const node = &nodes[node_count++];

    memset(node, 0, sizeof(*node));
    node->type = type;
    return node;
}

static ir_place_t at_end(void) {
    ir_place_t place;
    place.block = current;
    place.before = &current->inst_list;
    return place;
}

static ir_value_t pick(uint32_t kind) {
    return known[kind][next_random() % known_count[kind]];
}

static ir_value_t learn(uint32_t kind, ir_value_t value) {
    known[kind][known_count[kind]++] = value;
    return value;
}

static ir_value_t half(ir_value_t mask, uint32_t which) {
    return ir_make_2(at_end(), DXIL_IR_OP_CompositeExtractU32x2,
                     ir_make_1(at_end(), DXIL_IR_OP_UnpackUint2x32, mask), ir_value_u32(which));
}

/* An offset into shared memory of an access of @bytes: this thread's own words, or with
 * @is_any, any. */
static ir_value_t make_offset(uint32_t bytes, int is_any) {
    ir_value_t offset =
        ir_make_attribute_u32(at_end(), DXIL_IR_ATTRIBUTE_LOCAL_INVOCATION_INDEX, 0);

    if (is_any) {
        offset = ir_make_2(at_end(), DXIL_IR_OP_IAdd32, offset, pick(WORD));
        offset = ir_make_2(at_end(), DXIL_IR_OP_BitwiseAnd32, offset, ir_value_u32(63));
    }
    offset = ir_make_2(at_end(), DXIL_IR_OP_IMul32, offset, ir_value_u32(8));
    return ir_make_2(at_end(), DXIL_IR_OP_IAdd32, offset,
                     ir_value_u32(next_random() % (8 / bytes) * bytes));
}

static void make_inst(uint32_t uses, int is_uniform) {
    const int is_any = (uses & USE_OTHERS) && is_uniform;
    ir_value_t a = pick(WORD);
    ir_value_t b = pick(WORD);

    switch (next_random() % 20) {
    case 0:
    case 1:
        learn(WORD, ir_make_2(at_end(), DXIL_IR_OP_IAdd32, a, b));
        break;
    case 2:
        learn(BIT, ir_make_2(at_end(), DXIL_IR_OP_ULessThan32, a, b));
        break;
    case 3:
        ir_make_3(at_end(), DXIL_IR_OP_SetAttribute, ir_value_u32(next_random() % 9), a,
                  ir_value_u32(0));
        break;
    case 4:
    case 5:
    case 6:
        a = make_offset(4, 0);
        ir_make_2(at_end(), DXIL_IR_OP_WriteSharedU32, a, b);
        break;
    case 7:
    case 8:
        learn(WORD, ir_make_1(at_end(), DXIL_IR_OP_LoadSharedU32, make_offset(4, is_any)));
        break;
    case 9:
        if (uses & USE_HALVES) {
            a = make_offset(2, 0);
            ir_make_2(at_end(), DXIL_IR_OP_WriteSharedU16, a, pick(HALF));
            a = ir_make_1(at_end(), DXIL_IR_OP_LoadSharedU16, make_offset(2, is_any));
            learn(HALF, a);
            learn(WORD, ir_make_1(at_end(), DXIL_IR_OP_ConvertU32U16, a));
        }
        break;
    case 10:
        if (uses & USE_HALVES) {
            a = make_offset(8, 0);
            ir_make_2(at_end(), DXIL_IR_OP_WriteSharedU64, a,
                      ir_make_1(at_end(), DXIL_IR_OP_PackUint2x32,
                                ir_make_2(at_end(), DXIL_IR_OP_CompositeConstructU32x2, b, b)));
            a = ir_make_1(at_end(), DXIL_IR_OP_LoadSharedU64, make_offset(8, is_any));
            learn(WORD, half(a, next_random() % 2));
        }
        break;
    case 11:
        if (uses & USE_ATOMICS) {
            const int is_wide = (uses & USE_HALVES) && next_random() % 2;

            a = make_offset(is_wide ? 8 : 4, is_any);
            if (is_wide) {
                b = ir_make_1(at_end(), DXIL_IR_OP_PackUint2x32,
                              ir_make_2(at_end(), DXIL_IR_OP_CompositeConstructU32x2, b, b));
            }
            a = ir_make_2(at_end(),
                          is_wide ? DXIL_IR_OP_SharedAtomicIAdd64 : DXIL_IR_OP_SharedAtomicIAdd32,
                          a, b);
            learn(WORD, is_wide ? half(a, 1) : a);
        }
        break;
    case 12:
    case 13:
        if ((uses & USE_LANES) && is_uniform) {
            learn(WORD,
                  ir_make_2(at_end(), DXIL_IR_OP_ReadLane, a, ir_value_u32(next_random() % 64)));
        }
        break;
    case 14:
    case 15:
        if ((uses & USE_LANES) && is_uniform) {
            a = ir_make_1(at_end(), DXIL_IR_OP_Ballot, pick(BIT));
            learn(WORD, half(a, next_random() % 2));
        }
        break;
    case 16:
        if ((uses & USE_LANES) && is_uniform) {
            a = ir_make_1(at_end(), DXIL_IR_OP_Ballot, pick(BIT));
            b = ir_make_3(at_end(), DXIL_IR_OP_MaskedBitCount32, half(a, 0), ir_value_u32(0),
                          ir_value(IR_VALUE_U1, 0));
            learn(WORD, ir_make_3(at_end(), DXIL_IR_OP_MaskedBitCount32, half(a, 1), b,
                                  ir_value(IR_VALUE_U1, 1)));
        }
        break;
    default:
        learn(BIT, ir_make_2(at_end(), DXIL_IR_OP_IEqual32, a, b));
        break;
    }
}

static void make_insts(uint32_t uses, int is_uniform) {
    uint32_t count = 1 + next_random() % 8;

    while (count--) {
        make_inst(uses, is_uniform);
    }
}

/* A word that is the same in every thread, as what is written into a lane is */
static ir_value_t make_uniform_word(void) {
    switch (next_random() % 3) {
    case 0:
        return ir_value_u32(next_random() % 9);
    case 1:
        return ir_make_1(at_end(), DXIL_IR_OP_GetUserData, ir_value_u32(next_random() % 9));
    default:
        return ir_make_2(at_end(), DXIL_IR_OP_ReadLane, pick(WORD),
                         ir_value_u32(next_random() % 4));
    }
}

/* A condition that is the same in every thread, or not */
static ir_value_t make_condition(uint32_t uses, int is_uniform) {
    ir_value_t a = pick(WORD);

    if (is_uniform && (uses & USE_LANES)) {
        a = ir_make_2(at_end(), DXIL_IR_OP_ReadLane, a, ir_value_u32(next_random() % 64));
    } else if (is_uniform) {
        a = ir_make_1(at_end(), DXIL_IR_OP_GetUserData, ir_value_u32(next_random() % 9));
    } else {
        a = ir_make_2(at_end(), DXIL_IR_OP_IAdd32, a,
                      ir_make_attribute_u32(at_end(), DXIL_IR_ATTRIBUTE_LOCAL_INVOCATION_ID, 0));
    }
    a = ir_make_2(at_end(), DXIL_IR_OP_BitwiseAnd32, a, ir_value_u32(3));
    return ir_make_2(at_end(), DXIL_IR_OP_IEqual32, a, ir_value_u32(next_random() % 3));
}

static void make_if(uint32_t uses, int is_uniform, uint32_t depth) {
    const int stays_uniform = next_random() % 2 && is_uniform;
    uint32_t saved[KINDS];
    const ir_value_t cond = make_condition(uses, stays_uniform);
    const uint32_t if_at = node_count;
    ir_block_t* merge;
    ir_block_t* body;
    uint32_t end_at;

    add_node(DXIL_IR_NODE_IF)->data.if_node.cond = cond;
    memcpy(saved, known_count, sizeof(saved));
    body = add_block();
    make_insts(uses, stays_uniform);
    if (depth < 2 && next_random() % 3 == 0) {
        make_if(uses, stays_uniform, depth + 1);
    }
    memcpy(known_count, saved, sizeof(saved));
    end_at = node_count;
    add_node(DXIL_IR_NODE_END_IF);
    merge = add_block();
    nodes[if_at].data.if_node.body = body;
    nodes[if_at].data.if_node.merge = merge;
    nodes[end_at].data.end_if.merge = merge;
    make_insts(uses, is_uniform);
}

/* Goes round a few times, as many in every thread or not. A register goes round with it, whose
 * lanes are written. */
static void make_loop(uint32_t uses) {
    const int is_uniform = next_random() % 2;
    /* The lanes' passes leave alone what is in a loop */
    const uint32_t inner_uses = uses & ~USE_LANES;
    const ir_value_t start = pick(WORD);
    ir_block_t* const before = current;
    ir_block_t* const header = add_block();
    ir_inst_t* const round = ir_block_insert(header, &header->inst_list, DXIL_IR_OP_Phi, 0);
    ir_inst_t* const lanes = ir_block_insert(header, &header->inst_list, DXIL_IR_OP_Phi, 0);
    uint32_t saved[KINDS];
    ir_block_t* body;
    ir_block_t* merge;
    ir_value_t next_round;
    ir_value_t next_lanes;
    ir_value_t limit;
    uint32_t loop_at;
    uint32_t repeat_at;
    uint32_t i;

    round->flags = lanes->flags = IR_VALUE_U32;
    memcpy(saved, known_count, sizeof(saved));
    learn(WORD, ir_value_of(round));
    add_node(DXIL_IR_NODE_LOOP);
    loop_at = node_count - 1;
    body = add_block();
    make_insts(inner_uses, is_uniform);
    next_lanes = ir_value_of(lanes);
    for (i = is_uniform && (uses & USE_LANES) ? next_random() % 5 : 0; i > 0; i--) {
        const ir_value_t word = make_uniform_word();

        next_lanes = ir_make_3(at_end(), DXIL_IR_OP_WriteLane, next_lanes, word,
                               ir_value_u32(next_random() % 4));
    }
    if (is_uniform && (uses & USE_LANES)) {
        learn(WORD, ir_make_2(at_end(), DXIL_IR_OP_ReadLane, next_lanes,
                              ir_value_u32(next_random() % 4)));
        make_insts(inner_uses, is_uniform);
    }
    next_round = ir_make_2(at_end(), DXIL_IR_OP_IAdd32, ir_value_of(round), ir_value_u32(1));
    limit = is_uniform ? ir_value_u32(3)
                       : ir_make_2(at_end(), DXIL_IR_OP_BitwiseAnd32,
                                   ir_make_attribute_u32(
                                       at_end(), DXIL_IR_ATTRIBUTE_LOCAL_INVOCATION_INDEX, 0),
                                   ir_value_u32(3));
    limit = ir_make_2(at_end(), DXIL_IR_OP_ULessThan32, next_round, limit);
    add_node(DXIL_IR_NODE_REPEAT);
    repeat_at = node_count - 1;
    ir_inst_add_phi_arg(round, before, IR_VALUE_U32, 0);
    ir_inst_add_phi_arg(round, body, next_round.value_type, next_round.value_bits);
    ir_inst_add_phi_arg(lanes, before, start.value_type, start.value_bits);
    ir_inst_add_phi_arg(lanes, body, next_lanes.value_type, next_lanes.value_bits);
    memcpy(known_count, saved, sizeof(saved));
    merge = add_block();
    nodes[loop_at].data.loop.body = body;
    nodes[loop_at].data.loop.continue_block = body;
    nodes[loop_at].data.loop.merge = merge;
    nodes[repeat_at].data.repeat.cond = limit;
    nodes[repeat_at].data.repeat.loop_header = header;
    nodes[repeat_at].data.repeat.merge = merge;
    if (is_uniform && (uses & USE_LANES)) {
        learn(WORD, ir_make_2(at_end(), DXIL_IR_OP_ReadLane, next_lanes,
                              ir_value_u32(next_random() % 4)));
    }
    make_insts(uses, 1);
}

static void make_program(uint32_t seed, uint32_t uses) {
    uint32_t parts;
    uint32_t i;

    random_state = seed * 2654435761u + 1u;
    ir_inst_pool_reset(&pool);
    block_count = 0;
    node_count = 0;
    memset(known_count, 0, sizeof(known_count));
    add_block();
    learn(WORD, ir_value_u32(7));
    learn(WORD, ir_make_attribute_u32(at_end(), DXIL_IR_ATTRIBUTE_LOCAL_INVOCATION_INDEX, 0));
    learn(WORD, ir_make_1(at_end(), DXIL_IR_OP_GetUserData, ir_value_u32(1)));
    learn(HALF, ir_make_1(at_end(), DXIL_IR_OP_ConvertU16U32, pick(WORD)));
    learn(BIT, ir_make_2(at_end(), DXIL_IR_OP_ULessThan32, known[WORD][1], ir_value_u32(41)));
    parts = 1 + next_random() % 6;
    for (i = 0; i < parts; i++) {
        make_insts(uses, 1);
        if (next_random() % 2) {
            make_if(uses, 1, 0);
        } else if (next_random() % 2) {
            make_loop(uses);
        }
    }
    for (i = 0; i < known_count[WORD]; i++) {
        ir_make_3(at_end(), DXIL_IR_OP_SetAttribute, ir_value_u32(20), known[WORD][i],
                  ir_value_u32(0));
    }
    /* A block's barrier goes before its last instruction, the end of the game's */
    for (i = 0; i < block_count; i++) {
        ir_block_insert(blocks[i], &blocks[i]->inst_list, DXIL_IR_OP_Void, 0);
    }
}

static uint32_t count_op(uint32_t op) {
    list_hook_t* hook;
    uint32_t count = 0;
    uint32_t i;

    for (i = 0; i < block_count; i++) {
        list_for_each(hook, &blocks[i]->inst_list) {
            count += ir_inst_of(hook)->op == op;
        }
    }
    return count;
}

/* --- The checks --- */

static void check_programs(void) {
    static const uint32_t group_size[3] = {THREADS, 1, 1};
    uint32_t reads_before = 0;
    uint32_t reads_after = 0;
    uint32_t barriers = 0;
    uint32_t scratch = 0;
    uint32_t i;

    for (i = 0; i < PROGRAMS; i++) {
        uint64_t wanted;
        ir_wave_info_t info;

        make_program(i, USE_LANES | USE_OTHERS);
        wanted = run(64, 0);
        reads_before += count_op(DXIL_IR_OP_ReadLane);
        ir_eliminate_lane_reads(blocks, block_count);
        reads_after += count_op(DXIL_IR_OP_ReadLane);
        if (run(64, 0) != wanted) {
            fail("reads of lanes eliminated", i);
        }

        make_program(i, USE_LANES | USE_OTHERS);
        /* Those in loops are not lowered, and go first */
        ir_eliminate_lane_reads(blocks, block_count);
        {
            uint32_t k;
            int is_left = 0;

            for (k = 0; k < node_count; k++) {
                if (nodes[k].type == DXIL_IR_NODE_LOOP) {
                    list_hook_t* hook;

                    list_for_each(hook, &nodes[k].data.loop.body->inst_list) {
                        is_left |= ir_inst_of(hook)->op == DXIL_IR_OP_ReadLane ||
                                   ir_inst_of(hook)->op == DXIL_IR_OP_WriteLane;
                    }
                }
            }
            if (!is_left) {
                info.host_lanes = 32;
                info.thread_count = THREADS;
                info.shared_memory_size = GROUP_BYTES - 4;
                scratch |= ir_lower_waves(blocks, block_count, nodes, node_count, &info);
                if (run(32, 0) != wanted) {
                    fail("waves on subgroups of 32", i);
                }
            }
        }

        make_program(i, USE_HALVES | USE_OTHERS | (i % 2 ? USE_ATOMICS : 0u));
        wanted = run(64, 0);
        ir_simplify_shared_memory(blocks, block_count);
        if (!(i % 2) && ir_shared_memory_types(blocks, block_count) & ~(uint32_t)IR_VALUE_U32) {
            fail("shared memory is still used as other types", i);
        }
        if (run(64, 0) != wanted) {
            fail("shared memory in words", i);
        }
        ir_shared_memory_to_buffer(blocks, block_count, 2, GROUP_BYTES);
        if (ir_shared_memory_types(blocks, block_count) || run(64, 0) != wanted) {
            fail("shared memory in a buffer", i);
        }

        make_program(i, USE_OTHERS);
        wanted = run(64, 0);
        ir_insert_shared_barriers(nodes, node_count, group_size, 1);
        barriers += count_op(DXIL_IR_OP_Barrier);
        if (run(64, 1) != wanted) {
            fail("shared memory with barriers", i);
        }
    }
    if (reads_after >= reads_before || !barriers || scratch != 12) {
        printf("ir_lower_test: %lu reads of lanes of %lu, %lu barriers, %lu bytes\n",
               (unsigned long)reads_after, (unsigned long)reads_before, (unsigned long)barriers,
               (unsigned long)scratch);
        failures++;
    }
}

static uint32_t class_of(uint32_t bits) {
    const uint32_t size = bits & 0x7FFFFFFFu;
    const int is_negative = bits >> 31 != 0;

    if (size > 0x7F800000u) {
        return size & 0x400000u ? 1 : 0;
    }
    if (size == 0x7F800000u) {
        return is_negative ? 2 : 9;
    }
    if (size >= 0x800000u) {
        return is_negative ? 3 : 8;
    }
    if (size) {
        return is_negative ? 4 : 7;
    }
    return is_negative ? 5 : 6;
}

static void begin_block(void) {
    ir_inst_pool_reset(&pool);
    block_count = 0;
    node_count = 0;
    add_block();
}

/* Every mask, known and not, of floats on both sides of where each class begins */
static void check_classes(void) {
    static const uint32_t sizes[14] = {
        0u,          1u,          0x7FFFFFu,   0x800000u,   0x3F800000u, 0x7F7FFFFFu, 0x7F800000u,
        0x7F800001u, 0x7FBFFFFFu, 0x7FC00000u, 0x7FFFFFFFu, 2u,          0x800001u,   0x7FC00001u};
    uint32_t mask;
    uint32_t i;

    for (mask = 0; mask < 1024; mask++) {
        ir_value_t number;
        ir_value_t of_known;
        ir_value_t of_unknown;

        begin_block();
        /* A float for each thread: made of nothing, and set below */
        number = ir_make_0(at_end(), DXIL_IR_OP_UndefU32);
        of_unknown = ir_make_0(at_end(), DXIL_IR_OP_UndefU32);
        ir_value_inst(number)->definition = 0;
        of_known = ir_make_2(at_end(), DXIL_IR_OP_FPCmpClass32, number, ir_value_u32(mask));
        of_unknown = ir_make_2(at_end(), DXIL_IR_OP_FPCmpClass32, number, of_unknown);
        of_known = ir_make_1(at_end(), DXIL_IR_OP_LogicalNot, of_known);
        of_unknown = ir_make_1(at_end(), DXIL_IR_OP_LogicalNot, of_unknown);
        ir_lower_intrinsics(blocks, block_count);
        {
            list_hook_t* hook;
            uint32_t count = 0;

            list_for_each(hook, &current->inst_list) {
                ir_inst_t* const inst = ir_inst_of(hook);
                uint32_t thread;

                inst->definition = count;
                for (thread = 0; thread < 28; thread++) {
                    values[count][thread] =
                        count == 0   ? sizes[thread % 14] | (thread >= 14 ? 0x80000000u : 0u)
                        : count == 1 ? mask
                                     : evaluate(inst, thread, ~(uint64_t)0);
                }
                count++;
            }
        }
        for (i = 0; i < 28; i++) {
            const uint32_t bits = sizes[i % 14] | (i >= 14 ? 0x80000000u : 0u);
            const uint64_t wanted = !(mask >> class_of(bits) & 1);

            if (values[ir_value_inst(of_known)->definition][i] != wanted) {
                fail("a class of floats", mask);
            }
            if (values[ir_value_inst(of_unknown)->definition][i] != wanted) {
                fail("a class of floats, the mask not known", mask);
            }
        }
    }
}

/* A double's words and a float that is the same number, each made of the other */
static void check_doubles(void) {
    static const float numbers[10] = {0.0f,    -0.0f, 1.0f,    -2.5f,    1.17549435e-38f,
                                      3.4e38f, 0.1f,  -7e-20f, 65537.0f, -1e10f};
    uint32_t i;
    uint32_t k;

    for (i = 0; i < 12; i++) {
        union {
            float number;
            uint32_t bits;
        } narrow;
        union {
            double number;
            uint64_t bits;
        } wide;
        ir_value_t to_words;
        ir_value_t to_float;
        list_hook_t* hook;
        uint32_t count = 0;

        if (i < 10) {
            narrow.number = numbers[i];
            wide.number = narrow.number;
        } else {
            narrow.bits = i == 10 ? 0x7F800000u : 0xFF800000u;
            wide.bits = (uint64_t)(i == 10 ? 0x7FF00000u : 0xFFF00000u) << 32;
        }
        begin_block();
        to_words =
            ir_make_1(at_end(), DXIL_IR_OP_UnpackDouble2x32, ir_value(IR_VALUE_F32, narrow.bits));
        to_float = ir_make_1(at_end(), DXIL_IR_OP_PackDouble2x32,
                             ir_make_2(at_end(), DXIL_IR_OP_CompositeConstructU32x2,
                                       ir_value_u32((uint32_t)wide.bits),
                                       ir_value_u32((uint32_t)(wide.bits >> 32))));
        to_words = ir_make_1(at_end(), DXIL_IR_OP_UnpackUint2x32, to_words);
        to_float = ir_make_1(at_end(), DXIL_IR_OP_BitCastU32F32, to_float);
        k = ir_value_inst(ir_make_2(at_end(), DXIL_IR_OP_FPAdd64, to_float, to_float))->op;
        ir_lower_doubles(blocks, block_count);
        if (k != DXIL_IR_OP_FPAdd64 ||
            ir_inst_of(current->inst_list.prev)->op != DXIL_IR_OP_FPAdd32) {
            fail("a sum of doubles is one of floats", i);
        }
        list_hook_unlink(current->inst_list.prev);
        list_for_each(hook, &current->inst_list) {
            ir_inst_of(hook)->definition = count;
            values[count++][0] = evaluate(ir_inst_of(hook), 0, 1);
        }
        if (values[ir_value_inst(to_words)->definition][0] != wide.bits) {
            fail("the words of a double", i);
        }
        if (values[ir_value_inst(to_float)->definition][0] != narrow.bits) {
            fail("the float of a double", i);
        }
    }
}

int main(void) {
    host_lanes = 64;
    check_classes();
    check_doubles();
    check_programs();
    ir_inst_pool_free(&pool);
    if (failures) {
        return 1;
    }
    printf("ir_lower_test: ok, %d programs the same after each pass, 1024 masks of classes\n",
           PROGRAMS);
    return 0;
}
