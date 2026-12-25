/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef SHADPS4_SHADER_RECOMPILER_IR_IR_INST_H
#define SHADPS4_SHADER_RECOMPILER_IR_IR_INST_H

/* The recompiler's instructions: what each does, its operands, and who uses its result. The C++
 * sees them as IR::Inst (microinstruction.h).
 *
 * An operand that is another instruction's result is itself a link of that instruction's list
 * of uses. So taking a use out touches its two neighbours, however many there are, and no use
 * is a thing of its own to be made and given back. Instructions and their operands lie one
 * after another in a pool that is given back whole: none is freed by itself, and a shader like
 * those before it takes no memory from the heap. */

#include <stddef.h>
#include <stdint.h>

#include <retro_common_api.h>
#include <retro_inline.h>

#include "common/intrusive_list.h"

RETRO_BEGIN_DECLS

/* What a value is: IR::Type's numbers, those the C code asks for */
enum ir_value_type {
    IR_VALUE_NONE = 0,            /* no value, or an operand not set yet */
    IR_VALUE_INST = 1 << 0,       /* an instruction's result: the bits are its address */
    IR_VALUE_SCALAR_REG = 1 << 1, /* a register: the bits are its number */
    IR_VALUE_VECTOR_REG = 1 << 2,
    IR_VALUE_VIRTUAL_REG = 1 << 3, /* its number, and above that its type */
    IR_VALUE_ATTRIBUTE = 1 << 4,   /* an IR::Attribute's number */
    IR_VALUE_PATCH = 1 << 5,       /* an IR::Patch's */
    IR_VALUE_U1 = 1 << 6,          /* constants, and below: the bits, zeroes above them */
    IR_VALUE_U8 = 1 << 7,
    IR_VALUE_U16 = 1 << 8,
    IR_VALUE_U32 = 1 << 9,
    IR_VALUE_U64 = 1 << 10,
    IR_VALUE_F16 = 1 << 11,
    IR_VALUE_F32 = 1 << 12,
    IR_VALUE_F64 = 1 << 13,
    IR_VALUE_U32X2 = 1 << 14, /* and types that only results have */
    IR_VALUE_U32X3 = 1 << 15,
    IR_VALUE_U32X4 = 1 << 16,
    IR_VALUE_F32X2 = 1 << 20,
    IR_VALUE_F32X3 = 1 << 21,
    IR_VALUE_F32X4 = 1 << 22,
    IR_VALUE_STRING = 1 << 26 /* its address */
};

/* Which register a phi stands for (ir_inst_t's reg_tag[0]): IR::RegType's numbers. Those before
 * IR_REG_FIXED_END, with a register's number added, count the hardware's registers through. */
enum ir_reg_type {
    IR_REG_SCALAR = 0,
    IR_REG_VECTOR = 104,
    IR_REG_SCC = IR_REG_VECTOR + 256,
    IR_REG_EXEC,
    IR_REG_VCC_LO,
    IR_REG_VCC_HI,
    IR_REG_M0,
    IR_REG_FIXED_END,
    IR_REG_GOTO_VARIABLE,
    IR_REG_VIRTUAL, /* reg_tag[2] is its type */
    IR_REG_NONE
};

typedef struct ir_value {
    uint32_t value_type;
    uint32_t value_unused;
    uint64_t value_bits;
} ir_value_t;

typedef struct ir_inst ir_inst_t;
typedef struct ir_inst_chunk ir_inst_chunk_t;

/* One of an instruction's operands */
typedef struct ir_arg {
    uint32_t value_type;
    uint32_t operand; /* which of the instruction's it is */
    uint64_t value_bits;
    /* The next use of the same instruction, and what points at this one. Set only while the
     * operand is an instruction's result. */
    struct ir_arg* next_use;
    struct ir_arg** use_link;
} ir_arg_t;

/* Memory handed out one piece after another and given back whole */
typedef struct ir_chunks {
    unsigned char* free_at; /* in the current chunk */
    size_t free_left;
    ir_inst_chunk_t* first_chunk; /* of all of them, kept from one translation to the next */
    ir_inst_chunk_t* current_chunk;
} ir_chunks_t;

/* Not thread-safe: a pool belongs to one translation. A zeroed pool is an empty one. */
typedef struct ir_inst_pool {
    ir_chunks_t kept;    /* the instructions, their operands, the blocks' lists */
    ir_chunks_t scratch; /* what a pass notes while it runs (ir_scratch_take) */
    uint32_t last_mark;  /* ir_inst_pool_new_mark's */
} ir_inst_pool_t;

/* A list of addresses that grows, in the scratch memory. All zeroes is an empty one. */
typedef struct ir_scratch_list {
    void** items;
    uint32_t item_count;
    uint32_t item_capacity;
} ir_scratch_list_t;

struct ir_inst {
    list_hook_t hook; /* in its block. It has to come first. */
    ir_arg_t* args;
    ir_arg_t* uses; /* the latest first */
    ir_inst_pool_t* pool;
    void* parent; /* the block */
    uint64_t flags;
    uint32_t op; /* IR::Opcode's numbers: DXIL_IR_OP_* */
    uint32_t num_args;
    uint32_t arg_capacity;
    uint32_t num_uses;
    uint32_t definition;
    uint32_t mark;
    uint32_t scc_index; /* what a pass numbers an instruction with: good within the pass */
    uint32_t reg_tag[3];
};

void ir_inst_pool_free(ir_inst_pool_t* pool);

/* Gives every instruction back at once. None may be looked at again. */
void ir_inst_pool_reset(ir_inst_pool_t* pool);

/* A number no instruction of the pool is marked with yet, never 0: to mark those a pass has
 * been to */
uint32_t ir_inst_pool_new_mark(ir_inst_pool_t* pool);
/* The first of @count such, one after another: to number them with */
uint32_t ir_inst_pool_new_marks(ir_inst_pool_t* pool, uint32_t count);

/* Memory that stays until the pool is reset, 8-aligned, not cleared. Out of memory stops the
 * emulator, here and below. */
void* ir_inst_pool_take(ir_inst_pool_t* pool, size_t bytes);

/* Memory for the pass that runs, the same way. It gives all of it back as it ends. */
void* ir_scratch_take(ir_inst_pool_t* pool, size_t bytes);
void* ir_scratch_take_zeroed(ir_inst_pool_t* pool, size_t bytes);
void ir_scratch_reset(ir_inst_pool_t* pool);

void ir_scratch_list_grow(ir_inst_pool_t* pool, ir_scratch_list_t* list, uint32_t item_capacity);

static INLINE void ir_scratch_push(ir_inst_pool_t* pool, ir_scratch_list_t* list, void* item) {
    if (list->item_count == list->item_capacity) {
        ir_scratch_list_grow(pool, list, list->item_capacity ? list->item_capacity * 2 : 32);
    }
    list->items[list->item_count++] = item;
}

/* The last item, taken off the list */
static INLINE void* ir_scratch_pop(ir_scratch_list_t* list) {
    return list->items[--list->item_count];
}

/* An instruction in no block, with @num_args operands not set yet; a phi begins with none. Out
 * of memory stops the emulator. */
ir_inst_t* ir_inst_new(ir_inst_pool_t* pool, uint32_t op, uint32_t num_args, uint64_t flags);

/* Makes room for @num_args operands */
void ir_inst_reserve_args(ir_inst_t* inst, uint32_t num_args);

/* Adds an operand to a phi: the value it has when control comes from @block */
void ir_inst_add_phi_arg(ir_inst_t* phi, void* block, uint32_t value_type, uint64_t value_bits);

/* Drops the operands' values. A phi has none after it. */
void ir_inst_clear_args(ir_inst_t* inst);

/* Makes the instruction another, which has @num_args operands and is no phi. Those it has
 * beyond that are dropped. */
void ir_inst_replace_op(ir_inst_t* inst, uint32_t op, uint32_t num_args);

/* Puts a value in the place of the instruction's result wherever that is used */
void ir_inst_replace_uses(ir_inst_t* inst, uint32_t value_type, uint64_t value_bits);

/* Whether an instruction is there for more than its result */
int ir_op_has_side_effects(uint32_t op);

/* The type of an instruction's result. An opcode's: IR_VALUE_INST where it depends. */
uint32_t ir_inst_result_type(const ir_inst_t* inst);
uint32_t ir_op_result_type(uint32_t op);
/* How many operands an opcode takes (a phi: 0), and of what type operand @index, below 6, is:
 * IR_VALUE_INST where that may be any */
uint32_t ir_op_operand_count(uint32_t op);
uint32_t ir_op_operand_type(uint32_t op, uint32_t index);

/* The instruction @arg is an operand of: its address lies ahead of the first operand */
static INLINE ir_inst_t* ir_arg_user(const ir_arg_t* arg) {
    return ((ir_inst_t* const*)(const void*)(arg - arg->operand))[-1];
}

/* A phi's blocks lie behind its operands */
static INLINE void** ir_inst_phi_blocks(const ir_inst_t* phi) {
    return (void**)(void*)(phi->args + phi->arg_capacity);
}

/* The instruction whose result the operand is, or NULL */
static INLINE ir_inst_t* ir_arg_inst(const ir_arg_t* arg) {
    return arg->value_type == IR_VALUE_INST ? (ir_inst_t*)(uintptr_t)arg->value_bits : NULL;
}

/* Sets the value of an operand that is no instruction's result */
static INLINE void ir_arg_init(ir_arg_t* arg, uint32_t value_type, uint64_t value_bits) {
    arg->value_type = value_type;
    arg->value_bits = value_bits;
    if (value_type == IR_VALUE_INST) {
        ir_inst_t* const used = (ir_inst_t*)(uintptr_t)value_bits;

        arg->next_use = used->uses;
        if (used->uses) {
            used->uses->use_link = &arg->next_use;
        }
        arg->use_link = &used->uses;
        used->uses = arg;
        used->num_uses++;
    }
}

/* Takes the operand out of the list of uses it is in, if its value is an instruction's result */
static INLINE void ir_arg_drop(ir_arg_t* arg) {
    if (arg->value_type == IR_VALUE_INST) {
        *arg->use_link = arg->next_use;
        if (arg->next_use) {
            arg->next_use->use_link = arg->use_link;
        }
        ((ir_inst_t*)(uintptr_t)arg->value_bits)->num_uses--;
    }
}

static INLINE void ir_inst_set_arg(ir_inst_t* inst, uint32_t index, uint32_t value_type,
                                   uint64_t value_bits) {
    ir_arg_drop(&inst->args[index]);
    ir_arg_init(&inst->args[index], value_type, value_bits);
}

/* Puts a value in the place of the instruction's result and leaves nothing of the instruction
 * (Void), which stays where it is in its block */
void ir_inst_replace_with(ir_inst_t* inst, uint32_t value_type, uint64_t value_bits);

static INLINE void ir_inst_replace_with_inst(ir_inst_t* inst, const ir_inst_t* other) {
    ir_inst_replace_with(inst, IR_VALUE_INST, (uint64_t)(uintptr_t)other);
}

RETRO_END_DECLS

#endif /* SHADPS4_SHADER_RECOMPILER_IR_IR_INST_H */
