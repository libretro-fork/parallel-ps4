/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Buffers and images. Which of the host's an instruction is about, and what is in it, is known
 * from the descriptor, which the registers say where to find only when the whole program is there
 * (resources.c): until then an instruction has the descriptor for an operand, and all the address
 * registers it could need. */

#include "shader_recompiler/frontend/translate/gcn_translate.h"

#include <stdio.h>

#include "common/c_bridge.h"
#include "shader_recompiler/ir/passes/resources.h"

#define FIELD(inst, first, bits) ((uint32_t)((inst)->control >> (first)) & ((1u << (bits)) - 1u))

static const ir_value_t no_value = {IR_VALUE_NONE, 0, 0};

static ir_value_t zero(void) {
    return ir_value(IR_VALUE_F32, 0);
}

/* --- Buffers --- */

#define BUFFER_HAS_OFFSET(inst) FIELD(inst, 12, 1)
#define BUFFER_HAS_INDEX(inst) FIELD(inst, 13, 1)
#define BUFFER_IS_COHERENT(inst) FIELD(inst, 14, 1) /* or, of an atomic, wants what was there */

/* The first two operands: the descriptor's four words and the address's parts. Gives the
 * instruction's flags. */
static uint64_t start_buffer(const gcn_translator_t* translator, const gcn_inst_t* inst,
                             ir_value_t* operands) {
    const uint32_t address = inst->src[0].code;
    ir_value_t parts[3];
    uint64_t flags = (uint64_t)FIELD(inst, 0, 12) << 2;

    parts[0] = parts[1] = ir_value_u32(0);
    if (BUFFER_HAS_INDEX(inst)) {
        parts[0] = gcn_vector_register(translator, address);
        flags |= IR_BUFFER_INDEX;
    }
    if (BUFFER_HAS_OFFSET(inst)) {
        parts[1] = gcn_vector_register(translator, address + BUFFER_HAS_INDEX(inst));
        flags |= IR_BUFFER_OFFSET;
    }
    if (BUFFER_IS_COHERENT(inst)) {
        flags |= IR_BUFFER_GLOBALLY_COHERENT;
    }
    if (FIELD(inst, 54, 1)) {
        flags |= IR_BUFFER_SYSTEM_COHERENT;
    }
    parts[2] = gcn_source(translator, &inst->src[3], IR_VALUE_U32);
    operands[1] = ir_make_vector(translator->place, parts, 3);
    operands[0] = gcn_scalar_vector(translator, inst->src[2].code * 4, 4);
    return flags;
}

/* By the buffer's format, or for the T instructions by their own, which the flags have */
static uint64_t format_flags(const gcn_inst_t* inst) {
    uint64_t flags = IR_BUFFER_TYPED;

    if (inst->encoding == GCN_ENC_MTBUF) {
        flags |= (uint64_t)FIELD(inst, 19, 4) << IR_BUFFER_INST_DATA_FORMAT |
                 (uint64_t)FIELD(inst, 23, 3) << IR_BUFFER_INST_NUMBER_FORMAT;
    }
    return flags;
}

static void load_format(const gcn_translator_t* translator, const gcn_inst_t* inst,
                        uint32_t count) {
    ir_value_t operands[2];
    const uint64_t flags = start_buffer(translator, inst, operands) | format_flags(inst);
    const ir_value_t loaded =
        ir_make(translator->place, DXIL_IR_OP_LoadBufferFormatF32, flags, operands, 2);
    uint32_t i;

    for (i = 0; i < count; i++) {
        gcn_set_vector_register(translator, inst->src[1].code + i,
                                ir_make_extract(translator->place, loaded, i));
    }
}

static void load_words(const gcn_translator_t* translator, const gcn_inst_t* inst, uint32_t count) {
    ir_value_t operands[2];
    const uint64_t flags = start_buffer(translator, inst, operands);
    const ir_value_t loaded =
        ir_make_row(translator->place, DXIL_IR_OP_LoadBufferU32, count, flags, operands, 2);
    uint32_t i;

    for (i = 0; i < count; i++) {
        gcn_set_vector_register(translator, inst->src[1].code + i,
                                count == 1 ? loaded
                                           : ir_make_extract(translator->place, loaded, i));
    }
}

/* 8 or 16 bits: @op */
static void load_small(const gcn_translator_t* translator, const gcn_inst_t* inst, uint32_t op,
                       int is_signed) {
    ir_value_t operands[2];
    const uint64_t flags = start_buffer(translator, inst, operands);
    const ir_value_t loaded = ir_make(translator->place, op, flags, operands, 2);

    gcn_set_vector_register(translator, inst->src[1].code,
                            ir_make_int_resized(translator->place, 32, is_signed, loaded));
}

static void store_format(const gcn_translator_t* translator, const gcn_inst_t* inst,
                         uint32_t count) {
    ir_value_t operands[3];
    ir_value_t components[4];
    const uint64_t flags = start_buffer(translator, inst, operands) | format_flags(inst);
    uint32_t i;

    for (i = 0; i < 4; i++) {
        components[i] = i < count ? gcn_vector_float(translator, inst->src[1].code + i) : zero();
    }
    operands[2] = ir_make_vector(translator->place, components, 4);
    ir_make(translator->place, DXIL_IR_OP_StoreBufferFormatF32, flags, operands, 3);
}

static void store_words(const gcn_translator_t* translator, const gcn_inst_t* inst,
                        uint32_t count) {
    ir_value_t operands[3];
    ir_value_t words[4];
    const uint64_t flags = start_buffer(translator, inst, operands);
    uint32_t i;

    for (i = 0; i < count; i++) {
        words[i] = gcn_vector_register(translator, inst->src[1].code + i);
    }
    operands[2] = count == 1 ? words[0] : ir_make_vector(translator->place, words, count);
    ir_make_row(translator->place, DXIL_IR_OP_StoreBufferU32, count, flags, operands, 3);
}

static void store_small(const gcn_translator_t* translator, const gcn_inst_t* inst, uint32_t op,
                        uint32_t bits) {
    ir_value_t operands[3];
    const uint64_t flags = start_buffer(translator, inst, operands);

    operands[2] = ir_make_int_resized(translator->place, bits, 0,
                                      gcn_vector_register(translator, inst->src[1].code));
    ir_make(translator->place, op, flags, operands, 3);
}

/* What the atomics are, by their number after the first (SWAP): for buffers and for images the
 * same ones in another order. 0: the host has none. */
typedef struct atomic_op {
    uint16_t opcode;
    uint16_t op;
    uint16_t is_float;
} atomic_op_t;

static const atomic_op_t buffer_atomics[] = {
    {GCN_BUFFER_ATOMIC_SWAP, DXIL_IR_OP_BufferAtomicSwap32, 0},
    {GCN_BUFFER_ATOMIC_CMPSWAP, DXIL_IR_OP_BufferAtomicCmpSwap32, 0},
    {GCN_BUFFER_ATOMIC_ADD, DXIL_IR_OP_BufferAtomicIAdd32, 0},
    {GCN_BUFFER_ATOMIC_SUB, DXIL_IR_OP_BufferAtomicISub32, 0},
    {GCN_BUFFER_ATOMIC_SMIN, DXIL_IR_OP_BufferAtomicSMin32, 0},
    {GCN_BUFFER_ATOMIC_UMIN, DXIL_IR_OP_BufferAtomicUMin32, 0},
    {GCN_BUFFER_ATOMIC_SMAX, DXIL_IR_OP_BufferAtomicSMax32, 0},
    {GCN_BUFFER_ATOMIC_UMAX, DXIL_IR_OP_BufferAtomicUMax32, 0},
    {GCN_BUFFER_ATOMIC_AND, DXIL_IR_OP_BufferAtomicAnd32, 0},
    {GCN_BUFFER_ATOMIC_OR, DXIL_IR_OP_BufferAtomicOr32, 0},
    {GCN_BUFFER_ATOMIC_XOR, DXIL_IR_OP_BufferAtomicXor32, 0},
    {GCN_BUFFER_ATOMIC_INC, DXIL_IR_OP_BufferAtomicInc32, 0},
    {GCN_BUFFER_ATOMIC_DEC, DXIL_IR_OP_BufferAtomicDec32, 0},
    {GCN_BUFFER_ATOMIC_FCMPSWAP, DXIL_IR_OP_BufferAtomicFCmpSwap32, 1},
    {GCN_BUFFER_ATOMIC_FMIN, DXIL_IR_OP_BufferAtomicFMin32, 1},
    {GCN_BUFFER_ATOMIC_FMAX, DXIL_IR_OP_BufferAtomicFMax32, 1},
    {GCN_BUFFER_ATOMIC_ADD_X2, DXIL_IR_OP_BufferAtomicIAdd64, 0},
    {GCN_BUFFER_ATOMIC_SMIN_X2, DXIL_IR_OP_BufferAtomicSMin64, 0},
    {GCN_BUFFER_ATOMIC_UMIN_X2, DXIL_IR_OP_BufferAtomicUMin64, 0},
    {GCN_BUFFER_ATOMIC_SMAX_X2, DXIL_IR_OP_BufferAtomicSMax64, 0},
    {GCN_BUFFER_ATOMIC_UMAX_X2, DXIL_IR_OP_BufferAtomicUMax64, 0}};

static const atomic_op_t image_atomics[] = {
    {GCN_IMAGE_ATOMIC_SWAP, DXIL_IR_OP_ImageAtomicExchange32, 0},
    {GCN_IMAGE_ATOMIC_CMPSWAP, DXIL_IR_OP_ImageAtomicCmpSwap32, 0},
    {GCN_IMAGE_ATOMIC_ADD, DXIL_IR_OP_ImageAtomicIAdd32, 0},
    {GCN_IMAGE_ATOMIC_SUB, DXIL_IR_OP_ImageAtomicIAdd32, 0}, /* of the number negated */
    {GCN_IMAGE_ATOMIC_SMIN, DXIL_IR_OP_ImageAtomicSMin32, 0},
    {GCN_IMAGE_ATOMIC_UMIN, DXIL_IR_OP_ImageAtomicUMin32, 0},
    {GCN_IMAGE_ATOMIC_SMAX, DXIL_IR_OP_ImageAtomicSMax32, 0},
    {GCN_IMAGE_ATOMIC_UMAX, DXIL_IR_OP_ImageAtomicUMax32, 0},
    {GCN_IMAGE_ATOMIC_AND, DXIL_IR_OP_ImageAtomicAnd32, 0},
    {GCN_IMAGE_ATOMIC_OR, DXIL_IR_OP_ImageAtomicOr32, 0},
    {GCN_IMAGE_ATOMIC_XOR, DXIL_IR_OP_ImageAtomicXor32, 0},
    {GCN_IMAGE_ATOMIC_INC, DXIL_IR_OP_ImageAtomicInc32, 0},
    {GCN_IMAGE_ATOMIC_DEC, DXIL_IR_OP_ImageAtomicDec32, 0},
    {GCN_IMAGE_ATOMIC_FMIN, DXIL_IR_OP_ImageAtomicFMin32, 1},
    {GCN_IMAGE_ATOMIC_FMAX, DXIL_IR_OP_ImageAtomicFMax32, 1}};

static const atomic_op_t* find_atomic(const atomic_op_t* ops, uint32_t count, uint32_t opcode) {
    uint32_t i;

    for (i = 0; i < count; i++) {
        if (ops[i].opcode == opcode) {
            return &ops[i];
        }
    }
    return NULL;
}

/* A register's number as an atomic takes it: whole, a float, or two registers' */
static ir_value_t atomic_number(const gcn_translator_t* translator, uint32_t from, uint32_t type) {
    ir_value_t halves[2];

    if (type == IR_VALUE_F32) {
        return gcn_vector_float(translator, from);
    }
    halves[0] = gcn_vector_register(translator, from);
    if (type != IR_VALUE_U64) {
        return halves[0];
    }
    halves[1] = gcn_vector_register(translator, from + 1);
    return ir_make_1(translator->place, DXIL_IR_OP_PackUint2x32,
                     ir_make_vector(translator->place, halves, 2));
}

static int buffer_atomic(const gcn_translator_t* translator, const gcn_inst_t* inst) {
    const atomic_op_t* const found = find_atomic(
        buffer_atomics, sizeof(buffer_atomics) / sizeof(buffer_atomics[0]), inst->opcode);
    const uint32_t data = inst->src[1].code;
    const ir_place_t place = translator->place;
    ir_value_t operands[4];
    ir_value_t before;
    uint64_t flags;
    uint32_t count;
    uint32_t i;

    if (!found) {
        return 0;
    }
    flags = start_buffer(translator, inst, operands);
    count = ir_op_operand_count(found->op);
    for (i = 2; i < count; i++) {
        /* What it is compared to is the register behind */
        operands[i] = atomic_number(translator, data + i - 2, ir_op_operand_type(found->op, i));
    }
    before = ir_make(place, found->op, flags, operands, count);
    if (!BUFFER_IS_COHERENT(inst)) {
        return 1;
    }
    if (ir_value_type_of(before) == IR_VALUE_U64) {
        before = ir_make_1(place, DXIL_IR_OP_UnpackUint2x32, before);
        gcn_set_vector_register(translator, data, ir_make_extract(place, before, 0));
        gcn_set_vector_register(translator, data + 1, ir_make_extract(place, before, 1));
    } else {
        gcn_set_vector_register(translator, data, before);
    }
    return 1;
}

/* --- Images --- */

#define IMAGE_MASK(inst) FIELD(inst, 8, 4)
#define IMAGE_IS_UNNORMALIZED(inst) FIELD(inst, 12, 1)
#define IMAGE_GIVES_BEFORE(inst) FIELD(inst, 13, 1)
#define IMAGE_IS_ARRAY(inst) FIELD(inst, 14, 1)
#define IMAGE_IS_R128(inst) FIELD(inst, 15, 1)
/* gcn_decode.c's, of the instruction's name */
#define IMAGE_MODIFIERS(inst) FIELD(inst, 26, 8)
#define MODIFIER_LEVEL 0x01u
#define MODIFIER_BIAS 0x02u
#define MODIFIER_LEVEL_CLAMP 0x04u
#define MODIFIER_DERIVATIVES 0x18u /* of either kind */
#define MODIFIER_LEVEL_0 0x20u
#define MODIFIER_COMPARES 0x40u
#define MODIFIER_OFFSET 0x80u

/* The image's descriptor: eight words, or four */
static ir_value_t image_handle(const gcn_translator_t* translator, const gcn_inst_t* inst) {
    const uint32_t from = inst->src[2].code * 4;
    const ir_value_t low = gcn_scalar_vector(translator, from, 4);

    return ir_make_2(translator->place, DXIL_IR_OP_ImageHandle, low,
                     IMAGE_IS_R128(inst) ? no_value : gcn_scalar_vector(translator, from + 4, 4));
}

static uint64_t image_flags(const gcn_inst_t* inst) {
    return (IMAGE_IS_ARRAY(inst) ? IR_TEXTURE_IS_ARRAY : 0) |
           (IMAGE_IS_R128(inst) ? IR_TEXTURE_IS_R128 : 0);
}

/* Four address registers, whole numbers: coordinates, and the level or the sample behind */
static ir_value_t image_address(const gcn_translator_t* translator, const gcn_inst_t* inst) {
    ir_value_t numbers[4];
    uint32_t i;

    for (i = 0; i < 4; i++) {
        numbers[i] = gcn_vector_register(translator, inst->src[0].code + i);
    }
    return ir_make_vector(translator->place, numbers, 4);
}

/* The components @mask has, in registers one after another */
static void store_components(const gcn_translator_t* translator, const gcn_inst_t* inst,
                             ir_value_t vector, uint32_t mask) {
    uint32_t to = inst->dst[0].code;
    uint32_t i;

    for (i = 0; i < 4; i++) {
        if (mask >> i & 1) {
            gcn_set_vector_register(translator, to++,
                                    ir_make_extract(translator->place, vector, i));
        }
    }
}

static void load_image(const gcn_translator_t* translator, const gcn_inst_t* inst,
                       uint64_t has_level) {
    ir_value_t operands[4];

    operands[0] = image_handle(translator, inst);
    operands[1] = image_address(translator, inst);
    operands[2] = operands[3] = no_value;
    store_components(translator, inst,
                     ir_make(translator->place, DXIL_IR_OP_ImageRead, image_flags(inst) | has_level,
                             operands, 4),
                     IMAGE_MASK(inst));
}

static void store_image(const gcn_translator_t* translator, const gcn_inst_t* inst,
                        uint64_t has_level) {
    ir_value_t operands[5];
    ir_value_t components[4];
    uint32_t from = inst->dst[0].code;
    uint32_t i;

    operands[0] = image_handle(translator, inst);
    operands[1] = image_address(translator, inst);
    operands[2] = operands[3] = no_value;
    for (i = 0; i < 4; i++) {
        components[i] = IMAGE_MASK(inst) >> i & 1 ? gcn_vector_float(translator, from++) : zero();
    }
    operands[4] = ir_make_vector(translator->place, components, 4);
    ir_make(translator->place, DXIL_IR_OP_ImageWrite, image_flags(inst) | has_level, operands, 5);
}

/* The size of a level, and how many there are if that is asked for */
static void image_size(const gcn_translator_t* translator, const gcn_inst_t* inst) {
    ir_value_t operands[3];

    operands[0] = image_handle(translator, inst);
    operands[1] = gcn_vector_register(translator, inst->src[0].code);
    operands[2] = ir_value(IR_VALUE_U1, IMAGE_MASK(inst) >> 3);
    store_components(
        translator, inst,
        ir_make(translator->place, DXIL_IR_OP_ImageQueryDimensions, image_flags(inst), operands, 3),
        IMAGE_MASK(inst));
}

static int image_atomic(const gcn_translator_t* translator, const gcn_inst_t* inst) {
    const atomic_op_t* const found =
        find_atomic(image_atomics, sizeof(image_atomics) / sizeof(image_atomics[0]), inst->opcode);
    const uint32_t data = inst->dst[0].code;
    ir_value_t operands[4];
    ir_value_t before;
    uint32_t count;
    uint32_t i;

    if (!found) {
        return 0;
    }
    count = ir_op_operand_count(found->op);
    operands[0] = image_handle(translator, inst);
    operands[1] = image_address(translator, inst);
    for (i = 2; i < count; i++) {
        operands[i] = atomic_number(translator, data + i - 2, ir_op_operand_type(found->op, i));
    }
    if (inst->opcode == GCN_IMAGE_ATOMIC_SUB) {
        operands[2] = ir_make_1(translator->place, DXIL_IR_OP_INeg32, operands[2]);
    }
    before = ir_make(translator->place, found->op, image_flags(inst), operands, count);
    if (IMAGE_GIVES_BEFORE(inst)) {
        gcn_set_vector_register(translator, data, before);
    }
    return 1;
}

/* A sample as the console has it: the image, the sampler, and @count address registers in the
 * order it reads them, 0 behind */
static ir_value_t raw_sample(const gcn_translator_t* translator, const gcn_inst_t* inst,
                             uint32_t count, uint64_t flags) {
    const ir_place_t place = translator->place;
    ir_value_t operands[6];
    uint32_t vector;
    uint32_t i;

    operands[0] = image_handle(translator, inst);
    operands[1] = gcn_scalar_vector(translator, inst->src[3].code * 4, 4);
    for (vector = 0; vector < 3; vector++) {
        ir_value_t numbers[4];

        for (i = 0; i < 4; i++) {
            const uint32_t which = vector * 4 + i;

            numbers[i] =
                which < count ? gcn_vector_float(translator, inst->src[0].code + which) : zero();
        }
        /* The second and third are the same nought more often than not */
        operands[2 + vector] =
            vector == 2 && count <= 4 ? operands[3] : ir_make_vector(place, numbers, 4);
    }
    operands[5] = count > 12 ? gcn_vector_float(translator, inst->src[0].code + 12) : zero();
    if (IMAGE_IS_UNNORMALIZED(inst)) {
        flags |= IR_TEXTURE_IS_UNNORMALIZED;
    }
    return ir_make(place, DXIL_IR_OP_ImageSampleRaw, image_flags(inst) | flags, operands, 6);
}

/* What an instruction's name says of the sample. Its address registers are those of the
 * coordinates of any image, with the level, and the ones that come before. */
static uint64_t sample_flags(const gcn_inst_t* inst, uint32_t* count) {
    const uint32_t modifiers = IMAGE_MODIFIERS(inst);
    uint64_t flags = 0;

    *count = 4;
    if (modifiers & MODIFIER_OFFSET) {
        flags |= IR_TEXTURE_HAS_OFFSET;
        *count += 1;
    }
    if (modifiers & MODIFIER_BIAS) {
        flags |= IR_TEXTURE_HAS_BIAS;
        *count += 1;
    }
    if (modifiers & MODIFIER_COMPARES) {
        flags |= IR_TEXTURE_IS_DEPTH;
        *count += 1;
    }
    if (modifiers & MODIFIER_DERIVATIVES) {
        flags |= IR_TEXTURE_HAS_DERIVATIVES;
        *count += 6;
    }
    if (modifiers & MODIFIER_LEVEL) {
        flags |= IR_TEXTURE_HAS_LOD;
    }
    if (modifiers & MODIFIER_LEVEL_CLAMP) {
        flags |= IR_TEXTURE_HAS_LOD_CLAMP;
    }
    if (modifiers & MODIFIER_LEVEL_0) {
        flags |= IR_TEXTURE_FORCE_LEVEL_0;
    }
    return flags;
}

static void sample_image(const gcn_translator_t* translator, const gcn_inst_t* inst) {
    uint32_t count;
    const uint64_t flags = sample_flags(inst, &count);
    ir_value_t texel = raw_sample(translator, inst, count, flags);
    uint32_t to = inst->dst[0].code;
    uint32_t i;

    if (!(flags & IR_TEXTURE_IS_DEPTH)) {
        store_components(translator, inst, texel, IMAGE_MASK(inst));
        return;
    }
    /* What the comparison came to, for all but alpha */
    texel = ir_make_extract(translator->place, texel, 0);
    for (i = 0; i < 4; i++) {
        if (IMAGE_MASK(inst) >> i & 1) {
            gcn_set_vector_register(translator, to++,
                                    i < 3 ? texel : ir_value(IR_VALUE_F32, 0x3F800000u));
        }
    }
}

/* One component, the one the mask has, of the four texels around */
static void gather_image(const gcn_translator_t* translator, const gcn_inst_t* inst) {
    const uint32_t mask = IMAGE_MASK(inst);
    uint32_t count;
    const uint64_t flags = sample_flags(inst, &count) | IR_TEXTURE_IS_GATHER;
    uint32_t component = 0;

    while (component < 3 && !(mask >> component & 1)) {
        component++;
    }
    if (mask != 1u << component || (component && flags & IR_TEXTURE_IS_DEPTH)) {
        char message[48];

        sprintf(message, "Unexpected mask of a gather: %u", (unsigned)mask);
        c_unreachable(__FILE__, __LINE__, "gather_image", message);
    }
    store_components(translator, inst,
                     raw_sample(translator, inst, count,
                                flags | (uint64_t)component << IR_TEXTURE_GATHER_COMPONENT),
                     15);
}

/* The level a sample would be from */
static void sample_level(const gcn_translator_t* translator, const gcn_inst_t* inst) {
    store_components(translator, inst, raw_sample(translator, inst, 4, IR_TEXTURE_IS_LEVEL_QUERY),
                     IMAGE_MASK(inst) & 3u);
}

/* --- */

static int translate_buffer(const gcn_translator_t* translator, const gcn_inst_t* inst) {
    switch (inst->opcode) {
    case GCN_BUFFER_LOAD_FORMAT_X:
    case GCN_BUFFER_LOAD_FORMAT_XY:
    case GCN_BUFFER_LOAD_FORMAT_XYZ:
    case GCN_BUFFER_LOAD_FORMAT_XYZW:
        load_format(translator, inst, inst->opcode - GCN_BUFFER_LOAD_FORMAT_X + 1u);
        return 1;
    case GCN_TBUFFER_LOAD_FORMAT_X:
    case GCN_TBUFFER_LOAD_FORMAT_XY:
    case GCN_TBUFFER_LOAD_FORMAT_XYZ:
    case GCN_TBUFFER_LOAD_FORMAT_XYZW:
        load_format(translator, inst, inst->opcode - GCN_TBUFFER_LOAD_FORMAT_X + 1u);
        return 1;
    case GCN_BUFFER_STORE_FORMAT_X:
    case GCN_BUFFER_STORE_FORMAT_XY:
    case GCN_BUFFER_STORE_FORMAT_XYZ:
    case GCN_BUFFER_STORE_FORMAT_XYZW:
        store_format(translator, inst, inst->opcode - GCN_BUFFER_STORE_FORMAT_X + 1u);
        return 1;
    case GCN_TBUFFER_STORE_FORMAT_X:
    case GCN_TBUFFER_STORE_FORMAT_XY:
    case GCN_TBUFFER_STORE_FORMAT_XYZ:
    case GCN_TBUFFER_STORE_FORMAT_XYZW:
        store_format(translator, inst, inst->opcode - GCN_TBUFFER_STORE_FORMAT_X + 1u);
        return 1;
    case GCN_BUFFER_LOAD_UBYTE:
    case GCN_BUFFER_LOAD_SBYTE:
        load_small(translator, inst, DXIL_IR_OP_LoadBufferU8,
                   inst->opcode == GCN_BUFFER_LOAD_SBYTE);
        return 1;
    case GCN_BUFFER_LOAD_USHORT:
    case GCN_BUFFER_LOAD_SSHORT:
        load_small(translator, inst, DXIL_IR_OP_LoadBufferU16,
                   inst->opcode == GCN_BUFFER_LOAD_SSHORT);
        return 1;
    case GCN_BUFFER_LOAD_DWORD:
        load_words(translator, inst, 1);
        return 1;
    case GCN_BUFFER_LOAD_DWORDX2:
        load_words(translator, inst, 2);
        return 1;
    case GCN_BUFFER_LOAD_DWORDX3:
        load_words(translator, inst, 3);
        return 1;
    case GCN_BUFFER_LOAD_DWORDX4:
        load_words(translator, inst, 4);
        return 1;
    case GCN_BUFFER_STORE_BYTE:
        store_small(translator, inst, DXIL_IR_OP_StoreBufferU8, 8);
        return 1;
    case GCN_BUFFER_STORE_SHORT:
        store_small(translator, inst, DXIL_IR_OP_StoreBufferU16, 16);
        return 1;
    case GCN_BUFFER_STORE_DWORD:
        store_words(translator, inst, 1);
        return 1;
    case GCN_BUFFER_STORE_DWORDX2:
        store_words(translator, inst, 2);
        return 1;
    case GCN_BUFFER_STORE_DWORDX3:
        store_words(translator, inst, 3);
        return 1;
    case GCN_BUFFER_STORE_DWORDX4:
        store_words(translator, inst, 4);
        return 1;
    case GCN_BUFFER_WBINVL1_SC:
    case GCN_BUFFER_WBINVL1:
        ir_make_0(translator->place, DXIL_IR_OP_DeviceMemoryBarrier);
        return 1;
    default:
        return buffer_atomic(translator, inst);
    }
}

static int translate_image(const gcn_translator_t* translator, const gcn_inst_t* inst) {
    switch (inst->opcode) {
    case GCN_IMAGE_LOAD:
        load_image(translator, inst, 0);
        return 1;
    case GCN_IMAGE_LOAD_MIP:
        load_image(translator, inst, IR_TEXTURE_HAS_LOD);
        return 1;
    case GCN_IMAGE_STORE:
        store_image(translator, inst, 0);
        return 1;
    case GCN_IMAGE_STORE_MIP:
        store_image(translator, inst, IR_TEXTURE_HAS_LOD);
        return 1;
    case GCN_IMAGE_GET_RESINFO:
        image_size(translator, inst);
        return 1;
    /* Not those with a least level (CL), which no host instruction here takes, nor those that
     * compare with derivatives */
    case GCN_IMAGE_SAMPLE:
    case GCN_IMAGE_SAMPLE_D:
    case GCN_IMAGE_SAMPLE_L:
    case GCN_IMAGE_SAMPLE_B:
    case GCN_IMAGE_SAMPLE_LZ:
    case GCN_IMAGE_SAMPLE_C:
    case GCN_IMAGE_SAMPLE_C_L:
    case GCN_IMAGE_SAMPLE_C_B:
    case GCN_IMAGE_SAMPLE_C_LZ:
    case GCN_IMAGE_SAMPLE_O:
    case GCN_IMAGE_SAMPLE_D_O:
    case GCN_IMAGE_SAMPLE_L_O:
    case GCN_IMAGE_SAMPLE_B_O:
    case GCN_IMAGE_SAMPLE_LZ_O:
    case GCN_IMAGE_SAMPLE_C_O:
    case GCN_IMAGE_SAMPLE_C_L_O:
    case GCN_IMAGE_SAMPLE_C_B_O:
    case GCN_IMAGE_SAMPLE_C_LZ_O:
    case GCN_IMAGE_SAMPLE_CD:
        sample_image(translator, inst);
        return 1;
    case GCN_IMAGE_GATHER4:
    case GCN_IMAGE_GATHER4_L:
    case GCN_IMAGE_GATHER4_LZ:
    case GCN_IMAGE_GATHER4_C:
    case GCN_IMAGE_GATHER4_C_L:
    case GCN_IMAGE_GATHER4_C_LZ:
    case GCN_IMAGE_GATHER4_O:
    case GCN_IMAGE_GATHER4_L_O:
    case GCN_IMAGE_GATHER4_LZ_O:
    case GCN_IMAGE_GATHER4_C_O:
    case GCN_IMAGE_GATHER4_C_L_O:
    case GCN_IMAGE_GATHER4_C_LZ_O:
        gather_image(translator, inst);
        return 1;
    case GCN_IMAGE_GET_LOD:
        sample_level(translator, inst);
        return 1;
    default:
        return image_atomic(translator, inst);
    }
}

int gcn_translate_memory(const gcn_translator_t* translator, const gcn_inst_t* inst) {
    return inst->encoding == GCN_ENC_MIMG ? translate_image(translator, inst)
                                          : translate_buffer(translator, inst);
}
