/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "shader_recompiler/ir/ir_inst.h"

#include <stdlib.h>

#include "common/c_bridge.h"
#include "shader_recompiler/backend/dxil/dxil_ir_opcodes.h"

#define IR_INST_CHUNK_BYTES ((size_t)256 * 1024)

struct ir_inst_chunk {
    ir_inst_chunk_t* next;
    size_t bytes; /* behind this */
};

static void pool_enter_chunk(ir_inst_pool_t* pool, ir_inst_chunk_t* chunk) {
    pool->current = chunk;
    pool->free_at = chunk ? (unsigned char*)(chunk + 1) : NULL;
    pool->free_left = chunk ? chunk->bytes : 0;
}

/* Memory when the current chunk has not that much left: the next chunk's, or a new one's */
static void* pool_take_more(ir_inst_pool_t* pool, size_t bytes) {
    ir_inst_chunk_t* chunk = pool->current ? pool->current->next : pool->chunks;
    void* memory;

    if (!chunk || chunk->bytes < bytes) {
        const size_t wanted = bytes > IR_INST_CHUNK_BYTES ? bytes : IR_INST_CHUNK_BYTES;
        ir_inst_chunk_t* const added = (ir_inst_chunk_t*)malloc(sizeof(*added) + wanted);

        if (!added) {
            c_unreachable(__FILE__, __LINE__, "pool_take_more", "out of memory");
        }
        added->bytes = wanted;
        added->next = chunk;
        if (pool->current) {
            pool->current->next = added;
        } else {
            pool->chunks = added;
        }
        chunk = added;
    }
    pool_enter_chunk(pool, chunk);
    memory = pool->free_at;
    pool->free_at += bytes;
    pool->free_left -= bytes;
    return memory;
}

/* @bytes is a multiple of 8, and so is every address given */
static INLINE void* pool_take(ir_inst_pool_t* pool, size_t bytes) {
    void* memory = pool->free_at;

    if (pool->free_left < bytes) {
        return pool_take_more(pool, bytes);
    }
    pool->free_at += bytes;
    pool->free_left -= bytes;
    return memory;
}

void ir_inst_pool_free(ir_inst_pool_t* pool) {
    ir_inst_chunk_t* chunk = pool->chunks;

    while (chunk) {
        ir_inst_chunk_t* next = chunk->next;
        free(chunk);
        chunk = next;
    }
    pool->chunks = NULL;
    pool_enter_chunk(pool, NULL);
}

void ir_inst_pool_reset(ir_inst_pool_t* pool) {
    pool_enter_chunk(pool, pool->chunks);
}

uint32_t ir_inst_pool_new_mark(ir_inst_pool_t* pool) {
    if (++pool->last_mark == 0) {
        /* Four billion passes on, what an instruction is marked with is long gone */
        pool->last_mark = 1;
    }
    return pool->last_mark;
}

/* Operands laid at @memory, which has room for the user's address and @num_args of them */
static ir_arg_t* lay_args(ir_inst_t* inst, void* memory, uint32_t num_args) {
    ir_arg_t* const args = (ir_arg_t*)(void*)((ir_inst_t**)memory + 1);
    uint32_t i;

    *(ir_inst_t**)memory = inst;
    for (i = 0; i < num_args; i++) {
        args[i].value_type = IR_VALUE_NONE;
        args[i].operand = i;
        args[i].value_bits = 0;
    }
    return args;
}

ir_inst_t* ir_inst_new(ir_inst_pool_t* pool, uint32_t op, uint32_t num_args, uint64_t flags) {
    ir_inst_t* const inst = (ir_inst_t*)pool_take(pool, sizeof(*inst) + sizeof(ir_inst_t*) +
                                                            num_args * sizeof(ir_arg_t));

    list_hook_init(&inst->hook);
    inst->args = lay_args(inst, inst + 1, num_args);
    inst->uses = NULL;
    inst->pool = pool;
    inst->parent = NULL;
    inst->flags = flags;
    inst->op = op;
    inst->num_args = num_args;
    inst->arg_capacity = num_args;
    inst->num_uses = 0;
    inst->definition = 0;
    inst->mark = 0;
    inst->scc_index = 0;
    inst->reg_tag[0] = 0;
    inst->reg_tag[1] = 0;
    inst->reg_tag[2] = 0;
    return inst;
}

void ir_inst_reserve_args(ir_inst_t* inst, uint32_t num_args) {
    const int is_phi = inst->op == DXIL_IR_OP_Phi;
    void** const old_blocks = ir_inst_phi_blocks(inst);
    ir_arg_t* args;
    uint32_t i;

    if (num_args <= inst->arg_capacity) {
        return;
    }
    args = lay_args(inst,
                    pool_take(inst->pool, sizeof(ir_inst_t*) + num_args * sizeof(ir_arg_t) +
                                              (is_phi ? num_args * sizeof(void*) : 0)),
                    num_args);
    for (i = 0; i < inst->num_args; i++) {
        const ir_arg_t* const from = &inst->args[i];

        args[i] = *from;
        if (from->value_type == IR_VALUE_INST) {
            /* It keeps its place among the uses */
            *from->use_link = &args[i];
            if (from->next_use) {
                from->next_use->use_link = &args[i].next_use;
            }
        }
    }
    if (is_phi) {
        void** const blocks = (void**)(void*)(args + num_args);
        for (i = 0; i < inst->num_args; i++) {
            blocks[i] = old_blocks[i];
        }
    }
    inst->args = args;
    inst->arg_capacity = num_args;
}

void ir_inst_add_phi_arg(ir_inst_t* phi, void* block, uint32_t value_type, uint64_t value_bits) {
    const uint32_t index = phi->num_args;

    if (index == phi->arg_capacity) {
        ir_inst_reserve_args(phi, index ? index * 2 : 2);
    }
    phi->num_args = index + 1;
    ir_inst_phi_blocks(phi)[index] = block;
    ir_arg_init(&phi->args[index], value_type, value_bits);
}

static void drop_args(ir_inst_t* inst, uint32_t from) {
    uint32_t i;

    for (i = from; i < inst->num_args; i++) {
        ir_arg_drop(&inst->args[i]);
        inst->args[i].value_type = IR_VALUE_NONE;
        inst->args[i].value_bits = 0;
    }
}

void ir_inst_clear_args(ir_inst_t* inst) {
    drop_args(inst, 0);
    if (inst->op == DXIL_IR_OP_Phi) {
        inst->num_args = 0;
    }
}

void ir_inst_replace_op(ir_inst_t* inst, uint32_t op, uint32_t num_args) {
    drop_args(inst, inst->op == DXIL_IR_OP_Phi ? 0 : num_args);
    /* Those beyond the ones it had were never set, or dropped */
    inst->op = op;
    ir_inst_reserve_args(inst, num_args);
    inst->num_args = num_args;
}

void ir_inst_replace_uses(ir_inst_t* inst, uint32_t value_type, uint64_t value_bits) {
    ir_arg_t* use = inst->uses;

    inst->uses = NULL;
    inst->num_uses = 0;
    while (use) {
        ir_arg_t* const next = use->next_use;
        ir_arg_init(use, value_type, value_bits);
        use = next;
    }
}

int ir_op_has_side_effects(uint32_t op) {
    switch (op) {
    case DXIL_IR_OP_Barrier:
    case DXIL_IR_OP_WorkgroupMemoryBarrier:
    case DXIL_IR_OP_DeviceMemoryBarrier:
    case DXIL_IR_OP_SubgroupBarrier:
    case DXIL_IR_OP_ConditionRef:
    case DXIL_IR_OP_Prologue:
    case DXIL_IR_OP_Epilogue:
    case DXIL_IR_OP_Discard:
    case DXIL_IR_OP_DiscardCond:
    case DXIL_IR_OP_SetAttribute:
    case DXIL_IR_OP_SetTcsGenericAttribute:
    case DXIL_IR_OP_SetPatch:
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
    case DXIL_IR_OP_StoreBufferFormatF32:
    case DXIL_IR_OP_BufferAtomicIAdd32:
    case DXIL_IR_OP_BufferAtomicIAdd64:
    case DXIL_IR_OP_BufferAtomicISub32:
    case DXIL_IR_OP_BufferAtomicSMin32:
    case DXIL_IR_OP_BufferAtomicSMin64:
    case DXIL_IR_OP_BufferAtomicUMin32:
    case DXIL_IR_OP_BufferAtomicUMin64:
    case DXIL_IR_OP_BufferAtomicFMin32:
    case DXIL_IR_OP_BufferAtomicSMax32:
    case DXIL_IR_OP_BufferAtomicSMax64:
    case DXIL_IR_OP_BufferAtomicUMax32:
    case DXIL_IR_OP_BufferAtomicUMax64:
    case DXIL_IR_OP_BufferAtomicFMax32:
    case DXIL_IR_OP_BufferAtomicInc32:
    case DXIL_IR_OP_BufferAtomicDec32:
    case DXIL_IR_OP_BufferAtomicAnd32:
    case DXIL_IR_OP_BufferAtomicOr32:
    case DXIL_IR_OP_BufferAtomicXor32:
    case DXIL_IR_OP_BufferAtomicSwap32:
    case DXIL_IR_OP_BufferAtomicCmpSwap32:
    case DXIL_IR_OP_BufferAtomicFCmpSwap32:
    case DXIL_IR_OP_WriteSharedU16:
    case DXIL_IR_OP_WriteSharedU32:
    case DXIL_IR_OP_WriteSharedU64:
    case DXIL_IR_OP_SharedAtomicIAdd32:
    case DXIL_IR_OP_SharedAtomicISub32:
    case DXIL_IR_OP_SharedAtomicSMin32:
    case DXIL_IR_OP_SharedAtomicUMin32:
    case DXIL_IR_OP_SharedAtomicSMax32:
    case DXIL_IR_OP_SharedAtomicUMax32:
    case DXIL_IR_OP_SharedAtomicInc32:
    case DXIL_IR_OP_SharedAtomicDec32:
    case DXIL_IR_OP_SharedAtomicAnd32:
    case DXIL_IR_OP_SharedAtomicOr32:
    case DXIL_IR_OP_SharedAtomicXor32:
    case DXIL_IR_OP_SharedAtomicIAdd64:
    case DXIL_IR_OP_SharedAtomicISub64:
    case DXIL_IR_OP_SharedAtomicSMin64:
    case DXIL_IR_OP_SharedAtomicUMin64:
    case DXIL_IR_OP_SharedAtomicSMax64:
    case DXIL_IR_OP_SharedAtomicUMax64:
    case DXIL_IR_OP_SharedAtomicInc64:
    case DXIL_IR_OP_SharedAtomicDec64:
    case DXIL_IR_OP_SharedAtomicAnd64:
    case DXIL_IR_OP_SharedAtomicOr64:
    case DXIL_IR_OP_SharedAtomicXor64:
    case DXIL_IR_OP_SharedAtomicCmpSwap32:
    case DXIL_IR_OP_SharedAtomicCmpSwap64:
    case DXIL_IR_OP_ImageWrite:
    case DXIL_IR_OP_ImageAtomicIAdd32:
    case DXIL_IR_OP_ImageAtomicSMin32:
    case DXIL_IR_OP_ImageAtomicUMin32:
    case DXIL_IR_OP_ImageAtomicSMax32:
    case DXIL_IR_OP_ImageAtomicUMax32:
    case DXIL_IR_OP_ImageAtomicFMax32:
    case DXIL_IR_OP_ImageAtomicFMin32:
    case DXIL_IR_OP_ImageAtomicInc32:
    case DXIL_IR_OP_ImageAtomicDec32:
    case DXIL_IR_OP_ImageAtomicAnd32:
    case DXIL_IR_OP_ImageAtomicOr32:
    case DXIL_IR_OP_ImageAtomicXor32:
    case DXIL_IR_OP_ImageAtomicExchange32:
    case DXIL_IR_OP_ImageAtomicCmpSwap32:
    case DXIL_IR_OP_DebugPrint:
    case DXIL_IR_OP_EmitVertex:
    case DXIL_IR_OP_EmitPrimitive:
        return 1;
    default:
        return 0;
    }
}
