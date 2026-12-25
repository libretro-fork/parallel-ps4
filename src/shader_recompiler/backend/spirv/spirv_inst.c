/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "shader_recompiler/backend/spirv/spirv_writer.h"

#include <compat/intrinsics.h>

#include "common/c_bridge.h"

#define TYPE(name) (writer->type_ids[SPIRV_TYPE_##name])

/* --- One for one --- */

/* What an instruction is in SPIR-V: the opcode, or its number in GLSL.std.450, and how its
 * operands go into it. All have the type of the instruction's result. */
#define RULE_PLAIN 0x10000u    /* the operands as they are */
#define RULE_GLSL 0x20000u     /* as they are, of the extended set */
#define RULE_EXACT 0x40000u    /* and not to be made one with another */
#define RULE_SUBGROUP 0x80000u /* the subgroup before the operands */

#define PLAIN(name) (RULE_PLAIN | SpvOp##name)
#define EXACT(name) (RULE_PLAIN | RULE_EXACT | SpvOp##name)
#define GLSL(name) (RULE_GLSL | GLSLstd450##name)
#define SUBGROUP(name) (RULE_SUBGROUP | SpvOpGroupNonUniform##name)

#define ONE(name, rule)                                                                            \
    case DXIL_IR_OP_##name:                                                                        \
        return rule
#define BOTH(name, rule)                                                                           \
    case DXIL_IR_OP_##name##32:                                                                    \
    case DXIL_IR_OP_##name##64:                                                                    \
        return rule

static uint32_t rule_of(uint32_t op) {
    switch (op) {
        BOTH(FPAbs, GLSL(FAbs));
        BOTH(FPNeg, PLAIN(FNegate));
        BOTH(FPAdd, EXACT(FAdd));
        ONE(FPSub32, EXACT(FSub));
        BOTH(FPMul, EXACT(FMul));
        BOTH(FPDiv, EXACT(FDiv));
        BOTH(FPFma, RULE_EXACT | GLSL(Fma));
        /* The console's V_MIN and V_MAX give the other operand when one is not a number. FMin and
         * FMax leave that case undefined, and a GPU that passes the NaN on keeps one the console
         * drops: Shadow of the Colossus marks what is not valid in its fog's history with NaN and
         * takes a maximum with it, and the NaN spread until the fog covered the picture (from the
         * shadPS4 fork for that game, by way of its PC port). NMin and NMax are the console's. */
        BOTH(FPMin, GLSL(NMin));
        BOTH(FPMax, GLSL(NMax));
        BOTH(FPRecipSqrt, GLSL(InverseSqrt));
        ONE(FPSqrt, GLSL(Sqrt));
        ONE(FPExp2, GLSL(Exp2));
        ONE(FPLog2, GLSL(Log2));
        ONE(FPPow, GLSL(Pow));
        ONE(FPLdexp, GLSL(Ldexp));
        BOTH(FPRoundEven, GLSL(RoundEven));
        BOTH(FPFloor, GLSL(Floor));
        BOTH(FPCeil, GLSL(Ceil));
        BOTH(FPTrunc, GLSL(Trunc));
        BOTH(FPFract, GLSL(Fract));
        BOTH(FPOrdEqual, PLAIN(FOrdEqual));
        BOTH(FPUnordEqual, PLAIN(FUnordEqual));
        BOTH(FPOrdNotEqual, PLAIN(FOrdNotEqual));
        BOTH(FPUnordNotEqual, PLAIN(FUnordNotEqual));
        BOTH(FPOrdLessThan, PLAIN(FOrdLessThan));
        BOTH(FPUnordLessThan, PLAIN(FUnordLessThan));
        BOTH(FPOrdGreaterThan, PLAIN(FOrdGreaterThan));
        BOTH(FPUnordGreaterThan, PLAIN(FUnordGreaterThan));
        BOTH(FPOrdLessThanEqual, PLAIN(FOrdLessThanEqual));
        BOTH(FPUnordLessThanEqual, PLAIN(FUnordLessThanEqual));
        BOTH(FPOrdGreaterThanEqual, PLAIN(FOrdGreaterThanEqual));
        BOTH(FPUnordGreaterThanEqual, PLAIN(FUnordGreaterThanEqual));
        BOTH(FPIsNan, PLAIN(IsNan));
        BOTH(FPIsInf, PLAIN(IsInf));

        BOTH(IAdd, PLAIN(IAdd));
        BOTH(ISub, PLAIN(ISub));
        BOTH(IMul, PLAIN(IMul));
        ONE(SDiv32, PLAIN(SDiv));
        ONE(UDiv32, PLAIN(UDiv));
        ONE(SMod32, PLAIN(SMod));
        ONE(UMod32, PLAIN(UMod));
        BOTH(INeg, PLAIN(SNegate));
        ONE(IAbs32, GLSL(SAbs));
        ONE(SMin32, GLSL(SMin));
        ONE(UMin32, GLSL(UMin));
        ONE(SMax32, GLSL(SMax));
        ONE(UMax32, GLSL(UMax));
        BOTH(ShiftLeftLogical, PLAIN(ShiftLeftLogical));
        BOTH(ShiftRightLogical, PLAIN(ShiftRightLogical));
        BOTH(ShiftRightArithmetic, PLAIN(ShiftRightArithmetic));
        BOTH(BitwiseAnd, PLAIN(BitwiseAnd));
        BOTH(BitwiseOr, PLAIN(BitwiseOr));
        BOTH(BitwiseXor, PLAIN(BitwiseXor));
        BOTH(BitwiseNot, PLAIN(Not));
        ONE(BitFieldInsert32, PLAIN(BitFieldInsert));
        ONE(BitFieldSExtract, PLAIN(BitFieldSExtract));
        ONE(BitFieldUExtract, PLAIN(BitFieldUExtract));
        ONE(BitReverse32, PLAIN(BitReverse));
        ONE(BitCount32, PLAIN(BitCount));
        ONE(FindSMsb32, GLSL(FindSMsb));
        ONE(FindUMsb32, GLSL(FindUMsb));
        ONE(FindILsb32, GLSL(FindILsb));
        BOTH(IEqual, PLAIN(IEqual));
        BOTH(INotEqual, PLAIN(INotEqual));
        BOTH(SLessThan, PLAIN(SLessThan));
        BOTH(ULessThan, PLAIN(ULessThan));
        BOTH(SLessThanEqual, PLAIN(SLessThanEqual));
        BOTH(ULessThanEqual, PLAIN(ULessThanEqual));
        BOTH(SGreaterThan, PLAIN(SGreaterThan));
        BOTH(UGreaterThan, PLAIN(UGreaterThan));
        BOTH(SGreaterThanEqual, PLAIN(SGreaterThanEqual));
        BOTH(UGreaterThanEqual, PLAIN(UGreaterThanEqual));

        ONE(LogicalOr, PLAIN(LogicalOr));
        ONE(LogicalAnd, PLAIN(LogicalAnd));
        ONE(LogicalXor, PLAIN(LogicalNotEqual));
        ONE(LogicalNot, PLAIN(LogicalNot));
        ONE(SelectU1, PLAIN(Select));
        ONE(SelectU32, PLAIN(Select));
        ONE(SelectF32, PLAIN(Select));
        ONE(SelectU64, PLAIN(Select));

        BOTH(ConvertS32F, PLAIN(ConvertFToS));
        ONE(ConvertU32F32, PLAIN(ConvertFToU));
        ONE(ConvertF32S32, PLAIN(ConvertSToF));
        ONE(ConvertF64S32, PLAIN(ConvertSToF));
        ONE(ConvertF32U16, PLAIN(ConvertUToF));
        ONE(ConvertF32U32, PLAIN(ConvertUToF));
        ONE(ConvertF64U32, PLAIN(ConvertUToF));
        ONE(ConvertF16F32, PLAIN(FConvert));
        ONE(ConvertF32F16, PLAIN(FConvert));
        ONE(ConvertF32F64, PLAIN(FConvert));
        ONE(ConvertF64F32, PLAIN(FConvert));
        ONE(ConvertU16U32, PLAIN(UConvert));
        ONE(ConvertU32U16, PLAIN(UConvert));
        ONE(ConvertU64U32, PLAIN(UConvert));
        ONE(ConvertU8U32, PLAIN(UConvert));
        ONE(ConvertU32U8, PLAIN(UConvert));
        ONE(ConvertS32S8, PLAIN(SConvert));
        ONE(ConvertS32S16, PLAIN(SConvert));

        ONE(BitCastU16F16, PLAIN(Bitcast));
        ONE(BitCastU32F32, PLAIN(Bitcast));
        ONE(BitCastF16U16, PLAIN(Bitcast));
        ONE(BitCastF32U32, PLAIN(Bitcast));
        ONE(PackUint2x32, PLAIN(Bitcast));
        ONE(UnpackUint2x32, PLAIN(Bitcast));
        ONE(PackDouble2x32, PLAIN(Bitcast));
        ONE(UnpackDouble2x32, PLAIN(Bitcast));
        ONE(PackUnorm2x16, GLSL(PackUnorm2x16));
        ONE(UnpackUnorm2x16, GLSL(UnpackUnorm2x16));
        ONE(PackSnorm2x16, GLSL(PackSnorm2x16));
        ONE(UnpackSnorm2x16, GLSL(UnpackSnorm2x16));
        ONE(PackHalf2x16, GLSL(PackHalf2x16));
        ONE(UnpackHalf2x16, GLSL(UnpackHalf2x16));
        ONE(PackUnorm4x8, GLSL(PackUnorm4x8));
        ONE(UnpackUnorm4x8, GLSL(UnpackUnorm4x8));
        ONE(PackSnorm4x8, GLSL(PackSnorm4x8));
        ONE(UnpackSnorm4x8, GLSL(UnpackSnorm4x8));

        ONE(QuadBroadcast, SUBGROUP(QuadBroadcast));
        ONE(ReadFirstLane, SUBGROUP(BroadcastFirst));
        ONE(ReadLane, SUBGROUP(Broadcast));
        ONE(Shuffle, SUBGROUP(Shuffle));
        ONE(ShuffleXor, SUBGROUP(ShuffleXor));
        ONE(GroupAny, SUBGROUP(Any));
    default:
        return 0;
    }
}

static uint32_t subgroup(spirv_writer_t* writer) {
    return spirv_constant_u32(writer, SpvScopeSubgroup);
}

static uint32_t glsl_set(spirv_writer_t* writer) {
    if (!writer->glsl_set) {
        writer->glsl_set = spv_module_import(writer->spv, "GLSL.std.450");
    }
    return writer->glsl_set;
}

static uint32_t write_by_rule(spirv_writer_t* writer, const ir_inst_t* inst, uint32_t type,
                              uint32_t rule) {
    const uint32_t before = rule & RULE_GLSL ? 2 : rule & RULE_SUBGROUP ? 1 : 0;
    uint32_t words[6];
    uint32_t id;
    uint32_t i;

    for (i = 0; i < inst->num_args; i++) {
        words[before + i] = spirv_operand(writer, inst, i);
    }
    if (rule & RULE_GLSL) {
        words[0] = glsl_set(writer);
        words[1] = rule & 0xFFFF;
        id = spv_module_result(writer->spv, SpvOpExtInst, type, words, before + i);
    } else {
        if (before) {
            words[0] = subgroup(writer);
        }
        id = spv_module_result(writer->spv, rule & 0xFFFF, type, words, before + i);
    }
    if (rule & RULE_EXACT && !writer->is_contracted) {
        spv_Decorate0(writer->spv, id, SpvDecorationNoContraction);
    }
    return id;
}

/* --- More than one --- */

/* The least or the greatest of three, by GLSL.std.450's or AMD's own */
static uint32_t of_three(spirv_writer_t* writer, uint32_t type, uint32_t glsl, uint32_t amd,
                         const uint32_t* x) {
    uint32_t words[5];

    if (writer->has_three_operand && amd) {
        words[0] = spv_module_import(writer->spv, "SPV_AMD_shader_trinary_minmax");
        words[1] = amd;
        memcpy(&words[2], x, 3 * sizeof(*x));
        spv_module_extension(writer->spv, "SPV_AMD_shader_trinary_minmax");
        return spv_module_result(writer->spv, SpvOpExtInst, type, words, 5);
    }
    words[0] = glsl_set(writer);
    words[1] = glsl;
    words[2] = x[1];
    words[3] = x[2];
    words[3] = spv_module_result(writer->spv, SpvOpExtInst, type, words, 4);
    words[2] = x[0];
    return spv_module_result(writer->spv, SpvOpExtInst, type, words, 4);
}

typedef uint32_t (*two_fn)(spv_module_t* spv, uint32_t type, uint32_t a, uint32_t b);

/* The middle of three: the greater of the lesser two of a and b, and of c with the greater one */
static uint32_t middle(spirv_writer_t* writer, uint32_t type, two_fn least, two_fn most,
                       const uint32_t* x) {
    spv_module_t* const spv = writer->spv;
    const uint32_t high = least(spv, type, most(spv, type, x[0], x[1]), x[2]);

    return most(spv, type, least(spv, type, x[0], x[1]), high);
}

static uint32_t middle_float(spirv_writer_t* writer, const uint32_t* x) {
    spv_module_t* const spv = writer->spv;
    const uint32_t truth = TYPE(U1);
    uint32_t is_nan[3];
    uint32_t found;
    uint32_t least;
    uint32_t i;

    for (i = 0; i < 3; i++) {
        is_nan[i] = spv_OpIsNan(spv, truth, x[i]);
    }
    is_nan[1] = spv_OpLogicalOr(spv, truth, is_nan[1], is_nan[2]);
    is_nan[0] = spv_OpLogicalOr(spv, truth, is_nan[0], is_nan[1]);
    found = middle(writer, TYPE(F32), spv_OpFMin, spv_OpFMax, x);
    least = of_three(writer, TYPE(F32), GLSLstd450NMin, 0, x);
    return spv_OpSelect(spv, TYPE(F32), is_nan[0], least, found);
}

static uint32_t clamped_int(spirv_writer_t* writer, int is_signed, const uint32_t* x) {
    spv_module_t* const spv = writer->spv;
    const uint32_t type = is_signed ? TYPE(S32) : TYPE(U32);
    uint32_t as_signed[3];
    uint32_t i;

    if (!writer->has_broken_clamp) {
        return is_signed ? spv_OpSClamp(spv, TYPE(U32), x[0], x[1], x[2])
                         : spv_OpUClamp(spv, TYPE(U32), x[0], x[1], x[2]);
    }
    if (!is_signed) {
        return spv_OpUMax(spv, type, spv_OpUMin(spv, type, x[0], x[2]), x[1]);
    }
    for (i = 0; i < 3; i++) {
        as_signed[i] = spv_OpBitcast(spv, type, x[i]);
    }
    return spv_OpBitcast(
        spv, TYPE(U32),
        spv_OpSMax(spv, type, spv_OpSMin(spv, type, as_signed[0], as_signed[2]), as_signed[1]));
}

/* Vulkan has the instructions that count and find bits for 32 of them alone: of 64, in halves */
static uint32_t of_halves(spirv_writer_t* writer, uint32_t op, uint32_t value) {
    spv_module_t* const spv = writer->spv;
    const uint32_t type = TYPE(U32);
    const uint32_t halves = spv_OpBitcast(spv, TYPE(U32X2), value);
    uint32_t low = spv_OpCompositeExtract1(spv, type, halves, 0);
    uint32_t high = spv_OpCompositeExtract1(spv, type, halves, 1);
    uint32_t is_there;

    switch (op) {
    case DXIL_IR_OP_BitCount64:
        low = spv_OpBitCount(spv, type, low);
        high = spv_OpBitCount(spv, type, high);
        return spv_OpIAdd(spv, type, low, high);
    case DXIL_IR_OP_FindILsb64:
        low = spv_OpFindILsb(spv, type, low);
        high = spv_OpFindILsb(spv, type, high);
        is_there = spv_OpINotEqual(spv, TYPE(U1), low, spirv_constant_u32(writer, 0xFFFFFFFFu));
        /* The upper half's bits are 32 on. None in either is -1 all the same. */
        high = spv_OpBitwiseOr(spv, type, high, spirv_constant_u32(writer, 32));
        return spv_OpSelect(spv, type, is_there, low, high);
    default: /* FindUMsb64 */
        low = spv_OpFindUMsb(spv, type, low);
        high = spv_OpFindUMsb(spv, type, high);
        is_there = spv_OpINotEqual(spv, TYPE(U1), high, spirv_constant_u32(writer, 0xFFFFFFFFu));
        high = spv_OpIAdd(spv, type, high, spirv_constant_u32(writer, 32));
        return spv_OpSelect(spv, type, is_there, high, low);
    }
}

/* And puts bits into 32 alone. (base, what is put in, where, how many: less than 64) */
static uint32_t insert_wide(spirv_writer_t* writer, const ir_inst_t* inst, const uint32_t* x) {
    spv_module_t* const spv = writer->spv;
    const uint32_t type = TYPE(U64);
    const uint32_t one = spv_Constant64(spv, type, 1);
    uint32_t mask;
    uint32_t bits;

    if (inst->args[3].value_type == IR_VALUE_U32) {
        mask = spv_Constant64(spv, type, ((uint64_t)1 << (inst->args[3].value_bits & 63)) - 1);
    } else {
        mask = spv_OpISub(spv, type, spv_OpShiftLeftLogical(spv, type, one, x[3]), one);
    }
    bits = spv_OpShiftLeftLogical(spv, type, spv_OpBitwiseAnd(spv, type, x[1], mask), x[2]);
    mask = spv_OpNot(spv, type, spv_OpShiftLeftLogical(spv, type, mask, x[2]));
    return spv_OpBitwiseOr(spv, type, spv_OpBitwiseAnd(spv, type, x[0], mask), bits);
}

/* One end of a float taken apart, of a pair of the types @pair */
static uint32_t part_of_float(spirv_writer_t* writer, uint32_t pair, uint32_t type, uint32_t part,
                              uint32_t value) {
    const uint32_t both = spv_OpFrexpStruct(writer->spv, pair, value);
    const uint32_t id = spv_OpCompositeExtract1(writer->spv, part ? TYPE(S32) : type, both, part);

    return part ? spv_OpBitcast(writer->spv, type, id) : id;
}

static uint32_t high_product(spirv_writer_t* writer, int is_signed, const uint32_t* x) {
    spv_module_t* const spv = writer->spv;
    uint32_t a;
    uint32_t b;

    if (!is_signed) {
        return spv_OpCompositeExtract1(
            spv, TYPE(U32), spv_OpUMulExtended(spv, writer->unsigned_product_type, x[0], x[1]), 1);
    }
    a = spv_OpBitcast(spv, TYPE(S32), x[0]);
    b = spv_OpBitcast(spv, TYPE(S32), x[1]);
    a = spv_OpSMulExtended(spv, writer->signed_product_type, a, b);
    return spv_OpBitcast(spv, TYPE(U32), spv_OpCompositeExtract1(spv, TYPE(S32), a, 1));
}

/* --- Vectors in a word --- */

/* The fields of a word, from the lowest bit on */
typedef struct layout {
    uint8_t field_count;
    uint8_t widths[4];
} layout_t;

static const layout_t layout_16_16 = {2, {16, 16, 0, 0}};
static const layout_t layout_8_8_8_8 = {4, {8, 8, 8, 8}};
static const layout_t layout_10_11_11 = {3, {11, 11, 10, 0}};
static const layout_t layout_2_10_10_10 = {4, {10, 10, 10, 2}};

static uint32_t type_of_words(const spirv_writer_t* writer, uint32_t first, uint32_t count) {
    return writer->type_ids[first + count - 2];
}

/* The fields of @word as a vector of whole numbers */
static void take_fields(spirv_writer_t* writer, const layout_t* layout, int is_signed,
                        uint32_t word, uint32_t* fields) {
    uint32_t at = 0;
    uint32_t i;

    for (i = 0; i < layout->field_count; at += layout->widths[i++]) {
        const uint32_t first = spirv_constant_u32(writer, at);
        const uint32_t width = spirv_constant_u32(writer, layout->widths[i]);

        fields[i] = is_signed ? spv_OpBitFieldSExtract(writer->spv, TYPE(U32), word, first, width)
                              : spv_OpBitFieldUExtract(writer->spv, TYPE(U32), word, first, width);
    }
}

static uint32_t put_fields(spirv_writer_t* writer, const layout_t* layout, const uint32_t* fields) {
    uint32_t word = fields[0];
    uint32_t at = layout->widths[0];
    uint32_t i;

    for (i = 1; i < layout->field_count; at += layout->widths[i++]) {
        const uint32_t first = spirv_constant_u32(writer, at);

        word = spv_OpBitFieldInsert(writer->spv, TYPE(U32), word, fields[i], first,
                                    spirv_constant_u32(writer, layout->widths[i]));
    }
    return word;
}

static void take_apart(spirv_writer_t* writer, uint32_t type, uint32_t vector, uint32_t count,
                       uint32_t* elements) {
    uint32_t i;

    for (i = 0; i < count; i++) {
        elements[i] = spv_OpCompositeExtract1(writer->spv, type, vector, i);
    }
}

/* Whole numbers, in a vector the program has as floats of the same bits */
static uint32_t pack_whole(spirv_writer_t* writer, const layout_t* layout, uint32_t vector) {
    const uint32_t count = layout->field_count;
    uint32_t fields[4];

    vector = spv_OpBitcast(writer->spv, type_of_words(writer, SPIRV_TYPE_U32X2, count), vector);
    take_apart(writer, TYPE(U32), vector, count, fields);
    return put_fields(writer, layout, fields);
}

static uint32_t unpack_whole(spirv_writer_t* writer, const layout_t* layout, int is_signed,
                             uint32_t word) {
    const uint32_t count = layout->field_count;
    uint32_t fields[4];

    take_fields(writer, layout, is_signed, word, fields);
    word = spv_OpCompositeConstruct(writer->spv, type_of_words(writer, SPIRV_TYPE_U32X2, count),
                                    fields, count);
    return spv_OpBitcast(writer->spv, type_of_words(writer, SPIRV_TYPE_F32X2, count), word);
}

static uint32_t constant_float4(spirv_writer_t* writer, float xyz, float w) {
    uint32_t parts[4];

    parts[0] = spirv_constant_f32(writer, xyz);
    parts[1] = parts[0];
    parts[2] = parts[0];
    parts[3] = spirv_constant_f32(writer, w);
    return spv_ConstantComposite(writer->spv, writer->type_ids[SPIRV_TYPE_F32X2 + 2], parts, 4);
}

/* 2_10_10_10 of numbers from 0 or -1 to 1 */
static uint32_t pack_normalized(spirv_writer_t* writer, int is_signed, uint32_t vector) {
    spv_module_t* const spv = writer->spv;
    const uint32_t float4 = writer->type_ids[SPIRV_TYPE_F32X2 + 2];
    const uint32_t word4 = writer->type_ids[SPIRV_TYPE_U32X2 + 2];
    const uint32_t least =
        is_signed ? constant_float4(writer, -1, -1) : constant_float4(writer, 0, 0);
    const uint32_t most = constant_float4(writer, 1, 1);
    uint32_t fields[4];

    vector = spv_OpFClamp(spv, float4, vector, least, most);
    vector =
        spv_OpFMul(spv, float4, vector,
                   is_signed ? constant_float4(writer, 511, 1) : constant_float4(writer, 1023, 3));
    vector = spv_OpRoundEven(spv, float4, vector);
    vector =
        is_signed ? spv_OpConvertFToS(spv, word4, vector) : spv_OpConvertFToU(spv, word4, vector);
    take_apart(writer, TYPE(U32), vector, 4, fields);
    return put_fields(writer, &layout_2_10_10_10, fields);
}

static uint32_t unpack_normalized(spirv_writer_t* writer, int is_signed, uint32_t word) {
    spv_module_t* const spv = writer->spv;
    const uint32_t float4 = writer->type_ids[SPIRV_TYPE_F32X2 + 2];
    const uint32_t word4 = writer->type_ids[SPIRV_TYPE_U32X2 + 2];
    uint32_t fields[4];
    uint32_t vector;

    take_fields(writer, &layout_2_10_10_10, is_signed, word, fields);
    vector = spv_OpCompositeConstruct(spv, word4, fields, 4);
    vector =
        is_signed ? spv_OpConvertSToF(spv, float4, vector) : spv_OpConvertUToF(spv, float4, vector);
    return spv_OpFDiv(spv, float4, vector,
                      is_signed ? constant_float4(writer, 511, 1)
                                : constant_float4(writer, 1023, 3));
}

static uint32_t pack_small_floats(spirv_writer_t* writer, uint32_t vector) {
    uint32_t fields[3];
    uint32_t i;

    take_apart(writer, TYPE(F32), vector, 3, fields);
    for (i = 0; i < 3; i++) {
        fields[i] = spv_OpFunctionCall(
            writer->spv, TYPE(U32), i < 2 ? writer->pack_uf11_function : writer->pack_uf10_function,
            &fields[i], 1);
    }
    return put_fields(writer, &layout_10_11_11, fields);
}

static uint32_t unpack_small_floats(spirv_writer_t* writer, uint32_t word) {
    uint32_t fields[3];
    uint32_t i;

    take_fields(writer, &layout_10_11_11, 0, word, fields);
    for (i = 0; i < 3; i++) {
        fields[i] = spv_OpFunctionCall(
            writer->spv, TYPE(F32),
            i < 2 ? writer->unpack_uf11_function : writer->unpack_uf10_function, &fields[i], 1);
    }
    return spv_OpCompositeConstruct(writer->spv, writer->type_ids[SPIRV_TYPE_F32X2 + 1], fields, 3);
}

/* --- Vectors made and taken apart --- */

/* A constant if all of its elements are */
static uint32_t construct(spirv_writer_t* writer, const ir_inst_t* inst, uint32_t type) {
    int is_constant = 1;
    uint32_t elements[4];
    uint32_t i;

    for (i = 0; i < inst->num_args; i++) {
        elements[i] = spirv_operand(writer, inst, i);
        is_constant &= inst->args[i].value_type != IR_VALUE_INST;
    }
    return is_constant ? spv_ConstantComposite(writer->spv, type, elements, i)
                       : spv_OpCompositeConstruct(writer->spv, type, elements, i);
}

static uint32_t shuffle(spirv_writer_t* writer, const ir_inst_t* inst, uint32_t type) {
    const uint32_t a = spirv_operand(writer, inst, 0);
    const uint32_t b = spirv_operand(writer, inst, 1);
    uint32_t picked[4];
    uint32_t i;

    for (i = 2; i < inst->num_args; i++) {
        picked[i - 2] = (uint32_t)inst->args[i].value_bits;
    }
    return spv_OpVectorShuffle(writer->spv, type, a, b, picked, i - 2);
}

/* --- Lanes --- */

/* The lanes' bits as the group instructions take them: 64 of them, and zeroes behind */
static uint32_t lanes_of(spirv_writer_t* writer, uint32_t mask) {
    return spv_OpCompositeConstruct3(writer->spv, writer->type_ids[SPIRV_TYPE_U32X2 + 2],
                                     spv_OpBitcast(writer->spv, TYPE(U32X2), mask),
                                     writer->zero_u32_id, writer->zero_u32_id);
}

static uint32_t lanes_with(spirv_writer_t* writer, uint32_t condition) {
    static const uint32_t low_half[2] = {0, 1};
    const uint32_t lanes = spv_OpGroupNonUniformBallot(
        writer->spv, writer->type_ids[SPIRV_TYPE_U32X2 + 2], subgroup(writer), condition);

    return spv_OpBitcast(writer->spv, TYPE(U64),
                         spv_OpVectorShuffle(writer->spv, TYPE(U32X2), lanes, lanes, low_half, 2));
}

/* --- Memory --- */

uint32_t spirv_shared_pointer(spirv_writer_t* writer, uint32_t width, uint32_t offset) {
    const uint32_t variable = writer->shared_variables[width];
    const uint32_t type = writer->shared_pointers[width];
    const uint32_t index = spv_OpShiftRightLogical(writer->spv, TYPE(U32), offset,
                                                   spirv_constant_u32(writer, width + 1));

    return writer->is_shared_aliased
               ? spv_OpAccessChain2(writer->spv, type, variable, writer->zero_u32_id, index)
               : spv_OpAccessChain1(writer->spv, type, variable, index);
}

static void barrier(spirv_writer_t* writer, uint32_t op) {
    const uint32_t of_workgroup =
        SpvMemorySemanticsAcquireReleaseMask | SpvMemorySemanticsWorkgroupMemoryMask;
    uint32_t scope = SpvScopeWorkgroup;
    uint32_t semantics = of_workgroup;

    switch (op) {
    case DXIL_IR_OP_Barrier: {
        const uint32_t threads = spirv_constant_u32(writer, SpvScopeWorkgroup);

        if (writer->is_hull) {
            scope = SpvScopeInvocation;
            semantics = SpvMemorySemanticsMaskNone;
        }
        scope = spirv_constant_u32(writer, scope);
        spv_OpControlBarrier(writer->spv, threads, scope, spirv_constant_u32(writer, semantics));
        return;
    }
    case DXIL_IR_OP_SubgroupBarrier:
        scope = SpvScopeSubgroup;
        break;
    default:
        scope = op == DXIL_IR_OP_DeviceMemoryBarrier ? SpvScopeDevice : SpvScopeWorkgroup;
        semantics = of_workgroup | SpvMemorySemanticsUniformMemoryMask |
                    SpvMemorySemanticsAtomicCounterMemoryMask | SpvMemorySemanticsImageMemoryMask;
        break;
    }
    scope = spirv_constant_u32(writer, scope);
    spv_OpMemoryBarrier(writer->spv, scope, spirv_constant_u32(writer, semantics));
}

static void discard_if(spirv_writer_t* writer, uint32_t condition) {
    const uint32_t discards = spv_OpLabel(writer->spv);
    const uint32_t goes_on = spv_OpLabel(writer->spv);

    spv_OpSelectionMerge(writer->spv, goes_on, SpvSelectionControlMaskNone);
    spv_OpBranchConditional(writer->spv, condition, discards, goes_on);
    spirv_begin_block(writer, discards);
    spv_OpDemoteToHelperInvocationEXT(writer->spv);
    spv_OpBranch(writer->spv, goes_on);
    spirv_begin_block(writer, goes_on);
}

/* --- All of them --- */

#define IN(op, first, last) ((op) >= DXIL_IR_OP_##first && (op) <= DXIL_IR_OP_##last)

/* Those with a function of their own above. Their operands are @x. */
static uint32_t write_others(spirv_writer_t* writer, const ir_inst_t* inst, uint32_t type,
                             const uint32_t* x, int* is_known) {
    spv_module_t* const spv = writer->spv;

    switch (inst->op) {
    case DXIL_IR_OP_ConditionRef:
    case DXIL_IR_OP_GetPcLo:
        C_ASSERT(x[0] != 0, "spirv_write_inst");
        return x[0];
    case DXIL_IR_OP_UndefU1:
    case DXIL_IR_OP_UndefU8:
    case DXIL_IR_OP_UndefU16:
    case DXIL_IR_OP_UndefU32:
    case DXIL_IR_OP_UndefU32x2:
    case DXIL_IR_OP_UndefU32x3:
    case DXIL_IR_OP_UndefU32x4:
    case DXIL_IR_OP_UndefF32:
    case DXIL_IR_OP_UndefU64:
        return spv_OpUndef(spv, type);

    case DXIL_IR_OP_FPMinTri32:
        return of_three(writer, type, GLSLstd450NMin, 0, x);
    case DXIL_IR_OP_FPMaxTri32:
        return of_three(writer, type, GLSLstd450NMax, 0, x);
    case DXIL_IR_OP_FPMedTri32:
        return middle_float(writer, x);
    case DXIL_IR_OP_SMinTri32:
        return of_three(writer, type, GLSLstd450SMin, AMD_shader_trinary_minmaxSMin3AMD, x);
    case DXIL_IR_OP_UMinTri32:
        return of_three(writer, type, GLSLstd450UMin, AMD_shader_trinary_minmaxUMin3AMD, x);
    case DXIL_IR_OP_SMaxTri32:
        return of_three(writer, type, GLSLstd450SMax, AMD_shader_trinary_minmaxSMax3AMD, x);
    case DXIL_IR_OP_UMaxTri32:
        return of_three(writer, type, GLSLstd450UMax, AMD_shader_trinary_minmaxUMax3AMD, x);
    case DXIL_IR_OP_SMedTri32:
        return writer->has_three_operand
                   ? of_three(writer, type, 0, AMD_shader_trinary_minmaxSMid3AMD, x)
                   : middle(writer, type, spv_OpSMin, spv_OpSMax, x);
    case DXIL_IR_OP_UMedTri32:
        return writer->has_three_operand
                   ? of_three(writer, type, 0, AMD_shader_trinary_minmaxUMid3AMD, x)
                   : middle(writer, type, spv_OpUMin, spv_OpUMax, x);
    case DXIL_IR_OP_FPRecip32:
        return spv_OpFDiv(spv, type, writer->one_f32_id, x[0]);
    case DXIL_IR_OP_FPRecip64:
        return spv_OpFDiv(spv, type, spv_ConstantF64(spv, type, 1.0), x[0]);
    case DXIL_IR_OP_FPSin:
        return spv_OpSin(spv, type, spv_OpFMul(spv, type, writer->two_pi_id, x[0]));
    case DXIL_IR_OP_FPCos:
        return spv_OpCos(spv, type, spv_OpFMul(spv, type, writer->two_pi_id, x[0]));
    case DXIL_IR_OP_FPSaturate32:
        return spv_OpNClamp(spv, type, x[0], writer->zero_f32_id, writer->one_f32_id);
    case DXIL_IR_OP_FPSaturate64: {
        const uint32_t zero = spv_ConstantF64(spv, type, 0.0);

        return spv_OpNClamp(spv, type, x[0], zero, spv_ConstantF64(spv, type, 1.0));
    }
    case DXIL_IR_OP_FPClamp32:
    case DXIL_IR_OP_FPClamp64:
        /* What is no number gives the lower bound, as the console's clamp does */
        return spv_OpNMin(spv, type, spv_OpNMax(spv, type, x[0], x[1]), x[2]);
    case DXIL_IR_OP_FPFrexpSig32:
        return part_of_float(writer, writer->fraction_f32_type, type, 0, x[0]);
    case DXIL_IR_OP_FPFrexpSig64:
        return part_of_float(writer, writer->fraction_f64_type, type, 0, x[0]);
    case DXIL_IR_OP_FPFrexpExp32:
        return part_of_float(writer, writer->fraction_f32_type, type, 1, x[0]);
    case DXIL_IR_OP_FPFrexpExp64:
        return part_of_float(writer, writer->fraction_f64_type, type, 1, x[0]);

    case DXIL_IR_OP_SMulHi:
        return high_product(writer, 1, x);
    case DXIL_IR_OP_UMulHi:
        return high_product(writer, 0, x);
    case DXIL_IR_OP_SClamp32:
        return clamped_int(writer, 1, x);
    case DXIL_IR_OP_UClamp32:
        return clamped_int(writer, 0, x);
    case DXIL_IR_OP_BitCount64:
    case DXIL_IR_OP_FindUMsb64:
    case DXIL_IR_OP_FindILsb64:
        return of_halves(writer, inst->op, x[0]);

    case DXIL_IR_OP_BitFieldInsert64:
        return insert_wide(writer, inst, x);

    case DXIL_IR_OP_PackUint2x16:
    case DXIL_IR_OP_PackSint2x16:
        return pack_whole(writer, &layout_16_16, x[0]);
    case DXIL_IR_OP_UnpackUint2x16:
        return unpack_whole(writer, &layout_16_16, 0, x[0]);
    case DXIL_IR_OP_UnpackSint2x16:
        return unpack_whole(writer, &layout_16_16, 1, x[0]);
    case DXIL_IR_OP_PackUint4x8:
    case DXIL_IR_OP_PackSint4x8:
        return pack_whole(writer, &layout_8_8_8_8, x[0]);
    case DXIL_IR_OP_UnpackUint4x8:
        return unpack_whole(writer, &layout_8_8_8_8, 0, x[0]);
    case DXIL_IR_OP_UnpackSint4x8:
        return unpack_whole(writer, &layout_8_8_8_8, 1, x[0]);
    case DXIL_IR_OP_PackUint2_10_10_10:
    case DXIL_IR_OP_PackSint2_10_10_10:
        return pack_whole(writer, &layout_2_10_10_10, x[0]);
    case DXIL_IR_OP_UnpackUint2_10_10_10:
        return unpack_whole(writer, &layout_2_10_10_10, 0, x[0]);
    case DXIL_IR_OP_UnpackSint2_10_10_10:
        return unpack_whole(writer, &layout_2_10_10_10, 1, x[0]);
    case DXIL_IR_OP_PackUnorm2_10_10_10:
        return pack_normalized(writer, 0, x[0]);
    case DXIL_IR_OP_PackSnorm2_10_10_10:
        return pack_normalized(writer, 1, x[0]);
    case DXIL_IR_OP_UnpackUnorm2_10_10_10:
        return unpack_normalized(writer, 0, x[0]);
    case DXIL_IR_OP_UnpackSnorm2_10_10_10:
        return unpack_normalized(writer, 1, x[0]);
    case DXIL_IR_OP_PackUfloat10_11_11:
        return pack_small_floats(writer, x[0]);
    case DXIL_IR_OP_UnpackUfloat10_11_11:
        return unpack_small_floats(writer, x[0]);

    case DXIL_IR_OP_LaneId:
        return spv_OpLoad(spv, type, writer->lane_variable);
    case DXIL_IR_OP_WriteLane: {
        const uint32_t lane = spv_OpLoad(spv, type, writer->lane_variable);

        return spv_OpSelect(spv, type, spv_OpIEqual(spv, TYPE(U1), lane, x[2]), x[1], x[0]);
    }
    case DXIL_IR_OP_Ballot:
        return lanes_with(writer, x[0]);
    case DXIL_IR_OP_BallotFindLsb: {
        const uint32_t lanes = lanes_of(writer, x[0]);

        return spv_OpGroupNonUniformBallotFindLSB(spv, type, subgroup(writer), lanes);
    }
    case DXIL_IR_OP_InverseBallot: {
        const uint32_t lanes = lanes_of(writer, x[0]);

        return spv_OpGroupNonUniformInverseBallot(spv, type, subgroup(writer), lanes);
    }

    case DXIL_IR_OP_LoadSharedU16:
        return spv_OpLoad(spv, type, spirv_shared_pointer(writer, 0, x[0]));
    case DXIL_IR_OP_LoadSharedU32:
        return spv_OpLoad(spv, type, spirv_shared_pointer(writer, 1, x[0]));
    case DXIL_IR_OP_LoadSharedU64:
        return spv_OpLoad(spv, type, spirv_shared_pointer(writer, 2, x[0]));
    case DXIL_IR_OP_WriteSharedU16:
        spv_OpStore(spv, spirv_shared_pointer(writer, 0, x[0]), x[1]);
        return 0;
    case DXIL_IR_OP_WriteSharedU32:
        spv_OpStore(spv, spirv_shared_pointer(writer, 1, x[0]), x[1]);
        return 0;
    case DXIL_IR_OP_WriteSharedU64:
        spv_OpStore(spv, spirv_shared_pointer(writer, 2, x[0]), x[1]);
        return 0;

    case DXIL_IR_OP_Barrier:
    case DXIL_IR_OP_SubgroupBarrier:
    case DXIL_IR_OP_WorkgroupMemoryBarrier:
    case DXIL_IR_OP_DeviceMemoryBarrier:
        barrier(writer, inst->op);
        return 0;
    case DXIL_IR_OP_Discard:
        spv_OpDemoteToHelperInvocationEXT(spv);
        return 0;
    case DXIL_IR_OP_DiscardCond:
        discard_if(writer, x[0]);
        return 0;
    case DXIL_IR_OP_EmitVertex:
        spv_OpEmitVertex(spv);
        return 0;
    case DXIL_IR_OP_EmitPrimitive:
        spv_OpEndPrimitive(spv);
        return 0;
    case DXIL_IR_OP_Memtime:
        return writer->has_clock ? spv_OpReadClockKHR(spv, type, subgroup(writer))
                                 : spv_Constant64(spv, type, 1);
    case DXIL_IR_OP_DebugPrint:
        /* The flags are how many of its operands behind the text there are */
        return spv_OpDebugPrintf(spv, x[0], &x[1], (uint32_t)inst->flags);
    default:
        *is_known = 0;
        return 0;
    }
}

/* Attributes, whose operands may be no values, and what a shader begins and ends with. (They are
 * asked for one after another, so those of the hardware's registers are among them too: none is
 * left by now.) */
static int is_attribute(uint32_t op) {
    return IN(op, GetScalarRegister, ReadTcsGenericOuputAttribute) || IN(op, GetScc, SetM0) ||
           op == DXIL_IR_OP_Prologue || op == DXIL_IR_OP_Epilogue;
}

int spirv_write_inst(spirv_writer_t* writer, ir_inst_t* inst) {
    const uint32_t op = inst->op;
    const uint32_t rule = rule_of(op);
    const uint32_t result = ir_op_result_type(op);
    const uint32_t type = result > IR_VALUE_INST ? writer->type_ids[compat_ctz(result)] : 0;
    int is_known = 1;
    uint32_t x[5];
    uint32_t i;

    if (rule) {
        inst->definition = write_by_rule(writer, inst, type, rule);
        return 1;
    }
    if (op == DXIL_IR_OP_Void) {
        return 1;
    }
    if (IN(op, CompositeConstructU32x2, CompositeShuffleF32x4)) {
        const uint32_t last = inst->num_args - 1;
        const uint32_t place = (uint32_t)inst->args[last].value_bits;

        if (IN(op, CompositeConstructU32x2, CompositeConstructU32x2x2) ||
            IN(op, CompositeConstructF32x2, CompositeConstructF32x2x2)) {
            inst->definition = construct(writer, inst, type);
        } else if (IN(op, CompositeExtractU32x2, CompositeExtractU32x4) ||
                   IN(op, CompositeExtractF32x2, CompositeExtractF32x4)) {
            inst->definition =
                spv_OpCompositeExtract1(writer->spv, type, spirv_operand(writer, inst, 0), place);
        } else if (IN(op, CompositeInsertU32x2, CompositeInsertU32x4) ||
                   IN(op, CompositeInsertF32x2, CompositeInsertF32x4)) {
            x[0] = spirv_operand(writer, inst, 0);
            x[1] = spirv_operand(writer, inst, 1);
            inst->definition = spv_OpCompositeInsert1(writer->spv, type, x[1], x[0], place);
        } else {
            inst->definition = shuffle(writer, inst, type);
        }
        return 1;
    }
    if (IN(op, ReadConst, ReadConstBuffer) || IN(op, SharedAtomicIAdd32, GetUserData) ||
        IN(op, LoadBufferU8, BufferAtomicFCmpSwap32)) {
        return spirv_write_memory(writer, inst);
    }
    if (IN(op, ImageHandle, CubeFaceMajorAxis)) {
        return IN(op, ImageAtomicIAdd32, ImageAtomicCmpSwap32) ? spirv_write_memory(writer, inst)
                                                               : spirv_write_image(writer, inst);
    }
    if (is_attribute(op)) {
        return spirv_write_attribute(writer, inst);
    }
    for (i = 0; i < inst->num_args && i < 5; i++) {
        x[i] = spirv_operand(writer, inst, i);
    }
    inst->definition = write_others(writer, inst, type, x, &is_known);
    return is_known;
}
