/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "shader_recompiler/backend/spirv/spirv_writer.h"

#include <stdio.h>

#include "common/c_bridge.h"

#define TYPE(name) (writer->type_ids[SPIRV_TYPE_##name])
#define IN(op, first, last) ((op) >= DXIL_IR_OP_##first && (op) <= DXIL_IR_OP_##last)

/* --- Buffers --- */

static const spirv_buffer_t* buffer_of(const spirv_writer_t* writer, const ir_inst_t* inst) {
    return &writer->buffers[(uint32_t)inst->args[0].value_bits];
}

/* What is at @address among the buffer's words of a kind, from where it is bound */
static uint32_t word_pointer(spirv_writer_t* writer, const spirv_buffer_t* buffer, uint32_t kind,
                             uint32_t address) {
    return spv_OpAccessChain2(writer->spv, buffer->pointer_types[kind], buffer->variables[kind],
                              writer->zero_u32_id, address);
}

/* The host may bind a buffer some way before where it starts: that is added */
static uint32_t in_buffer(spirv_writer_t* writer, const spirv_buffer_t* buffer, uint32_t kind,
                          uint32_t address) {
    const uint32_t offset = buffer->offsets[kind];

    return offset ? spv_OpIAdd(writer->spv, TYPE(U32), address, offset) : address;
}

/* A load or a store of @count words, one after another. A store's are @value. */
static uint32_t access(spirv_writer_t* writer, const ir_inst_t* inst, uint32_t kind, uint32_t count,
                       uint32_t address, const uint32_t* value) {
    static const uint8_t type_places[SPIRV_WORD_KINDS] = {
        SPIRV_TYPE_U8, SPIRV_TYPE_U16, SPIRV_TYPE_U32, SPIRV_TYPE_F32, SPIRV_TYPE_U64};
    spv_module_t* const spv = writer->spv;
    const spirv_buffer_t* const buffer = buffer_of(writer, inst);
    const uint32_t type = writer->type_ids[type_places[kind]];
    uint32_t words[4];
    uint32_t i;

    address = in_buffer(writer, buffer, kind, address);
    for (i = 0; i < count; i++) {
        const uint32_t at =
            i ? spv_OpIAdd(spv, TYPE(U32), address, spirv_constant_u32(writer, i)) : address;
        const uint32_t pointer = word_pointer(writer, buffer, kind, at);

        if (value) {
            spv_OpStore(spv, pointer,
                        count == 1 ? *value : spv_OpCompositeExtract1(spv, type, *value, i));
        } else {
            words[i] = spv_OpLoad(spv, type, pointer);
        }
    }
    if (value) {
        return 0;
    }
    return count == 1 ? words[0]
                      : spv_OpCompositeConstruct(
                            spv, spirv_vector_type(writer, type_places[kind], count), words, count);
}

/* A word of the buffer that has the user data and what is read through it */
static uint32_t user_word(spirv_writer_t* writer, uint32_t index) {
    const uint32_t at = spirv_constant_u32(writer, index);

    return spv_OpLoad(
        writer->spv, TYPE(U32),
        word_pointer(writer, &writer->buffers[writer->user_data_buffer], SPIRV_WORD_U32, at));
}

static uint32_t user_data(spirv_writer_t* writer, uint32_t number) {
    const uint32_t id = user_word(writer, number);
    char text[24];

    if (writer->spv->names) {
        sprintf(text, "ud_%u", (unsigned)number);
        spv_Name(writer->spv, id, text);
    }
    return id;
}

/* --- Atomics --- */

/* What the instructions of shared memory, buffers and images are in SPIR-V; 0 for those that are
 * no atomics */
static uint32_t atomic_op(uint32_t op) {
#define ATOMIC(name, spirv)                                                                        \
    case DXIL_IR_OP_SharedAtomic##name##32:                                                        \
    case DXIL_IR_OP_SharedAtomic##name##64:                                                        \
    case DXIL_IR_OP_BufferAtomic##name##32:                                                        \
    case DXIL_IR_OP_ImageAtomic##name##32:                                                         \
        return SpvOpAtomic##spirv
    switch (op) {
    case DXIL_IR_OP_BufferAtomicIAdd64:
        ATOMIC(IAdd, IAdd);
    case DXIL_IR_OP_BufferAtomicSMin64:
        ATOMIC(SMin, SMin);
    case DXIL_IR_OP_BufferAtomicUMin64:
        ATOMIC(UMin, UMin);
    case DXIL_IR_OP_BufferAtomicSMax64:
        ATOMIC(SMax, SMax);
    case DXIL_IR_OP_BufferAtomicUMax64:
        ATOMIC(UMax, UMax);
        ATOMIC(And, And);
        ATOMIC(Or, Or);
        ATOMIC(Xor, Xor);
        ATOMIC(CmpSwap, CompareExchange);
    case DXIL_IR_OP_SharedAtomicISub32:
    case DXIL_IR_OP_SharedAtomicISub64:
    case DXIL_IR_OP_BufferAtomicISub32:
        return SpvOpAtomicISub;
    /* An image's has where it wraps as an operand, which is taken for all ones, as a buffer's
     * is */
    case DXIL_IR_OP_SharedAtomicInc32:
    case DXIL_IR_OP_SharedAtomicInc64:
    case DXIL_IR_OP_BufferAtomicInc32:
    case DXIL_IR_OP_ImageAtomicInc32:
        return SpvOpAtomicIIncrement;
    case DXIL_IR_OP_SharedAtomicDec32:
    case DXIL_IR_OP_SharedAtomicDec64:
    case DXIL_IR_OP_BufferAtomicDec32:
    case DXIL_IR_OP_ImageAtomicDec32:
        return SpvOpAtomicIDecrement;
    case DXIL_IR_OP_BufferAtomicSwap32:
    case DXIL_IR_OP_ImageAtomicExchange32:
        return SpvOpAtomicExchange;
    case DXIL_IR_OP_BufferAtomicFCmpSwap32:
        return SpvOpAtomicCompareExchange;
    case DXIL_IR_OP_BufferAtomicFMin32:
    case DXIL_IR_OP_ImageAtomicFMin32:
        return SpvOpAtomicFMinEXT;
    case DXIL_IR_OP_BufferAtomicFMax32:
    case DXIL_IR_OP_ImageAtomicFMax32:
        return SpvOpAtomicFMaxEXT;
    default:
        return 0;
    }
#undef ATOMIC
}

/* @x: the value, and what a compare and exchange compares with. Not all have them. */
static uint32_t atomic(spirv_writer_t* writer, uint32_t op, uint32_t type, uint32_t pointer,
                       const uint32_t* x) {
    uint32_t words[6];
    uint32_t count = 3;

    words[0] = pointer;
    words[1] = spirv_constant_u32(writer, SpvScopeDevice);
    words[2] = writer->zero_u32_id; /* no order between it and others */
    if (op == SpvOpAtomicCompareExchange) {
        words[count++] = writer->zero_u32_id;
        words[count++] = x[0];
        words[count++] = x[1];
    } else if (op != SpvOpAtomicIIncrement && op != SpvOpAtomicIDecrement) {
        words[count++] = x[0];
    }
    return spv_module_result(writer->spv, op, type, words, count);
}

/* Of a word of a buffer, or a texel. @x: where it is, and then as above */
static uint32_t atomic_at(spirv_writer_t* writer, const ir_inst_t* inst, uint32_t op, int is_float,
                          const uint32_t* x) {
    const int is_wide = ir_op_result_type(inst->op) == IR_VALUE_U64;
    const uint32_t type = is_wide ? TYPE(U64) : is_float ? TYPE(F32) : TYPE(U32);
    uint32_t pointer;

    if (IN(inst->op, ImageAtomicIAdd32, ImageAtomicCmpSwap32)) {
        pointer = spirv_texel_pointer(writer, inst, is_float, x[0]);
    } else {
        const spirv_buffer_t* const buffer = buffer_of(writer, inst);
        const uint32_t kind = is_wide ? SPIRV_WORD_U64 : is_float ? SPIRV_WORD_F32 : SPIRV_WORD_U32;

        pointer = word_pointer(writer, buffer, kind, in_buffer(writer, buffer, kind, x[0]));
    }
    return atomic(writer, op, type, pointer, &x[1]);
}

/* A float atomic min or max made of integer atomics, for devices without
 * VK_EXT_shader_atomic_float2 (NVIDIA): float order is signed integer order for values that are
 * not negative and reversed unsigned order for negative ones. The two atomics are in branches of
 * their own, so only the one for the value's sign runs: under an OpSelect both ran, and a min and
 * a max on one address left the value coming in, whichever came last (depth reductions: The
 * Order's shadow cascade bounds; from TdlifePeng's shadPS4, by way of doax3-scarlet-pc). The phi
 * takes the labels the branches end in. */
static uint32_t float_extreme(spirv_writer_t* writer, const ir_inst_t* inst, int is_least,
                              const uint32_t* x) {
    spv_module_t* const spv = writer->spv;
    uint32_t words[3];
    uint32_t results[4];
    uint32_t labels[3];
    uint32_t is_negative;
    uint32_t bit;
    uint32_t i;

    words[0] = x[0];
    words[1] = spv_OpBitcast(spv, TYPE(U32), x[1]);
    words[2] = 0;
    bit = spirv_constant_u32(writer, 31);
    is_negative =
        spv_OpBitFieldUExtract(spv, TYPE(U32), words[1], bit, spirv_constant_u32(writer, 1));
    is_negative = spv_OpINotEqual(spv, TYPE(U1), is_negative, writer->zero_u32_id);
    for (i = 0; i < 3; i++) {
        labels[i] = spv_OpLabel(spv);
    }
    spv_OpSelectionMerge(spv, labels[2], SpvSelectionControlMaskNone);
    spv_OpBranchConditional(spv, is_negative, labels[0], labels[1]);
    for (i = 0; i < 2; i++) {
        const uint32_t op = i == 0 ? (is_least ? SpvOpAtomicUMax : SpvOpAtomicUMin)
                                   : (is_least ? SpvOpAtomicSMin : SpvOpAtomicSMax);

        spirv_begin_block(writer, labels[i]);
        results[i * 2] = spv_OpBitcast(spv, TYPE(F32), atomic_at(writer, inst, op, 0, words));
        results[i * 2 + 1] = writer->last_label;
        spv_OpBranch(spv, labels[2]);
    }
    spirv_begin_block(writer, labels[2]);
    return spv_OpPhi(spv, TYPE(F32), results, 4);
}

static uint32_t write_atomic(spirv_writer_t* writer, const ir_inst_t* inst, uint32_t op,
                             uint32_t* x) {
    const int is_image = IN(inst->op, ImageAtomicIAdd32, ImageAtomicCmpSwap32);

    if (IN(inst->op, SharedAtomicIAdd32, SharedAtomicCmpSwap64)) {
        const int is_wide = ir_op_result_type(inst->op) == IR_VALUE_U64;

        return atomic(writer, op, is_wide ? TYPE(U64) : TYPE(U32),
                      spirv_shared_pointer(writer, is_wide ? 2 : 1, x[0]), &x[1]);
    }
    if (op == SpvOpAtomicFMinEXT || op == SpvOpAtomicFMaxEXT) {
        const int is_there =
            is_image ? spirv_is_float_image(writer, inst) : writer->has_buffer_float_extremes;

        return is_there ? atomic_at(writer, inst, op, 1, x)
                        : float_extreme(writer, inst, op == SpvOpAtomicFMinEXT, x);
    }
    if (inst->op == DXIL_IR_OP_BufferAtomicFCmpSwap32) {
        x[1] = spv_OpBitcast(writer->spv, TYPE(U32), x[1]);
        x[2] = spv_OpBitcast(writer->spv, TYPE(U32), x[2]);
        return spv_OpBitcast(writer->spv, TYPE(F32), atomic_at(writer, inst, op, 0, x));
    }
    return atomic_at(writer, inst, op, 0, x);
}

/* --- All of them --- */

int spirv_write_memory(spirv_writer_t* writer, ir_inst_t* inst) {
    const uint32_t op = inst->op;
    const uint32_t atomic_is = atomic_op(op);
    /* The first operand of all but shared memory's says which buffer or image it is */
    const uint32_t first = !IN(op, SharedAtomicIAdd32, SharedAtomicCmpSwap64);
    uint32_t x[3] = {0, 0, 0};
    uint32_t i;

    if (op == DXIL_IR_OP_GetUserData) {
        inst->definition = user_data(writer, (uint32_t)inst->args[0].value_bits);
        return 1;
    }
    if (op == DXIL_IR_OP_ReadConst) {
        /* The flags are where in the user data's buffer it is, or 0 if that is not known */
        const uint32_t known = (uint32_t)inst->flags;

        x[0] = spirv_operand(writer, inst, 0);
        x[1] = spirv_operand(writer, inst, 1);
        inst->definition =
            !known && writer->read_const_function
                ? spv_OpFunctionCall(writer->spv, TYPE(U32), writer->read_const_function, x, 2)
                : user_word(writer, known);
        return 1;
    }
    if (!atomic_is && op != DXIL_IR_OP_ReadConstBuffer && !IN(op, LoadBufferU8, StoreBufferF32x4)) {
        return 0;
    }
    for (i = first; i < inst->num_args; i++) {
        x[i - first] = spirv_operand(writer, inst, i);
    }
    if (atomic_is) {
        inst->definition = write_atomic(writer, inst, atomic_is, x);
        return 1;
    }
    switch (op) {
#define ACCESS(name, kind, count)                                                                  \
    case DXIL_IR_OP_LoadBuffer##name:                                                              \
        inst->definition = access(writer, inst, SPIRV_WORD_##kind, count, x[0], NULL);             \
        return 1;                                                                                  \
    case DXIL_IR_OP_StoreBuffer##name:                                                             \
        inst->definition = access(writer, inst, SPIRV_WORD_##kind, count, x[0], &x[1]);            \
        return 1
        ACCESS(U8, U8, 1);
        ACCESS(U16, U16, 1);
    case DXIL_IR_OP_ReadConstBuffer:
        ACCESS(U32, U32, 1);
        ACCESS(U32x2, U32, 2);
        ACCESS(U32x3, U32, 3);
        ACCESS(U32x4, U32, 4);
        ACCESS(U64, U64, 1);
        ACCESS(F32, F32, 1);
        ACCESS(F32x2, F32, 2);
        ACCESS(F32x3, F32, 3);
        ACCESS(F32x4, F32, 4);
#undef ACCESS
    default: /* those with a format: none is left (formats.c) */
        return 0;
    }
}
