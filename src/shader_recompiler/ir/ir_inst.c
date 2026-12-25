/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "shader_recompiler/ir/ir_inst.h"

#include <stdlib.h>
#include <string.h>

#include "common/c_bridge.h"
#include "shader_recompiler/backend/dxil/dxil_ir_opcodes.h"

#define IR_INST_CHUNK_BYTES ((size_t)256 * 1024)

struct ir_inst_chunk {
    ir_inst_chunk_t* next;
    size_t bytes; /* behind this */
};

static void enter_chunk(ir_chunks_t* chunks, ir_inst_chunk_t* chunk) {
    chunks->current_chunk = chunk;
    chunks->free_at = chunk ? (unsigned char*)(chunk + 1) : NULL;
    chunks->free_left = chunk ? chunk->bytes : 0;
}

/* Memory when the current chunk has not that much left: the next chunk's, or a new one's */
static void* chunks_take_more(ir_chunks_t* chunks, size_t bytes) {
    ir_inst_chunk_t* chunk =
        chunks->current_chunk ? chunks->current_chunk->next : chunks->first_chunk;
    void* memory;

    if (!chunk || chunk->bytes < bytes) {
        size_t wanted = IR_INST_CHUNK_BYTES;
        ir_inst_chunk_t* added;

        /* Rounded up, for the next one that is a little larger to fit in it too */
        while (wanted < bytes) {
            wanted *= 2;
        }
        added = (ir_inst_chunk_t*)malloc(sizeof(*added) + wanted);

        if (!added) {
            c_unreachable(__FILE__, __LINE__, "chunks_take_more", "out of memory");
        }
        added->bytes = wanted;
        added->next = chunk;
        if (chunks->current_chunk) {
            chunks->current_chunk->next = added;
        } else {
            chunks->first_chunk = added;
        }
        chunk = added;
    }
    enter_chunk(chunks, chunk);
    memory = chunks->free_at;
    chunks->free_at += bytes;
    chunks->free_left -= bytes;
    return memory;
}

/* @bytes is a multiple of 8, and so is every address given */
static INLINE void* chunks_take(ir_chunks_t* chunks, size_t bytes) {
    void* memory = chunks->free_at;

    if (chunks->free_left < bytes) {
        return chunks_take_more(chunks, bytes);
    }
    chunks->free_at += bytes;
    chunks->free_left -= bytes;
    return memory;
}

static void chunks_free(ir_chunks_t* chunks) {
    ir_inst_chunk_t* chunk = chunks->first_chunk;

    while (chunk) {
        ir_inst_chunk_t* next = chunk->next;
        free(chunk);
        chunk = next;
    }
    chunks->first_chunk = NULL;
    enter_chunk(chunks, NULL);
}

void ir_inst_pool_free(ir_inst_pool_t* pool) {
    chunks_free(&pool->kept);
    chunks_free(&pool->scratch);
}

void ir_inst_pool_reset(ir_inst_pool_t* pool) {
    enter_chunk(&pool->kept, pool->kept.first_chunk);
    ir_scratch_reset(pool);
}

void* ir_inst_pool_take(ir_inst_pool_t* pool, size_t bytes) {
    return chunks_take(&pool->kept, (bytes + 7) & ~(size_t)7);
}

void* ir_scratch_take(ir_inst_pool_t* pool, size_t bytes) {
    return chunks_take(&pool->scratch, (bytes + 7) & ~(size_t)7);
}

void* ir_scratch_take_zeroed(ir_inst_pool_t* pool, size_t bytes) {
    void* const memory = ir_scratch_take(pool, bytes);
    memset(memory, 0, bytes);
    return memory;
}

void ir_scratch_reset(ir_inst_pool_t* pool) {
    enter_chunk(&pool->scratch, pool->scratch.first_chunk);
}

void ir_scratch_list_grow(ir_inst_pool_t* pool, ir_scratch_list_t* list, uint32_t item_capacity) {
    void** const items = (void**)ir_scratch_take(pool, item_capacity * sizeof(void*));

    if (list->item_count) {
        memcpy(items, list->items, list->item_count * sizeof(void*));
    }
    list->items = items;
    list->item_capacity = item_capacity;
}

uint32_t ir_inst_pool_new_marks(ir_inst_pool_t* pool, uint32_t count) {
    const uint32_t first = pool->last_mark + 1;

    if (first == 0 || 0xFFFFFFFFu - first < count) {
        /* Four billion marks on, what an instruction is marked with is long gone */
        pool->last_mark = count;
        return 1;
    }
    pool->last_mark += count;
    return first;
}

uint32_t ir_inst_pool_new_mark(ir_inst_pool_t* pool) {
    return ir_inst_pool_new_marks(pool, 1);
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
    ir_inst_t* const inst = (ir_inst_t*)chunks_take(
        &pool->kept, sizeof(*inst) + sizeof(ir_inst_t*) + num_args * sizeof(ir_arg_t));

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
    inst->reg_tag[0] = IR_REG_NONE;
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
    args =
        lay_args(inst,
                 chunks_take(&inst->pool->kept, sizeof(ir_inst_t*) + num_args * sizeof(ir_arg_t) +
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

void ir_inst_replace_with(ir_inst_t* inst, uint32_t value_type, uint64_t value_bits) {
    ir_inst_replace_uses(inst, value_type, value_bits);
    drop_args(inst, 0);
    inst->op = DXIL_IR_OP_Void;
    inst->num_args = 0;
}

/* IR::Type's numbers by the names the list of opcodes has for them */
enum ir_type_name {
    IR_TYPE_Void = 0,
    IR_TYPE_Opaque = 1 << 0,
    IR_TYPE_ScalarReg = 1 << 1,
    IR_TYPE_VectorReg = 1 << 2,
    IR_TYPE_VirtualReg = 1 << 3,
    IR_TYPE_Attribute = 1 << 4,
    IR_TYPE_Patch = 1 << 5,
    IR_TYPE_U1 = 1 << 6,
    IR_TYPE_U8 = 1 << 7,
    IR_TYPE_U16 = 1 << 8,
    IR_TYPE_U32 = 1 << 9,
    IR_TYPE_U64 = 1 << 10,
    IR_TYPE_F16 = 1 << 11,
    IR_TYPE_F32 = 1 << 12,
    IR_TYPE_F64 = 1 << 13,
    IR_TYPE_U32x2 = 1 << 14,
    IR_TYPE_U32x3 = 1 << 15,
    IR_TYPE_U32x4 = 1 << 16,
    IR_TYPE_F16x2 = 1 << 17,
    IR_TYPE_F16x3 = 1 << 18,
    IR_TYPE_F16x4 = 1 << 19,
    IR_TYPE_F32x2 = 1 << 20,
    IR_TYPE_F32x3 = 1 << 21,
    IR_TYPE_F32x4 = 1 << 22,
    IR_TYPE_F64x2 = 1 << 23,
    IR_TYPE_F64x3 = 1 << 24,
    IR_TYPE_F64x4 = 1 << 25,
    IR_TYPE_StringLiteral = 1 << 26
};

uint32_t ir_op_result_type(uint32_t op) {
#define IR_RESULT_TYPE(name, type) IR_TYPE_##type,
    static const uint32_t types[] = {DXIL_IR_OPCODES(IR_RESULT_TYPE) IR_TYPE_Void};
#undef IR_RESULT_TYPE

    return types[op];
}

uint32_t ir_inst_result_type(const ir_inst_t* inst) {
    if (inst->op == DXIL_IR_OP_Phi) {
        return (uint32_t)inst->flags;
    }
    if (inst->op == DXIL_IR_OP_GetVirtualRegister) {
        return (uint32_t)(inst->args[0].value_bits >> 32);
    }
    return ir_op_result_type(inst->op);
}

uint32_t ir_op_operand_count(uint32_t op) {
#define IR_OPERAND_COUNT(name, count, a, b, c, d, e, f) count,
    static const uint8_t counts[] = {DXIL_IR_OPCODE_OPERANDS(IR_OPERAND_COUNT) 0};
#undef IR_OPERAND_COUNT

    return counts[op];
}

uint32_t ir_op_operand_type(uint32_t op, uint32_t index) {
#define IR_OPERAND_TYPES(name, count, a, b, c, d, e, f)                                            \
    {IR_TYPE_##a, IR_TYPE_##b, IR_TYPE_##c, IR_TYPE_##d, IR_TYPE_##e, IR_TYPE_##f},
    static const uint32_t types[][6] = {DXIL_IR_OPCODE_OPERANDS(IR_OPERAND_TYPES){0}};
#undef IR_OPERAND_TYPES

    return types[op][index];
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
