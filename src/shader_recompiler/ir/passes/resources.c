/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* ir_discover_resources: which descriptors a program uses, and what it did to them */

#include <string.h>

#include "shader_recompiler/backend/dxil/dxil_ir.h"
#include "shader_recompiler/backend/dxil/dxil_ir_opcodes.h"
#include "shader_recompiler/ir/passes/resources.h"

uint32_t ir_inst_access(const ir_inst_t* inst) {
    switch (inst->op) {
    case DXIL_IR_OP_LoadBufferU8:
    case DXIL_IR_OP_LoadBufferU16:
    case DXIL_IR_OP_LoadBufferU32:
    case DXIL_IR_OP_LoadBufferU32x2:
    case DXIL_IR_OP_LoadBufferU32x3:
    case DXIL_IR_OP_LoadBufferU32x4:
    case DXIL_IR_OP_LoadBufferU64:
    case DXIL_IR_OP_LoadBufferF32:
    case DXIL_IR_OP_LoadBufferF32x2:
    case DXIL_IR_OP_LoadBufferF32x3:
    case DXIL_IR_OP_LoadBufferF32x4:
    case DXIL_IR_OP_LoadBufferFormatF32:
    case DXIL_IR_OP_ReadConstBuffer:
        return IR_ACCESS_BUFFER;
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
        return IR_ACCESS_BUFFER | IR_ACCESS_WRITES;
    case DXIL_IR_OP_ImageRead:
    case DXIL_IR_OP_ImageQueryDimensions:
    case DXIL_IR_OP_ImageSampleRaw:
        return IR_ACCESS_IMAGE;
    case DXIL_IR_OP_ImageWrite:
        return IR_ACCESS_IMAGE | IR_ACCESS_WRITES;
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
        return IR_ACCESS_IMAGE | IR_ACCESS_WRITES | IR_ACCESS_ATOMIC;
    case DXIL_IR_OP_DataAppend:
    case DXIL_IR_OP_DataConsume:
        return IR_ACCESS_GLOBAL_SHARE;
    case DXIL_IR_OP_LoadSharedU16:
    case DXIL_IR_OP_LoadSharedU32:
    case DXIL_IR_OP_LoadSharedU64:
    case DXIL_IR_OP_WriteSharedU16:
    case DXIL_IR_OP_WriteSharedU32:
    case DXIL_IR_OP_WriteSharedU64:
    case DXIL_IR_OP_SharedAtomicIAdd32:
    case DXIL_IR_OP_SharedAtomicIAdd64:
    case DXIL_IR_OP_SharedAtomicISub32:
    case DXIL_IR_OP_SharedAtomicISub64:
    case DXIL_IR_OP_SharedAtomicSMin32:
    case DXIL_IR_OP_SharedAtomicSMin64:
    case DXIL_IR_OP_SharedAtomicUMin32:
    case DXIL_IR_OP_SharedAtomicUMin64:
    case DXIL_IR_OP_SharedAtomicSMax32:
    case DXIL_IR_OP_SharedAtomicSMax64:
    case DXIL_IR_OP_SharedAtomicUMax32:
    case DXIL_IR_OP_SharedAtomicUMax64:
    case DXIL_IR_OP_SharedAtomicInc32:
    case DXIL_IR_OP_SharedAtomicInc64:
    case DXIL_IR_OP_SharedAtomicDec32:
    case DXIL_IR_OP_SharedAtomicDec64:
    case DXIL_IR_OP_SharedAtomicAnd32:
    case DXIL_IR_OP_SharedAtomicAnd64:
    case DXIL_IR_OP_SharedAtomicOr32:
    case DXIL_IR_OP_SharedAtomicOr64:
    case DXIL_IR_OP_SharedAtomicXor32:
    case DXIL_IR_OP_SharedAtomicXor64:
    case DXIL_IR_OP_SharedAtomicCmpSwap32:
    case DXIL_IR_OP_SharedAtomicCmpSwap64:
        return inst->flags & 0xFF ? IR_ACCESS_GLOBAL_SHARE : 0; /* else a workgroup's own */
    default:
        return 0;
    }
}

/* --- What a shader does to a descriptor --- */

/* The other operand of a @op with the constant @number, or no value */
static ir_value_t operand_beside(ir_value_t value, uint32_t op, uint32_t number) {
    const ir_inst_t* const inst = ir_value_inst(value);
    uint32_t i;

    if (inst && inst->op == op) {
        for (i = 0; i < 2; i++) {
            if (inst->args[i].value_type == IR_VALUE_U32 && inst->args[i].value_bits == number) {
                return ir_arg_value(inst, 1 - i);
            }
        }
    }
    return ir_value(IR_VALUE_NONE, 0);
}

/* The other operand of a @op with any constant, which goes to @number */
static ir_value_t operand_beside_constant(ir_value_t value, uint32_t op, uint32_t* number) {
    const ir_inst_t* const inst = ir_value_inst(value);
    uint32_t i;

    if (inst && inst->op == op) {
        for (i = 0; i < 2; i++) {
            if (inst->args[i].value_type == IR_VALUE_U32) {
                *number = (uint32_t)inst->args[i].value_bits;
                return ir_arg_value(inst, 1 - i);
            }
        }
    }
    return ir_value(IR_VALUE_NONE, 0);
}

static ir_value_t without_first_lane(ir_value_t value) {
    const ir_inst_t* const inst = ir_value_inst(value);

    return inst && inst->op == DXIL_IR_OP_ReadFirstLane ? ir_arg_value(inst, 0) : value;
}

static void find_buffer_fixup(ir_value_t* words, ir_sharp_t* sharp) {
    ir_value_t word;
    ir_value_t records;
    uint32_t number;

    /* s_getpc_b64 s[32:33]; s_add_u32 s32, <constant>, s32; s_addc_u32 s33, 0, s33: a constant
     * buffer that lies behind the program */
    word = operand_beside_constant(words[0], DXIL_IR_OP_IAdd32, &number);
    if (word.value_type == IR_VALUE_INST) {
        const ir_inst_t* const pc = ir_value_inst(word);

        if (pc->op == DXIL_IR_OP_GetPcLo) {
            words[0] = ir_value_u32((uint32_t)pc->args[0].value_bits + number);
            words[1] = ir_value_u32(0);
            sharp->fixup = IR_FIXUP_PROGRAM_BASE;
            return;
        }
    }
    /* s_or_b32 s37, s101, 0x400000: a stride for a buffer that had none */
    word = operand_beside_constant(words[1], DXIL_IR_OP_BitwiseOr32, &number);
    if (word.value_type != IR_VALUE_NONE) {
        words[1] = word;
        sharp->fixup = IR_FIXUP_OR_WORD_1;
        sharp->fixup_number = number;
        return;
    }
    /* s_and_b32 s21, s21, 0xffff; s_lshl_b32 s22, s22, <constant>: bytes out of records */
    word = operand_beside(words[1], DXIL_IR_OP_BitwiseAnd32, 0xFFFFu);
    if (word.value_type != IR_VALUE_NONE) {
        const ir_inst_t* const shift = ir_value_inst(words[2]);

        if (shift && shift->op == DXIL_IR_OP_ShiftLeftLogical32 &&
            shift->args[1].value_type == IR_VALUE_U32) {
            records = ir_arg_value(shift, 0);
            sharp->fixup = IR_FIXUP_SHIFT_RECORDS;
            sharp->fixup_number = (uint32_t)shift->args[1].value_bits;
            words[1] = word;
            words[2] = records;
        }
    }
}

/* s_bfe_u32 vcc_lo, s16, 0xd0000; s_mul_i32 vcc_lo, vcc_lo, 6; s_add_i32 vcc_lo, vcc_lo, 5;
 * s_and_b32 vcc_hi, 0x1fff, vcc_lo; s_and_b32 vcc_lo, s16, 0xffffe000; s_or_b32 s16, vcc_hi,
 * vcc_lo; s_and_b32 vcc_lo, s15, 0xfffffff; s_or_b32 s15, 0xd0000000, vcc_lo: a cube map's faces
 * as an array's layers */
static void find_image_fixup(ir_value_t* words, ir_sharp_t* sharp) {
    const ir_value_t type =
        operand_beside(operand_beside(words[3], DXIL_IR_OP_BitwiseOr32, 0xD0000000u),
                       DXIL_IR_OP_BitwiseAnd32, 0x0FFFFFFFu);
    const ir_inst_t* const depth = ir_value_inst(words[4]);
    uint32_t i;

    if (type.value_type == IR_VALUE_NONE || !depth || depth->op != DXIL_IR_OP_BitwiseOr32) {
        return;
    }
    for (i = 0; i < 2; i++) {
        const ir_value_t rest =
            operand_beside(ir_arg_value(depth, 1 - i), DXIL_IR_OP_BitwiseAnd32, 0xFFFFE000u);

        if (rest.value_type != IR_VALUE_NONE) {
            words[3] = type;
            words[4] = rest;
            sharp->fixup = IR_FIXUP_CUBE_TO_ARRAY;
            return;
        }
    }
}

/* s_bfe_u32 s0, s7, 0x0008000c; s_and_b32 s1, s12, 0xfffff1ff; s_cmp_eq_u32 s0, 0;
 * s_cselect_b32 s12, s1, s12: no anisotropy for a texture of one level, whose word 3 this
 * gives */
static ir_inst_t* find_one_level(ir_value_t word, ir_value_t* unchanged) {
    const ir_inst_t* const select = ir_value_inst(word);
    const ir_inst_t* levels;
    ir_value_t masked;

    if (!select || select->op != DXIL_IR_OP_SelectU32) {
        return NULL;
    }
    levels = ir_value_inst(operand_beside(ir_arg_value(select, 0), DXIL_IR_OP_IEqual32, 0));
    if (!levels || levels->op != DXIL_IR_OP_BitFieldUExtract ||
        levels->args[1].value_type != IR_VALUE_U32 || levels->args[1].value_bits != 12 ||
        levels->args[2].value_type != IR_VALUE_U32 || levels->args[2].value_bits != 8) {
        return NULL;
    }
    masked = operand_beside(ir_arg_value(select, 1), DXIL_IR_OP_BitwiseAnd32, 0xFFFFF1FFu);
    if (masked.value_type == IR_VALUE_NONE) {
        return NULL;
    }
    *unchanged = ir_arg_value(select, 2);
    return ir_value_inst(ir_arg_value(levels, 0));
}

static int is_source(const ir_inst_t* inst) {
    return inst->op == DXIL_IR_OP_GetUserData || inst->op == DXIL_IR_OP_ReadConst ||
           inst->op == DXIL_IR_OP_ReadConstBuffer;
}

/* What is read through a constant buffer to find a resource has to be in the flat buffer too */
static void mark_source(ir_inst_t* source) {
    if (source->op == DXIL_IR_OP_ReadConstBuffer) {
        source->flags |= IR_BUFFER_SHARP_SOURCE;
    }
}

static void find_sampler_fixup(ir_value_t* words, ir_sharp_t* sharp) {
    ir_value_t unchanged;
    ir_inst_t* const image_word = find_one_level(words[0], &unchanged);
    ir_value_t word;

    if (image_word) {
        words[0] = unchanged;
        /* One that cannot be read leaves the sampler its anisotropy */
        if (is_source(image_word)) {
            mark_source(image_word);
            sharp->lod_source = image_word;
            sharp->fixup = IR_FIXUP_NO_ANISO_ONE_LEVEL;
        }
        return;
    }
    word = operand_beside(words[0], DXIL_IR_OP_BitwiseAnd32, 0xFFFFFE00u);
    if (word.value_type != IR_VALUE_NONE) {
        words[0] = word;
        sharp->fixup = IR_FIXUP_WRAP;
        return;
    }
    word = operand_beside(operand_beside(words[0], DXIL_IR_OP_BitwiseOr32, 0x12u),
                          DXIL_IR_OP_BitwiseAnd32, 0xFFFFFE00u);
    if (word.value_type != IR_VALUE_NONE) {
        words[0] = word;
        sharp->fixup = IR_FIXUP_LAST_TEXEL;
        return;
    }
    word = operand_beside(words[0], DXIL_IR_OP_BitwiseAnd32, 0xFFF8F1FFu);
    if (word.value_type != IR_VALUE_NONE) {
        words[0] = word;
        sharp->fixup = IR_FIXUP_NO_ANISO;
    }
}

/* --- The list --- */

typedef void (*fixup_finder_t)(ir_value_t* words, ir_sharp_t* sharp);

/* The words of the descriptor that @low, and @high after it, are put together of */
static void find_words(const ir_inst_t* low, const ir_inst_t* high, fixup_finder_t find_fixup,
                       ir_sharp_t* sharp) {
    ir_value_t words[IR_SHARP_WORDS];
    uint32_t count = 0;
    uint32_t i;

    memset(sharp, 0, sizeof(*sharp));
    memset(words, 0, sizeof(words));
    for (; low; low = high, high = NULL) {
        for (i = 0; i < low->num_args && count < IR_SHARP_WORDS; i++) {
            words[count++] = without_first_lane(ir_arg_value(low, i));
        }
    }
    find_fixup(words, sharp);
    sharp->word_count = count;
    for (i = 0; i < count; i++) {
        const ir_value_t word = without_first_lane(words[i]);
        ir_inst_t* const source = ir_value_inst(word);

        if (source && is_source(source)) {
            mark_source(source);
            sharp->sources[i] = source;
        } else if (word.value_type == IR_VALUE_U32) {
            sharp->constants[i] = (uint32_t)word.value_bits;
        } else {
            sharp->unknown_mask |= (uint32_t)1 << i;
        }
    }
}

static ir_resource_t* new_resource(ir_inst_pool_t* pool, ir_inst_t* inst, uint32_t access) {
    const uint32_t sharp_count = access & IR_ACCESS_GLOBAL_SHARE         ? 0
                                 : inst->op == DXIL_IR_OP_ImageSampleRaw ? 2
                                                                         : 1;
    ir_resource_t* const resource = (ir_resource_t*)ir_inst_pool_take(
        pool, sizeof(ir_resource_t) + sharp_count * sizeof(ir_sharp_t));

    resource->next = NULL;
    resource->user = inst;
    resource->access = access;
    resource->sharp_count = sharp_count;
    resource->sharps = (ir_sharp_t*)(void*)(resource + 1);
    if (access & IR_ACCESS_BUFFER) {
        find_words(ir_arg_inst(&inst->args[0]), NULL, find_buffer_fixup, &resource->sharps[0]);
    } else if (access & IR_ACCESS_IMAGE) {
        const ir_inst_t* const handle = ir_arg_inst(&inst->args[0]);

        find_words(ir_arg_inst(&handle->args[0]), ir_arg_inst(&handle->args[1]), find_image_fixup,
                   &resource->sharps[0]);
        if (sharp_count == 2) {
            find_words(ir_arg_inst(&inst->args[1]), NULL, find_sampler_fixup, &resource->sharps[1]);
        }
    }
    return resource;
}

ir_resource_t* ir_discover_resources(ir_block_t* const* blocks, uint32_t count) {
    ir_resource_t* first = NULL;
    ir_resource_t** last = &first;
    uint32_t i;

    for (i = 0; i < count; i++) {
        ir_block_t* const block = blocks[i];
        list_hook_t* hook;

        for (hook = block->inst_list.next; hook != &block->inst_list; hook = hook->next) {
            ir_inst_t* const inst = ir_inst_of(hook);
            const uint32_t access = ir_inst_access(inst);

            if (access) {
                *last = new_resource(block->pool, inst, access);
                last = &(*last)->next;
            }
        }
    }
    return first;
}

uint32_t ir_flat_offset(const ir_inst_t* source) {
    uint32_t offset;

    if (source->op == DXIL_IR_OP_GetUserData) {
        return (uint32_t)source->args[0].value_bits;
    }
    offset = source->op == DXIL_IR_OP_ReadConstBuffer ? IR_BUFFER_FLAT_OFFSET(source->flags)
                                                      : (uint32_t)source->flags & 0xFFFFu;
    return offset ? offset : IR_FETCH_UNKNOWN;
}

void ir_sharp_find(const ir_sharp_t* sharp, ir_sharp_fetch_t* fetch) {
    const uint32_t all = ((uint32_t)1 << sharp->word_count) - 1;
    uint32_t is_unknown = sharp->unknown_mask;
    uint32_t is_apart = 0;
    uint32_t i;

    memset(fetch, 0, sizeof(*fetch));
    for (i = 0; i < sharp->word_count; i++) {
        if (sharp->sources[i]) {
            const uint32_t offset = ir_flat_offset(sharp->sources[i]);

            fetch->offsets[i] = (uint16_t)offset;
            fetch->load_mask |= (uint8_t)(1u << i);
            is_unknown |= offset == IR_FETCH_UNKNOWN;
            is_apart |= offset - fetch->offsets[0] != i;
        } else {
            fetch->immediates[i] = sharp->constants[i];
        }
    }
    fetch->summary = is_unknown                            ? IR_FETCH_INVALID
                     : is_apart || fetch->load_mask != all ? IR_FETCH_MULTI_LOAD
                                                           : IR_FETCH_SINGLE_LOAD;
}
