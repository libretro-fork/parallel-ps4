/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Functions a shader calls for what takes many instructions: small floats, and words of the
 * game's memory. */

#include "common/c_bridge.h"
#include "shader_recompiler/backend/spirv/spirv_writer.h"
#include "shader_recompiler/ir/passes/resources.h"

#define TYPE(name) (writer->type_ids[SPIRV_TYPE_##name])
#define WORD(number) spirv_constant_u32(writer, number)
#define FLOAT(number) spirv_constant_f32(writer, number)

/* The start of one that gives @type of @count parameters, whose types are at @parameters: they are
 * their values after */
static uint32_t begin_function(spirv_writer_t* writer, uint32_t type, uint32_t* parameters,
                               uint32_t count, const char* name) {
    spv_module_t* const spv = writer->spv;
    const uint32_t function = spv_OpFunction(spv, type, SpvFunctionControlMaskNone,
                                             spv_TypeFunction(spv, type, parameters, count));
    uint32_t i;

    for (i = 0; i < count; i++) {
        parameters[i] = spv_OpFunctionParameter(spv, parameters[i]);
    }
    spv_Name(spv, function, name);
    spirv_begin_block(writer, spv_OpLabel(spv));
    return function;
}

static void end_function(spirv_writer_t* writer, uint32_t result) {
    spv_OpReturnValue(writer->spv, result);
    spv_OpFunctionEnd(writer->spv);
}

static void branch_on(spirv_writer_t* writer, uint32_t condition, uint32_t yes, uint32_t no,
                      uint32_t merge) {
    spv_OpSelectionMerge(writer->spv, merge, SpvSelectionControlMaskNone);
    spv_OpBranchConditional(writer->spv, condition, yes, no);
}

/* @first if the code comes from @first_label, else @second */
static uint32_t either(spirv_writer_t* writer, uint32_t type, uint32_t first, uint32_t first_label,
                       uint32_t second, uint32_t second_label) {
    uint32_t pairs[4];

    pairs[0] = first;
    pairs[1] = first_label;
    pairs[2] = second;
    pairs[3] = second_label;
    return spv_OpPhi(writer->spv, type, pairs, 4);
}

/* --- Floats without a sign, of 5 bits of exponent and @bits below them, after Mesa's
 * format_r11g11b10f.h --- */

/* Rounded to the nearest, to the even one of two as near. What is less than 0 is 0, and what is
 * more than the most there is, but for infinity, is that. */
static uint32_t define_pack(spirv_writer_t* writer, uint32_t bits, const char* name) {
    spv_module_t* const spv = writer->spv;
    const uint32_t f32 = TYPE(F32);
    const uint32_t u32 = TYPE(U32);
    const uint32_t s32 = TYPE(S32);
    const uint32_t u1 = TYPE(U1);
    const uint32_t dropped = 23 - bits; /* of the mantissa */
    uint32_t value = f32;
    const uint32_t function = begin_function(writer, u32, &value, 1, name);
    const uint32_t word = spv_OpBitcast(spv, u32, value);
    const uint32_t magnitude = spv_OpBitwiseAnd(spv, u32, word, WORD(0x7FFFFFFFu));
    uint32_t small, normal, is_even_up, is, result;

    /* Without an exponent. One more than the most of them is the least that has one. */
    small = spv_OpFMul(spv, f32, value, FLOAT((float)(1u << (bits + 14))));
    small = spv_OpConvertFToU(spv, u32, spv_OpRoundEven(spv, f32, small));

    /* With one: the same fields further down, the exponent counted from -15 and not from -127.
     * What rounds up to the next power of two goes over into it. */
    normal = spv_OpFMin(spv, f32, value, FLOAT((float)((2u << bits) - 1) * (float)(32768 >> bits)));
    normal = spv_OpISub(spv, u32, spv_OpBitcast(spv, u32, normal), WORD((127u - 15u) << 23));
    is_even_up = spv_OpBitFieldUExtract(spv, u32, normal, WORD(dropped), WORD(1));
    normal = spv_OpIAdd(spv, u32, spv_OpIAdd(spv, u32, normal, is_even_up),
                        WORD((1u << (dropped - 1)) - 1));
    normal = spv_OpShiftRightLogical(spv, u32, normal, WORD(dropped));

    is = spv_OpULessThan(spv, u1, word, WORD((127u - 14u) << 23));
    result = spv_OpSelect(spv, u32, is, small, normal);
    is = spv_OpSLessThan(spv, u1, spv_OpBitcast(spv, s32, word), spv_Constant32(spv, s32, 0));
    result = spv_OpSelect(spv, u32, is, writer->zero_u32_id, result);
    is = spv_OpIEqual(spv, u1, word, WORD(0x7F800000u));
    result = spv_OpSelect(spv, u32, is, WORD(31u << bits), result);
    is = spv_OpUGreaterThan(spv, u1, magnitude, WORD(0x7F800000u));
    result = spv_OpSelect(spv, u32, is, WORD(31u << bits | 1), result);
    end_function(writer, result);
    return function;
}

static uint32_t define_unpack(spirv_writer_t* writer, uint32_t bits, const char* name) {
    spv_module_t* const spv = writer->spv;
    const uint32_t f32 = TYPE(F32);
    const uint32_t u32 = TYPE(U32);
    const uint32_t u1 = TYPE(U1);
    uint32_t value = u32;
    const uint32_t function = begin_function(writer, f32, &value, 1, name);
    uint32_t exponent, mantissa, small, normal, special, result;

    exponent = spv_OpBitFieldUExtract(spv, u32, value, WORD(bits), WORD(5));
    mantissa = spv_OpBitFieldUExtract(spv, u32, value, writer->zero_u32_id, WORD(bits));
    small = spv_OpFMul(spv, f32, spv_OpConvertUToF(spv, f32, mantissa),
                       FLOAT(1.0f / (float)(1u << (14 + bits))));
    /* The same fields further up, the exponent counted from -127 and not from -15 */
    normal =
        spv_OpBitFieldInsert(spv, u32, writer->zero_u32_id, value, WORD(23 - bits), WORD(5 + bits));
    special = spv_OpBitwiseOr(spv, u32, normal, WORD(0x7F800000u));
    normal = spv_OpIAdd(spv, u32, normal, WORD((127u - 15u) << 23));
    normal = spv_OpSelect(spv, u32, spv_OpIEqual(spv, u1, exponent, WORD(31)), special, normal);
    result = spv_OpSelect(spv, f32, spv_OpIEqual(spv, u1, exponent, writer->zero_u32_id), small,
                          spv_OpBitcast(spv, f32, normal));
    end_function(writer, result);
    return function;
}

/* --- The game's memory --- */

/* The game's address space as the buffer cache has it (BufferCache::ADDRESS_SPACE_BITS): the page
 * table and the buffer of faults have a page for every address below this and none above */
#define ADDRESS_BITS 40

/* A pointer to a word of a buffer of the emulator's own */
static uint32_t word_of(spirv_writer_t* writer, uint32_t buffer, uint32_t kind, uint32_t index) {
    const spirv_buffer_t* const words = &writer->buffers[buffer];

    C_ASSERT(words->variables[kind], "word_of");
    return spv_OpAccessChain2(writer->spv, words->pointer_types[kind], words->variables[kind],
                              writer->zero_u32_id, index);
}

/* Where the host has an address of the game's, or 0 where it has not: that is noted then, for the
 * next time */
static uint32_t define_address(spirv_writer_t* writer) {
    spv_module_t* const spv = writer->spv;
    const uint32_t page_bits = writer->host->sparse_page_shift;
    const uint32_t u1 = TYPE(U1);
    const uint32_t u32 = TYPE(U32);
    const uint32_t u64 = TYPE(U64);
    const uint32_t nowhere = spv_Constant64(spv, u64, 0);
    uint32_t address = u64;
    const uint32_t function = begin_function(writer, u64, &address, 1, "get_bda_pointer");
    const uint32_t entry_label = writer->last_label;
    const uint32_t lookup_label = spv_OpLabel(spv);
    const uint32_t fault_label = spv_OpLabel(spv);
    const uint32_t known_label = spv_OpLabel(spv);
    const uint32_t merge_label = spv_OpLabel(spv);
    const uint32_t end_label = spv_OpLabel(spv);
    uint32_t above, page, base, pointer, bit, word, found;

    /* An address outside the game's address space (what a shader takes for a pointer need not
     * be one) has no page in the table and no bit among the faults: looking it up read past
     * the table, and noting the fault wrote past the buffer, which lost the GPU device
     * ("write to an invalid address"; Sekiro after its intro movie). It reads as nothing. */
    above = spv_OpShiftRightLogical(spv, u64, address, WORD(ADDRESS_BITS));
    branch_on(writer, spv_OpIEqual(spv, u1, above, nowhere), lookup_label, end_label, end_label);

    spirv_begin_block(writer, lookup_label);
    page = spv_OpUConvert(spv, u32, spv_OpShiftRightLogical(spv, u64, address, WORD(page_bits)));
    base = spv_OpLoad(spv, u64, word_of(writer, writer->page_table, SPIRV_WORD_U64, page));
    branch_on(writer, spv_OpIEqual(spv, u1, base, nowhere), fault_label, known_label, merge_label);

    spirv_begin_block(writer, fault_label);
    word = spv_OpShiftRightLogical(spv, u32, page, WORD(5));
    bit = spv_OpShiftLeftLogical(spv, u32, WORD(1), spv_OpBitwiseAnd(spv, u32, page, WORD(31)));
    pointer = word_of(writer, writer->faults, SPIRV_WORD_U32, word);
    /* Others may note theirs in the same word */
    spv_OpAtomicOr(spv, u32, pointer, WORD(SpvScopeDevice), writer->zero_u32_id, bit);
    spv_OpBranch(spv, merge_label);

    spirv_begin_block(writer, known_label);
    found = spv_OpBitwiseAnd(spv, u64, address,
                             spv_Constant64(spv, u64, ((uint64_t)1 << page_bits) - 1));
    found = spv_OpIAdd(spv, u64, base, found);
    spv_OpBranch(spv, merge_label);

    spirv_begin_block(writer, merge_label);
    found = either(writer, u64, found, known_label, nowhere, fault_label);
    spv_OpBranch(spv, end_label);

    spirv_begin_block(writer, end_label);
    end_function(writer, either(writer, u64, found, merge_label, nowhere, entry_label));
    return function;
}

/* A word of the game's memory: (the address, a word's place from there). What the GPU does not
 * have of it is 0. */
static uint32_t define_read_const(spirv_writer_t* writer) {
    spv_module_t* const spv = writer->spv;
    const uint32_t u32 = TYPE(U32);
    const uint32_t u64 = TYPE(U64);
    const uint32_t pointer_type = spv_TypePointer(spv, SpvStorageClassPhysicalStorageBuffer, u32);
    uint32_t parameters[2];
    uint32_t function, entry_label, known_label, merge_label;
    uint32_t place, address, word;

    parameters[0] = TYPE(U32X2);
    parameters[1] = u32;
    function = begin_function(writer, u32, parameters, 2, "read_const_dynamic");
    entry_label = writer->last_label;
    known_label = spv_OpLabel(spv);
    merge_label = spv_OpLabel(spv);

    place = spv_OpShiftLeftLogical(spv, u32, parameters[1], WORD(2));
    address = spv_OpBitcast(spv, u64, parameters[0]);
    place = spv_OpIAdd(spv, u64, address, spv_OpUConvert(spv, u64, place));
    address = spv_OpFunctionCall(spv, u64, writer->address_function, &place, 1);
    branch_on(writer, spv_OpINotEqual(spv, TYPE(U1), address, spv_Constant64(spv, u64, 0)),
              known_label, merge_label, merge_label);

    spirv_begin_block(writer, known_label);
    word = spv_OpLoadAligned(spv, u32, spv_OpConvertUToPtr(spv, pointer_type, address), 4);
    spv_OpBranch(spv, merge_label);

    spirv_begin_block(writer, merge_label);
    end_function(writer, either(writer, u32, writer->zero_u32_id, entry_label, word, known_label));
    return function;
}

void spirv_define_functions(spirv_writer_t* writer) {
    const spirv_shader_t* const shader = writer->shader;

    if (shader->usage_bits & IR_USES_PACK_10_11_11) {
        writer->pack_uf11_function = define_pack(writer, 6, "f32_to_uf11");
        writer->pack_uf10_function = define_pack(writer, 5, "f32_to_uf10");
    }
    if (shader->usage_bits & IR_USES_UNPACK_10_11_11) {
        writer->unpack_uf11_function = define_unpack(writer, 6, "uf11_to_f32");
        writer->unpack_uf10_function = define_unpack(writer, 5, "uf10_to_f32");
    }
    if (shader->reads_game_memory) {
        writer->address_function = define_address(writer);
        writer->read_const_function = define_read_const(writer);
    }
}
