/* SPDX-FileCopyrightText: Copyright 2025 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* ir_shared_memory_types, ir_simplify_shared_memory and ir_shared_memory_to_buffer */

#include "common/c_bridge.h"
#include "shader_recompiler/backend/dxil/dxil_ir.h"
#include "shader_recompiler/backend/dxil/dxil_ir_opcodes.h"
#include "shader_recompiler/ir/passes/lower.h"

/* The type an access of shared memory is of; IR_VALUE_NONE for another instruction */
static uint32_t shared_type(uint32_t op) {
    switch (op) {
    case DXIL_IR_OP_LoadSharedU16:
    case DXIL_IR_OP_WriteSharedU16:
        return IR_VALUE_U16;
    case DXIL_IR_OP_LoadSharedU32:
    case DXIL_IR_OP_WriteSharedU32:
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
    case DXIL_IR_OP_SharedAtomicCmpSwap32:
        return IR_VALUE_U32;
    case DXIL_IR_OP_LoadSharedU64:
    case DXIL_IR_OP_WriteSharedU64:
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
    case DXIL_IR_OP_SharedAtomicCmpSwap64:
        return IR_VALUE_U64;
    default:
        return IR_VALUE_NONE;
    }
}

static int is_load_or_store(uint32_t op) {
    switch (op) {
    case DXIL_IR_OP_LoadSharedU16:
    case DXIL_IR_OP_LoadSharedU32:
    case DXIL_IR_OP_LoadSharedU64:
    case DXIL_IR_OP_WriteSharedU16:
    case DXIL_IR_OP_WriteSharedU32:
    case DXIL_IR_OP_WriteSharedU64:
        return 1;
    default:
        return 0;
    }
}

uint32_t ir_shared_memory_types(ir_block_t* const* blocks, uint32_t count) {
    uint32_t types = IR_VALUE_NONE;
    list_hook_t* hook;
    uint32_t i;

    for (i = 0; i < count; i++) {
        list_for_each(hook, &blocks[i]->inst_list) {
            types |= shared_type(ir_inst_of(hook)->op);
        }
    }
    return types;
}

/* --- 16 and 64 bits in words --- */

static ir_value_t bitwise_and(ir_place_t place, ir_value_t value, uint32_t mask) {
    return ir_make_2(place, DXIL_IR_OP_BitwiseAnd32, value, ir_value_u32(mask));
}

/* Where in its word the 16 bits at an offset begin */
static ir_value_t half_position(ir_place_t place, ir_value_t offset) {
    return ir_make_2(place, DXIL_IR_OP_IMul32, bitwise_and(place, offset, 2), ir_value_u32(8));
}

static void load_half(ir_inst_t* inst) {
    const ir_place_t place = ir_place_before(inst);
    const ir_value_t offset = ir_arg_value(inst, 0);
    const ir_value_t word =
        ir_make_1(place, DXIL_IR_OP_LoadSharedU32, bitwise_and(place, offset, ~(uint32_t)3));
    const ir_value_t half = ir_make_3(place, DXIL_IR_OP_BitFieldUExtract, word,
                                      half_position(place, offset), ir_value_u32(16));

    ir_inst_replace_with_value(inst, ir_make_1(place, DXIL_IR_OP_ConvertU16U32, half));
}

static void store_half(ir_inst_t* inst) {
    const ir_place_t place = ir_place_before(inst);
    const ir_value_t offset = ir_arg_value(inst, 0);
    const ir_value_t value = ir_make_1(place, DXIL_IR_OP_ConvertU32U16, ir_arg_value(inst, 1));
    const ir_value_t position = half_position(place, offset);
    const ir_value_t word_offset = bitwise_and(place, offset, ~(uint32_t)3);
    const ir_value_t word = ir_make_1(place, DXIL_IR_OP_LoadSharedU32, word_offset);

    ir_make_2(
        place, DXIL_IR_OP_WriteSharedU32, word_offset,
        ir_make_4(place, DXIL_IR_OP_BitFieldInsert32, word, value, position, ir_value_u32(16)));
    ir_inst_replace_with(inst, IR_VALUE_NONE, 0);
}

static ir_value_t next_word(ir_place_t place, ir_value_t offset) {
    return ir_make_2(place, DXIL_IR_OP_IAdd32, offset, ir_value_u32(4));
}

static void load_pair(ir_inst_t* inst) {
    const ir_place_t place = ir_place_before(inst);
    const ir_value_t offset = ir_arg_value(inst, 0);
    const ir_value_t low = ir_make_1(place, DXIL_IR_OP_LoadSharedU32, offset);
    const ir_value_t high = ir_make_1(place, DXIL_IR_OP_LoadSharedU32, next_word(place, offset));

    ir_inst_replace_with_value(
        inst, ir_make_1(place, DXIL_IR_OP_PackUint2x32,
                        ir_make_2(place, DXIL_IR_OP_CompositeConstructU32x2, low, high)));
}

static void store_pair(ir_inst_t* inst) {
    const ir_place_t place = ir_place_before(inst);
    const ir_value_t offset = ir_arg_value(inst, 0);
    const ir_value_t words = ir_make_1(place, DXIL_IR_OP_UnpackUint2x32, ir_arg_value(inst, 1));
    const ir_value_t low =
        ir_make_2(place, DXIL_IR_OP_CompositeExtractU32x2, words, ir_value_u32(0));
    const ir_value_t high =
        ir_make_2(place, DXIL_IR_OP_CompositeExtractU32x2, words, ir_value_u32(1));

    ir_make_2(place, DXIL_IR_OP_WriteSharedU32, offset, low);
    ir_make_2(place, DXIL_IR_OP_WriteSharedU32, next_word(place, offset), high);
    ir_inst_replace_with(inst, IR_VALUE_NONE, 0);
}

void ir_simplify_shared_memory(ir_block_t* const* blocks, uint32_t count) {
    uint32_t atomic_types = IR_VALUE_NONE;
    uint32_t other_types = IR_VALUE_NONE;
    list_hook_t* hook;
    uint32_t i;

    for (i = 0; i < count; i++) {
        list_for_each(hook, &blocks[i]->inst_list) {
            const uint32_t op = ir_inst_of(hook)->op;

            if (is_load_or_store(op)) {
                other_types |= shared_type(op);
            } else {
                atomic_types |= shared_type(op);
            }
        }
    }
    if (!(other_types & ~atomic_types & (IR_VALUE_U16 | IR_VALUE_U64))) {
        return;
    }
    for (i = 0; i < count; i++) {
        list_for_each(hook, &blocks[i]->inst_list) {
            ir_inst_t* const inst = ir_inst_of(hook);

            if (shared_type(inst->op) & atomic_types) {
                continue;
            }
            switch (inst->op) {
            case DXIL_IR_OP_LoadSharedU16:
                load_half(inst);
                break;
            case DXIL_IR_OP_WriteSharedU16:
                store_half(inst);
                break;
            case DXIL_IR_OP_LoadSharedU64:
                load_pair(inst);
                break;
            case DXIL_IR_OP_WriteSharedU64:
                store_pair(inst);
                break;
            default:
                break;
            }
        }
    }
}

/* --- Shared memory in a buffer --- */

/* The operation on a buffer that is @op on shared memory */
static uint32_t buffer_op(uint32_t op) {
    switch (op) {
    case DXIL_IR_OP_LoadSharedU16:
        return DXIL_IR_OP_LoadBufferU16;
    case DXIL_IR_OP_LoadSharedU32:
        return DXIL_IR_OP_LoadBufferU32;
    case DXIL_IR_OP_LoadSharedU64:
        return DXIL_IR_OP_LoadBufferU64;
    case DXIL_IR_OP_WriteSharedU16:
        return DXIL_IR_OP_StoreBufferU16;
    case DXIL_IR_OP_WriteSharedU32:
        return DXIL_IR_OP_StoreBufferU32;
    case DXIL_IR_OP_WriteSharedU64:
        return DXIL_IR_OP_StoreBufferU64;
    case DXIL_IR_OP_SharedAtomicIAdd32:
        return DXIL_IR_OP_BufferAtomicIAdd32;
    case DXIL_IR_OP_SharedAtomicIAdd64:
        return DXIL_IR_OP_BufferAtomicIAdd64;
    case DXIL_IR_OP_SharedAtomicISub32:
        return DXIL_IR_OP_BufferAtomicISub32;
    case DXIL_IR_OP_SharedAtomicSMin32:
        return DXIL_IR_OP_BufferAtomicSMin32;
    case DXIL_IR_OP_SharedAtomicSMin64:
        return DXIL_IR_OP_BufferAtomicSMin64;
    case DXIL_IR_OP_SharedAtomicUMin32:
        return DXIL_IR_OP_BufferAtomicUMin32;
    case DXIL_IR_OP_SharedAtomicUMin64:
        return DXIL_IR_OP_BufferAtomicUMin64;
    case DXIL_IR_OP_SharedAtomicSMax32:
        return DXIL_IR_OP_BufferAtomicSMax32;
    case DXIL_IR_OP_SharedAtomicSMax64:
        return DXIL_IR_OP_BufferAtomicSMax64;
    case DXIL_IR_OP_SharedAtomicUMax32:
        return DXIL_IR_OP_BufferAtomicUMax32;
    case DXIL_IR_OP_SharedAtomicUMax64:
        return DXIL_IR_OP_BufferAtomicUMax64;
    case DXIL_IR_OP_SharedAtomicInc32:
        return DXIL_IR_OP_BufferAtomicInc32;
    case DXIL_IR_OP_SharedAtomicDec32:
        return DXIL_IR_OP_BufferAtomicDec32;
    case DXIL_IR_OP_SharedAtomicAnd32:
        return DXIL_IR_OP_BufferAtomicAnd32;
    case DXIL_IR_OP_SharedAtomicOr32:
        return DXIL_IR_OP_BufferAtomicOr32;
    case DXIL_IR_OP_SharedAtomicXor32:
        return DXIL_IR_OP_BufferAtomicXor32;
    case DXIL_IR_OP_SharedAtomicCmpSwap32:
        return DXIL_IR_OP_BufferAtomicCmpSwap32;
    default:
        c_unreachable(__FILE__, __LINE__, "buffer_op",
                      "an atomic operation of 64 bits that buffers do not have");
        return 0;
    }
}

void ir_shared_memory_to_buffer(ir_block_t* const* blocks, uint32_t count, uint32_t binding,
                                uint32_t group_bytes) {
    list_hook_t* hook;
    uint32_t i;
    uint32_t k;

    for (i = 0; i < count; i++) {
        list_for_each(hook, &blocks[i]->inst_list) {
            ir_inst_t* const inst = ir_inst_of(hook);
            ir_inst_t* access;
            ir_place_t place;
            ir_value_t address;

            if (shared_type(inst->op) == IR_VALUE_NONE) {
                continue;
            }
            place = ir_place_before(inst);
            address = ir_make_2(place, DXIL_IR_OP_IMul32,
                                ir_make_attribute_u32(place, DXIL_IR_ATTRIBUTE_WORKGROUP_INDEX, 0),
                                ir_value_u32(group_bytes));
            address = ir_make_2(place, DXIL_IR_OP_IAdd32, ir_arg_value(inst, 0), address);
            access =
                ir_block_insert(place.block, place.before, buffer_op(inst->op), inst->num_args + 1);
            ir_arg_init(&access->args[0], IR_VALUE_U32, binding);
            ir_arg_init(&access->args[1], address.value_type, address.value_bits);
            for (k = 1; k < inst->num_args; k++) {
                ir_arg_init(&access->args[k + 1], inst->args[k].value_type,
                            inst->args[k].value_bits);
            }
            ir_inst_replace_with_inst(inst, access);
        }
    }
}
