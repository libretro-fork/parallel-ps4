/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <string.h>

#include "shader_recompiler/backend/dxil/dxil_emit.h"
#include "shader_recompiler/backend/dxil/dxil_hull.h"
#include "shader_recompiler/backend/dxil/dxil_ir_file.h"
#include "shader_recompiler/backend/dxil/dxil_shader.h"

/* The dx.op operations' numbers (DirectXShaderCompiler's DxilConstants.h) */
#define OP_FABS 6u
#define OP_SATURATE 7u
#define OP_IS_NAN 8u
#define OP_IS_INF 9u
#define OP_COS 12u
#define OP_SIN 13u
#define OP_EXP 21u /* two to the power */
#define OP_FRC 22u
#define OP_LOG 23u /* to the base two */
#define OP_SQRT 24u
#define OP_RSQRT 25u
#define OP_ROUND_NE 26u
#define OP_ROUND_NI 27u
#define OP_ROUND_PI 28u
#define OP_ROUND_Z 29u
#define OP_BFREV 30u
#define OP_COUNT_BITS 31u
#define OP_FIRST_BIT_LOW 32u /* from the lowest */
#define OP_FIRST_BIT_HIGH 33u /* counted from the highest */
#define OP_FIRST_BIT_SIGNED 34u
#define OP_FMAX 35u
#define OP_FMIN 36u
#define OP_IMAX 37u
#define OP_IMIN 38u
#define OP_UMAX 39u
#define OP_UMIN 40u
#define OP_FMAD 46u
#define OP_FMA 47u
#define OP_IMUL 41u
#define OP_UMUL 42u
#define OP_IBFE 51u
#define OP_UBFE 52u
#define OP_BFI 53u
#define OP_BARRIER 80u
#define OP_DISCARD 82u
#define OP_THREAD_ID 93u /* then the group's, the thread's in its group, and that as one */
#define OP_SAMPLE_INDEX 90u
#define OP_COVERAGE 91u
#define OP_GEOMETRY_INSTANCE 100u
#define OP_MAKE_DOUBLE 101u
#define OP_SPLIT_DOUBLE 102u
#define OP_DOMAIN_LOCATION 105u
#define OP_POINT_ID 107u
#define OP_PRIMITIVE_ID 108u
#define OP_LANE_INDEX 111u
#define OP_ANY_TRUE 113u
#define OP_BALLOT 116u
#define OP_READ_LANE_AT 117u
#define OP_READ_LANE_FIRST 118u
#define OP_QUAD_READ_LANE_AT 122u
#define OP_F32_TO_F16 130u
#define OP_F16_TO_F32 131u

/* What a barrier waits for, and whether the group's threads wait for each other at it */
#define BARRIER_THREADS 1u
#define BARRIER_WRITTEN 2u /* what is written through resources, for the whole device */
#define BARRIER_SHARED 8u  /* the group's shared memory */

#define EMIT_ATTRIBUTES 104u /* IR_ATTRIBUTE_COUNT and a little */
#define EMIT_NO_ELEMENT 0xffu
#define EMIT_BUFFERS DXIL_EMIT_BUFFERS_MAX
#define EMIT_IMAGES DXIL_EMIT_IMAGES_MAX
/* The registers that are the same in every stage whatever else it has, the last three: the clip
 * and cull distances' two, and the one of the render target's index and the viewport's */
#define EMIT_DISTANCE_ROW 29u
#define EMIT_LAYER_ROW 31u
#define EMIT_DISTANCES 8u /* of the two kinds together */
#define EMIT_SAMPLERS DXIL_EMIT_SAMPLERS_MAX
#define EMIT_PATCHES 30u /* fours of numbers for the whole patch */

/* The dx.op functions, each declared the first time it is wanted */
enum emit_function {
    EMIT_FN_UNARY_F32,
    EMIT_FN_BINARY_F32,
    EMIT_FN_BINARY_I32,
    EMIT_FN_SPECIAL_F32,
    EMIT_FN_DISCARD,
    EMIT_FN_TERTIARY_F32,
    EMIT_FN_TERTIARY_I32,
    EMIT_FN_TWO_OUTS_I32,
    EMIT_FN_F16_TO_F32,
    EMIT_FN_F32_TO_F16,
    EMIT_FN_LANE_INDEX,
    EMIT_FN_READ_LANE_AT,
    EMIT_FN_READ_LANE_FIRST,
    EMIT_FN_QUAD_READ_LANE_AT,
    EMIT_FN_THREAD_ID,
    EMIT_FN_GROUP_ID,
    EMIT_FN_THREAD_ID_IN_GROUP,
    EMIT_FN_FLATTENED_THREAD_ID,
    EMIT_FN_SAMPLE_INDEX,
    EMIT_FN_COVERAGE,
    EMIT_FN_GEOMETRY_INSTANCE,
    EMIT_FN_PRIMITIVE_ID,
    EMIT_FN_POINT_ID,
    EMIT_FN_DOMAIN_LOCATION,
    EMIT_FN_UNARY_I32,
    EMIT_FN_UNARY_BITS,
    EMIT_FN_QUATERNARY_I32,
    EMIT_FN_BARRIER,
    EMIT_FN_BALLOT,
    EMIT_FN_ANY_TRUE,
    EMIT_FN_UNARY_F64,
    EMIT_FN_BINARY_F64,
    EMIT_FN_TERTIARY_F64,
    EMIT_FN_MAKE_DOUBLE,
    EMIT_FN_SPLIT_DOUBLE,
    EMIT_FN_COUNT
};

typedef struct emit_context {
    const dxil_ir_program_t* program;
    dxil_module_t* module;
    dxil_emit_result_t* result;
    dxil_value_t* values;  /* four an instruction: its components */
    dxil_label_t* labels;  /* one a block */
    dxil_shader_ops_t ops; /* the input and output operations */
    dxil_type_t type_i1;
    dxil_type_t type_i64;
    dxil_type_t type_double;
    dxil_value_t functions[EMIT_FN_COUNT];
    /* The signature element of each attribute read and of each written */
    uint8_t input_of[EMIT_ATTRIBUTES];
    uint8_t output_of[EMIT_ATTRIBUTES];
    uint8_t input_used[EMIT_ATTRIBUTES];
    uint8_t output_used[EMIT_ATTRIBUTES];
    /* The places of the clip distances (0 to 7) and the cull distances (8 to 15) read and
     * written: a signature element times 4, and the column in it */
    uint8_t distance_in[2 * EMIT_DISTANCES];
    uint8_t distance_out[2 * EMIT_DISTANCES];
    /* The buffers read, by the number the program has them under: each one's handle, made
     * in the function's first block */
    dxil_value_t buffers[EMIT_BUFFERS];
    dxil_value_t position_run; /* where a vertex shader stores its position, or DXIL_NONE */
    /* And the images and samplers it samples with */
    dxil_value_t images[EMIT_IMAGES];
    dxil_value_t samplers[EMIT_SAMPLERS];
    /* The same samplers where they compare: Direct3D's are of another kind, so a sampler
     * the program uses both ways is two */
    dxil_value_t comparers[EMIT_SAMPLERS];
    /* The memory a compute shader's group shares, as words; DXIL_NONE if it uses none */
    dxil_value_t shared;
    /* Which of the weights are read for each of the six: Direct3D has a pixel shader read one set
     * of each kind alone, with perspective and without */
    uint8_t weights_of[6];
    /* A pixel shader that reads the barycentric weights reads its parameters as they are at
     * each vertex and interpolates them itself */
    int per_vertex;
    /* The components of the position a vertex or geometry shader writes that the program
     * never does: Direct3D wants all four written, so those are given a value */
    unsigned position_missing;
    /* A vertex or geometry shader's position that is changed before it is written (dxil_ir.h): the
     * components the block being written has set so far */
    dxil_value_t position[4];
    unsigned position_set;
    /* A hull shader is given as two functions (dxil_hull.h): which of them each instruction and
     * node is for, the one being written, the point the console's run is (a value), and where
     * the end of the run goes on to in the patch's */
    uint8_t* split_insts;
    uint8_t* split_nodes;
    unsigned function;
    dxil_value_t point;
    dxil_label_t run_end;
    /* The control points' parameters are one element, as some are read or written at a number the
     * shader works out: of the inputs, of the outputs */
    int point_rows[2];
    /* The places of the patch's numbers: a hull shader's levels are elements 0 and 1 */
    uint8_t patch_of[EMIT_PATCHES];
    uint8_t point_missing[32]; /* of each parameter of its points a hull shader writes */
    uint32_t patches_used;
    int block_open; /* the block being written has no ending yet */
} emit_context_t;

static int emit_refuse(emit_context_t* ctx, uint32_t inst) {
    ctx->result->refused_inst = inst;
    ctx->result->refused_opcode =
        inst < ctx->program->inst_count ? ctx->program->insts[inst].opcode : DXIL_IR_OP_COUNT;
    return 0;
}

/* How many components a type has, 0 for one that is no value here */
static unsigned emit_components(uint32_t type) {
    switch (type) {
    case DXIL_IR_TYPE_U1:
    case DXIL_IR_TYPE_U8:
    case DXIL_IR_TYPE_U16:
    case DXIL_IR_TYPE_U32:
    case DXIL_IR_TYPE_U64:
    case DXIL_IR_TYPE_F16:
    case DXIL_IR_TYPE_F32:
    case DXIL_IR_TYPE_F64:
        return 1;
    case DXIL_IR_TYPE_U32X2:
    case DXIL_IR_TYPE_F32X2:
    case DXIL_IR_TYPE_F64X2:
        return 2;
    case DXIL_IR_TYPE_U32X3:
    case DXIL_IR_TYPE_F32X3:
    case DXIL_IR_TYPE_F64X3:
        return 3;
    case DXIL_IR_TYPE_U32X4:
    case DXIL_IR_TYPE_F32X4:
    case DXIL_IR_TYPE_F64X4:
        return 4;
    default:
        return 0;
    }
}

/* The DXIL type of one component of a type */
static dxil_type_t emit_scalar_type(const emit_context_t* ctx, uint32_t type) {
    switch (type) {
    case DXIL_IR_TYPE_U1:
        return ctx->type_i1;
    /* The 8 and 16-bit integers are kept in 32 bits with nothing above them, and a half
     * float as its 16 bits the same way: a shader with narrower values than 32 bits asks
     * more of a device, for nothing here */
    case DXIL_IR_TYPE_U8:
    case DXIL_IR_TYPE_U16:
    case DXIL_IR_TYPE_F16:
    case DXIL_IR_TYPE_U32:
    case DXIL_IR_TYPE_U32X2:
    case DXIL_IR_TYPE_U32X3:
    case DXIL_IR_TYPE_U32X4:
        return ctx->ops.type_i32;
    case DXIL_IR_TYPE_U64:
        return ctx->type_i64;
    case DXIL_IR_TYPE_F32:
    case DXIL_IR_TYPE_F32X2:
    case DXIL_IR_TYPE_F32X3:
    case DXIL_IR_TYPE_F32X4:
        return ctx->ops.type_float;
    case DXIL_IR_TYPE_F64:
    case DXIL_IR_TYPE_F64X2:
    case DXIL_IR_TYPE_F64X3:
    case DXIL_IR_TYPE_F64X4:
        return ctx->type_double;
    default:
        return DXIL_NONE;
    }
}

/* Component @component of an operand: an instruction's, or a constant made of a value of its
 * own. DXIL_NONE if it is not there to be had. */
static dxil_value_t emit_operand(emit_context_t* ctx, const dxil_ir_value_t* value,
                                 unsigned component) {
    switch (value->type) {
    case DXIL_IR_TYPE_OPAQUE:
        if (value->payload >= ctx->program->inst_count || component > 3) {
            return DXIL_NONE;
        }
        return ctx->values[value->payload * 4 + component];
    case DXIL_IR_TYPE_U1:
        return dxil_const_int(ctx->module, ctx->type_i1, value->payload & 1);
    case DXIL_IR_TYPE_U8:
        return dxil_const_int(ctx->module, ctx->ops.type_i32, value->payload & 0xffu);
    case DXIL_IR_TYPE_U16:
        return dxil_const_int(ctx->module, ctx->ops.type_i32, value->payload & 0xffffu);
    case DXIL_IR_TYPE_U32:
        return dxil_const_int(ctx->module, ctx->ops.type_i32, value->payload);
    case DXIL_IR_TYPE_U64:
        return dxil_const_int(ctx->module, ctx->type_i64, value->payload);
    case DXIL_IR_TYPE_F32:
        return dxil_const_float(ctx->module, ctx->ops.type_float, value->payload);
    case DXIL_IR_TYPE_F64:
        return dxil_const_float(ctx->module, ctx->type_double, value->payload);
    default:
        return DXIL_NONE;
    }
}

static dxil_value_t emit_function(emit_context_t* ctx, enum emit_function which) {
    static const char* const names[EMIT_FN_COUNT] = {
        "dx.op.unary.f32",    "dx.op.binary.f32",   "dx.op.binary.i32",
        "dx.op.isSpecialFloat.f32", "dx.op.discard", "dx.op.tertiary.f32",
        "dx.op.tertiary.i32", "dx.op.binaryWithTwoOuts.i32", "dx.op.legacyF16ToF32",
        "dx.op.legacyF32ToF16", "dx.op.waveGetLaneIndex", "dx.op.waveReadLaneAt.i32",
        "dx.op.waveReadLaneFirst.i32", "dx.op.quadReadLaneAt.i32", "dx.op.threadId.i32",
        "dx.op.groupId.i32", "dx.op.threadIdInGroup.i32",
        "dx.op.flattenedThreadIdInGroup.i32",
        "dx.op.sampleIndex.i32", "dx.op.coverage.i32", "dx.op.gsInstanceID.i32",
        "dx.op.primitiveID.i32", "dx.op.outputControlPointID.i32", "dx.op.domainLocation.f32",
        "dx.op.unary.i32", "dx.op.unaryBits.i32", "dx.op.quaternary.i32", "dx.op.barrier",
        "dx.op.waveActiveBallot", "dx.op.waveAnyTrue", "dx.op.unary.f64",
        "dx.op.binary.f64", "dx.op.tertiary.f64", "dx.op.makeDouble.f64",
        "dx.op.splitDouble.f64"};
    dxil_type_t parameters[5];
    dxil_type_t result;
    unsigned count;
    unsigned attributes = DXIL_FUNCTION_NOUNWIND | DXIL_FUNCTION_READNONE;
    if (ctx->functions[which] != DXIL_NONE) {
        return ctx->functions[which];
    }
    /* The operation's number first, in all of them */
    parameters[0] = ctx->ops.type_i32;
    switch (which) {
    case EMIT_FN_UNARY_F32:
        parameters[1] = ctx->ops.type_float;
        result = ctx->ops.type_float;
        count = 2;
        break;
    case EMIT_FN_BINARY_F32:
        parameters[1] = ctx->ops.type_float;
        parameters[2] = ctx->ops.type_float;
        result = ctx->ops.type_float;
        count = 3;
        break;
    case EMIT_FN_BINARY_I32:
        parameters[1] = ctx->ops.type_i32;
        parameters[2] = ctx->ops.type_i32;
        result = ctx->ops.type_i32;
        count = 3;
        break;
    case EMIT_FN_SPECIAL_F32:
        parameters[1] = ctx->ops.type_float;
        result = ctx->type_i1;
        count = 2;
        break;
    case EMIT_FN_TERTIARY_F32:
        parameters[1] = ctx->ops.type_float;
        parameters[2] = ctx->ops.type_float;
        parameters[3] = ctx->ops.type_float;
        result = ctx->ops.type_float;
        count = 4;
        break;
    case EMIT_FN_TERTIARY_I32:
        parameters[1] = ctx->ops.type_i32;
        parameters[2] = ctx->ops.type_i32;
        parameters[3] = ctx->ops.type_i32;
        result = ctx->ops.type_i32;
        count = 4;
        break;
    case EMIT_FN_F16_TO_F32:
        /* A half float in the low 16 bits of a word, as a float */
        parameters[1] = ctx->ops.type_i32;
        result = ctx->ops.type_float;
        count = 2;
        break;
    case EMIT_FN_F32_TO_F16:
        /* And a float as a half float, in the low 16 bits of a word */
        parameters[1] = ctx->ops.type_float;
        result = ctx->ops.type_i32;
        count = 2;
        break;
    /* Which thread of a compute shader this is: one of three numbers by its place, or all
     * in one */
    case EMIT_FN_THREAD_ID:
    case EMIT_FN_GROUP_ID:
    case EMIT_FN_THREAD_ID_IN_GROUP:
        parameters[1] = ctx->ops.type_i32;
        result = ctx->ops.type_i32;
        count = 2;
        break;
    case EMIT_FN_DOMAIN_LOCATION:
        parameters[1] = ctx->ops.type_i8;
        result = ctx->ops.type_float;
        count = 2;
        break;
    case EMIT_FN_FLATTENED_THREAD_ID:
    case EMIT_FN_SAMPLE_INDEX:
    case EMIT_FN_COVERAGE:
    case EMIT_FN_GEOMETRY_INSTANCE:
    case EMIT_FN_PRIMITIVE_ID:
    case EMIT_FN_POINT_ID:
        result = ctx->ops.type_i32;
        count = 1;
        break;
    /* What looks at the lanes the shader is run in beside this one: not the same for every
     * call with the same operands, so only said not to unwind */
    case EMIT_FN_LANE_INDEX:
        result = ctx->ops.type_i32;
        count = 1;
        attributes = DXIL_FUNCTION_NOUNWIND;
        break;
    case EMIT_FN_READ_LANE_FIRST:
        parameters[1] = ctx->ops.type_i32;
        result = ctx->ops.type_i32;
        count = 2;
        attributes = DXIL_FUNCTION_NOUNWIND;
        break;
    case EMIT_FN_READ_LANE_AT:
    case EMIT_FN_QUAD_READ_LANE_AT:
        parameters[1] = ctx->ops.type_i32;
        parameters[2] = ctx->ops.type_i32;
        result = ctx->ops.type_i32;
        count = 3;
        attributes = DXIL_FUNCTION_NOUNWIND;
        break;
    case EMIT_FN_TWO_OUTS_I32: {
        /* Two results at once: a product's two halves */
        dxil_type_t members[2];
        members[0] = ctx->ops.type_i32;
        members[1] = ctx->ops.type_i32;
        parameters[1] = ctx->ops.type_i32;
        parameters[2] = ctx->ops.type_i32;
        result = dxil_type_struct(ctx->module, "dx.types.twoi32", members, 2);
        count = 3;
        break;
    }
    case EMIT_FN_UNARY_I32:
    case EMIT_FN_UNARY_BITS:
        parameters[1] = ctx->ops.type_i32;
        result = ctx->ops.type_i32;
        count = 2;
        break;
    case EMIT_FN_QUATERNARY_I32:
        parameters[1] = ctx->ops.type_i32;
        parameters[2] = ctx->ops.type_i32;
        parameters[3] = ctx->ops.type_i32;
        parameters[4] = ctx->ops.type_i32;
        result = ctx->ops.type_i32;
        count = 5;
        break;
    case EMIT_FN_BARRIER:
        parameters[1] = ctx->ops.type_i32;
        result = ctx->ops.type_void;
        count = 2;
        attributes = DXIL_FUNCTION_NOUNWIND | DXIL_FUNCTION_NODUPLICATE;
        break;
    case EMIT_FN_BALLOT: {
        dxil_type_t members[4];
        members[0] = members[1] = members[2] = members[3] = ctx->ops.type_i32;
        parameters[1] = ctx->type_i1;
        result = dxil_type_struct(ctx->module, "dx.types.fouri32", members, 4);
        count = 2;
        attributes = DXIL_FUNCTION_NOUNWIND;
        break;
    }
    case EMIT_FN_ANY_TRUE:
        parameters[1] = ctx->type_i1;
        result = ctx->type_i1;
        count = 2;
        attributes = DXIL_FUNCTION_NOUNWIND;
        break;
    case EMIT_FN_UNARY_F64:
    case EMIT_FN_BINARY_F64:
    case EMIT_FN_TERTIARY_F64:
        parameters[1] = ctx->type_double;
        parameters[2] = ctx->type_double;
        parameters[3] = ctx->type_double;
        result = ctx->type_double;
        count = which == EMIT_FN_UNARY_F64 ? 2 : which == EMIT_FN_BINARY_F64 ? 3 : 4;
        break;
    case EMIT_FN_MAKE_DOUBLE:
        parameters[1] = ctx->ops.type_i32;
        parameters[2] = ctx->ops.type_i32;
        result = ctx->type_double;
        count = 3;
        break;
    case EMIT_FN_SPLIT_DOUBLE: {
        dxil_type_t members[2];
        members[0] = members[1] = ctx->ops.type_i32;
        parameters[1] = ctx->type_double;
        result = dxil_type_struct(ctx->module, "dx.types.splitdouble", members, 2);
        count = 2;
        break;
    }
    default:
        parameters[1] = ctx->type_i1;
        result = ctx->ops.type_void;
        count = 2;
        attributes = DXIL_FUNCTION_NOUNWIND;
        break;
    }
    ctx->functions[which] = dxil_function(
        ctx->module, names[which], dxil_type_function(ctx->module, result, parameters, count), 0);
    dxil_function_attributes(ctx->module, ctx->functions[which], attributes);
    return ctx->functions[which];
}

/* A dx.op call of one or two operands after the operation's number */
static dxil_value_t emit_op(emit_context_t* ctx, enum emit_function which, unsigned op,
                            dxil_value_t a, dxil_value_t b) {
    dxil_value_t arguments[3];
    arguments[0] = dxil_const_int(ctx->module, ctx->ops.type_i32, op);
    arguments[1] = a;
    arguments[2] = b;
    return dxil_inst_call(ctx->module, emit_function(ctx, which), arguments,
                          b == DXIL_NONE ? 2 : 3);
}

/* And of three */
static dxil_value_t emit_op3(emit_context_t* ctx, enum emit_function which, unsigned op,
                             dxil_value_t a, dxil_value_t b, dxil_value_t c) {
    dxil_value_t arguments[4];
    arguments[0] = dxil_const_int(ctx->module, ctx->ops.type_i32, op);
    arguments[1] = a;
    arguments[2] = b;
    arguments[3] = c;
    return dxil_inst_call(ctx->module, emit_function(ctx, which), arguments, 4);
}

static dxil_value_t emit_i32(emit_context_t* ctx, uint32_t value) {
    return dxil_const_int(ctx->module, ctx->ops.type_i32, value);
}

static dxil_value_t emit_f32(emit_context_t* ctx, uint32_t bits) {
    return dxil_const_float(ctx->module, ctx->ops.type_float, bits);
}

/* @a and a constant */
static dxil_value_t emit_with(emit_context_t* ctx, enum dxil_binop op, dxil_value_t a,
                              uint32_t constant) {
    return dxil_inst_binop(ctx->module, op, a, emit_i32(ctx, constant));
}

/* The two words of a 64-bit integer, the lower first */
static void emit_words(emit_context_t* ctx, dxil_value_t value, dxil_value_t* words) {
    dxil_module_t* const m = ctx->module;
    words[0] = dxil_inst_cast(m, DXIL_TRUNC, value, ctx->ops.type_i32);
    words[1] = dxil_inst_cast(
        m, DXIL_TRUNC,
        dxil_inst_binop(m, DXIL_LSHR, value, dxil_const_int(m, ctx->type_i64, 32)),
        ctx->ops.type_i32);
}

static dxil_value_t emit_from_words(emit_context_t* ctx, dxil_value_t low, dxil_value_t high) {
    dxil_module_t* const m = ctx->module;
    return dxil_inst_binop(
        m, DXIL_OR, dxil_inst_cast(m, DXIL_ZEXT, low, ctx->type_i64),
        dxil_inst_binop(m, DXIL_SHL, dxil_inst_cast(m, DXIL_ZEXT, high, ctx->type_i64),
                        dxil_const_int(m, ctx->type_i64, 32)));
}

/* The place of a word's lowest set bit, or its highest (one that differs from the sign's, if
 * @op is the signed one), counted from the lowest; all ones if it has none */
static dxil_value_t emit_find_bit(emit_context_t* ctx, unsigned op, dxil_value_t word) {
    const dxil_value_t none = emit_i32(ctx, 0xffffffffu);
    const dxil_value_t at = emit_op(ctx, EMIT_FN_UNARY_BITS, op, word, DXIL_NONE);
    if (op == OP_FIRST_BIT_LOW) {
        return at;
    }
    /* These two count from the highest */
    return dxil_inst_select(ctx->module, dxil_inst_compare(ctx->module, DXIL_ICMP_EQ, at, none),
                            none, dxil_inst_binop(ctx->module, DXIL_SUB, emit_i32(ctx, 31), at));
}

/* Two to the power of a whole number from -126 to 127 */
static dxil_value_t emit_power_of_two(emit_context_t* ctx, dxil_value_t power) {
    return dxil_inst_cast(
        ctx->module, DXIL_BITCAST,
        emit_with(ctx, DXIL_SHL, emit_with(ctx, DXIL_ADD, power, 127), 23), ctx->ops.type_float);
}

/* How a component is put in its field of a word */
enum emit_field {
    EMIT_FIELD_INTEGER, /* its bits as they are */
    EMIT_FIELD_UNORM,
    EMIT_FIELD_SNORM,
    EMIT_FIELD_HALF,
    EMIT_FIELD_SMALL_FLOAT /* a half float without its sign and lowest bits */
};

typedef struct emit_layout {
    enum emit_field field;
    unsigned count;
    uint8_t bits[4]; /* from the lowest up */
} emit_layout_t;

/* The formats packed into one word; 0 if @opcode is not one of them */
static int emit_pack_layout(unsigned opcode, emit_layout_t* layout) {
    static const uint8_t bits_of[4][4] = {
        {16, 16, 0, 0}, {8, 8, 8, 8}, {10, 10, 10, 2}, {11, 11, 10, 0}};
    unsigned which;
    switch (opcode) {
    case DXIL_IR_OP_PackUnorm2x16:
    case DXIL_IR_OP_PackSnorm2x16:
    case DXIL_IR_OP_PackUint2x16:
    case DXIL_IR_OP_PackSint2x16:
    case DXIL_IR_OP_PackHalf2x16:
        which = 0;
        break;
    case DXIL_IR_OP_PackUnorm4x8:
    case DXIL_IR_OP_PackSnorm4x8:
    case DXIL_IR_OP_PackUint4x8:
    case DXIL_IR_OP_PackSint4x8:
        which = 1;
        break;
    case DXIL_IR_OP_PackUnorm2_10_10_10:
    case DXIL_IR_OP_PackSnorm2_10_10_10:
    case DXIL_IR_OP_PackUint2_10_10_10:
    case DXIL_IR_OP_PackSint2_10_10_10:
    case DXIL_IR_OP_UnpackUnorm2_10_10_10:
    case DXIL_IR_OP_UnpackSnorm2_10_10_10:
    case DXIL_IR_OP_UnpackUint2_10_10_10:
    case DXIL_IR_OP_UnpackSint2_10_10_10:
        which = 2;
        break;
    case DXIL_IR_OP_PackUfloat10_11_11:
    case DXIL_IR_OP_UnpackUfloat10_11_11:
        which = 3;
        break;
    default:
        return 0;
    }
    memcpy(layout->bits, bits_of[which], sizeof(layout->bits));
    layout->count = which == 0 ? 2u : which == 3 ? 3u : 4u;
    switch (opcode) {
    case DXIL_IR_OP_PackUnorm2x16:
    case DXIL_IR_OP_PackUnorm4x8:
    case DXIL_IR_OP_PackUnorm2_10_10_10:
    case DXIL_IR_OP_UnpackUnorm2_10_10_10:
        layout->field = EMIT_FIELD_UNORM;
        break;
    case DXIL_IR_OP_PackSnorm2x16:
    case DXIL_IR_OP_PackSnorm4x8:
    case DXIL_IR_OP_PackSnorm2_10_10_10:
    case DXIL_IR_OP_UnpackSnorm2_10_10_10:
        layout->field = EMIT_FIELD_SNORM;
        break;
    case DXIL_IR_OP_PackHalf2x16:
        layout->field = EMIT_FIELD_HALF;
        break;
    case DXIL_IR_OP_PackUfloat10_11_11:
    case DXIL_IR_OP_UnpackUfloat10_11_11:
        layout->field = EMIT_FIELD_SMALL_FLOAT;
        break;
    default:
        layout->field = EMIT_FIELD_INTEGER;
        break;
    }
    return 1;
}

/* The largest value of a normalized field, as a float */
static dxil_value_t emit_largest(emit_context_t* ctx, enum emit_field field, unsigned bits) {
    /* All its bits set (but the sign): 1 to 16 of them, exact in a float */
    const unsigned ones = field == EMIT_FIELD_SNORM ? bits - 1u : bits;
    const uint32_t mantissa = ((1u << ones) - 1u) << (24u - ones);
    return emit_f32(ctx, (127u + ones - 1u) << 23 | (mantissa & 0x7fffffu));
}

static dxil_value_t emit_pack(emit_context_t* ctx, const emit_layout_t* layout,
                              const dxil_ir_value_t* vector) {
    dxil_module_t* const m = ctx->module;
    dxil_value_t word = DXIL_NONE;
    unsigned at = 0;
    unsigned i;
    for (i = 0; i < layout->count; i++) {
        const unsigned bits = layout->bits[i];
        const int is_last = i + 1u == layout->count;
        dxil_value_t part = emit_operand(ctx, vector, i);
        int has_more = 0; /* bits above the field's */
        if (part == DXIL_NONE) {
            return DXIL_NONE;
        }
        switch (layout->field) {
        case EMIT_FIELD_UNORM:
            part = emit_op(ctx, EMIT_FN_UNARY_F32, OP_SATURATE, part, DXIL_NONE);
            part = dxil_inst_binop(m, DXIL_MUL, part, emit_largest(ctx, layout->field, bits));
            part = emit_op(ctx, EMIT_FN_UNARY_F32, OP_ROUND_NE, part, DXIL_NONE);
            part = dxil_inst_cast(m, DXIL_FPTOUI, part, ctx->ops.type_i32);
            break;
        case EMIT_FIELD_SNORM:
            part = emit_op(ctx, EMIT_FN_BINARY_F32, OP_FMAX, part, emit_f32(ctx, 0xbf800000u));
            part = emit_op(ctx, EMIT_FN_BINARY_F32, OP_FMIN, part, emit_f32(ctx, 0x3f800000u));
            part = dxil_inst_binop(m, DXIL_MUL, part, emit_largest(ctx, layout->field, bits));
            part = emit_op(ctx, EMIT_FN_UNARY_F32, OP_ROUND_NE, part, DXIL_NONE);
            part = dxil_inst_cast(m, DXIL_FPTOSI, part, ctx->ops.type_i32);
            has_more = 1;
            break;
        case EMIT_FIELD_HALF:
            part = emit_op(ctx, EMIT_FN_F32_TO_F16, OP_F32_TO_F16, part, DXIL_NONE);
            break;
        case EMIT_FIELD_SMALL_FLOAT:
            /* Nothing below zero; then a half float's exponent and the top of its mantissa */
            part = emit_op(ctx, EMIT_FN_BINARY_F32, OP_FMAX, part, emit_f32(ctx, 0));
            part = emit_op(ctx, EMIT_FN_F32_TO_F16, OP_F32_TO_F16, part, DXIL_NONE);
            part = emit_with(ctx, DXIL_LSHR, part, 15u - bits);
            break;
        default:
            part = dxil_inst_cast(m, DXIL_BITCAST, part, ctx->ops.type_i32);
            has_more = 1;
            break;
        }
        if (has_more && !is_last) {
            /* The last one's go off the top of the word by themselves */
            part = emit_with(ctx, DXIL_AND, part, (1u << bits) - 1u);
        }
        if (at != 0) {
            part = emit_with(ctx, DXIL_SHL, part, at);
        }
        word = word == DXIL_NONE ? part : dxil_inst_binop(m, DXIL_OR, word, part);
        at += bits;
    }
    return word;
}

/* And apart again, into @out */
static int emit_unpack(emit_context_t* ctx, const emit_layout_t* layout, int is_signed,
                       dxil_value_t word, dxil_value_t* out) {
    dxil_module_t* const m = ctx->module;
    unsigned at = 0;
    unsigned i;
    for (i = 0; i < layout->count; i++) {
        const unsigned bits = layout->bits[i];
        dxil_value_t part = word;
        if (is_signed) {
            /* To the top of the word, then down again with its sign */
            if (at + bits != 32) {
                part = emit_with(ctx, DXIL_SHL, part, 32u - bits - at);
            }
            part = emit_with(ctx, DXIL_ASHR, part, 32u - bits);
        } else {
            if (at != 0) {
                part = emit_with(ctx, DXIL_LSHR, part, at);
            }
            if (at + bits != 32) {
                part = emit_with(ctx, DXIL_AND, part, (1u << bits) - 1u);
            }
        }
        switch (layout->field) {
        case EMIT_FIELD_UNORM:
        case EMIT_FIELD_SNORM:
            part = dxil_inst_cast(m, is_signed ? DXIL_SITOFP : DXIL_UITOFP, part,
                                  ctx->ops.type_float);
            part = dxil_inst_binop(m, DXIL_SDIV, part, emit_largest(ctx, layout->field, bits));
            if (is_signed) {
                /* The most negative value is -1 too */
                part =
                    emit_op(ctx, EMIT_FN_BINARY_F32, OP_FMAX, part, emit_f32(ctx, 0xbf800000u));
            }
            break;
        case EMIT_FIELD_SMALL_FLOAT:
            /* The missing bits put back as zeroes, it is a half float */
            part = emit_op(ctx, EMIT_FN_F16_TO_F32, OP_F16_TO_F32,
                           emit_with(ctx, DXIL_SHL, part, 15u - bits), DXIL_NONE);
            break;
        default:
            part = dxil_inst_cast(m, DXIL_BITCAST, part, ctx->ops.type_float);
            break;
        }
        out[i] = part;
        at += bits;
    }
    return dxil_module_ok(m);
}

static int emit_is_shared(unsigned opcode) {
    return opcode >= DXIL_IR_OP_LoadSharedU16 && opcode <= DXIL_IR_OP_SharedAtomicCmpSwap64;
}

static int emit_uses_shared(const dxil_ir_program_t* program) {
    uint32_t i;
    for (i = 0; i < program->inst_count; i++) {
        if (emit_is_shared(program->insts[i].opcode)) {
            return 1;
        }
    }
    return 0;
}

/* A half of a word put in its place among the other half's bits, which stay whoever else
 * changes them meanwhile: @clear is what is kept, then @set is put in */
static void emit_shared_bits(emit_context_t* ctx, dxil_value_t pointer, dxil_value_t keep,
                             dxil_value_t set) {
    dxil_inst_atomic(ctx->module, DXIL_RMW_AND, pointer, keep);
    dxil_inst_atomic(ctx->module, DXIL_RMW_OR, pointer, set);
}

/* The memory a compute shader's group shares: (the place in bytes, a value, what to look for).
 * It is 32-bit words here, whatever the program reads them as. */
static int emit_shared(emit_context_t* ctx, uint32_t index) {
    const dxil_ir_inst_t* const inst = &ctx->program->insts[index];
    const dxil_ir_value_t* const args = ctx->program->args + inst->first_arg;
    dxil_module_t* const m = ctx->module;
    dxil_value_t* const out = ctx->values + (size_t)index * 4;
    dxil_value_t place;
    dxil_value_t pointer;
    dxil_value_t word;
    dxil_value_t value = DXIL_NONE;
    dxil_value_t bit;
    enum dxil_atomic_rmw op;
    if (ctx->shared == DXIL_NONE || inst->arg_count < 1) {
        return emit_refuse(ctx, index);
    }
    place = emit_operand(ctx, &args[0], 0);
    if (inst->arg_count > 1) {
        value = emit_operand(ctx, &args[1], 0);
    }
    if (place == DXIL_NONE || (inst->arg_count > 1 && value == DXIL_NONE)) {
        return emit_refuse(ctx, index);
    }
    word = emit_with(ctx, DXIL_LSHR, place, 2);
    if (inst->opcode == DXIL_IR_OP_LoadSharedU64 || inst->opcode == DXIL_IR_OP_WriteSharedU64) {
        /* The place's low three bits do not count: the lower word is an even one */
        dxil_value_t words[2];
        dxil_value_t upper;
        word = emit_with(ctx, DXIL_AND, word, 0xfffffffeu);
        pointer = dxil_inst_element(m, ctx->shared, word);
        upper = dxil_inst_element(m, ctx->shared, emit_with(ctx, DXIL_OR, word, 1));
        if (inst->opcode == DXIL_IR_OP_LoadSharedU64) {
            words[0] = dxil_inst_load(m, pointer);
            words[1] = dxil_inst_load(m, upper);
            out[0] = emit_from_words(ctx, words[0], words[1]);
        } else {
            emit_words(ctx, value, words);
            dxil_inst_store(m, pointer, words[0]);
            dxil_inst_store(m, upper, words[1]);
        }
        return dxil_module_ok(m) || emit_refuse(ctx, index);
    }
    pointer = dxil_inst_element(m, ctx->shared, word);
    switch (inst->opcode) {
    case DXIL_IR_OP_LoadSharedU32:
        out[0] = dxil_inst_load(m, pointer);
        return out[0] != DXIL_NONE || emit_refuse(ctx, index);
    case DXIL_IR_OP_WriteSharedU32:
        dxil_inst_store(m, pointer, value);
        return dxil_module_ok(m) || emit_refuse(ctx, index);
    case DXIL_IR_OP_LoadSharedU16:
    case DXIL_IR_OP_WriteSharedU16:
        /* How many bits into the word: 0 or 16 */
        bit = emit_with(ctx, DXIL_SHL, emit_with(ctx, DXIL_AND, place, 2), 3);
        if (inst->opcode == DXIL_IR_OP_LoadSharedU16) {
            out[0] = emit_with(
                ctx, DXIL_AND, dxil_inst_binop(m, DXIL_LSHR, dxil_inst_load(m, pointer), bit),
                0xffffu);
            return out[0] != DXIL_NONE || emit_refuse(ctx, index);
        }
        emit_shared_bits(ctx, pointer,
                         dxil_inst_binop(m, DXIL_LSHR, emit_i32(ctx, 0xffff0000u), bit),
                         dxil_inst_binop(m, DXIL_SHL, value, bit));
        return dxil_module_ok(m) || emit_refuse(ctx, index);
    case DXIL_IR_OP_SharedAtomicCmpSwap32: {
        /* (.., the value to put, the value to find) */
        const dxil_value_t find =
            inst->arg_count == 3 ? emit_operand(ctx, &args[2], 0) : DXIL_NONE;
        if (find == DXIL_NONE) {
            return emit_refuse(ctx, index);
        }
        out[0] = dxil_inst_atomic_compare(m, pointer, find, value);
        return out[0] != DXIL_NONE || emit_refuse(ctx, index);
    }
    case DXIL_IR_OP_SharedAtomicInc32:
        value = emit_i32(ctx, 1);
        op = DXIL_RMW_ADD;
        break;
    case DXIL_IR_OP_SharedAtomicDec32:
        value = emit_i32(ctx, 0xffffffffu);
        op = DXIL_RMW_ADD;
        break;
    case DXIL_IR_OP_SharedAtomicIAdd32:
        op = DXIL_RMW_ADD;
        break;
    case DXIL_IR_OP_SharedAtomicISub32:
        /* Turned round and added, as for buffers: the validator takes no other */
        value = dxil_inst_binop(m, DXIL_SUB, emit_i32(ctx, 0), value);
        op = DXIL_RMW_ADD;
        break;
    case DXIL_IR_OP_SharedAtomicSMin32:
        op = DXIL_RMW_SIGNED_MIN;
        break;
    case DXIL_IR_OP_SharedAtomicUMin32:
        op = DXIL_RMW_UNSIGNED_MIN;
        break;
    case DXIL_IR_OP_SharedAtomicSMax32:
        op = DXIL_RMW_SIGNED_MAX;
        break;
    case DXIL_IR_OP_SharedAtomicUMax32:
        op = DXIL_RMW_UNSIGNED_MAX;
        break;
    case DXIL_IR_OP_SharedAtomicAnd32:
        op = DXIL_RMW_AND;
        break;
    case DXIL_IR_OP_SharedAtomicOr32:
        op = DXIL_RMW_OR;
        break;
    case DXIL_IR_OP_SharedAtomicXor32:
        op = DXIL_RMW_XOR;
        break;
    default:
        return emit_refuse(ctx, index); /* 64 bits in one step */
    }
    out[0] = value == DXIL_NONE ? DXIL_NONE : dxil_inst_atomic(m, op, pointer, value);
    return out[0] != DXIL_NONE || emit_refuse(ctx, index);
}

/* The byte a 32-bit word of a buffer starts at, from its place counted in words */
static dxil_value_t emit_word_offset(emit_context_t* ctx, dxil_value_t word) {
    return dxil_inst_binop(ctx->module, DXIL_SHL, word,
                           dxil_const_int(ctx->module, ctx->ops.type_i32, 2));
}

/* The buffer an instruction names, if the program has it */
static int emit_buffer(const emit_context_t* ctx, const dxil_ir_value_t* value,
                       dxil_value_t* handle) {
    if (value->type != DXIL_IR_TYPE_U32 || value->payload >= EMIT_BUFFERS ||
        ctx->buffers[value->payload] == DXIL_NONE) {
        return 0;
    }
    *handle = ctx->buffers[value->payload];
    return 1;
}

/* The instructions that are one LLVM instruction of two operands; -1: not one of them */
static int emit_binop_of(unsigned opcode) {
    switch (opcode) {
    case DXIL_IR_OP_IAdd32:
    case DXIL_IR_OP_IAdd64:
    case DXIL_IR_OP_FPAdd32:
    case DXIL_IR_OP_FPAdd64:
        return DXIL_ADD;
    case DXIL_IR_OP_ISub32:
    case DXIL_IR_OP_ISub64:
    case DXIL_IR_OP_FPSub32:
        return DXIL_SUB;
    case DXIL_IR_OP_IMul32:
    case DXIL_IR_OP_IMul64:
    case DXIL_IR_OP_FPMul32:
    case DXIL_IR_OP_FPMul64:
        return DXIL_MUL;
    case DXIL_IR_OP_UDiv32:
        return DXIL_UDIV;
    case DXIL_IR_OP_SDiv32:
    case DXIL_IR_OP_FPDiv32:
    case DXIL_IR_OP_FPDiv64:
        return DXIL_SDIV;
    case DXIL_IR_OP_UMod32:
        return DXIL_UREM;
    case DXIL_IR_OP_ShiftLeftLogical32:
    case DXIL_IR_OP_ShiftLeftLogical64:
        return DXIL_SHL;
    case DXIL_IR_OP_ShiftRightLogical32:
    case DXIL_IR_OP_ShiftRightLogical64:
        return DXIL_LSHR;
    case DXIL_IR_OP_ShiftRightArithmetic32:
    case DXIL_IR_OP_ShiftRightArithmetic64:
        return DXIL_ASHR;
    case DXIL_IR_OP_BitwiseAnd32:
    case DXIL_IR_OP_BitwiseAnd64:
    case DXIL_IR_OP_LogicalAnd:
        return DXIL_AND;
    case DXIL_IR_OP_BitwiseOr32:
    case DXIL_IR_OP_BitwiseOr64:
    case DXIL_IR_OP_LogicalOr:
        return DXIL_OR;
    case DXIL_IR_OP_BitwiseXor32:
    case DXIL_IR_OP_BitwiseXor64:
    case DXIL_IR_OP_LogicalXor:
        return DXIL_XOR;
    default:
        return -1;
    }
}

/* The comparisons; 0: not one */
static unsigned emit_compare_of(unsigned opcode) {
    switch (opcode) {
    case DXIL_IR_OP_IEqual32:
    case DXIL_IR_OP_IEqual64:
        return DXIL_ICMP_EQ;
    case DXIL_IR_OP_INotEqual32:
    case DXIL_IR_OP_INotEqual64:
        return DXIL_ICMP_NE;
    case DXIL_IR_OP_SLessThan32:
    case DXIL_IR_OP_SLessThan64:
        return DXIL_ICMP_SLT;
    case DXIL_IR_OP_ULessThan32:
    case DXIL_IR_OP_ULessThan64:
        return DXIL_ICMP_ULT;
    case DXIL_IR_OP_SLessThanEqual32:
    case DXIL_IR_OP_SLessThanEqual64:
        return DXIL_ICMP_SLE;
    case DXIL_IR_OP_ULessThanEqual32:
    case DXIL_IR_OP_ULessThanEqual64:
        return DXIL_ICMP_ULE;
    case DXIL_IR_OP_SGreaterThan32:
    case DXIL_IR_OP_SGreaterThan64:
        return DXIL_ICMP_SGT;
    case DXIL_IR_OP_UGreaterThan32:
    case DXIL_IR_OP_UGreaterThan64:
        return DXIL_ICMP_UGT;
    case DXIL_IR_OP_SGreaterThanEqual32:
    case DXIL_IR_OP_SGreaterThanEqual64:
        return DXIL_ICMP_SGE;
    case DXIL_IR_OP_UGreaterThanEqual32:
    case DXIL_IR_OP_UGreaterThanEqual64:
        return DXIL_ICMP_UGE;
    case DXIL_IR_OP_FPOrdEqual32:
    case DXIL_IR_OP_FPOrdEqual64:
        return DXIL_FCMP_OEQ;
    case DXIL_IR_OP_FPUnordEqual32:
    case DXIL_IR_OP_FPUnordEqual64:
        return DXIL_FCMP_UEQ;
    case DXIL_IR_OP_FPOrdNotEqual32:
    case DXIL_IR_OP_FPOrdNotEqual64:
        return DXIL_FCMP_ONE;
    case DXIL_IR_OP_FPUnordNotEqual32:
    case DXIL_IR_OP_FPUnordNotEqual64:
        return DXIL_FCMP_UNE;
    case DXIL_IR_OP_FPOrdLessThan32:
    case DXIL_IR_OP_FPOrdLessThan64:
        return DXIL_FCMP_OLT;
    case DXIL_IR_OP_FPUnordLessThan32:
    case DXIL_IR_OP_FPUnordLessThan64:
        return DXIL_FCMP_ULT;
    case DXIL_IR_OP_FPOrdGreaterThan32:
    case DXIL_IR_OP_FPOrdGreaterThan64:
        return DXIL_FCMP_OGT;
    case DXIL_IR_OP_FPUnordGreaterThan32:
    case DXIL_IR_OP_FPUnordGreaterThan64:
        return DXIL_FCMP_UGT;
    case DXIL_IR_OP_FPOrdLessThanEqual32:
    case DXIL_IR_OP_FPOrdLessThanEqual64:
        return DXIL_FCMP_OLE;
    case DXIL_IR_OP_FPUnordLessThanEqual32:
    case DXIL_IR_OP_FPUnordLessThanEqual64:
        return DXIL_FCMP_ULE;
    case DXIL_IR_OP_FPOrdGreaterThanEqual32:
    case DXIL_IR_OP_FPOrdGreaterThanEqual64:
        return DXIL_FCMP_OGE;
    case DXIL_IR_OP_FPUnordGreaterThanEqual32:
    case DXIL_IR_OP_FPUnordGreaterThanEqual64:
        return DXIL_FCMP_UGE;
    default:
        return 0;
    }
}

/* The conversions that are one cast, by what they give; -1: not one. A conversion is named
 * for what it gives first and what it takes second. */
static int emit_cast_of(unsigned opcode) {
    switch (opcode) {
    case DXIL_IR_OP_ConvertS32F32:
    case DXIL_IR_OP_ConvertS32F64:
        return DXIL_FPTOSI;
    case DXIL_IR_OP_ConvertU32F32:
        return DXIL_FPTOUI;
    case DXIL_IR_OP_ConvertF32S32:
    case DXIL_IR_OP_ConvertF64S32:
        return DXIL_SITOFP;
    case DXIL_IR_OP_ConvertF32U32:
    case DXIL_IR_OP_ConvertF64U32:
        return DXIL_UITOFP;
    case DXIL_IR_OP_ConvertF32F64:
        return DXIL_FPTRUNC;
    case DXIL_IR_OP_ConvertF64F32:
        return DXIL_FPEXT;
    case DXIL_IR_OP_ConvertU64U32:
        return DXIL_ZEXT;
    case DXIL_IR_OP_BitCastU32F32:
    case DXIL_IR_OP_BitCastF32U32:
        return DXIL_BITCAST;
    default:
        return -1;
    }
}

/* The float instructions that are one dx.op of one operand; 0: not one */
static unsigned emit_unary_of(unsigned opcode) {
    switch (opcode) {
    case DXIL_IR_OP_FPAbs32:
        return OP_FABS;
    case DXIL_IR_OP_FPSaturate32:
        return OP_SATURATE;
    case DXIL_IR_OP_FPCos:
        return OP_COS;
    case DXIL_IR_OP_FPSin:
        return OP_SIN;
    case DXIL_IR_OP_FPExp2:
        return OP_EXP;
    case DXIL_IR_OP_FPFract32:
        return OP_FRC;
    case DXIL_IR_OP_FPLog2:
        return OP_LOG;
    case DXIL_IR_OP_FPSqrt:
        return OP_SQRT;
    case DXIL_IR_OP_FPRecipSqrt32:
        return OP_RSQRT;
    case DXIL_IR_OP_FPRoundEven32:
        return OP_ROUND_NE;
    case DXIL_IR_OP_FPFloor32:
        return OP_ROUND_NI;
    case DXIL_IR_OP_FPCeil32:
        return OP_ROUND_PI;
    case DXIL_IR_OP_FPTrunc32:
        return OP_ROUND_Z;
    default:
        return 0;
    }
}

/* Reading and writing the stage's inputs and outputs */

static int emit_attribute(const emit_context_t* ctx, const dxil_ir_value_t* value,
                          unsigned* attribute) {
    (void)ctx;
    if (value->type != DXIL_IR_TYPE_ATTRIBUTE || value->payload >= EMIT_ATTRIBUTES) {
        return 0;
    }
    *attribute = (unsigned)value->payload;
    return 1;
}

static int emit_small(const dxil_ir_value_t* value, unsigned below, unsigned* number) {
    if (value->type != DXIL_IR_TYPE_U32 || value->payload >= below) {
        return 0;
    }
    *number = (unsigned)value->payload;
    return 1;
}

/* The six barycentric attributes: no perspective and smooth, each at the pixel's centre, at
 * the centroid and at the sample */
static int emit_barycentric(unsigned attribute) {
    return attribute >= DXIL_IR_ATTRIBUTE_BARY_COORD_NO_PERSP &&
           attribute < DXIL_IR_ATTRIBUTE_BARY_COORD_NO_PERSP + 6;
}

/* The operation that gives a compute shader's attribute; 0 if it is not one of them.
 * @function: which of the translator's functions, as a number. */
static int emit_thread_function(unsigned attribute, unsigned* function) {
    switch (attribute) {
    case DXIL_IR_ATTRIBUTE_GLOBAL_INVOCATION_ID:
        *function = EMIT_FN_THREAD_ID;
        return 1;
    case DXIL_IR_ATTRIBUTE_WORKGROUP_ID:
        *function = EMIT_FN_GROUP_ID;
        return 1;
    case DXIL_IR_ATTRIBUTE_LOCAL_INVOCATION_ID:
        *function = EMIT_FN_THREAD_ID_IN_GROUP;
        return 1;
    case DXIL_IR_ATTRIBUTE_LOCAL_INVOCATION_INDEX:
        *function = EMIT_FN_FLATTENED_THREAD_ID;
        return 1;
    default:
        return 0;
    }
}

/* What the program leaves of the position unwritten: nothing for x, y and z, one for w, so
 * that a vertex with only some of it said is still a point */
static void emit_position_fill(emit_context_t* ctx) {
    dxil_module_t* const m = ctx->module;
    const dxil_value_t zero = dxil_const_float(m, ctx->ops.type_float, 0);
    unsigned component;
    unsigned i;
    /* What the program may say on some of its ways only: a distance not said is nought. And what
     * the next stage reads that this one has not */
    for (i = 0; i < 2 * EMIT_DISTANCES; i++) {
        if (ctx->distance_out[i] != EMIT_NO_ELEMENT) {
            dxil_shader_store_output(m, &ctx->ops, DXIL_SIGNATURE_FLOAT32,
                                     ctx->distance_out[i] / 4u, 0, ctx->distance_out[i] % 4u, zero);
        }
    }
    for (i = 0; i < 32; i++) {
        for (component = 0; component < 4 && (ctx->program->extra_parameters >> i & 1u);
             component++) {
            dxil_shader_store_output(m, &ctx->ops, DXIL_SIGNATURE_FLOAT32,
                                     ctx->output_of[DXIL_IR_ATTRIBUTE_PARAM0 + i], 0, component,
                                     zero);
        }
    }
    if (ctx->program->position_changes != 0) {
        return; /* written with the others (emit_position_changed) */
    }
    for (component = 0; component < 4; component++) {
        if (ctx->position_missing & (1u << component)) {
            dxil_shader_store_output(m, &ctx->ops, DXIL_SIGNATURE_FLOAT32,
                                     ctx->output_of[DXIL_IR_ATTRIBUTE_POSITION0], 0, component,
                                     component == 3
                                         ? dxil_const_float(m, ctx->ops.type_float, 0x3f800000u)
                                         : zero);
        }
    }
}

/* The position as the rasterizer has it into its place in the draw's run (dxil_ir.h's
 * position_run). A vertex past the count goes to the spare place. */
static void emit_position_stored(emit_context_t* ctx) {
    dxil_module_t* const m = ctx->module;
    const dxil_type_t i32 = ctx->ops.type_i32;
    const dxil_value_t words = dxil_shader_raw_buffer_load(
        m, &ctx->ops, DXIL_SIGNATURE_UINT32, ctx->buffers[ctx->program->position_run],
        dxil_const_int(m, i32, 0), 3u);
    const dxil_value_t count = dxil_inst_extract(m, words, 1);
    dxil_value_t vertex = dxil_shader_load_input(
        m, &ctx->ops, DXIL_SIGNATURE_UINT32, ctx->input_of[DXIL_IR_ATTRIBUTE_VERTEX_ID], 0, 0);
    dxil_value_t place = dxil_shader_load_input(
        m, &ctx->ops, DXIL_SIGNATURE_UINT32, ctx->input_of[DXIL_IR_ATTRIBUTE_INSTANCE_ID], 0, 0);
    dxil_value_t is_inside;
    vertex = dxil_inst_binop(m, DXIL_SUB, vertex, dxil_inst_extract(m, words, 0));
    is_inside = dxil_inst_compare(m, DXIL_ICMP_ULT, vertex, count);
    place = dxil_inst_binop(m, DXIL_MUL, place, count);
    place = dxil_inst_binop(m, DXIL_ADD, place, vertex);
    place = dxil_inst_binop(m, DXIL_ADD, place, dxil_const_int(m, i32, 1));
    place = dxil_inst_select(m, is_inside, place, dxil_const_int(m, i32, 0));
    place = dxil_inst_binop(m, DXIL_SHL, place, dxil_const_int(m, i32, 4));
    dxil_shader_raw_buffer_store(m, &ctx->ops, DXIL_SIGNATURE_FLOAT32, ctx->position_run, place,
                                 ctx->position, 0xfu);
}

/* The position written as the rasterizer is to have it, once the program has set the whole of
 * it: each change takes more than one of its components, and an output cannot be read back */
static int emit_position_changed(emit_context_t* ctx) {
    dxil_module_t* const m = ctx->module;
    const unsigned changes = ctx->program->position_changes;
    dxil_value_t* const position = ctx->position;
    unsigned component;
    for (component = 0; component < 4; component++) {
        if (ctx->position_missing & (1u << component)) {
            position[component] = dxil_const_float(m, ctx->ops.type_float,
                                                   component == 3 ? 0x3f800000u : 0u);
        }
    }
    if (changes & DXIL_IR_POSITION_DEPTH_FROM_MINUS_W) {
        position[2] = dxil_inst_binop(m, DXIL_MUL,
                                      dxil_inst_binop(m, DXIL_ADD, position[2], position[3]),
                                      dxil_const_float(m, ctx->ops.type_float, 0x3f000000u));
    }
    if (changes & DXIL_IR_POSITION_WINDOW) {
        const dxil_value_t words = dxil_shader_raw_buffer_load(
            m, &ctx->ops, DXIL_SIGNATURE_FLOAT32, ctx->buffers[ctx->program->position_buffer],
            dxil_const_int(m, ctx->ops.type_i32, 0), 0xfu);
        for (component = 0; component < 2; component++) {
            const dxil_value_t scaled = dxil_inst_binop(m, DXIL_MUL, position[component],
                                                        dxil_inst_extract(m, words, component * 2));
            const dxil_value_t moved = dxil_inst_binop(
                m, DXIL_MUL, position[3], dxil_inst_extract(m, words, component * 2 + 1));
            position[component] = dxil_inst_binop(m, DXIL_ADD, scaled, moved);
        }
    }
    if (changes & DXIL_IR_POSITION_TURN_Y) {
        position[1] = dxil_inst_binop(
            m, DXIL_SUB, dxil_const_float(m, ctx->ops.type_float, 0x80000000u), position[1]);
    }
    for (component = 0; component < 4; component++) {
        dxil_shader_store_output(m, &ctx->ops, DXIL_SIGNATURE_FLOAT32,
                                 ctx->output_of[DXIL_IR_ATTRIBUTE_POSITION0], 0, component,
                                 position[component]);
    }
    if (changes & DXIL_IR_POSITION_STORED) {
        emit_position_stored(ctx);
    }
    ctx->position_set = 0;
    return dxil_module_ok(m);
}

/* The number of the lane this run of the shader is */
static dxil_value_t emit_lane_index(emit_context_t* ctx) {
    dxil_value_t operation = dxil_const_int(ctx->module, ctx->ops.type_i32, OP_LANE_INDEX);
    return dxil_inst_call(ctx->module, emit_function(ctx, EMIT_FN_LANE_INDEX), &operation, 1);
}

/* Which of the parameters that the stage before writes a pixel shader's parameter is */
static unsigned emit_input_parameter(const emit_context_t* ctx, unsigned attribute) {
    const unsigned parameter =
        ctx->program->input_parameters[attribute - DXIL_IR_ATTRIBUTE_PARAM0];
    return parameter != 0 ? parameter - 1u : attribute - DXIL_IR_ATTRIBUTE_PARAM0;
}

/* The first of a pixel shader's parameters that is the same one of the stage before's as
 * @attribute, and read: one element stands for all of them */
static unsigned emit_input_first(const emit_context_t* ctx, unsigned attribute) {
    const unsigned parameter = emit_input_parameter(ctx, attribute);
    unsigned other;
    for (other = DXIL_IR_ATTRIBUTE_PARAM0; other < attribute; other++) {
        if (ctx->input_used[other] != 0 && emit_input_parameter(ctx, other) == parameter) {
            return other;
        }
    }
    return attribute;
}

/* How a pixel shader's parameter comes to it: DXIL_INTERPOLATION_* or DXIL_IR_INPUT_PER_VERTEX.
 * Where several are one of the stage before's, as the first of them does. */
static unsigned emit_input_way(const emit_context_t* ctx, unsigned attribute) {
    const unsigned way = ctx->program->input_ways[emit_input_first(ctx, attribute) -
                                                  DXIL_IR_ATTRIBUTE_PARAM0];
    return way != 0          ? way
           : ctx->per_vertex ? DXIL_IR_INPUT_PER_VERTEX
                             : (unsigned)DXIL_INTERPOLATION_LINEAR;
}

/* A signature element for attribute @attribute, read (@output 0) or written: what it is
 * called, what it holds and the register it is in. Returns 0 for an attribute this stage does
 * not have that way yet.
 *
 * The registers are the same in the stage that writes and the stage that reads: the position
 * in 0, parameter n in n + 1, target n in n. (A vertex shader's inputs are numbered apart, by
 * emit_signatures.) Which parameter a pixel shader's is, the game says: input_parameters. */
static int emit_element(const emit_context_t* ctx, unsigned attribute, int output,
                        dxil_signature_element_t* element) {
    const enum dxil_shader_kind stage = ctx->program->stage;
    memset(element, 0, sizeof(*element));
    element->type = DXIL_SIGNATURE_FLOAT32;
    element->columns = 4;
    if (attribute >= DXIL_IR_ATTRIBUTE_PARAM0 && attribute < DXIL_IR_ATTRIBUTE_PARAM0 + 32 &&
        (stage != DXIL_SHADER_PIXEL || !output)) {
        const unsigned parameter = stage == DXIL_SHADER_PIXEL
                                       ? emit_input_parameter(ctx, attribute)
                                       : attribute - DXIL_IR_ATTRIBUTE_PARAM0;
        element->name = "TEXCOORD";
        element->index = parameter;
        element->semantic = DXIL_SEMANTIC_ARBITRARY;
        element->row = (uint8_t)(parameter + 1);
        /* Between stages it is interpolated, unless the pixel shader does that itself; a
         * vertex's own inputs are not */
        if (stage == DXIL_SHADER_PIXEL || stage == DXIL_SHADER_HULL ||
            stage == DXIL_SHADER_DOMAIN || output) {
            element->interpolation = DXIL_INTERPOLATION_LINEAR;
            if (stage == DXIL_SHADER_PIXEL) {
                const unsigned way = emit_input_way(ctx, attribute);
                element->interpolation =
                    (uint8_t)(way == DXIL_IR_INPUT_PER_VERTEX ? DXIL_INTERPOLATION_CONSTANT : way);
            }
        }
        return element->row < 32;
    }
    if ((attribute == DXIL_IR_ATTRIBUTE_RENDER_TARGET_INDEX ||
         attribute == DXIL_IR_ATTRIBUTE_VIEWPORT_INDEX) &&
        (stage == DXIL_SHADER_GEOMETRY || (stage == DXIL_SHADER_PIXEL && !output) ||
         ((stage == DXIL_SHADER_VERTEX || stage == DXIL_SHADER_DOMAIN) && output))) {
        /* The layer the triangle is drawn to, and the viewport: written by a vertex or
         * geometry shader, read by a pixel shader (and by the geometry shader that is put
         * between the two, dxil_rect.h). The same register in all, the last, so that they meet
         * whatever else each has. Whether Direct3D gives a pixel shader this when no stage
         * before writes it is to be seen on Windows. */
        const int layer = attribute == DXIL_IR_ATTRIBUTE_RENDER_TARGET_INDEX;
        element->row = EMIT_LAYER_ROW;
        element->first_column = (uint8_t)!layer;
        element->name = layer ? "SV_RenderTargetArrayIndex" : "SV_ViewportArrayIndex";
        element->semantic = (uint8_t)(layer ? DXIL_SEMANTIC_RENDER_TARGET_ARRAY_INDEX
                                            : DXIL_SEMANTIC_VIEWPORT_ARRAY_INDEX);
        element->type = DXIL_SIGNATURE_UINT32;
        element->interpolation = DXIL_INTERPOLATION_CONSTANT;
        element->columns = 1;
        return 1;
    }
    if (stage == DXIL_SHADER_PIXEL && !output && attribute == DXIL_IR_ATTRIBUTE_IS_FRONT_FACE) {
        /* Made for the pixel shader alone: its register is the one after those it shares
         * with the stage before (emit_signatures) */
        element->name = "SV_IsFrontFace";
        element->semantic = DXIL_SEMANTIC_IS_FRONT_FACE;
        element->type = DXIL_SIGNATURE_UINT32;
        element->interpolation = DXIL_INTERPOLATION_CONSTANT;
        element->columns = 1;
        return 1;
    }
    if (stage == DXIL_SHADER_PIXEL && !output && emit_barycentric(attribute)) {
        /* The three weights, the first the first vertex's; the program's two are the second
         * and third. */
        static const uint8_t interpolations[6] = {
            DXIL_INTERPOLATION_LINEAR_NOPERSPECTIVE,
            DXIL_INTERPOLATION_LINEAR_NOPERSPECTIVE_CENTROID,
            DXIL_INTERPOLATION_LINEAR_NOPERSPECTIVE_SAMPLE,
            DXIL_INTERPOLATION_LINEAR,
            DXIL_INTERPOLATION_LINEAR_CENTROID,
            DXIL_INTERPOLATION_LINEAR_SAMPLE};
        /* It is in no register; a shader can have two of them, numbered by emit_signatures */
        element->name = "SV_Barycentrics";
        element->semantic = DXIL_SEMANTIC_BARYCENTRICS;
        element->interpolation =
            interpolations[attribute - DXIL_IR_ATTRIBUTE_BARY_COORD_NO_PERSP];
        element->columns = 3;
        element->no_register = 1;
        return 1;
    }
    if (((stage == DXIL_SHADER_VERTEX || stage == DXIL_SHADER_DOMAIN) && output &&
         attribute == DXIL_IR_ATTRIBUTE_POSITION0) ||
        (stage == DXIL_SHADER_GEOMETRY && attribute == DXIL_IR_ATTRIBUTE_POSITION0)) {
        /* A geometry shader reads each vertex's and writes its own */
        element->name = "SV_Position";
        element->semantic = DXIL_SEMANTIC_POSITION;
        element->interpolation = DXIL_INTERPOLATION_LINEAR_NOPERSPECTIVE;
        return 1;
    }
    if (stage == DXIL_SHADER_PIXEL && !output && attribute == DXIL_IR_ATTRIBUTE_FRAG_COORD) {
        element->name = "SV_Position";
        element->semantic = DXIL_SEMANTIC_POSITION;
        element->interpolation = DXIL_INTERPOLATION_LINEAR_NOPERSPECTIVE;
        return 1;
    }
    if (stage == DXIL_SHADER_PIXEL && output && attribute < DXIL_IR_ATTRIBUTE_RENDER_TARGET0 + 8) {
        element->name = "SV_Target";
        element->index = attribute;
        element->semantic = DXIL_SEMANTIC_TARGET;
        element->row = (uint8_t)attribute;
        if ((ctx->program->target_types >> (attribute * 2u)) & 3u) {
            element->type = (uint8_t)((ctx->program->target_types >> (attribute * 2u)) & 3u);
        }
        return 1;
    }
    if (stage == DXIL_SHADER_PIXEL && output &&
        (attribute == DXIL_IR_ATTRIBUTE_DEPTH || attribute == DXIL_IR_ATTRIBUTE_STENCIL_REFERENCE ||
         attribute == DXIL_IR_ATTRIBUTE_SAMPLE_MASK)) {
        /* In no register: a pixel's depth, stencil value and samples */
        if (attribute == DXIL_IR_ATTRIBUTE_DEPTH) {
            element->name = "SV_Depth";
            element->semantic = DXIL_SEMANTIC_DEPTH;
        } else {
            const int stencil = attribute == DXIL_IR_ATTRIBUTE_STENCIL_REFERENCE;
            element->name = stencil ? "SV_StencilRef" : "SV_Coverage";
            element->semantic =
                (uint8_t)(stencil ? DXIL_SEMANTIC_STENCIL_REF : DXIL_SEMANTIC_COVERAGE);
            element->type = DXIL_SIGNATURE_UINT32;
        }
        element->columns = 1;
        element->no_register = 1;
        return 1;
    }
    if (!output && ((stage == DXIL_SHADER_PIXEL && attribute == DXIL_IR_ATTRIBUTE_SAMPLE_INDEX) ||
                    (stage == DXIL_SHADER_GEOMETRY && attribute == DXIL_IR_ATTRIBUTE_PRIMITIVE_ID))) {
        /* Read by an operation (emit_number_function), and named in the signature all the same */
        const int sample = stage == DXIL_SHADER_PIXEL;
        element->name = sample ? "SV_SampleIndex" : "SV_PrimitiveID";
        element->semantic = (uint8_t)(sample ? DXIL_SEMANTIC_SAMPLE_INDEX : DXIL_SEMANTIC_PRIMITIVE_ID);
        element->type = DXIL_SIGNATURE_UINT32;
        element->interpolation =
            (uint8_t)(sample ? DXIL_INTERPOLATION_CONSTANT : DXIL_INTERPOLATION_UNDEFINED);
        element->columns = 1;
        element->no_register = 1;
        return 1;
    }
    if (stage == DXIL_SHADER_VERTEX && !output &&
        (attribute == DXIL_IR_ATTRIBUTE_VERTEX_ID || attribute == DXIL_IR_ATTRIBUTE_INSTANCE_ID)) {
        const int vertex = attribute == DXIL_IR_ATTRIBUTE_VERTEX_ID;
        element->name = vertex ? "SV_VertexID" : "SV_InstanceID";
        element->semantic =
            (uint8_t)(vertex ? DXIL_SEMANTIC_VERTEX_ID : DXIL_SEMANTIC_INSTANCE_ID);
        element->type = DXIL_SIGNATURE_UINT32;
        element->columns = 1;
        return 1;
    }
    return 0;
}

/* The elements of the clip and cull distances of which the first eight bits and the last of
 * @used are, added to @elements at @count: they follow each other without gaps, in the two
 * registers Direct3D has for both kinds, whatever their numbers. The place of each into @places.
 * The new count, or 0 for more than the two registers hold. */
static unsigned emit_distances(uint32_t used, dxil_signature_element_t* elements, unsigned count,
                               uint8_t* places) {
    unsigned kinds[2];
    unsigned at = 0;
    unsigned i;
    kinds[0] = kinds[1] = 0;
    for (i = 0; i < 2 * EMIT_DISTANCES; i++) {
        const unsigned cull = i >= EMIT_DISTANCES;
        dxil_signature_element_t* element;
        if (!(used & (1u << i))) {
            continue;
        }
        if (at >= EMIT_DISTANCES || count >= DXIL_SIGNATURE_ELEMENTS_MAX) {
            return 0;
        }
        element = &elements[count];
        if (at % 4 != 0 && kinds[cull] != 0) {
            element--; /* the one begun */
        } else {
            memset(element, 0, sizeof(*element));
            element->name = cull ? "SV_CullDistance" : "SV_ClipDistance";
            element->index = kinds[cull]++;
            element->semantic =
                (uint8_t)(cull ? DXIL_SEMANTIC_CULL_DISTANCE : DXIL_SEMANTIC_CLIP_DISTANCE);
            element->type = DXIL_SIGNATURE_FLOAT32;
            element->interpolation = DXIL_INTERPOLATION_LINEAR;
            element->row = (uint8_t)(EMIT_DISTANCE_ROW + at / 4);
            element->first_column = (uint8_t)(at % 4);
            count++;
        }
        places[i] = (uint8_t)((element - elements) * 4 + element->columns);
        element->used |= (uint8_t)(1u << element->columns++);
        at++;
    }
    return count;
}

/* Whether no two of @count elements are in one place */
static int emit_places(const dxil_signature_element_t* elements, unsigned count) {
    uint32_t taken[4];
    unsigned i;
    memset(taken, 0, sizeof(taken));
    for (i = 0; i < count; i++) {
        const uint32_t columns = ((1u << elements[i].columns) - 1u) << elements[i].first_column;
        const uint32_t bits = columns << elements[i].row % 8 * 4;
        if (elements[i].no_register) {
            continue;
        }
        if (elements[i].row > 31 || (taken[elements[i].row / 8] & bits)) {
            return 0;
        }
        taken[elements[i].row / 8] |= bits;
    }
    return 1;
}

/* An instruction that changes memory in one step */
static int emit_is_atomic(uint32_t opcode) {
    return (opcode >= DXIL_IR_OP_BufferAtomicIAdd32 && opcode <= DXIL_IR_OP_BufferAtomicCmpSwap32) ||
           (opcode >= DXIL_IR_OP_ImageAtomicIAdd32 && opcode <= DXIL_IR_OP_ImageAtomicCmpSwap32);
}

/* What of an attribute's numbers an instruction names: eight for the distances */
static unsigned emit_attribute_size(unsigned attribute) {
    return attribute == DXIL_IR_ATTRIBUTE_CLIP_DISTANCE ||
                   attribute == DXIL_IR_ATTRIBUTE_CULL_DISTANCE
               ? EMIT_DISTANCES
               : 4;
}

/* Whether the parameter @attribute is, is among the bits of @parameters */
static int emit_is_parameter_of(unsigned attribute, uint32_t parameters) {
    return attribute >= DXIL_IR_ATTRIBUTE_PARAM0 && attribute < DXIL_IR_ATTRIBUTE_PARAM0 + 32 &&
           (parameters >> (attribute - DXIL_IR_ATTRIBUTE_PARAM0) & 1u);
}

/* The operation that gives an attribute that is one number and no element's, or EMIT_FN_COUNT */
static enum emit_function emit_number_function(enum dxil_shader_kind stage, unsigned attribute,
                                               unsigned* op) {
    if (stage == DXIL_SHADER_PIXEL) {
        switch (attribute) {
        case DXIL_IR_ATTRIBUTE_SAMPLE_INDEX:
            *op = OP_SAMPLE_INDEX;
            return EMIT_FN_SAMPLE_INDEX;
        case DXIL_IR_ATTRIBUTE_SAMPLE_MASK:
        case DXIL_IR_ATTRIBUTE_IS_HELPER:
            /* A pixel that is run for its neighbours' sake alone covers no sample */
            *op = OP_COVERAGE;
            return EMIT_FN_COVERAGE;
        default:
            break;
        }
    } else if (stage == DXIL_SHADER_GEOMETRY) {
        if (attribute == DXIL_IR_ATTRIBUTE_INVOCATION_ID) {
            *op = OP_GEOMETRY_INSTANCE;
            return EMIT_FN_GEOMETRY_INSTANCE;
        }
        if (attribute == DXIL_IR_ATTRIBUTE_PRIMITIVE_ID) {
            *op = OP_PRIMITIVE_ID;
            return EMIT_FN_PRIMITIVE_ID;
        }
    } else if ((stage == DXIL_SHADER_HULL || stage == DXIL_SHADER_DOMAIN) &&
               attribute == DXIL_IR_ATTRIBUTE_PRIMITIVE_ID) {
        *op = OP_PRIMITIVE_ID;
        return EMIT_FN_PRIMITIVE_ID;
    }
    return EMIT_FN_COUNT;
}

/* An attribute only a hull or a domain shader reads, and by an operation */
static int emit_is_tessellation(enum dxil_shader_kind stage, unsigned attribute) {
    return stage == DXIL_SHADER_HULL
               ? attribute == DXIL_IR_ATTRIBUTE_INVOCATION_ID ||
                     attribute == DXIL_IR_ATTRIBUTE_PACKED_HULL_INVOCATION ||
                     attribute == DXIL_IR_ATTRIBUTE_PATCH_VERTICES ||
                     attribute == DXIL_IR_ATTRIBUTE_PRIMITIVE_ID
               : stage == DXIL_SHADER_DOMAIN && (attribute == DXIL_IR_ATTRIBUTE_TESS_POINT_U ||
                                                 attribute == DXIL_IR_ATTRIBUTE_TESS_POINT_U + 1u ||
                                                 attribute == DXIL_IR_ATTRIBUTE_PRIMITIVE_ID);
}

/* How many of a patch's levels are of edges, and of the inside, by what is divided */
static unsigned emit_edge_levels(uint32_t domain) {
    return domain == DXIL_IR_TESS_DOMAIN_ISOLINE ? 2u : domain == DXIL_IR_TESS_DOMAIN_QUAD ? 4u : 3u;
}

static unsigned emit_inside_levels(uint32_t domain) {
    return domain == DXIL_IR_TESS_DOMAIN_ISOLINE ? 0u : domain == DXIL_IR_TESS_DOMAIN_QUAD ? 2u : 1u;
}

/* The parameters of control points a hull or domain shader reads and writes, and the numbers for
 * the whole patch: which there are. @inst is one of the instructions for them. */
static int emit_count_point(emit_context_t* ctx, uint32_t index) {
    const dxil_ir_program_t* const program = ctx->program;
    const dxil_ir_inst_t* const inst = &program->insts[index];
    const dxil_ir_value_t* const args = program->args + inst->first_arg;
    const int written = inst->opcode != DXIL_IR_OP_GetTessGenericAttribute;
    const uint32_t parameters =
        written ? program->tess_parameters_out : program->tess_parameters_in;
    uint8_t* const used = written ? ctx->output_used : ctx->input_used;
    unsigned attribute;
    unsigned component;
    if (inst->opcode == DXIL_IR_OP_SetPatch || inst->opcode == DXIL_IR_OP_GetPatch) {
        const uint64_t number = args[0].payload;
        if (args[0].type != DXIL_IR_TYPE_PATCH ||
            number >= DXIL_IR_PATCH_COMPONENT_0 + EMIT_PATCHES * 4u) {
            return 0;
        }
        if (number >= DXIL_IR_PATCH_COMPONENT_0) {
            ctx->patches_used |= 1u << (number - DXIL_IR_PATCH_COMPONENT_0) / 4u;
        }
        return 1;
    }
    if (inst->arg_count != 3) {
        return 0;
    }
    if (args[1].type != DXIL_IR_TYPE_U32) {
        /* Any of them */
        ctx->point_rows[written] = 1;
        return parameters != 0;
    }
    if (!emit_small(&args[1], parameters, &attribute)) {
        return 0;
    }
    /* Which of the four can be worked out too, when it is read */
    used[DXIL_IR_ATTRIBUTE_PARAM0 + attribute] |=
        (uint8_t)(emit_small(&args[2], 4, &component) ? 1u << component : 0xfu);
    return 1;
}

/* The elements of a patch: how much its edges and its inside are divided, a row each, and then
 * the fours of numbers. The two shaders have them in the same places. */
static int emit_patch_signature(emit_context_t* ctx) {
    const dxil_ir_program_t* const program = ctx->program;
    dxil_signature_element_t* const patches = ctx->result->patches;
    const uint8_t given = program->stage == DXIL_SHADER_HULL;
    const unsigned edges = emit_edge_levels(program->tess_domain);
    const unsigned inside = emit_inside_levels(program->tess_domain);
    unsigned count = 0;
    unsigned i;
    memset(patches, 0, sizeof(ctx->result->patches));
    memset(ctx->patch_of, EMIT_NO_ELEMENT, sizeof(ctx->patch_of));
    for (i = 0; i < 2; i++) {
        const unsigned levels = i == 0 ? edges : inside;
        dxil_signature_element_t* const element = &patches[count];
        if (levels == 0) {
            continue;
        }
        element->name = i == 0 ? "SV_TessFactor" : "SV_InsideTessFactor";
        element->semantic =
            (uint8_t)(i == 0 ? DXIL_SEMANTIC_TESS_FACTOR : DXIL_SEMANTIC_INSIDE_TESS_FACTOR);
        element->type = DXIL_SIGNATURE_FLOAT32;
        element->columns = 1;
        element->first_column = i == 0 ? 3 : 0;
        element->row = (uint8_t)(i == 0 ? 0 : edges);
        element->more_rows = (uint8_t)(levels - 1);
        element->used = given;
        count++;
    }
    for (i = 0; i < EMIT_PATCHES; i++) {
        dxil_signature_element_t* const element = &patches[count];
        if (!(ctx->patches_used >> i & 1u) ||
            (!given && (program->absent_patches >> i & 1u))) {
            continue;
        }
        if (edges + inside + i > 31) {
            return 0;
        }
        element->name = "PATCH";
        element->index = i;
        element->semantic = DXIL_SEMANTIC_ARBITRARY;
        element->type = DXIL_SIGNATURE_FLOAT32;
        element->columns = 4;
        element->row = (uint8_t)(edges + inside + i);
        element->used = 0xf;
        ctx->patch_of[i] = (uint8_t)count++;
    }
    ctx->result->shader.patches = patches;
    ctx->result->shader.patch_count = count;
    return 1;
}

/* The signatures, from what the program reads and writes: an element for each attribute, in
 * the order of the attributes' numbers */
static int emit_signatures(emit_context_t* ctx) {
    const dxil_ir_program_t* const program = ctx->program;
    dxil_emit_result_t* const result = ctx->result;
    unsigned inputs = 0;
    unsigned outputs = 0;
    unsigned resources = 0;
    unsigned weights = 0;
    unsigned next_row = 0;
    uint32_t buffers_read = 0;
    uint32_t buffers_written = 0;
    uint32_t images_read = 0;
    uint32_t samplers_read = 0;
    uint32_t comparers_read = 0;
    unsigned attribute;
    unsigned component;
    uint32_t i;
    memset(&result->shader, 0, sizeof(result->shader));
    memset(ctx->input_of, EMIT_NO_ELEMENT, sizeof(ctx->input_of));
    memset(ctx->output_of, EMIT_NO_ELEMENT, sizeof(ctx->output_of));
    memset(ctx->input_used, 0, sizeof(ctx->input_used));
    memset(ctx->output_used, 0, sizeof(ctx->output_used));
    ctx->per_vertex = 0;
    ctx->position_missing = 0;
    ctx->position_set = 0;
    ctx->point_rows[0] = 0;
    ctx->point_rows[1] = 0;
    ctx->patches_used = 0;
    if ((program->stage == DXIL_SHADER_VERTEX || program->stage == DXIL_SHADER_DOMAIN ||
         program->stage == DXIL_SHADER_GEOMETRY) &&
        (program->position_changes & DXIL_IR_POSITION_WINDOW)) {
        if (program->position_buffer >= EMIT_BUFFERS) {
            return emit_refuse(ctx, program->inst_count);
        }
        buffers_read |= 1u << program->position_buffer;
    }
    result->vertex_number_added = 0;
    ctx->position_run = DXIL_NONE;
    if (program->position_changes & DXIL_IR_POSITION_STORED) {
        if (program->stage != DXIL_SHADER_VERTEX || program->position_run >= EMIT_BUFFERS) {
            return emit_refuse(ctx, program->inst_count);
        }
        buffers_read |= 1u << program->position_run;
    }
    if (program->scale_buffer != 0) {
        if (program->scale_buffer > EMIT_BUFFERS) {
            return emit_refuse(ctx, program->inst_count);
        }
        buffers_read |= 1u << (program->scale_buffer - 1u);
    }
    for (i = 0; i < program->inst_count; i++) {
        const dxil_ir_inst_t* const inst = &program->insts[i];
        const dxil_ir_value_t* const args = program->args + inst->first_arg;
        if (ctx->split_insts) {
            /* Only the patch's function has the points the others have given, and nothing reads
             * the patch's numbers back. What changes memory in one step is not done twice. */
            if ((inst->opcode == DXIL_IR_OP_ReadTcsGenericOuputAttribute &&
                 (ctx->split_insts[i] & DXIL_HULL_POINT)) ||
                inst->opcode == DXIL_IR_OP_GetPatch || emit_is_atomic(inst->opcode)) {
                return emit_refuse(ctx, i);
            }
            if (ctx->split_insts[i] == 0) {
                continue;
            }
        }
        switch (inst->opcode) {
        case DXIL_IR_OP_GetTessGenericAttribute:
        case DXIL_IR_OP_ReadTcsGenericOuputAttribute:
        case DXIL_IR_OP_SetTcsGenericAttribute:
        case DXIL_IR_OP_GetPatch:
        case DXIL_IR_OP_SetPatch:
            if ((program->stage != DXIL_SHADER_HULL && program->stage != DXIL_SHADER_DOMAIN) ||
                !emit_count_point(ctx, i)) {
                return emit_refuse(ctx, i);
            }
            break;
        case DXIL_IR_OP_GetAttribute:
        case DXIL_IR_OP_GetAttributeU32:
        case DXIL_IR_OP_GetAttributeU1:
            if (inst->arg_count < 2 || !emit_attribute(ctx, &args[0], &attribute) ||
                !emit_small(&args[1], emit_attribute_size(attribute), &component)) {
                return emit_refuse(ctx, i);
            }
            if (attribute == DXIL_IR_ATTRIBUTE_SUBGROUP_LT_MASK) {
                result->shader.features |= DXIL_SHADER_FEATURE_WAVE_OPS;
                break;
            }
            if (program->stage == DXIL_SHADER_COMPUTE) {
                /* A compute shader has no inputs but which thread it is, and those are
                 * operations, not a signature's elements */
                if (!emit_thread_function(attribute, &component)) {
                    result->refused_attribute = attribute;
                    result->refused_attribute_output = 0;
                    return emit_refuse(ctx, program->inst_count);
                }
                break;
            }
            if (emit_is_parameter_of(attribute, program->absent_parameters) ||
                emit_is_tessellation(program->stage, attribute)) {
                break;
            }
            if (attribute != DXIL_IR_ATTRIBUTE_SAMPLE_INDEX &&
                attribute != DXIL_IR_ATTRIBUTE_PRIMITIVE_ID) {
                unsigned op;
                if (emit_number_function(program->stage, attribute, &op) != EMIT_FN_COUNT) {
                    break;
                }
            }
            if (attribute == DXIL_IR_ATTRIBUTE_BARY_COORD_PULL_MODEL &&
                program->stage == DXIL_SHADER_PIXEL && component < 3) {
                /* Made of the weights and of the position's last */
                ctx->input_used[DXIL_IR_ATTRIBUTE_FRAG_COORD] |= 8u;
                if (component < 2) {
                    ctx->input_used[DXIL_IR_ATTRIBUTE_BARY_COORD_SMOOTH] |=
                        (uint8_t)(2u << component);
                    ctx->per_vertex = 1;
                }
                break;
            }
            if (emit_barycentric(attribute)) {
                /* The program's two weights are the second and third of the three */
                if (component > 1) {
                    return emit_refuse(ctx, i);
                }
                component++;
                ctx->per_vertex = 1;
            }
            ctx->input_used[attribute] |= (uint8_t)(1u << component);
            break;
        case DXIL_IR_OP_SetAttribute:
            if (inst->arg_count < 3 || !emit_attribute(ctx, &args[0], &attribute) ||
                !emit_small(&args[2], emit_attribute_size(attribute), &component)) {
                return emit_refuse(ctx, i);
            }
            if (program->stage == DXIL_SHADER_COMPUTE) {
                /* And no outputs at all */
                result->refused_attribute = attribute;
                result->refused_attribute_output = 1;
                return emit_refuse(ctx, program->inst_count);
            }
            if (attribute == DXIL_IR_ATTRIBUTE_POINT_SIZE || attribute == DXIL_IR_ATTRIBUTE_NULL) {
                break; /* Direct3D's points are a pixel */
            }
            if (attribute == DXIL_IR_ATTRIBUTE_STENCIL_REFERENCE &&
                (program->pixel_ways & DXIL_IR_PIXEL_NO_STENCIL)) {
                break;
            }
            ctx->output_used[attribute] |= (uint8_t)(1u << component);
            break;
        case DXIL_IR_OP_ReadConstBuffer:
        case DXIL_IR_OP_LoadBufferU32:
        case DXIL_IR_OP_LoadBufferU32x2:
        case DXIL_IR_OP_LoadBufferU32x3:
        case DXIL_IR_OP_LoadBufferU32x4:
        case DXIL_IR_OP_LoadBufferF32:
        case DXIL_IR_OP_LoadBufferF32x2:
        case DXIL_IR_OP_LoadBufferF32x3:
        case DXIL_IR_OP_LoadBufferF32x4:
        case DXIL_IR_OP_LoadBufferU8:
        case DXIL_IR_OP_LoadBufferU16:
        case DXIL_IR_OP_LoadBufferU64:
            if (inst->arg_count != 2 || !emit_small(&args[0], EMIT_BUFFERS, &component)) {
                return emit_refuse(ctx, i);
            }
            buffers_read |= 1u << component;
            break;
        case DXIL_IR_OP_StoreBufferU32:
        case DXIL_IR_OP_StoreBufferU32x2:
        case DXIL_IR_OP_StoreBufferU32x3:
        case DXIL_IR_OP_StoreBufferU32x4:
        case DXIL_IR_OP_StoreBufferF32:
        case DXIL_IR_OP_StoreBufferF32x2:
        case DXIL_IR_OP_StoreBufferF32x3:
        case DXIL_IR_OP_StoreBufferF32x4:
        case DXIL_IR_OP_StoreBufferU64:
        case DXIL_IR_OP_StoreBufferU8:
        case DXIL_IR_OP_StoreBufferU16:
            if (inst->arg_count != 3 || !emit_small(&args[0], EMIT_BUFFERS, &component)) {
                return emit_refuse(ctx, i);
            }
            buffers_read |= 1u << component;
            buffers_written |= 1u << component;
            break;
        case DXIL_IR_OP_ImageSampleImplicitLod:
        case DXIL_IR_OP_ImageSampleExplicitLod:
            /* The image in the low half of the first operand, the sampler in the high */
            if (inst->arg_count != 4 || args[0].type != DXIL_IR_TYPE_U32 ||
                (args[0].payload & 0xffffu) >= EMIT_IMAGES ||
                (args[0].payload & 0xffffu) >= program->image_count ||
                (args[0].payload >> 16) >= EMIT_SAMPLERS ||
                /* A texture the program writes is not one a sampler reads */
                program->images[args[0].payload & 0xffffu].written) {
                return emit_refuse(ctx, i);
            }
            images_read |= 1u << (args[0].payload & 0xffffu);
            samplers_read |= 1u << (args[0].payload >> 16);
            break;
        case DXIL_IR_OP_ImageGather:
        case DXIL_IR_OP_ImageQueryLod:
        case DXIL_IR_OP_ImageGradient:
        case DXIL_IR_OP_ImageSampleDrefImplicitLod:
        case DXIL_IR_OP_ImageSampleDrefExplicitLod:
        case DXIL_IR_OP_ImageGatherDref:
            if (inst->arg_count < 2 || args[0].type != DXIL_IR_TYPE_U32 ||
                (args[0].payload & 0xffffu) >= EMIT_IMAGES ||
                (args[0].payload & 0xffffu) >= program->image_count ||
                (args[0].payload >> 16) >= EMIT_SAMPLERS ||
                program->images[args[0].payload & 0xffffu].written) {
                return emit_refuse(ctx, i);
            }
            images_read |= 1u << (args[0].payload & 0xffffu);
            if (inst->opcode == DXIL_IR_OP_ImageGather ||
                inst->opcode == DXIL_IR_OP_ImageQueryLod ||
                inst->opcode == DXIL_IR_OP_ImageGradient) {
                samplers_read |= 1u << (args[0].payload >> 16);
            } else {
                comparers_read |= 1u << (args[0].payload >> 16);
            }
            break;
        case DXIL_IR_OP_ImageQueryDimensions:
            if (inst->arg_count != 3 || args[0].type != DXIL_IR_TYPE_U32 ||
                (args[0].payload & 0xffffu) >= EMIT_IMAGES ||
                (args[0].payload & 0xffffu) >= program->image_count) {
                return emit_refuse(ctx, i);
            }
            images_read |= 1u << (args[0].payload & 0xffffu);
            break;
        case DXIL_IR_OP_ImageRead:
            /* An image alone: no sampler */
            if (inst->arg_count != 4 || args[0].type != DXIL_IR_TYPE_U32 ||
                (args[0].payload & 0xffffu) >= EMIT_IMAGES ||
                (args[0].payload & 0xffffu) >= program->image_count) {
                return emit_refuse(ctx, i);
            }
            images_read |= 1u << (args[0].payload & 0xffffu);
            /* Four values a texel read from a texture that is also written: a device has
             * to be able to */
            if (program->images[args[0].payload & 0xffffu].written) {
                result->shader.features |= DXIL_SHADER_FEATURE_TYPED_UAV_LOAD;
            }
            break;
        case DXIL_IR_OP_GetUserData:
        case DXIL_IR_OP_ReadConst:
            if (program->user_data_buffer >= EMIT_BUFFERS) {
                return emit_refuse(ctx, i);
            }
            buffers_read |= 1u << program->user_data_buffer;
            break;
        case DXIL_IR_OP_BufferAtomicIAdd32:
        case DXIL_IR_OP_BufferAtomicISub32:
        case DXIL_IR_OP_BufferAtomicSMin32:
        case DXIL_IR_OP_BufferAtomicUMin32:
        case DXIL_IR_OP_BufferAtomicSMax32:
        case DXIL_IR_OP_BufferAtomicUMax32:
        case DXIL_IR_OP_BufferAtomicInc32:
        case DXIL_IR_OP_BufferAtomicDec32:
        case DXIL_IR_OP_BufferAtomicAnd32:
        case DXIL_IR_OP_BufferAtomicOr32:
        case DXIL_IR_OP_BufferAtomicXor32:
        case DXIL_IR_OP_BufferAtomicSwap32:
        case DXIL_IR_OP_BufferAtomicCmpSwap32:
            if (inst->arg_count < 2 || !emit_small(&args[0], EMIT_BUFFERS, &component)) {
                return emit_refuse(ctx, i);
            }
            buffers_read |= 1u << component;
            buffers_written |= 1u << component;
            break;
        case DXIL_IR_OP_ImageAtomicIAdd32:
        case DXIL_IR_OP_ImageAtomicSMin32:
        case DXIL_IR_OP_ImageAtomicUMin32:
        case DXIL_IR_OP_ImageAtomicSMax32:
        case DXIL_IR_OP_ImageAtomicUMax32:
        case DXIL_IR_OP_ImageAtomicInc32:
        case DXIL_IR_OP_ImageAtomicDec32:
        case DXIL_IR_OP_ImageAtomicAnd32:
        case DXIL_IR_OP_ImageAtomicOr32:
        case DXIL_IR_OP_ImageAtomicXor32:
        case DXIL_IR_OP_ImageAtomicExchange32:
        case DXIL_IR_OP_ImageAtomicCmpSwap32:
            /* Of an image that is written and holds integers */
            if (inst->arg_count < 2 || args[0].type != DXIL_IR_TYPE_U32 ||
                (args[0].payload & 0xffffu) >= EMIT_IMAGES ||
                (args[0].payload & 0xffffu) >= program->image_count ||
                !program->images[args[0].payload & 0xffffu].written ||
                program->images[args[0].payload & 0xffffu].component ==
                    DXIL_SIGNATURE_FLOAT32) {
                return emit_refuse(ctx, i);
            }
            images_read |= 1u << (args[0].payload & 0xffffu);
            break;
        case DXIL_IR_OP_LaneId:
        case DXIL_IR_OP_Shuffle:
        case DXIL_IR_OP_ShuffleXor:
        case DXIL_IR_OP_ReadLane:
        case DXIL_IR_OP_ReadFirstLane:
        case DXIL_IR_OP_QuadBroadcast:
        case DXIL_IR_OP_WriteLane:
        case DXIL_IR_OP_Ballot:
        case DXIL_IR_OP_InverseBallot:
        case DXIL_IR_OP_GroupAny:
            result->shader.features |= DXIL_SHADER_FEATURE_WAVE_OPS;
            break;
        case DXIL_IR_OP_ImageWrite:
            /* Only of an image the table says is written: it is bound as one */
            if (inst->arg_count != 5 || args[0].type != DXIL_IR_TYPE_U32 ||
                (args[0].payload & 0xffffu) >= EMIT_IMAGES ||
                (args[0].payload & 0xffffu) >= program->image_count ||
                !program->images[args[0].payload & 0xffffu].written) {
                return emit_refuse(ctx, i);
            }
            images_read |= 1u << (args[0].payload & 0xffffu);
            break;
        default:
            break;
        }
    }
    /* A buffer read is a raw buffer in the register of its number */
    for (i = 0; i < EMIT_BUFFERS; i++) {
        if (buffers_read & (1u << i)) {
            dxil_resource_binding_t* const resource = &result->resources[resources];
            /* One the program writes anywhere is in the registers of what is written (u),
             * the same number, and read from there too */
            resource->type = (buffers_written & (1u << i)) ? DXIL_RESOURCE_UAV_RAW
                                                           : DXIL_RESOURCE_SRV_RAW;
            resource->space = 0;
            resource->lower = i;
            resource->upper = i;
            resource->kind = DXIL_RESOURCE_KIND_RAW_BUFFER;
            resource->flags = 0;
            resource->component = 0;
            /* Kept for emit_handles: which of the resources it is */
            ctx->buffers[i] = resources++;
        } else {
            ctx->buffers[i] = DXIL_NONE;
        }
    }
    if (program->position_changes & DXIL_IR_POSITION_STORED) {
        dxil_resource_binding_t* const resource = &result->resources[resources];
        memset(resource, 0, sizeof(*resource));
        resource->type = DXIL_RESOURCE_UAV_RAW;
        resource->lower = program->position_run;
        resource->upper = program->position_run;
        resource->kind = DXIL_RESOURCE_KIND_RAW_BUFFER;
        ctx->position_run = resources++;
        /* Both numbers are the draw's own there */
        result->vertex_number_added = ctx->input_used[DXIL_IR_ATTRIBUTE_VERTEX_ID] == 0;
        ctx->input_used[DXIL_IR_ATTRIBUTE_VERTEX_ID] |= 1u;
        ctx->input_used[DXIL_IR_ATTRIBUTE_INSTANCE_ID] |= 1u;
    }
    /* An image is a texture in the register of its place, in a space of the images' own */
    for (i = 0; i < EMIT_IMAGES; i++) {
        if (images_read & (1u << i)) {
            dxil_resource_binding_t* const resource = &result->resources[resources];
            /* One the program writes is in the registers of what is written (u), the same
             * number and space */
            resource->type = program->images[i].written ? DXIL_RESOURCE_UAV_TYPED
                                                        : DXIL_RESOURCE_SRV_TYPED;
            resource->space = 1;
            resource->lower = i;
            resource->upper = i;
            resource->kind = program->images[i].kind;
            resource->flags = 0;
            resource->component = program->images[i].component;
            ctx->images[i] = resources++;
        } else {
            ctx->images[i] = DXIL_NONE;
        }
    }
    for (i = 0; i < EMIT_SAMPLERS; i++) {
        if (samplers_read & (1u << i)) {
            dxil_resource_binding_t* const resource = &result->resources[resources];
            resource->type = DXIL_RESOURCE_SAMPLER;
            resource->space = 0;
            resource->lower = i;
            resource->upper = i;
            resource->kind = DXIL_RESOURCE_KIND_SAMPLER;
            resource->flags = 0;
            resource->component = 0;
            ctx->samplers[i] = resources++;
        } else {
            ctx->samplers[i] = DXIL_NONE;
        }
    }
    /* The samplers that compare, in the register of their number too, in a space of their
     * own */
    for (i = 0; i < EMIT_SAMPLERS; i++) {
        if (comparers_read & (1u << i)) {
            dxil_resource_binding_t* const resource = &result->resources[resources];
            resource->type = DXIL_RESOURCE_SAMPLER;
            resource->space = 1;
            resource->lower = i;
            resource->upper = i;
            resource->kind = DXIL_RESOURCE_KIND_SAMPLER;
            resource->flags = 0;
            resource->component = 1;
            ctx->comparers[i] = resources++;
        } else {
            ctx->comparers[i] = DXIL_NONE;
        }
    }
    for (i = 0; i < 32; i++) {
        if (program->extra_parameters >> i & 1u) {
            ctx->output_used[DXIL_IR_ATTRIBUTE_PARAM0 + i] |= 0xfu;
        }
    }
    if (program->stage == DXIL_SHADER_HULL) {
        /* All its points have, for the domain shader may read any of it: what this one leaves is
         * nought (emit_position_fill's list, but a component at a time) */
        for (i = 0; i < program->tess_parameters_out; i++) {
            ctx->point_missing[i] =
                (uint8_t)(~(unsigned)ctx->output_used[DXIL_IR_ATTRIBUTE_PARAM0 + i] & 0xfu);
            ctx->output_used[DXIL_IR_ATTRIBUTE_PARAM0 + i] = 0xf;
        }
    }
    /* Of the weights of a kind at the pixel, its centroid and the sample, the first the program
     * reads stand for the others: they differ where a triangle's edge crosses a multisampled
     * pixel */
    for (i = 0; i < 6; i++) {
        uint8_t* const used = &ctx->input_used[DXIL_IR_ATTRIBUTE_BARY_COORD_NO_PERSP + i / 3 * 3];
        const unsigned first = used[0] != 0 ? 0u : used[1] != 0 ? 1u : 2u;
        ctx->weights_of[i] =
            (uint8_t)(DXIL_IR_ATTRIBUTE_BARY_COORD_NO_PERSP + i / 3 * 3 + first);
        if (i % 3 > first) {
            used[first] |= used[i % 3];
            used[i % 3] = 0;
        }
    }
    /* The layer or the viewport given by another stage than the geometry shader: by this one, or
     * read here by that */
    if (program->stage != DXIL_SHADER_PIXEL) {
        const uint8_t* const used =
            program->stage == DXIL_SHADER_VERTEX || program->stage == DXIL_SHADER_DOMAIN
                ? ctx->output_used
                : ctx->input_used;
        if (used[DXIL_IR_ATTRIBUTE_RENDER_TARGET_INDEX] | used[DXIL_IR_ATTRIBUTE_VIEWPORT_INDEX]) {
            result->shader.features |= DXIL_SHADER_FEATURE_LAYER_FROM_VERTEX;
        }
    }
    memset(ctx->distance_in, EMIT_NO_ELEMENT, sizeof(ctx->distance_in));
    memset(ctx->distance_out, EMIT_NO_ELEMENT, sizeof(ctx->distance_out));
    /* Control points' parameters read or written at a number the shader works out: one element of
     * all there are, that number its row */
    for (i = 0; i < 2; i++) {
        const uint32_t rows = i == 0 ? program->tess_parameters_in : program->tess_parameters_out;
        dxil_signature_element_t* const element = i == 0 ? result->inputs : result->outputs;
        if (!ctx->point_rows[i]) {
            continue;
        }
        if (rows > 31 || !emit_element(ctx, DXIL_IR_ATTRIBUTE_PARAM0, (int)i, element)) {
            return emit_refuse(ctx, program->inst_count);
        }
        element->more_rows = (uint8_t)(rows - 1);
        element->used = 0xf;
        memset((i == 0 ? ctx->input_used : ctx->output_used) + DXIL_IR_ATTRIBUTE_PARAM0, 0, 32);
        (i == 0 ? ctx->input_of : ctx->output_of)[DXIL_IR_ATTRIBUTE_PARAM0] = 0;
        inputs += i == 0;
        outputs += i != 0;
    }
    for (attribute = 0; attribute < EMIT_ATTRIBUTES; attribute++) {
        if (attribute == DXIL_IR_ATTRIBUTE_CULL_DISTANCE) {
            continue; /* with the clip distances */
        }
        if (attribute == DXIL_IR_ATTRIBUTE_CLIP_DISTANCE) {
            uint32_t used[2];
            used[0] = ctx->input_used[DXIL_IR_ATTRIBUTE_CULL_DISTANCE];
            used[1] = ctx->output_used[DXIL_IR_ATTRIBUTE_CULL_DISTANCE];
            used[0] = used[0] << EMIT_DISTANCES | ctx->input_used[attribute];
            used[1] = used[1] << EMIT_DISTANCES | ctx->output_used[attribute];
            /* Read by the geometry shader that hands them on alone */
            if (used[0] != 0 &&
                (program->stage != DXIL_SHADER_GEOMETRY ||
                 (inputs = emit_distances(used[0], result->inputs, inputs, ctx->distance_in)) ==
                     0)) {
                result->refused_attribute = attribute;
                return emit_refuse(ctx, program->inst_count);
            }
            if (used[1] != 0 &&
                ((program->stage != DXIL_SHADER_VERTEX && program->stage != DXIL_SHADER_DOMAIN &&
                  program->stage != DXIL_SHADER_GEOMETRY) ||
                 (outputs = emit_distances(used[1], result->outputs, outputs,
                                           ctx->distance_out)) == 0)) {
                result->refused_attribute = attribute;
                result->refused_attribute_output = 1;
                return emit_refuse(ctx, program->inst_count);
            }
            continue;
        }
        if (ctx->input_used[attribute] != 0 && program->stage == DXIL_SHADER_PIXEL &&
            attribute >= DXIL_IR_ATTRIBUTE_PARAM0 && attribute < DXIL_IR_ATTRIBUTE_PARAM0 + 32 &&
            emit_input_first(ctx, attribute) != attribute) {
            /* The same parameter of the stage before as one above: its element */
            const unsigned element = ctx->input_of[emit_input_first(ctx, attribute)];
            result->inputs[element].used |= (uint8_t)(
                ctx->input_used[attribute] & ((1u << result->inputs[element].columns) - 1u));
            ctx->input_of[attribute] = (uint8_t)element;
        } else if (ctx->input_used[attribute] != 0) {
            if (inputs >= DXIL_SIGNATURE_ELEMENTS_MAX ||
                !emit_element(ctx, attribute, 0, &result->inputs[inputs])) {
                result->refused_attribute = attribute;
                result->refused_attribute_output = 0;
                return emit_refuse(ctx, program->inst_count);
            }
            /* A vertex shader's inputs meet no other stage's outputs: a register each, in
             * their order */
            if (program->stage == DXIL_SHADER_VERTEX) {
                result->inputs[inputs].row = (uint8_t)inputs;
            }
            /* What is made for the pixel shader alone goes in the register after the last
             * it shares: the attributes come in rising order, and this one's number is past
             * the parameters' */
            if (attribute == DXIL_IR_ATTRIBUTE_IS_FRONT_FACE) {
                if (next_row >= EMIT_LAYER_ROW) {
                    result->refused_attribute = attribute;
                    return emit_refuse(ctx, program->inst_count);
                }
                result->inputs[inputs].row = (uint8_t)next_row;
            }
            if (!result->inputs[inputs].no_register &&
                attribute != DXIL_IR_ATTRIBUTE_RENDER_TARGET_INDEX &&
                attribute != DXIL_IR_ATTRIBUTE_VIEWPORT_INDEX &&
                (unsigned)result->inputs[inputs].row + 1 > next_row) {
                next_row = (unsigned)result->inputs[inputs].row + 1;
            }
            /* Direct3D has two sets of weights at most, the first and the second */
            if (emit_barycentric(attribute)) {
                if (weights > 1) {
                    result->refused_attribute = attribute;
                    return emit_refuse(ctx, program->inst_count);
                }
                result->inputs[inputs].index = weights++;
                result->shader.features |= DXIL_SHADER_FEATURE_BARYCENTRICS;
            }
            result->inputs[inputs].used = (uint8_t)(
                ctx->input_used[attribute] & ((1u << result->inputs[inputs].columns) - 1u));
            if (program->stage == DXIL_SHADER_PIXEL && attribute >= DXIL_IR_ATTRIBUTE_PARAM0 &&
                attribute < DXIL_IR_ATTRIBUTE_PARAM0 + 32 &&
                emit_input_way(ctx, attribute) == DXIL_IR_INPUT_PER_VERTEX) {
                result->shader.features |= DXIL_SHADER_FEATURE_BARYCENTRICS;
            }
            ctx->input_of[attribute] = (uint8_t)inputs++;
        }
        if (ctx->output_used[attribute] != 0) {
            if (outputs >= DXIL_SIGNATURE_ELEMENTS_MAX ||
                !emit_element(ctx, attribute, 1, &result->outputs[outputs])) {
                result->refused_attribute = attribute;
                result->refused_attribute_output = 1;
                return emit_refuse(ctx, program->inst_count);
            }
            if (attribute == DXIL_IR_ATTRIBUTE_POSITION0 &&
                result->outputs[outputs].semantic == DXIL_SEMANTIC_POSITION) {
                ctx->position_missing = ~(unsigned)ctx->output_used[attribute] & 0xfu;
                ctx->output_used[attribute] = 0xf;
            }
            if (attribute == DXIL_IR_ATTRIBUTE_STENCIL_REFERENCE) {
                result->shader.features |= DXIL_SHADER_FEATURE_STENCIL_REF;
            }
            result->outputs[outputs].used = ctx->output_used[attribute];
            ctx->output_of[attribute] = (uint8_t)outputs++;
        }
    }
    /* No two elements of a side in one place (a parameter that takes the distances') */
    if (!emit_places(result->inputs, inputs) || !emit_places(result->outputs, outputs)) {
        return emit_refuse(ctx, program->inst_count);
    }
    if (program->stage == DXIL_SHADER_PIXEL) {
        result->shader.depth_output = ctx->output_used[DXIL_IR_ATTRIBUTE_DEPTH] != 0;
        result->shader.sample_frequency = ctx->input_used[DXIL_IR_ATTRIBUTE_SAMPLE_INDEX] != 0;
        for (i = 0; i < inputs; i++) {
            if (result->inputs[i].interpolation == DXIL_INTERPOLATION_LINEAR_SAMPLE ||
                result->inputs[i].interpolation == DXIL_INTERPOLATION_LINEAR_NOPERSPECTIVE_SAMPLE) {
                result->shader.sample_frequency = 1;
            }
        }
        result->shader.tested_before = (program->pixel_ways & DXIL_IR_PIXEL_TESTED_BEFORE) != 0 &&
                                       !ctx->output_used[DXIL_IR_ATTRIBUTE_DEPTH] &&
                                       !ctx->output_used[DXIL_IR_ATTRIBUTE_STENCIL_REFERENCE];
    }
    if ((program->stage == DXIL_SHADER_HULL || program->stage == DXIL_SHADER_DOMAIN) &&
        !emit_patch_signature(ctx)) {
        return emit_refuse(ctx, program->inst_count);
    }
    result->shader.tess_domain = program->tess_domain;
    result->shader.tess_partitioning = program->tess_partitioning;
    result->shader.tess_output = program->tess_output;
    result->shader.tess_points_in = program->tess_points_in;
    result->shader.tess_points_out = program->tess_points_out;
    result->shader.geometry_input = program->geometry_input;
    result->shader.geometry_output = program->geometry_output;
    result->shader.geometry_max_vertices = program->geometry_max_vertices;
    result->shader.geometry_instances = program->geometry_instances;
    result->shader.kind = program->stage;
    result->shader.group_size[0] = program->group_size[0];
    result->shader.group_size[1] = program->group_size[1];
    result->shader.group_size[2] = program->group_size[2];
    result->shader.inputs = result->inputs;
    result->shader.input_count = inputs;
    result->shader.outputs = result->outputs;
    result->shader.output_count = outputs;
    result->shader.resources = result->resources;
    result->shader.resource_count = resources;
    return 1;
}

/* Which of the resources each buffer, image and sampler is, as emit_signatures left it */
static void emit_places_of_resources(emit_context_t* ctx) {
    const dxil_validation_t* const shader = &ctx->result->shader;
    unsigned i;
    for (i = 0; i < shader->resource_count; i++) {
        const dxil_resource_binding_t* const resource = &shader->resources[i];
        if (resource->type == DXIL_RESOURCE_SAMPLER) {
            (resource->space ? ctx->comparers : ctx->samplers)[resource->lower] = i;
        } else {
            (resource->space ? ctx->images : ctx->buffers)[resource->lower] = i;
        }
    }
}

/* The handles of the resources, in the function's first block, which every other follows */
static dxil_value_t emit_handle(emit_context_t* ctx, uint32_t resource) {
    const dxil_validation_t* const shader = &ctx->result->shader;
    return dxil_shader_create_handle(
        ctx->module, &ctx->ops, dxil_shader_resource_class(&shader->resources[resource]),
        dxil_shader_resource_range(shader, resource), shader->resources[resource].lower);
}

static void emit_handles(emit_context_t* ctx) {
    unsigned i;
    if (ctx->function == DXIL_HULL_PATCH) {
        /* A function has handles of its own: which resource each is, from the places again */
        emit_places_of_resources(ctx);
    }
    for (i = 0; i < EMIT_BUFFERS; i++) {
        if (ctx->buffers[i] != DXIL_NONE) {
            ctx->buffers[i] = emit_handle(ctx, ctx->buffers[i]);
        }
    }
    if (ctx->position_run != DXIL_NONE) {
        ctx->position_run = emit_handle(ctx, ctx->position_run);
    }
    for (i = 0; i < EMIT_IMAGES; i++) {
        if (ctx->images[i] != DXIL_NONE) {
            ctx->images[i] = emit_handle(ctx, ctx->images[i]);
        }
    }
    for (i = 0; i < EMIT_SAMPLERS; i++) {
        if (ctx->samplers[i] != DXIL_NONE) {
            ctx->samplers[i] = emit_handle(ctx, ctx->samplers[i]);
        }
    }
    for (i = 0; i < EMIT_SAMPLERS; i++) {
        if (ctx->comparers[i] != DXIL_NONE) {
            ctx->comparers[i] = emit_handle(ctx, ctx->comparers[i]);
        }
    }
}

/* How many coordinates a texture of this kind is sampled at, with an array's layer, and of
 * how many of them a sample can be moved by whole texels; 0 coordinates: not one sampled */
static unsigned emit_image_coordinates(unsigned kind, unsigned* offsets) {
    switch (kind) {
    case DXIL_RESOURCE_KIND_TEXTURE_1D:
        *offsets = 1;
        return 1;
    case DXIL_RESOURCE_KIND_TEXTURE_1D_ARRAY:
        *offsets = 1;
        return 2;
    case DXIL_RESOURCE_KIND_TEXTURE_2D:
        *offsets = 2;
        return 2;
    case DXIL_RESOURCE_KIND_TEXTURE_2D_ARRAY:
        *offsets = 2;
        return 3;
    case DXIL_RESOURCE_KIND_TEXTURE_3D:
        *offsets = 3;
        return 3;
    case DXIL_RESOURCE_KIND_TEXTURE_CUBE:
        *offsets = 0;
        return 3;
    case DXIL_RESOURCE_KIND_TEXTURE_CUBE_ARRAY:
        *offsets = 0;
        return 4;
    default:
        *offsets = 0;
        return 0;
    }
}

/* The program's coordinates for an image (the console's) as the bound texture's: floats to
 * sample at, or whole numbers to read a texel at. Gives how many, 0 when one is missing or
 * the image's kind does not go with what it was. */
static unsigned emit_image_place(emit_context_t* ctx, const dxil_ir_image_t* described,
                                 const dxil_ir_value_t* given, int is_float, unsigned count,
                                 dxil_value_t* coordinates) {
    dxil_module_t* const m = ctx->module;
    const dxil_value_t zero = is_float ? dxil_const_float(m, ctx->ops.type_float, 0)
                                       : dxil_const_int(m, ctx->ops.type_i32, 0);
    unsigned i;
    switch (described->lowered) {
    case DXIL_IR_IMAGE_FROM_1D:
        if (described->kind != DXIL_RESOURCE_KIND_TEXTURE_2D) {
            return 0;
        }
        coordinates[0] = emit_operand(ctx, given, 0);
        coordinates[1] = zero;
        return coordinates[0] != DXIL_NONE ? 2 : 0;
    case DXIL_IR_IMAGE_FROM_1D_ARRAY:
        if (described->kind != DXIL_RESOURCE_KIND_TEXTURE_2D_ARRAY) {
            return 0;
        }
        coordinates[0] = emit_operand(ctx, given, 0);
        coordinates[1] = zero;
        coordinates[2] = emit_operand(ctx, given, 1);
        return coordinates[0] != DXIL_NONE && coordinates[2] != DXIL_NONE ? 3 : 0;
    case DXIL_IR_IMAGE_FROM_CUBE:
        if (described->kind != DXIL_RESOURCE_KIND_TEXTURE_2D_ARRAY) {
            return 0;
        }
        for (i = 0; i < 3; i++) {
            coordinates[i] = emit_operand(ctx, given, i);
            if (coordinates[i] == DXIL_NONE) {
                return 0;
            }
        }
        if (is_float) {
            /* The place on the face from 1 to 2 made 0 to 1; and of the third number the
             * face: itself less twice the eights in it */
            const dxil_value_t one = dxil_const_float(m, ctx->ops.type_float, 0x3f800000u);
            const dxil_value_t face = coordinates[2];
            coordinates[0] = dxil_inst_binop(m, DXIL_SUB, coordinates[0], one);
            coordinates[1] = dxil_inst_binop(m, DXIL_SUB, coordinates[1], one);
            coordinates[2] = emit_op3(
                ctx, EMIT_FN_TERTIARY_F32, OP_FMAD,
                emit_op(ctx, EMIT_FN_UNARY_F32, OP_ROUND_NI,
                        dxil_inst_binop(m, DXIL_SDIV, face,
                                        dxil_const_float(m, ctx->ops.type_float, 0x41000000u)),
                        DXIL_NONE),
                dxil_const_float(m, ctx->ops.type_float, 0xc0000000u), face);
        }
        return 3;
    default:
        for (i = 0; i < count; i++) {
            coordinates[i] = emit_operand(ctx, given, i);
            if (coordinates[i] == DXIL_NONE) {
                return 0;
            }
        }
        return count;
    }
}

/* --- A frame drawn smaller than the game takes it to be (spirv_scale.h) --- */

/* The scale's words from byte @offset on: four floats or whole numbers */
static dxil_value_t emit_scale_words(emit_context_t* ctx, unsigned type, unsigned offset,
                                     unsigned mask) {
    return dxil_shader_raw_buffer_load(ctx->module, &ctx->ops, type,
                                       ctx->buffers[ctx->program->scale_buffer - 1u],
                                       dxil_const_int(ctx->module, ctx->ops.type_i32, offset),
                                       mask);
}

/* The image's two factors, to the smaller size and back: 1 for one that is as large as the game
 * has it. Returns 0 for one that never is smaller. */
static int emit_scale_of(emit_context_t* ctx, unsigned image, dxil_value_t* factors) {
    dxil_module_t* const m = ctx->module;
    const dxil_ir_image_t* const described = &ctx->program->images[image];
    const dxil_type_t i32 = ctx->ops.type_i32;
    dxil_value_t floats;
    dxil_value_t is_smaller;
    unsigned i;
    if (ctx->program->scale_buffer == 0 || described->lowered != DXIL_IR_IMAGE_AS_IT_IS ||
        (described->kind != DXIL_RESOURCE_KIND_TEXTURE_2D &&
         described->kind != DXIL_RESOURCE_KIND_TEXTURE_2D_ARRAY &&
         described->kind != DXIL_RESOURCE_KIND_TEXTURE_2D_MS &&
         described->kind != DXIL_RESOURCE_KIND_TEXTURE_2D_MS_ARRAY)) {
        return 0;
    }
    floats = emit_scale_words(ctx, DXIL_SIGNATURE_FLOAT32, 0, 0xfu);
    is_smaller = dxil_inst_extract(m, emit_scale_words(ctx, DXIL_SIGNATURE_UINT32, 16, 1u), 0);
    is_smaller = dxil_inst_binop(m, DXIL_AND, is_smaller, dxil_const_int(m, i32, 1u << image));
    is_smaller = dxil_inst_compare(m, DXIL_ICMP_NE, is_smaller, dxil_const_int(m, i32, 0));
    for (i = 0; i < 2; i++) {
        factors[i] = dxil_inst_select(m, is_smaller, dxil_inst_extract(m, floats, i),
                                      dxil_const_float(m, ctx->ops.type_float, 0x3f800000u));
    }
    return 1;
}

/* The pixel that has the middle of pixel @number, in pixels @factor as large */
static dxil_value_t emit_pixel_with(emit_context_t* ctx, dxil_value_t number, dxil_value_t factor) {
    dxil_module_t* const m = ctx->module;
    const dxil_type_t type_float = ctx->ops.type_float;
    number = dxil_inst_cast(m, DXIL_UITOFP, number, type_float);
    number = dxil_inst_binop(m, DXIL_ADD, number, dxil_const_float(m, type_float, 0x3f000000u));
    number = dxil_inst_binop(m, DXIL_MUL, number, factor);
    return dxil_inst_cast(m, DXIL_FPTOUI, number, ctx->ops.type_i32);
}

/* The game's texel at @coordinates as the image has it. Of those that fall into one, only the one
 * a pixel shader there would stand for is written (@is_written): the others go nowhere. */
static void emit_scaled_place(emit_context_t* ctx, unsigned image, int is_written,
                              dxil_value_t* coordinates) {
    dxil_module_t* const m = ctx->module;
    const dxil_value_t far_away = dxil_const_int(m, ctx->ops.type_i32, 0xffffu);
    dxil_value_t factors[2];
    dxil_value_t is_drawn = DXIL_NONE;
    unsigned i;
    if (!emit_scale_of(ctx, image, factors)) {
        return;
    }
    for (i = 0; i < 2; i++) {
        const dxil_value_t asked =
            emit_op(ctx, EMIT_FN_BINARY_I32, OP_UMIN, coordinates[i], far_away);
        coordinates[i] = emit_pixel_with(ctx, asked, factors[0]);
        if (is_written) {
            const dxil_value_t is_this = dxil_inst_compare(
                m, DXIL_ICMP_EQ, emit_pixel_with(ctx, coordinates[i], factors[1]), asked);
            is_drawn = i == 0 ? is_this : dxil_inst_binop(m, DXIL_AND, is_drawn, is_this);
        }
    }
    if (is_written) {
        coordinates[0] = dxil_inst_select(m, is_drawn, coordinates[0], far_away);
    }
}

/* An image's width and height as the game has them */
static void emit_unscaled_size(emit_context_t* ctx, unsigned image, dxil_value_t* size) {
    dxil_module_t* const m = ctx->module;
    const dxil_type_t type_float = ctx->ops.type_float;
    dxil_value_t factors[2];
    unsigned i;
    if (!emit_scale_of(ctx, image, factors)) {
        return;
    }
    for (i = 0; i < 2; i++) {
        size[i] = dxil_inst_cast(m, DXIL_UITOFP, size[i], type_float);
        size[i] = dxil_inst_binop(m, DXIL_MUL, size[i], factors[1]);
        size[i] = dxil_inst_binop(m, DXIL_ADD, size[i], dxil_const_float(m, type_float, 0x3f000000u));
        size[i] = dxil_inst_cast(m, DXIL_FPTOUI, size[i], ctx->ops.type_i32);
    }
}

/* A texture of whole numbers sampled (four, at the coordinates @given; @level NULL for the first
 * level), which Direct3D has not: the texel the place is in is read. The console filters none of
 * them either. A place beyond the edge gives the texel at the edge, whatever the sampler says. */
static int emit_whole_sample(emit_context_t* ctx, unsigned image, const dxil_ir_value_t* given,
                             const dxil_ir_value_t* level, dxil_value_t* out) {
    dxil_module_t* const m = ctx->module;
    const dxil_type_t type_float = ctx->ops.type_float;
    const dxil_type_t i32 = ctx->ops.type_i32;
    const dxil_ir_image_t* const described = &ctx->program->images[image];
    const dxil_value_t zero = dxil_const_int(m, i32, 0);
    dxil_value_t coordinates[4];
    dxil_value_t size;
    dxil_value_t mip = zero;
    dxil_value_t texel;
    unsigned sized;
    unsigned i;
    const unsigned count = emit_image_coordinates(described->kind, &sized);
    if (count == 0 || count > 3) {
        return 0;
    }
    coordinates[0] = coordinates[1] = coordinates[2] = coordinates[3] = DXIL_NONE;
    if (emit_image_place(ctx, described, given, 1, count, coordinates) != count) {
        return 0;
    }
    if (level) {
        mip = emit_operand(ctx, level, 0);
        if (mip == DXIL_NONE) {
            return 0;
        }
        mip = emit_op(ctx, EMIT_FN_BINARY_F32, OP_FMAX, mip, dxil_const_float(m, type_float, 0));
        mip = dxil_inst_cast(m, DXIL_FPTOSI, mip, i32);
    }
    size = dxil_shader_dimensions(m, &ctx->ops, ctx->images[image], mip);
    for (i = 0; i < count; i++) {
        const dxil_value_t length = dxil_inst_extract(m, size, i);
        dxil_value_t at = coordinates[i];
        if (i < sized) {
            at = dxil_inst_binop(m, DXIL_MUL, at, dxil_inst_cast(m, DXIL_UITOFP, length, type_float));
            at = emit_op(ctx, EMIT_FN_UNARY_F32, OP_ROUND_NI, at, DXIL_NONE);
        } else {
            at = emit_op(ctx, EMIT_FN_UNARY_F32, OP_ROUND_NE, at, DXIL_NONE); /* a layer */
        }
        at = dxil_inst_cast(m, DXIL_FPTOSI, at, i32);
        at = emit_op(ctx, EMIT_FN_BINARY_I32, OP_IMIN, at,
                     dxil_inst_binop(m, DXIL_SUB, length, dxil_const_int(m, i32, 1)));
        coordinates[i] = emit_op(ctx, EMIT_FN_BINARY_I32, OP_IMAX, at, zero);
    }
    texel = dxil_shader_texture_load(m, &ctx->ops, DXIL_SIGNATURE_UINT32, ctx->images[image], mip,
                                     coordinates);
    for (i = 0; i < 4; i++) {
        /* The program has every texel as floats: an integer's is its bits */
        out[i] = dxil_inst_cast(m, DXIL_BITCAST, dxil_inst_extract(m, texel, i), type_float);
    }
    return out[3] != DXIL_NONE;
}

/* A sample's offset in whole texels, when it is constants: a number of its own, or a vector
 * made of numbers. Anything else is no offset, as it is for the SPIR-V. */
static const dxil_ir_value_t* emit_constant_offset(const emit_context_t* ctx,
                                                   const dxil_ir_value_t* value,
                                                   unsigned* count) {
    if (value->type == DXIL_IR_TYPE_U32) {
        *count = 1;
        return value;
    }
    if (value->type == DXIL_IR_TYPE_OPAQUE && value->payload < ctx->program->inst_count) {
        const dxil_ir_inst_t* const inst = &ctx->program->insts[value->payload];
        const dxil_ir_value_t* const args = ctx->program->args + inst->first_arg;
        unsigned i;
        if (inst->opcode != DXIL_IR_OP_CompositeConstructU32x2 &&
            inst->opcode != DXIL_IR_OP_CompositeConstructU32x3) {
            return NULL;
        }
        for (i = 0; i < inst->arg_count; i++) {
            if (args[i].type != DXIL_IR_TYPE_U32) {
                return NULL;
            }
        }
        *count = inst->arg_count;
        return args;
    }
    return NULL;
}

/* An attribute that is no element of the signature, or not as it stands: gives 1 with its value
 * in @out (DXIL_NONE when it could not be made), 0 for one that is read as elements are */
static int emit_given_apart(emit_context_t* ctx, const dxil_ir_inst_t* inst, unsigned attribute,
                            unsigned component, dxil_value_t* out) {
    dxil_module_t* const m = ctx->module;
    const dxil_type_t type = emit_scalar_type(ctx, inst->type);
    const dxil_type_t i32 = ctx->ops.type_i32;
    unsigned op = 0;
    const enum emit_function function =
        emit_number_function(ctx->program->stage, attribute, &op);
    if (emit_is_tessellation(ctx->program->stage, attribute) &&
        attribute != DXIL_IR_ATTRIBUTE_PRIMITIVE_ID) {
        if (ctx->program->stage == DXIL_SHADER_DOMAIN) {
            *out = emit_op(ctx, EMIT_FN_DOMAIN_LOCATION, OP_DOMAIN_LOCATION,
                           dxil_const_int(m, ctx->ops.type_i8,
                                          attribute - DXIL_IR_ATTRIBUTE_TESS_POINT_U),
                           DXIL_NONE);
        } else if (attribute == DXIL_IR_ATTRIBUTE_PATCH_VERTICES) {
            *out = dxil_const_int(m, i32, ctx->program->tess_points_in);
        } else if (attribute == DXIL_IR_ATTRIBUTE_INVOCATION_ID) {
            *out = ctx->point;
        } else {
            /* The point's number is from bit 8 on; the patch's, below, is only to find its place
             * in the console's memory by. A shader that runs once for all its points is the
             * first whichever it hands on. */
            *out = ctx->program->tess_one_thread
                       ? dxil_const_int(m, i32, 0)
                       : dxil_inst_binop(m, DXIL_SHL, ctx->point, dxil_const_int(m, i32, 8));
        }
    } else if (function != EMIT_FN_COUNT) {
        dxil_value_t operation = dxil_const_int(m, i32, op);
        *out = component == 0 ? dxil_inst_call(m, emit_function(ctx, function), &operation, 1)
                              : dxil_const_int(m, i32, 0);
        if (attribute == DXIL_IR_ATTRIBUTE_IS_HELPER) {
            *out = dxil_inst_compare(m, DXIL_ICMP_EQ, *out, dxil_const_int(m, i32, 0));
            if (type != ctx->type_i1) {
                *out = dxil_inst_cast(m, DXIL_ZEXT, *out, i32);
            }
        }
    } else if (emit_is_parameter_of(attribute, ctx->program->absent_parameters)) {
        *out = type == ctx->ops.type_float ? dxil_const_float(m, type, 0)
                                           : dxil_const_int(m, type, 0);
    } else if (attribute == DXIL_IR_ATTRIBUTE_SUBGROUP_LT_MASK) {
        /* A bit for each lane before this one, in two words */
        const dxil_value_t lane = emit_lane_index(ctx);
        const dxil_value_t upper = dxil_inst_compare(m, DXIL_ICMP_UGE, lane, dxil_const_int(m, i32, 32));
        const dxil_value_t bits = dxil_inst_binop(
            m, DXIL_SUB,
            dxil_inst_binop(m, DXIL_SHL, dxil_const_int(m, i32, 1),
                            dxil_inst_binop(m, DXIL_AND, lane, dxil_const_int(m, i32, 31))),
            dxil_const_int(m, i32, 1));
        *out = component == 0
                   ? dxil_inst_select(m, upper, dxil_const_int(m, i32, 0xffffffffu), bits)
               : component == 1 ? dxil_inst_select(m, upper, bits, dxil_const_int(m, i32, 0))
                                : dxil_const_int(m, i32, 0);
    } else if (attribute == DXIL_IR_ATTRIBUTE_BARY_COORD_PULL_MODEL &&
               ctx->program->stage == DXIL_SHADER_PIXEL && component < 3) {
        /* I/W, J/W and 1/W */
        *out = dxil_shader_load_input(m, &ctx->ops, DXIL_SIGNATURE_FLOAT32,
                                      ctx->input_of[DXIL_IR_ATTRIBUTE_FRAG_COORD], 0, 3);
        if (component < 2) {
            *out = dxil_inst_binop(
                m, DXIL_MUL, *out,
                dxil_shader_load_input(m, &ctx->ops, DXIL_SIGNATURE_FLOAT32,
                                       ctx->input_of[ctx->weights_of[3]], 0,
                                       component + 1));
        }
    } else if (attribute == DXIL_IR_ATTRIBUTE_CLIP_DISTANCE ||
               attribute == DXIL_IR_ATTRIBUTE_CULL_DISTANCE) {
        const uint8_t at =
            ctx->distance_in[(attribute - DXIL_IR_ATTRIBUTE_CLIP_DISTANCE) * EMIT_DISTANCES +
                             component];
        unsigned vertex;
        *out = at != EMIT_NO_ELEMENT && inst->arg_count >= 3 &&
                       emit_small(&ctx->program->args[inst->first_arg + 2], 6, &vertex)
                   ? dxil_shader_load_input_of_vertex(m, &ctx->ops, DXIL_SIGNATURE_FLOAT32, at / 4u,
                                                      0, at % 4u, vertex)
                   : DXIL_NONE;
    } else {
        return 0;
    }
    if (*out != DXIL_NONE && dxil_value_type(m, *out) != type) {
        if (type == ctx->type_i1) {
            *out = dxil_inst_compare(m, DXIL_ICMP_NE, *out, dxil_const_int(m, i32, 0));
        } else {
            *out = dxil_inst_cast(m, DXIL_BITCAST, *out, type);
        }
    }
    return 1;
}

/* A parameter of a control point, or a number for the whole patch: read into @out, or written */
static int emit_point(emit_context_t* ctx, const dxil_ir_inst_t* inst, dxil_value_t* out) {
    const dxil_ir_program_t* const program = ctx->program;
    const dxil_ir_value_t* const args = program->args + inst->first_arg;
    dxil_module_t* const m = ctx->module;
    const dxil_type_t i32 = ctx->ops.type_i32;
    const int written = inst->opcode != DXIL_IR_OP_GetTessGenericAttribute;
    dxil_value_t point;
    dxil_value_t row;
    unsigned element;
    unsigned attribute = 0;
    unsigned component;
    if (inst->opcode == DXIL_IR_OP_GetPatch || inst->opcode == DXIL_IR_OP_SetPatch) {
        const unsigned number = (unsigned)args[0].payload;
        const unsigned edges = emit_edge_levels(program->tess_domain);
        const int inside = number >= DXIL_IR_PATCH_LEVEL_INSIDE;
        const dxil_value_t value =
            inst->opcode == DXIL_IR_OP_SetPatch ? emit_operand(ctx, &args[1], 0) : DXIL_NONE;
        if (inst->opcode == DXIL_IR_OP_SetPatch && value == DXIL_NONE) {
            return 0;
        }
        if (number >= DXIL_IR_PATCH_COMPONENT_0) {
            element = ctx->patch_of[(number - DXIL_IR_PATCH_COMPONENT_0) / 4u];
            row = 0;
            component = (number - DXIL_IR_PATCH_COMPONENT_0) % 4u;
        } else {
            element = inside ? 1 : 0;
            row = inside ? number - DXIL_IR_PATCH_LEVEL_INSIDE : number;
            component = 0;
            if (row >= (inside ? emit_inside_levels(program->tess_domain) : edges)) {
                element = EMIT_NO_ELEMENT; /* one this domain has not */
            }
        }
        if (element != EMIT_NO_ELEMENT) {
            out[0] = dxil_shader_patch_constant(m, &ctx->ops, element, row, component, value);
        } else if (value == DXIL_NONE) {
            out[0] = dxil_const_float(m, ctx->ops.type_float, 0);
        }
        return dxil_module_ok(m);
    }
    if (ctx->point_rows[written]) {
        element = 0;
        row = emit_operand(ctx, &args[1], 0);
    } else {
        if (!emit_small(&args[1], 32, &attribute)) {
            return 0;
        }
        element = (written ? ctx->output_of : ctx->input_of)[DXIL_IR_ATTRIBUTE_PARAM0 + attribute];
        row = dxil_const_int(m, i32, 0);
    }
    point = emit_operand(ctx, &args[0], 0); /* or what is written */
    if (element == EMIT_NO_ELEMENT || row == DXIL_NONE || point == DXIL_NONE) {
        return 0;
    }
    if (inst->opcode == DXIL_IR_OP_SetTcsGenericAttribute) {
        if (!emit_small(&args[2], 4, &component)) {
            return 0;
        }
        dxil_shader_store_output_at(m, &ctx->ops, DXIL_SIGNATURE_FLOAT32, element, row, component,
                                    point);
        return dxil_module_ok(m);
    }
    if (args[0].type == DXIL_IR_TYPE_U32 &&
        args[0].payload >= (written ? program->tess_points_out : program->tess_points_in)) {
        /* A point the patch has not */
        out[0] = dxil_const_float(m, ctx->ops.type_float, 0);
    } else if (emit_small(&args[2], 4, &component)) {
        out[0] = dxil_shader_load_point(m, &ctx->ops, written, element, row, component, point);
    } else {
        /* One of the four, which the shader works out */
        const dxil_value_t which = emit_operand(ctx, &args[2], 0);
        if (which == DXIL_NONE) {
            return 0;
        }
        out[0] = dxil_shader_load_point(m, &ctx->ops, written, element, row, 0, point);
        for (component = 1; component < 4; component++) {
            const dxil_value_t is_this =
                dxil_inst_compare(m, DXIL_ICMP_EQ, which, dxil_const_int(m, i32, component));
            out[0] = dxil_inst_select(
                m, is_this,
                dxil_shader_load_point(m, &ctx->ops, written, element, row, component, point),
                out[0]);
        }
    }
    return out[0] != DXIL_NONE;
}

/* One instruction. Its components' values go into ctx->values. */
static int emit_inst(emit_context_t* ctx, uint32_t index) {
    const dxil_ir_inst_t* const inst = &ctx->program->insts[index];
    const dxil_ir_value_t* const args = ctx->program->args + inst->first_arg;
    dxil_module_t* const m = ctx->module;
    dxil_value_t* const out = ctx->values + (size_t)index * 4;
    const unsigned opcode = inst->opcode;
    const unsigned components = emit_components(inst->type);
    dxil_value_t a;
    dxil_value_t b;
    dxil_value_t c;
    unsigned attribute;
    unsigned component;
    unsigned i;
    int op;

    /* What is the same for every component, and what is no instruction at all */
    switch (opcode) {
    case DXIL_IR_OP_Void:
    case DXIL_IR_OP_Prologue:
    case DXIL_IR_OP_Epilogue:
        return 1;
    case DXIL_IR_OP_Phi:
        /* One phi a component; where its values come from is filled in when every block has
         * been written (emit_phis) */
        if (components == 0 || (inst->arg_count & 1) != 0 || inst->arg_count == 0) {
            return emit_refuse(ctx, index);
        }
        for (i = 0; i < components; i++) {
            out[i] = dxil_inst_phi(m, emit_scalar_type(ctx, inst->type), inst->arg_count / 2u);
        }
        return 1;
    case DXIL_IR_OP_ConditionRef:
        out[0] = emit_operand(ctx, &args[0], 0);
        return out[0] != DXIL_NONE || emit_refuse(ctx, index);
    case DXIL_IR_OP_UndefU1:
    case DXIL_IR_OP_UndefU8:
    case DXIL_IR_OP_UndefU16:
    case DXIL_IR_OP_UndefU32:
    case DXIL_IR_OP_UndefU32x2:
    case DXIL_IR_OP_UndefU32x3:
    case DXIL_IR_OP_UndefU32x4:
    case DXIL_IR_OP_UndefF32:
    case DXIL_IR_OP_UndefU64:
        for (i = 0; i < components; i++) {
            /* A register the program never set. Nought rather than anything, which Direct3D
             * does not have a program make use of */
            const dxil_type_t type = emit_scalar_type(ctx, inst->type);
            out[i] = type == ctx->ops.type_float ? dxil_const_float(m, type, 0)
                                                 : dxil_const_int(m, type, 0);
        }
        return components != 0 || emit_refuse(ctx, index);

    /* Vectors are their components: nothing to compute */
    case DXIL_IR_OP_CompositeConstructU32x2:
    case DXIL_IR_OP_CompositeConstructU32x3:
    case DXIL_IR_OP_CompositeConstructU32x4:
    case DXIL_IR_OP_CompositeConstructF32x2:
    case DXIL_IR_OP_CompositeConstructF32x3:
    case DXIL_IR_OP_CompositeConstructF32x4:
        if (inst->arg_count != components) {
            return emit_refuse(ctx, index);
        }
        for (i = 0; i < components; i++) {
            out[i] = emit_operand(ctx, &args[i], 0);
            if (out[i] == DXIL_NONE) {
                return emit_refuse(ctx, index);
            }
        }
        return 1;
    case DXIL_IR_OP_CompositeExtractU32x2:
    case DXIL_IR_OP_CompositeExtractU32x3:
    case DXIL_IR_OP_CompositeExtractU32x4:
    case DXIL_IR_OP_CompositeExtractF32x2:
    case DXIL_IR_OP_CompositeExtractF32x3:
    case DXIL_IR_OP_CompositeExtractF32x4:
        if (inst->arg_count != 2 || !emit_small(&args[1], 4, &component)) {
            return emit_refuse(ctx, index);
        }
        out[0] = emit_operand(ctx, &args[0], component);
        return out[0] != DXIL_NONE || emit_refuse(ctx, index);
    case DXIL_IR_OP_CompositeInsertU32x2:
    case DXIL_IR_OP_CompositeInsertU32x3:
    case DXIL_IR_OP_CompositeInsertU32x4:
    case DXIL_IR_OP_CompositeInsertF32x2:
    case DXIL_IR_OP_CompositeInsertF32x3:
    case DXIL_IR_OP_CompositeInsertF32x4:
        if (inst->arg_count != 3 || !emit_small(&args[2], components, &component)) {
            return emit_refuse(ctx, index);
        }
        for (i = 0; i < components; i++) {
            out[i] = i == component ? emit_operand(ctx, &args[1], 0)
                                    : emit_operand(ctx, &args[0], i);
            if (out[i] == DXIL_NONE) {
                return emit_refuse(ctx, index);
            }
        }
        return 1;
    case DXIL_IR_OP_CompositeShuffleU32x2:
    case DXIL_IR_OP_CompositeShuffleU32x3:
    case DXIL_IR_OP_CompositeShuffleU32x4:
    case DXIL_IR_OP_CompositeShuffleF32x2:
    case DXIL_IR_OP_CompositeShuffleF32x3:
    case DXIL_IR_OP_CompositeShuffleF32x4:
        /* Two vectors of this size, then which component of the two laid end to end each
         * component is */
        if (inst->arg_count != 2 + components) {
            return emit_refuse(ctx, index);
        }
        for (i = 0; i < components; i++) {
            if (!emit_small(&args[2 + i], components * 2, &component)) {
                return emit_refuse(ctx, index);
            }
            out[i] = component < components
                         ? emit_operand(ctx, &args[0], component)
                         : emit_operand(ctx, &args[1], component - components);
            if (out[i] == DXIL_NONE) {
                return emit_refuse(ctx, index);
            }
        }
        return 1;

    /* The stage's inputs and outputs */
    case DXIL_IR_OP_GetAttribute:
    case DXIL_IR_OP_GetAttributeU32:
    case DXIL_IR_OP_GetAttributeU1:
        if (emit_attribute(ctx, &args[0], &attribute) && emit_small(&args[1], 2, &component) &&
            attribute == DXIL_IR_ATTRIBUTE_SUBGROUP_LT_MASK) {
            return (emit_given_apart(ctx, inst, attribute, component, &out[0]) &&
                    out[0] != DXIL_NONE) ||
                   emit_refuse(ctx, index);
        }
        if (ctx->program->stage == DXIL_SHADER_COMPUTE) {
            /* Which thread this is: the operation's number goes with the function's place
             * among the four */
            unsigned function;
            if (opcode != DXIL_IR_OP_GetAttributeU32 ||
                !emit_attribute(ctx, &args[0], &attribute) ||
                !emit_small(&args[1], 3, &component) ||
                !emit_thread_function(attribute, &function)) {
                return emit_refuse(ctx, index);
            }
            if (function == EMIT_FN_FLATTENED_THREAD_ID) {
                dxil_value_t operation = dxil_const_int(m, ctx->ops.type_i32, OP_THREAD_ID + 3u);
                out[0] = dxil_inst_call(m, emit_function(ctx, EMIT_FN_FLATTENED_THREAD_ID),
                                        &operation, 1);
            } else {
                out[0] = emit_op(ctx, (enum emit_function)function,
                                 OP_THREAD_ID + (function - EMIT_FN_THREAD_ID),
                                 dxil_const_int(m, ctx->ops.type_i32, component), DXIL_NONE);
            }
            return out[0] != DXIL_NONE || emit_refuse(ctx, index);
        }
        if (!emit_attribute(ctx, &args[0], &attribute) ||
            !emit_small(&args[1], emit_attribute_size(attribute), &component)) {
            return emit_refuse(ctx, index);
        }
        if (emit_given_apart(ctx, inst, attribute, component, &out[0])) {
            return out[0] != DXIL_NONE || emit_refuse(ctx, index);
        }
        if (emit_barycentric(attribute)) {
            attribute = ctx->weights_of[attribute - DXIL_IR_ATTRIBUTE_BARY_COORD_NO_PERSP];
        }
        if (ctx->input_of[attribute] == EMIT_NO_ELEMENT ||
            component >= ctx->result->inputs[ctx->input_of[attribute]].columns) {
            return emit_refuse(ctx, index);
        }
        if (emit_barycentric(attribute)) {
            component++;
        }
        if (ctx->program->stage == DXIL_SHADER_PIXEL && attribute >= DXIL_IR_ATTRIBUTE_PARAM0 &&
            attribute < DXIL_IR_ATTRIBUTE_PARAM0 + 32 &&
            emit_input_way(ctx, attribute) == DXIL_IR_INPUT_PER_VERTEX) {
            /* The parameter as it is at one of the triangle's vertices */
            unsigned vertex;
            if (inst->arg_count < 3 || !emit_small(&args[2], 3, &vertex)) {
                return emit_refuse(ctx, index);
            }
            out[0] = dxil_shader_attribute_at_vertex(m, &ctx->ops, ctx->input_of[attribute], 0,
                                                     component, vertex);
        } else if (ctx->program->stage == DXIL_SHADER_GEOMETRY) {
            /* As one of the vertices given has it: the third operand says which */
            unsigned vertex;
            if (inst->arg_count < 3 || !emit_small(&args[2], 6, &vertex)) {
                return emit_refuse(ctx, index);
            }
            out[0] = dxil_shader_load_input_of_vertex(
                m, &ctx->ops, ctx->result->inputs[ctx->input_of[attribute]].type,
                ctx->input_of[attribute], 0, component, vertex);
        } else {
            out[0] = dxil_shader_load_input(m, &ctx->ops,
                                            ctx->result->inputs[ctx->input_of[attribute]].type,
                                            ctx->input_of[attribute], 0, component);
            if (ctx->program->scale_buffer != 0 && attribute == DXIL_IR_ATTRIBUTE_FRAG_COORD &&
                ctx->program->stage == DXIL_SHADER_PIXEL && component < 2) {
                out[0] = dxil_inst_binop(
                    m, DXIL_MUL, out[0],
                    dxil_inst_extract(m, emit_scale_words(ctx, DXIL_SIGNATURE_FLOAT32, 0, 0xfu), 2));
            }
        }
        /* A truth is read as a number: not zero */
        if (out[0] != DXIL_NONE && opcode == DXIL_IR_OP_GetAttributeU1) {
            out[0] = dxil_inst_compare(m, DXIL_ICMP_NE, out[0],
                                       dxil_const_int(m, ctx->ops.type_i32, 0));
            return out[0] != DXIL_NONE || emit_refuse(ctx, index);
        }
        /* A number asked for as a float, or the other way round, is its bits */
        if (out[0] != DXIL_NONE &&
            dxil_value_type(m, out[0]) != emit_scalar_type(ctx, inst->type)) {
            out[0] = dxil_inst_cast(m, DXIL_BITCAST, out[0], emit_scalar_type(ctx, inst->type));
        }
        return out[0] != DXIL_NONE || emit_refuse(ctx, index);
    case DXIL_IR_OP_SetAttribute:
        if (!emit_attribute(ctx, &args[0], &attribute) ||
            !emit_small(&args[2], emit_attribute_size(attribute), &component)) {
            return emit_refuse(ctx, index);
        }
        if (attribute == DXIL_IR_ATTRIBUTE_POINT_SIZE || attribute == DXIL_IR_ATTRIBUTE_NULL ||
            (attribute == DXIL_IR_ATTRIBUTE_STENCIL_REFERENCE &&
             (ctx->program->pixel_ways & DXIL_IR_PIXEL_NO_STENCIL))) {
            return 1;
        }
        if (attribute == DXIL_IR_ATTRIBUTE_CLIP_DISTANCE ||
            attribute == DXIL_IR_ATTRIBUTE_CULL_DISTANCE) {
            const uint8_t at =
                ctx->distance_out[(attribute - DXIL_IR_ATTRIBUTE_CLIP_DISTANCE) * EMIT_DISTANCES +
                                  component];
            a = emit_operand(ctx, &args[1], 0);
            if (a == DXIL_NONE || at == EMIT_NO_ELEMENT) {
                return emit_refuse(ctx, index);
            }
            dxil_shader_store_output(m, &ctx->ops, DXIL_SIGNATURE_FLOAT32, at / 4u, 0, at % 4u, a);
            return 1;
        }
        if (ctx->output_of[attribute] == EMIT_NO_ELEMENT) {
            return emit_refuse(ctx, index);
        }
        a = emit_operand(ctx, &args[1], 0);
        if (a == DXIL_NONE) {
            return emit_refuse(ctx, index);
        }
        if (attribute == DXIL_IR_ATTRIBUTE_POSITION0 && ctx->program->position_changes != 0) {
            ctx->position[component] = a;
            ctx->position_set |= 1u << component;
            return (ctx->position_set | ctx->position_missing) != 0xfu ||
                   emit_position_changed(ctx) || emit_refuse(ctx, index);
        }
        /* The program's value is a float: an output of integers takes its bits */
        if (ctx->result->outputs[ctx->output_of[attribute]].type != DXIL_SIGNATURE_FLOAT32 &&
            dxil_value_type(m, a) == ctx->ops.type_float) {
            a = dxil_inst_cast(m, DXIL_BITCAST, a, ctx->ops.type_i32);
        }
        dxil_shader_store_output(m, &ctx->ops,
                                 ctx->result->outputs[ctx->output_of[attribute]].type,
                                 ctx->output_of[attribute], 0, component, a);
        return 1;

    /* A hull or domain shader's control points, and what is for the whole patch */
    case DXIL_IR_OP_GetTessGenericAttribute:
    case DXIL_IR_OP_ReadTcsGenericOuputAttribute:
    case DXIL_IR_OP_SetTcsGenericAttribute:
    case DXIL_IR_OP_GetPatch:
    case DXIL_IR_OP_SetPatch:
        return emit_point(ctx, inst, out) || emit_refuse(ctx, index);

    /* A geometry shader's: the outputs as they stand are a vertex, and a strip is ended */
    case DXIL_IR_OP_EmitVertex:
    case DXIL_IR_OP_EmitPrimitive:
        if (ctx->program->stage != DXIL_SHADER_GEOMETRY) {
            return emit_refuse(ctx, index);
        }
        dxil_shader_stream(m, &ctx->ops, opcode == DXIL_IR_OP_EmitPrimitive);
        if (opcode == DXIL_IR_OP_EmitVertex) {
            /* The next vertex starts with nothing said */
            emit_position_fill(ctx);
        }
        return dxil_module_ok(m) || emit_refuse(ctx, index);

    /* The console's user data registers, and constants read through them: words of the
     * buffer the recompiler gathers them in. A register's number is its word; a constant's
     * place is in the instruction's flags (none there: an address worked out as the shader
     * runs, which nothing here can follow). */
    case DXIL_IR_OP_GetUserData:
    case DXIL_IR_OP_ReadConst: {
        dxil_ir_value_t buffer;
        uint32_t word;
        buffer.type = DXIL_IR_TYPE_U32;
        buffer.reserved = 0;
        buffer.payload = ctx->program->user_data_buffer;
        if (opcode == DXIL_IR_OP_GetUserData) {
            if (inst->arg_count != 1 || args[0].type != DXIL_IR_TYPE_SCALAR_REG ||
                args[0].payload > 0xffffu) {
                return emit_refuse(ctx, index);
            }
            word = (uint32_t)args[0].payload;
        } else {
            if (inst->flags == 0) {
                return emit_refuse(ctx, index);
            }
            word = inst->flags;
        }
        if (!emit_buffer(ctx, &buffer, &a)) {
            return emit_refuse(ctx, index);
        }
        c = dxil_shader_raw_buffer_load(
            m, &ctx->ops, DXIL_SIGNATURE_UINT32, a,
            dxil_const_int(m, ctx->ops.type_i32, (uint64_t)word << 2), 1u);
        out[0] = dxil_inst_extract(m, c, 0);
        return out[0] != DXIL_NONE || emit_refuse(ctx, index);
    }

    /* A word of a buffer or a texel of an image changed in one step, and what it was. Of
     * integers: Direct3D has none for floats, nor for 64-bit words without asking more of
     * a device. */
    case DXIL_IR_OP_BufferAtomicIAdd32:
    case DXIL_IR_OP_BufferAtomicISub32:
    case DXIL_IR_OP_BufferAtomicSMin32:
    case DXIL_IR_OP_BufferAtomicUMin32:
    case DXIL_IR_OP_BufferAtomicSMax32:
    case DXIL_IR_OP_BufferAtomicUMax32:
    case DXIL_IR_OP_BufferAtomicInc32:
    case DXIL_IR_OP_BufferAtomicDec32:
    case DXIL_IR_OP_BufferAtomicAnd32:
    case DXIL_IR_OP_BufferAtomicOr32:
    case DXIL_IR_OP_BufferAtomicXor32:
    case DXIL_IR_OP_BufferAtomicSwap32:
    case DXIL_IR_OP_BufferAtomicCmpSwap32:
    case DXIL_IR_OP_ImageAtomicIAdd32:
    case DXIL_IR_OP_ImageAtomicSMin32:
    case DXIL_IR_OP_ImageAtomicUMin32:
    case DXIL_IR_OP_ImageAtomicSMax32:
    case DXIL_IR_OP_ImageAtomicUMax32:
    case DXIL_IR_OP_ImageAtomicInc32:
    case DXIL_IR_OP_ImageAtomicDec32:
    case DXIL_IR_OP_ImageAtomicAnd32:
    case DXIL_IR_OP_ImageAtomicOr32:
    case DXIL_IR_OP_ImageAtomicXor32:
    case DXIL_IR_OP_ImageAtomicExchange32:
    case DXIL_IR_OP_ImageAtomicCmpSwap32: {
        const int of_image = opcode >= DXIL_IR_OP_ImageAtomicIAdd32;
        dxil_value_t coordinates[3];
        dxil_value_t handle;
        dxil_value_t value = DXIL_NONE;
        enum dxil_atomic how = DXIL_ATOMIC_ADD;
        int compare = 0;
        int given = 1; /* the value is an operand */
        coordinates[0] = coordinates[1] = coordinates[2] = DXIL_NONE;
        if (of_image) {
            const unsigned image = (unsigned)(args[0].payload & 0xffffu);
            const dxil_ir_image_t* const described = &ctx->program->images[image];
            unsigned coordinate_count;
            switch (described->kind) {
            case DXIL_RESOURCE_KIND_TEXTURE_1D:
                coordinate_count = 1;
                break;
            case DXIL_RESOURCE_KIND_TEXTURE_1D_ARRAY:
            case DXIL_RESOURCE_KIND_TEXTURE_2D:
                coordinate_count = 2;
                break;
            case DXIL_RESOURCE_KIND_TEXTURE_2D_ARRAY:
            case DXIL_RESOURCE_KIND_TEXTURE_3D:
                coordinate_count = 3;
                break;
            default:
                coordinate_count = 0;
                break;
            }
            if (coordinate_count == 0 ||
                emit_image_place(ctx, described, &args[1], 0, coordinate_count,
                                 coordinates) != coordinate_count) {
                return emit_refuse(ctx, index);
            }
            emit_scaled_place(ctx, image, 0, coordinates);
            handle = ctx->images[image];
        } else {
            if (!emit_buffer(ctx, &args[0], &handle)) {
                return emit_refuse(ctx, index);
            }
            b = emit_operand(ctx, &args[1], 0);
            if (b == DXIL_NONE) {
                return emit_refuse(ctx, index);
            }
            coordinates[0] = emit_word_offset(ctx, b);
        }
        switch (opcode) {
        case DXIL_IR_OP_BufferAtomicISub32:
            how = DXIL_ATOMIC_ADD;
            break;
        case DXIL_IR_OP_BufferAtomicSMin32:
        case DXIL_IR_OP_ImageAtomicSMin32:
            how = DXIL_ATOMIC_SIGNED_MIN;
            break;
        case DXIL_IR_OP_BufferAtomicUMin32:
        case DXIL_IR_OP_ImageAtomicUMin32:
            how = DXIL_ATOMIC_UNSIGNED_MIN;
            break;
        case DXIL_IR_OP_BufferAtomicSMax32:
        case DXIL_IR_OP_ImageAtomicSMax32:
            how = DXIL_ATOMIC_SIGNED_MAX;
            break;
        case DXIL_IR_OP_BufferAtomicUMax32:
        case DXIL_IR_OP_ImageAtomicUMax32:
            how = DXIL_ATOMIC_UNSIGNED_MAX;
            break;
        case DXIL_IR_OP_BufferAtomicInc32:
        case DXIL_IR_OP_ImageAtomicInc32:
            value = dxil_const_int(m, ctx->ops.type_i32, 1);
            given = 0;
            break;
        case DXIL_IR_OP_BufferAtomicDec32:
        case DXIL_IR_OP_ImageAtomicDec32:
            value = dxil_const_int(m, ctx->ops.type_i32, 0xffffffffu);
            given = 0;
            break;
        case DXIL_IR_OP_BufferAtomicAnd32:
        case DXIL_IR_OP_ImageAtomicAnd32:
            how = DXIL_ATOMIC_AND;
            break;
        case DXIL_IR_OP_BufferAtomicOr32:
        case DXIL_IR_OP_ImageAtomicOr32:
            how = DXIL_ATOMIC_OR;
            break;
        case DXIL_IR_OP_BufferAtomicXor32:
        case DXIL_IR_OP_ImageAtomicXor32:
            how = DXIL_ATOMIC_XOR;
            break;
        case DXIL_IR_OP_BufferAtomicSwap32:
        case DXIL_IR_OP_ImageAtomicExchange32:
            how = DXIL_ATOMIC_EXCHANGE;
            break;
        case DXIL_IR_OP_BufferAtomicCmpSwap32:
        case DXIL_IR_OP_ImageAtomicCmpSwap32:
            compare = 1;
            break;
        default:
            break;
        }
        if (given) {
            if (inst->arg_count < 3) {
                return emit_refuse(ctx, index);
            }
            value = emit_operand(ctx, &args[2], 0);
            if (value == DXIL_NONE) {
                return emit_refuse(ctx, index);
            }
            if (opcode == DXIL_IR_OP_BufferAtomicISub32) {
                /* Taking away is adding what is taken, turned round */
                value = dxil_inst_binop(m, DXIL_SUB, dxil_const_int(m, ctx->ops.type_i32, 0),
                                        value);
            }
        }
        if (compare) {
            /* (.., the value to put, the value to find) */
            if (inst->arg_count != 4) {
                return emit_refuse(ctx, index);
            }
            c = emit_operand(ctx, &args[3], 0);
            if (c == DXIL_NONE) {
                return emit_refuse(ctx, index);
            }
            out[0] = dxil_shader_atomic_compare_exchange(m, &ctx->ops, handle, coordinates, c,
                                                         value);
        } else {
            out[0] = dxil_shader_atomic(m, &ctx->ops, handle, how, coordinates, value);
        }
        return out[0] != DXIL_NONE || emit_refuse(ctx, index);
    }

    /* Reads of buffers: the place is counted in 32-bit words */
    case DXIL_IR_OP_ReadConstBuffer:
    case DXIL_IR_OP_LoadBufferU32:
    case DXIL_IR_OP_LoadBufferU32x2:
    case DXIL_IR_OP_LoadBufferU32x3:
    case DXIL_IR_OP_LoadBufferU32x4:
    case DXIL_IR_OP_LoadBufferF32:
    case DXIL_IR_OP_LoadBufferF32x2:
    case DXIL_IR_OP_LoadBufferF32x3:
    case DXIL_IR_OP_LoadBufferF32x4:
        if (components == 0 || !emit_buffer(ctx, &args[0], &a)) {
            return emit_refuse(ctx, index);
        }
        b = emit_operand(ctx, &args[1], 0);
        if (b == DXIL_NONE) {
            return emit_refuse(ctx, index);
        }
        /* One load for all of a vector's components */
        c = dxil_shader_raw_buffer_load(m, &ctx->ops,
                                        emit_scalar_type(ctx, inst->type) == ctx->ops.type_float
                                            ? DXIL_SIGNATURE_FLOAT32
                                            : DXIL_SIGNATURE_UINT32,
                                        a, emit_word_offset(ctx, b), (1u << components) - 1u);
        for (i = 0; i < components; i++) {
            out[i] = dxil_inst_extract(m, c, i);
        }
        return out[0] != DXIL_NONE || emit_refuse(ctx, index);

    /* Writes to buffers: the place counted in the values written, as a read's is */
    case DXIL_IR_OP_StoreBufferU32:
    case DXIL_IR_OP_StoreBufferU32x2:
    case DXIL_IR_OP_StoreBufferU32x3:
    case DXIL_IR_OP_StoreBufferU32x4:
    case DXIL_IR_OP_StoreBufferF32:
    case DXIL_IR_OP_StoreBufferF32x2:
    case DXIL_IR_OP_StoreBufferF32x3:
    case DXIL_IR_OP_StoreBufferF32x4: {
        const unsigned count = emit_components(args[2].type == DXIL_IR_TYPE_OPAQUE &&
                                                       args[2].payload < ctx->program->inst_count
                                                   ? ctx->program->insts[args[2].payload].type
                                                   : args[2].type);
        const int is_float = opcode >= DXIL_IR_OP_StoreBufferF32;
        dxil_value_t values[4];
        if (count == 0 || !emit_buffer(ctx, &args[0], &a)) {
            return emit_refuse(ctx, index);
        }
        b = emit_operand(ctx, &args[1], 0);
        if (b == DXIL_NONE) {
            return emit_refuse(ctx, index);
        }
        for (i = 0; i < 4; i++) {
            values[i] = DXIL_NONE;
            if (i < count) {
                values[i] = emit_operand(ctx, &args[2], i);
                if (values[i] == DXIL_NONE) {
                    return emit_refuse(ctx, index);
                }
            }
        }
        /* One store for all of a vector's components */
        dxil_shader_raw_buffer_store(m, &ctx->ops,
                                     is_float ? DXIL_SIGNATURE_FLOAT32 : DXIL_SIGNATURE_UINT32,
                                     a, emit_word_offset(ctx, b), values, (1u << count) - 1u);
        return dxil_module_ok(m) || emit_refuse(ctx, index);
    }
    case DXIL_IR_OP_StoreBufferU64: {
        /* Two words, the lower first */
        dxil_value_t values[4];
        if (!emit_buffer(ctx, &args[0], &a)) {
            return emit_refuse(ctx, index);
        }
        b = emit_operand(ctx, &args[1], 0);
        c = emit_operand(ctx, &args[2], 0);
        if (b == DXIL_NONE || c == DXIL_NONE) {
            return emit_refuse(ctx, index);
        }
        values[0] = dxil_inst_cast(m, DXIL_TRUNC, c, ctx->ops.type_i32);
        values[1] = dxil_inst_cast(
            m, DXIL_TRUNC,
            dxil_inst_binop(m, DXIL_LSHR, c, dxil_const_int(m, ctx->type_i64, 32)),
            ctx->ops.type_i32);
        values[2] = values[3] = DXIL_NONE;
        dxil_shader_raw_buffer_store(
            m, &ctx->ops, DXIL_SIGNATURE_UINT32, a,
            dxil_inst_binop(m, DXIL_SHL, b, dxil_const_int(m, ctx->ops.type_i32, 3)), values,
            3u);
        return dxil_module_ok(m) || emit_refuse(ctx, index);
    }

    /* Reads of other widths, from the same raw buffers. The place is counted in values of
     * the width read. A buffer is read a 32-bit word at a time, so a byte or a 16-bit value
     * is the word it is in, moved down to it. */
    case DXIL_IR_OP_LoadBufferU8:
    case DXIL_IR_OP_LoadBufferU16: {
        const unsigned narrow = opcode == DXIL_IR_OP_LoadBufferU8 ? 0u : 1u;
        const dxil_type_t i32 = ctx->ops.type_i32;
        if (!emit_buffer(ctx, &args[0], &a)) {
            return emit_refuse(ctx, index);
        }
        b = emit_operand(ctx, &args[1], 0);
        if (b == DXIL_NONE) {
            return emit_refuse(ctx, index);
        }
        /* The place in bytes, the word's place in it, and how many bits into the word */
        if (narrow) {
            b = dxil_inst_binop(m, DXIL_SHL, b, dxil_const_int(m, i32, 1));
        }
        c = dxil_shader_raw_buffer_load(
            m, &ctx->ops, DXIL_SIGNATURE_UINT32, a,
            dxil_inst_binop(m, DXIL_AND, b, dxil_const_int(m, i32, 0xfffffffcu)), 1u);
        out[0] = dxil_inst_binop(
            m, DXIL_AND,
            dxil_inst_binop(
                m, DXIL_LSHR, dxil_inst_extract(m, c, 0),
                dxil_inst_binop(m, DXIL_SHL,
                                dxil_inst_binop(m, DXIL_AND, b, dxil_const_int(m, i32, 3)),
                                dxil_const_int(m, i32, 3))),
            dxil_const_int(m, i32, narrow ? 0xffffu : 0xffu));
        return out[0] != DXIL_NONE || emit_refuse(ctx, index);
    }
    case DXIL_IR_OP_LoadBufferU64:
        /* Two words, the lower first */
        if (!emit_buffer(ctx, &args[0], &a)) {
            return emit_refuse(ctx, index);
        }
        b = emit_operand(ctx, &args[1], 0);
        if (b == DXIL_NONE) {
            return emit_refuse(ctx, index);
        }
        c = dxil_shader_raw_buffer_load(
            m, &ctx->ops, DXIL_SIGNATURE_UINT32, a,
            dxil_inst_binop(m, DXIL_SHL, b, dxil_const_int(m, ctx->ops.type_i32, 3)), 3u);
        out[0] = dxil_inst_binop(
            m, DXIL_OR, dxil_inst_cast(m, DXIL_ZEXT, dxil_inst_extract(m, c, 0), ctx->type_i64),
            dxil_inst_binop(
                m, DXIL_SHL,
                dxil_inst_cast(m, DXIL_ZEXT, dxil_inst_extract(m, c, 1), ctx->type_i64),
                dxil_const_int(m, ctx->type_i64, 32)));
        return out[0] != DXIL_NONE || emit_refuse(ctx, index);

    /* A 64-bit value made of two words (the lower first), and taken apart */
    case DXIL_IR_OP_PackUint2x32:
        a = emit_operand(ctx, &args[0], 0);
        b = emit_operand(ctx, &args[0], 1);
        if (a == DXIL_NONE || b == DXIL_NONE || inst->arg_count != 1) {
            return emit_refuse(ctx, index);
        }
        out[0] = dxil_inst_binop(
            m, DXIL_OR, dxil_inst_cast(m, DXIL_ZEXT, a, ctx->type_i64),
            dxil_inst_binop(m, DXIL_SHL, dxil_inst_cast(m, DXIL_ZEXT, b, ctx->type_i64),
                            dxil_const_int(m, ctx->type_i64, 32)));
        return out[0] != DXIL_NONE || emit_refuse(ctx, index);
    case DXIL_IR_OP_UnpackUint2x32:
        a = emit_operand(ctx, &args[0], 0);
        if (a == DXIL_NONE || inst->arg_count != 1 || components != 2) {
            return emit_refuse(ctx, index);
        }
        out[0] = dxil_inst_cast(m, DXIL_TRUNC, a, ctx->ops.type_i32);
        out[1] = dxil_inst_cast(
            m, DXIL_TRUNC,
            dxil_inst_binop(m, DXIL_LSHR, a, dxil_const_int(m, ctx->type_i64, 32)),
            ctx->ops.type_i32);
        return out[0] != DXIL_NONE || emit_refuse(ctx, index);

    /* One texel read: (image, whole coordinates, the level, the sample) */
    case DXIL_IR_OP_ImageRead: {
        const unsigned image = (unsigned)(args[0].payload & 0xffffu);
        const dxil_ir_image_t* const described = &ctx->program->images[image];
        const int multisampled = described->kind == DXIL_RESOURCE_KIND_TEXTURE_2D_MS ||
                                 described->kind == DXIL_RESOURCE_KIND_TEXTURE_2D_MS_ARRAY;
        const int is_float = described->component == DXIL_SIGNATURE_FLOAT32;
        dxil_value_t coordinates[3];
        dxil_value_t level;
        unsigned coordinate_count;
        switch (described->kind) {
        case DXIL_RESOURCE_KIND_TEXTURE_1D:
            coordinate_count = 1;
            break;
        case DXIL_RESOURCE_KIND_TEXTURE_1D_ARRAY:
        case DXIL_RESOURCE_KIND_TEXTURE_2D:
        case DXIL_RESOURCE_KIND_TEXTURE_2D_MS:
            coordinate_count = 2;
            break;
        case DXIL_RESOURCE_KIND_TEXTURE_2D_ARRAY:
        case DXIL_RESOURCE_KIND_TEXTURE_2D_MS_ARRAY:
        case DXIL_RESOURCE_KIND_TEXTURE_3D:
            coordinate_count = 3;
            break;
        default:
            /* A cube has no texels to read by whole coordinates in Direct3D */
            coordinate_count = 0;
            break;
        }
        /* An image the program also writes has one level to read, and no samples */
        if (coordinate_count == 0 || components != 4 ||
            (described->written &&
             (multisampled || (args[2].type != DXIL_IR_TYPE_VOID &&
                               (args[2].type != DXIL_IR_TYPE_U32 || args[2].payload != 0))))) {
            return emit_refuse(ctx, index);
        }
        coordinates[0] = coordinates[1] = coordinates[2] = DXIL_NONE;
        if (emit_image_place(ctx, described, &args[1], 0, coordinate_count, coordinates) !=
            coordinate_count) {
            return emit_refuse(ctx, index);
        }
        emit_scaled_place(ctx, image, 0, coordinates);
        /* The level of a texture with levels (the first when none is said), the sample of
         * one with samples */
        level = emit_operand(ctx, &args[multisampled ? 3 : 2], 0);
        if (level == DXIL_NONE) {
            if (args[multisampled ? 3 : 2].type != DXIL_IR_TYPE_VOID) {
                return emit_refuse(ctx, index);
            }
            level = dxil_const_int(m, ctx->ops.type_i32, 0);
        }
        if (described->written) {
            level = DXIL_NONE;
        }
        a = dxil_shader_texture_load(m, &ctx->ops,
                                     is_float ? DXIL_SIGNATURE_FLOAT32 : DXIL_SIGNATURE_UINT32,
                                     ctx->images[image], level, coordinates);
        for (i = 0; i < 4; i++) {
            /* The program has every texel as floats: an integer's is its bits */
            out[i] = dxil_inst_extract(m, a, i);
            if (!is_float) {
                out[i] = dxil_inst_cast(m, DXIL_BITCAST, out[i], ctx->ops.type_float);
            }
        }
        return out[0] != DXIL_NONE || emit_refuse(ctx, index);
    }

    /* One texel written: (image, whole coordinates, the level, the sample, four values).
     * At the image's one level. */
    case DXIL_IR_OP_ImageWrite: {
        const unsigned image = (unsigned)(args[0].payload & 0xffffu);
        const dxil_ir_image_t* const described = &ctx->program->images[image];
        const int is_float = described->component == DXIL_SIGNATURE_FLOAT32;
        dxil_value_t coordinates[3];
        dxil_value_t values[4];
        unsigned coordinate_count;
        switch (described->kind) {
        case DXIL_RESOURCE_KIND_TEXTURE_1D:
            coordinate_count = 1;
            break;
        case DXIL_RESOURCE_KIND_TEXTURE_1D_ARRAY:
        case DXIL_RESOURCE_KIND_TEXTURE_2D:
            coordinate_count = 2;
            break;
        case DXIL_RESOURCE_KIND_TEXTURE_2D_ARRAY:
        case DXIL_RESOURCE_KIND_TEXTURE_3D:
            coordinate_count = 3;
            break;
        default:
            coordinate_count = 0;
            break;
        }
        if (coordinate_count == 0 || args[3].type != DXIL_IR_TYPE_VOID ||
            (args[2].type != DXIL_IR_TYPE_VOID &&
             (args[2].type != DXIL_IR_TYPE_U32 || args[2].payload != 0))) {
            return emit_refuse(ctx, index);
        }
        coordinates[0] = coordinates[1] = coordinates[2] = DXIL_NONE;
        if (emit_image_place(ctx, described, &args[1], 0, coordinate_count, coordinates) !=
            coordinate_count) {
            return emit_refuse(ctx, index);
        }
        emit_scaled_place(ctx, image, 1, coordinates);
        for (i = 0; i < 4; i++) {
            /* The program has every texel as floats: an integer's is its bits */
            values[i] = emit_operand(ctx, &args[4], i);
            if (values[i] == DXIL_NONE) {
                return emit_refuse(ctx, index);
            }
            if (!is_float) {
                values[i] = dxil_inst_cast(m, DXIL_BITCAST, values[i], ctx->ops.type_i32);
            }
        }
        dxil_shader_texture_store(m, &ctx->ops,
                                  is_float ? DXIL_SIGNATURE_FLOAT32 : DXIL_SIGNATURE_UINT32,
                                  ctx->images[image], coordinates, values);
        return dxil_module_ok(m) || emit_refuse(ctx, index);
    }

    /* Words taken apart into the numbers packed in them */
    case DXIL_IR_OP_UnpackUnorm2x16:
    case DXIL_IR_OP_UnpackSnorm2x16:
    case DXIL_IR_OP_UnpackUint2x16:
    case DXIL_IR_OP_UnpackSint2x16:
    case DXIL_IR_OP_UnpackHalf2x16:
    case DXIL_IR_OP_UnpackUnorm4x8:
    case DXIL_IR_OP_UnpackSnorm4x8:
    case DXIL_IR_OP_UnpackUint4x8:
    case DXIL_IR_OP_UnpackSint4x8: {
        const unsigned bits = components == 2 ? 16u : 8u;
        const int is_signed = opcode == DXIL_IR_OP_UnpackSnorm2x16 ||
                              opcode == DXIL_IR_OP_UnpackSint2x16 ||
                              opcode == DXIL_IR_OP_UnpackSnorm4x8 ||
                              opcode == DXIL_IR_OP_UnpackSint4x8;
        const int normalized = opcode == DXIL_IR_OP_UnpackUnorm2x16 ||
                               opcode == DXIL_IR_OP_UnpackSnorm2x16 ||
                               opcode == DXIL_IR_OP_UnpackUnorm4x8 ||
                               opcode == DXIL_IR_OP_UnpackSnorm4x8;
        a = emit_operand(ctx, &args[0], 0);
        if (a == DXIL_NONE || (components != 2 && components != 4) || inst->arg_count != 1) {
            return emit_refuse(ctx, index);
        }
        for (i = 0; i < components; i++) {
            dxil_value_t field;
            if (is_signed) {
                /* The field to the top of the word, then down again with its sign */
                field = dxil_inst_binop(
                    m, DXIL_ASHR,
                    dxil_inst_binop(m, DXIL_SHL, a,
                                    dxil_const_int(m, ctx->ops.type_i32, 32u - bits * (i + 1))),
                    dxil_const_int(m, ctx->ops.type_i32, 32u - bits));
            } else {
                field = dxil_inst_binop(
                    m, DXIL_AND,
                    dxil_inst_binop(m, DXIL_LSHR, a,
                                    dxil_const_int(m, ctx->ops.type_i32, bits * i)),
                    dxil_const_int(m, ctx->ops.type_i32, (1u << bits) - 1u));
            }
            if (opcode == DXIL_IR_OP_UnpackHalf2x16) {
                field = emit_op(ctx, EMIT_FN_F16_TO_F32, OP_F16_TO_F32, field, DXIL_NONE);
            } else if (normalized && is_signed) {
                /* Over the largest positive value, and no less than -1: the most negative
                 * value is -1 too */
                const uint32_t scale = bits == 16 ? 0x46fffe00u : 0x42fe0000u;
                field = dxil_inst_binop(m, DXIL_SDIV,
                                        dxil_inst_cast(m, DXIL_SITOFP, field,
                                                       ctx->ops.type_float),
                                        dxil_const_float(m, ctx->ops.type_float, scale));
                field = emit_op(ctx, EMIT_FN_BINARY_F32, OP_FMAX, field,
                                dxil_const_float(m, ctx->ops.type_float, 0xbf800000u));
            } else if (normalized) {
                const uint32_t scale = bits == 16 ? 0x477fff00u : 0x437f0000u;
                field = dxil_inst_binop(m, DXIL_SDIV,
                                        dxil_inst_cast(m, DXIL_UITOFP, field,
                                                       ctx->ops.type_float),
                                        dxil_const_float(m, ctx->ops.type_float, scale));
            } else {
                /* The integers are handed on as a float's bits, as every value of this
                 * family is a float to the program */
                field = dxil_inst_cast(m, DXIL_BITCAST, field, ctx->ops.type_float);
            }
            out[i] = field;
        }
        return out[0] != DXIL_NONE || emit_refuse(ctx, index);
    }

    /* A texture sampled with each texel compared first: (image and sampler, coordinates,
     * the value to compare with, a bias or the level, an offset). Direct3D at this level of
     * DXIL has that at the filter's own level and at the first level, and no other. */
    case DXIL_IR_OP_ImageSampleDrefImplicitLod:
    case DXIL_IR_OP_ImageSampleDrefExplicitLod: {
        const unsigned image = (unsigned)(args[0].payload & 0xffffu);
        const unsigned sampler = (unsigned)(args[0].payload >> 16);
        const dxil_ir_image_t* const described = &ctx->program->images[image];
        const dxil_ir_value_t* constant;
        dxil_value_t coordinates[4];
        dxil_value_t offsets[3];
        unsigned coordinate_count;
        unsigned offset_count;
        unsigned given = 0;
        int level_zero = 0;
        coordinate_count = emit_image_coordinates(described->kind, &offset_count);
        if (inst->arg_count != 5 || coordinate_count == 0 ||
            described->component != DXIL_SIGNATURE_FLOAT32 || components != 4) {
            return emit_refuse(ctx, index);
        }
        if (opcode == DXIL_IR_OP_ImageSampleDrefExplicitLod) {
            /* Direct3D has the first level alone here, whichever is said: shadow maps have no
             * other */
            level_zero = 1;
        } else if (ctx->program->stage != DXIL_SHADER_PIXEL) {
            level_zero = 1; /* as a sample that compares nothing, below */
        }
        coordinates[0] = coordinates[1] = coordinates[2] = coordinates[3] = DXIL_NONE;
        a = emit_operand(ctx, &args[2], 0);
        if (a == DXIL_NONE ||
            emit_image_place(ctx, described, &args[1], 1, coordinate_count, coordinates) !=
                coordinate_count) {
            return emit_refuse(ctx, index);
        }
        constant = emit_constant_offset(ctx, &args[4], &given);
        for (i = 0; i < 3; i++) {
            if (i >= offset_count) {
                offsets[i] = DXIL_NONE;
            } else if (constant && i < given) {
                offsets[i] = dxil_const_int(m, ctx->ops.type_i32, constant[i].payload);
            } else {
                offsets[i] = dxil_const_int(m, ctx->ops.type_i32, 0);
            }
        }
        a = dxil_shader_sample_compare(m, &ctx->ops, level_zero, ctx->images[image],
                                       ctx->comparers[sampler], coordinates, offsets, a);
        /* One result, and zeros beside it */
        out[0] = dxil_inst_extract(m, a, 0);
        out[1] = out[2] = out[3] = dxil_const_float(m, ctx->ops.type_float, 0);
        return out[0] != DXIL_NONE || emit_refuse(ctx, index);
    }

    /* A texture sampled at the level given rates of change make: (image and sampler,
     * coordinates, the rates across, the rates down, an offset, a least level) */
    case DXIL_IR_OP_ImageGradient: {
        const unsigned image = (unsigned)(args[0].payload & 0xffffu);
        const unsigned sampler = (unsigned)(args[0].payload >> 16);
        const dxil_ir_image_t* const described = &ctx->program->images[image];
        const dxil_ir_value_t* constant;
        dxil_value_t coordinates[4];
        dxil_value_t offsets[3];
        dxil_value_t ddx[3];
        dxil_value_t ddy[3];
        dxil_value_t least = DXIL_NONE;
        unsigned coordinate_count;
        unsigned offset_count;
        unsigned given = 0;
        coordinate_count = emit_image_coordinates(described->kind, &offset_count);
        if (inst->arg_count != 6 || coordinate_count == 0 || components != 4) {
            return emit_refuse(ctx, index);
        }
        if (described->component != DXIL_SIGNATURE_FLOAT32) {
            return emit_whole_sample(ctx, image, &args[1], NULL, out) || emit_refuse(ctx, index);
        }
        coordinates[0] = coordinates[1] = coordinates[2] = coordinates[3] = DXIL_NONE;
        if (emit_image_place(ctx, described, &args[1], 1, coordinate_count, coordinates) !=
            coordinate_count) {
            return emit_refuse(ctx, index);
        }
        /* As many rates as the texture has directions; a 1D image's second is none */
        for (i = 0; i < 3; i++) {
            ddx[i] = ddy[i] = DXIL_NONE;
            if (i < offset_count) {
                if (i == 1 && (described->lowered == DXIL_IR_IMAGE_FROM_1D ||
                               described->lowered == DXIL_IR_IMAGE_FROM_1D_ARRAY)) {
                    ddx[i] = ddy[i] = dxil_const_float(m, ctx->ops.type_float, 0);
                } else {
                    ddx[i] = emit_operand(ctx, &args[2], i);
                    ddy[i] = emit_operand(ctx, &args[3], i);
                    if (ddx[i] == DXIL_NONE || ddy[i] == DXIL_NONE) {
                        return emit_refuse(ctx, index);
                    }
                }
            }
        }
        if (args[5].type != DXIL_IR_TYPE_VOID) {
            least = emit_operand(ctx, &args[5], 0);
            if (least == DXIL_NONE) {
                return emit_refuse(ctx, index);
            }
        }
        constant = emit_constant_offset(ctx, &args[4], &given);
        for (i = 0; i < 3; i++) {
            if (i >= offset_count) {
                offsets[i] = DXIL_NONE;
            } else if (constant && i < given) {
                offsets[i] = dxil_const_int(m, ctx->ops.type_i32, constant[i].payload);
            } else {
                offsets[i] = dxil_const_int(m, ctx->ops.type_i32, 0);
            }
        }
        a = dxil_shader_sample_gradient(m, &ctx->ops, ctx->images[image],
                                        ctx->samplers[sampler], coordinates, offsets, ddx, ddy,
                                        least);
        for (i = 0; i < 4; i++) {
            out[i] = dxil_inst_extract(m, a, i);
        }
        return out[0] != DXIL_NONE || emit_refuse(ctx, index);
    }

    /* The four texels a filter would mix, one channel of each (the instruction's flags say
     * which), or each compared: (image and sampler, coordinates, an offset[, the value to
     * compare with]). The offset need not be constants here. */
    case DXIL_IR_OP_ImageGather:
    case DXIL_IR_OP_ImageGatherDref: {
        const unsigned image = (unsigned)(args[0].payload & 0xffffu);
        const unsigned sampler = (unsigned)(args[0].payload >> 16);
        const dxil_ir_image_t* const described = &ctx->program->images[image];
        const int compare = opcode == DXIL_IR_OP_ImageGatherDref;
        const int is_float = described->component == DXIL_SIGNATURE_FLOAT32;
        const dxil_ir_value_t* constant;
        dxil_value_t coordinates[4];
        dxil_value_t offsets[2];
        dxil_value_t reference = DXIL_NONE;
        unsigned coordinate_count;
        unsigned offset_count;
        unsigned given = 0;
        coordinate_count = emit_image_coordinates(described->kind, &offset_count);
        /* Of 2D textures and their arrays (a cube is one here), as Direct3D has it */
        if (inst->arg_count != (compare ? 4u : 3u) || coordinate_count == 0 ||
            offset_count != 2 || components != 4 || (compare && !is_float)) {
            return emit_refuse(ctx, index);
        }
        coordinates[0] = coordinates[1] = coordinates[2] = coordinates[3] = DXIL_NONE;
        if (emit_image_place(ctx, described, &args[1], 1, coordinate_count, coordinates) !=
            coordinate_count) {
            return emit_refuse(ctx, index);
        }
        if (compare) {
            reference = emit_operand(ctx, &args[3], 0);
            if (reference == DXIL_NONE) {
                return emit_refuse(ctx, index);
            }
        }
        constant = emit_constant_offset(ctx, &args[2], &given);
        for (i = 0; i < 2; i++) {
            if (constant) {
                offsets[i] = dxil_const_int(m, ctx->ops.type_i32,
                                            i < given ? constant[i].payload : 0);
            } else if (args[2].type == DXIL_IR_TYPE_VOID) {
                offsets[i] = dxil_const_int(m, ctx->ops.type_i32, 0);
            } else {
                offsets[i] = emit_operand(ctx, &args[2], i);
                if (offsets[i] == DXIL_NONE) {
                    return emit_refuse(ctx, index);
                }
            }
        }
        a = dxil_shader_gather(m, &ctx->ops,
                               is_float ? DXIL_SIGNATURE_FLOAT32 : DXIL_SIGNATURE_UINT32,
                               ctx->images[image],
                               compare ? ctx->comparers[sampler] : ctx->samplers[sampler],
                               coordinates, offsets, (inst->flags >> 6) & 3u, reference);
        for (i = 0; i < 4; i++) {
            out[i] = dxil_inst_extract(m, a, i);
            if (!is_float) {
                out[i] = dxil_inst_cast(m, DXIL_BITCAST, out[i], ctx->ops.type_float);
            }
        }
        return out[0] != DXIL_NONE || emit_refuse(ctx, index);
    }

    /* An image's size at a level, and how many levels it has: (image, the level, whether
     * the levels are wanted). As the console's image: a 1D image has a width alone, a 1D
     * array a width and its layers. */
    case DXIL_IR_OP_ImageQueryDimensions: {
        const unsigned image = (unsigned)(args[0].payload & 0xffffu);
        const dxil_ir_image_t* const described = &ctx->program->images[image];
        const int multisampled = described->kind == DXIL_RESOURCE_KIND_TEXTURE_2D_MS ||
                                 described->kind == DXIL_RESOURCE_KIND_TEXTURE_2D_MS_ARRAY;
        const dxil_value_t zero = dxil_const_int(m, ctx->ops.type_i32, 0);
        dxil_value_t level;
        if (components != 4 || args[2].type != DXIL_IR_TYPE_U1) {
            return emit_refuse(ctx, index);
        }
        /* A multisampled texture has one level, and is not asked about another; nor is one
         * the program writes */
        level = multisampled || described->written ? dxil_const_undef(m, ctx->ops.type_i32)
                                                   : emit_operand(ctx, &args[1], 0);
        if (level == DXIL_NONE) {
            return emit_refuse(ctx, index);
        }
        a = dxil_shader_dimensions(m, &ctx->ops, ctx->images[image], level);
        out[0] = dxil_inst_extract(m, a, 0);
        out[1] = out[2] = zero;
        switch (described->kind) {
        case DXIL_RESOURCE_KIND_TEXTURE_2D:
        case DXIL_RESOURCE_KIND_TEXTURE_2D_MS:
            if (described->lowered != DXIL_IR_IMAGE_FROM_1D) {
                out[1] = dxil_inst_extract(m, a, 1);
            }
            break;
        case DXIL_RESOURCE_KIND_TEXTURE_2D_ARRAY:
        case DXIL_RESOURCE_KIND_TEXTURE_2D_MS_ARRAY:
        case DXIL_RESOURCE_KIND_TEXTURE_3D:
            if (described->lowered == DXIL_IR_IMAGE_FROM_1D_ARRAY) {
                out[1] = dxil_inst_extract(m, a, 2);
            } else {
                out[1] = dxil_inst_extract(m, a, 1);
                out[2] = dxil_inst_extract(m, a, 2);
            }
            break;
        default:
            return emit_refuse(ctx, index);
        }
        emit_unscaled_size(ctx, image, out);
        /* The levels where they are wanted; a multisampled texture's fourth number is its
         * samples, not levels: it has one */
        out[3] = !args[2].payload                      ? zero
                 : multisampled || described->written ? dxil_const_int(m, ctx->ops.type_i32, 1)
                                                      : dxil_inst_extract(m, a, 3);
        return out[0] != DXIL_NONE || emit_refuse(ctx, index);
    }

    /* The level a sample would be taken from: (image and sampler, coordinates). Two
     * numbers: the level kept to those the texture has, and as worked out. */
    case DXIL_IR_OP_ImageQueryLod: {
        const unsigned image = (unsigned)(args[0].payload & 0xffffu);
        const unsigned sampler = (unsigned)(args[0].payload >> 16);
        const dxil_ir_image_t* const described = &ctx->program->images[image];
        dxil_value_t coordinates[4];
        unsigned coordinate_count;
        unsigned offset_count;
        coordinate_count = emit_image_coordinates(described->kind, &offset_count);
        if (inst->arg_count != 2 || coordinate_count == 0 || components != 4) {
            return emit_refuse(ctx, index);
        }
        if (ctx->program->stage != DXIL_SHADER_PIXEL) {
            /* Where nothing changes between pixels it is the first */
            out[0] = out[1] = out[2] = out[3] = dxil_const_float(m, ctx->ops.type_float, 0);
            return 1;
        }
        coordinates[0] = coordinates[1] = coordinates[2] = coordinates[3] = DXIL_NONE;
        if (emit_image_place(ctx, described, &args[1], 1, coordinate_count, coordinates) !=
            coordinate_count) {
            return emit_refuse(ctx, index);
        }
        /* An array's layer is no part of it */
        for (i = offset_count; i < 3; i++) {
            coordinates[i] = DXIL_NONE;
        }
        out[0] = dxil_shader_level_of_detail(m, &ctx->ops, ctx->images[image],
                                             ctx->samplers[sampler], coordinates, 1);
        out[1] = dxil_shader_level_of_detail(m, &ctx->ops, ctx->images[image],
                                             ctx->samplers[sampler], coordinates, 0);
        out[2] = out[3] = dxil_const_float(m, ctx->ops.type_float, 0);
        return out[0] != DXIL_NONE || emit_refuse(ctx, index);
    }

    /* A texture sampled: (image and sampler, coordinates, a bias or the level, an offset) */
    case DXIL_IR_OP_ImageSampleImplicitLod:
    case DXIL_IR_OP_ImageSampleExplicitLod: {
        const unsigned image = (unsigned)(args[0].payload & 0xffffu);
        const unsigned sampler = (unsigned)(args[0].payload >> 16);
        const dxil_ir_image_t* const described = &ctx->program->images[image];
        const dxil_ir_value_t* constant;
        dxil_value_t coordinates[4];
        dxil_value_t offsets[3];
        dxil_value_t extra = DXIL_NONE;
        enum dxil_sample how;
        unsigned coordinate_count;
        unsigned offset_count;
        unsigned given = 0;
        coordinate_count = emit_image_coordinates(described->kind, &offset_count);
        if (coordinate_count == 0 || components != 4) {
            return emit_refuse(ctx, index);
        }
        if (described->component != DXIL_SIGNATURE_FLOAT32) {
            return emit_whole_sample(ctx, image, &args[1],
                                     opcode == DXIL_IR_OP_ImageSampleExplicitLod ? &args[2] : NULL,
                                     out) ||
                   emit_refuse(ctx, index);
        }
        coordinates[0] = coordinates[1] = coordinates[2] = coordinates[3] = DXIL_NONE;
        if (emit_image_place(ctx, described, &args[1], 1, coordinate_count, coordinates) !=
            coordinate_count) {
            return emit_refuse(ctx, index);
        }
        if (opcode == DXIL_IR_OP_ImageSampleExplicitLod) {
            how = DXIL_SAMPLE_LEVEL;
            extra = emit_operand(ctx, &args[2], 0);
            if (extra == DXIL_NONE) {
                return emit_refuse(ctx, index);
            }
        } else {
            /* The level from how the coordinates change between pixels: a pixel shader's. In
             * another nothing changes, which is the first level. */
            const int pixel = ctx->program->stage == DXIL_SHADER_PIXEL;
            how = pixel ? DXIL_SAMPLE : DXIL_SAMPLE_LEVEL;
            if (args[2].type != DXIL_IR_TYPE_VOID) {
                how = pixel ? DXIL_SAMPLE_BIAS : DXIL_SAMPLE_LEVEL;
                extra = emit_operand(ctx, &args[2], 0);
                if (extra == DXIL_NONE) {
                    return emit_refuse(ctx, index);
                }
            } else if (!pixel) {
                extra = dxil_const_float(m, ctx->ops.type_float, 0);
            }
        }
        constant = emit_constant_offset(ctx, &args[3], &given);
        for (i = 0; i < 3; i++) {
            if (i >= offset_count) {
                offsets[i] = DXIL_NONE;
            } else if (constant && i < given) {
                offsets[i] = dxil_const_int(m, ctx->ops.type_i32, constant[i].payload);
            } else {
                offsets[i] = dxil_const_int(m, ctx->ops.type_i32, 0);
            }
        }
        a = dxil_shader_sample(m, &ctx->ops, how, ctx->images[image], ctx->samplers[sampler],
                               coordinates, offsets, extra);
        for (i = 0; i < 4; i++) {
            out[i] = dxil_inst_extract(m, a, i);
        }
        return out[0] != DXIL_NONE || emit_refuse(ctx, index);
    }

    /* What the group's threads wait for. Threads that are in no group have no shared memory
     * to wait for, and none to wait with. */
    case DXIL_IR_OP_Barrier:
    case DXIL_IR_OP_SubgroupBarrier:
    case DXIL_IR_OP_WorkgroupMemoryBarrier:
    case DXIL_IR_OP_DeviceMemoryBarrier: {
        const int is_group = ctx->program->stage == DXIL_SHADER_COMPUTE;
        const unsigned what = opcode == DXIL_IR_OP_Barrier ? BARRIER_THREADS | BARRIER_SHARED
                              : opcode == DXIL_IR_OP_SubgroupBarrier
                                  ? BARRIER_SHARED
                                  : BARRIER_WRITTEN | (is_group ? BARRIER_SHARED : 0u);
        if (!is_group && (what & BARRIER_WRITTEN) == 0) {
            return emit_refuse(ctx, index);
        }
        emit_op(ctx, EMIT_FN_BARRIER, OP_BARRIER, emit_i32(ctx, what), DXIL_NONE);
        return dxil_module_ok(m) || emit_refuse(ctx, index);
    }

    /* A byte or 16 bits written: a buffer is written a word at a time, so the word's other
     * bits are kept, whoever else changes them meanwhile */
    case DXIL_IR_OP_StoreBufferU8:
    case DXIL_IR_OP_StoreBufferU16: {
        const uint32_t ones = opcode == DXIL_IR_OP_StoreBufferU8 ? 0xffu : 0xffffu;
        dxil_value_t coordinates[3];
        dxil_value_t bit;
        if (!emit_buffer(ctx, &args[0], &a)) {
            return emit_refuse(ctx, index);
        }
        b = emit_operand(ctx, &args[1], 0);
        c = emit_operand(ctx, &args[2], 0);
        if (b == DXIL_NONE || c == DXIL_NONE) {
            return emit_refuse(ctx, index);
        }
        if (opcode == DXIL_IR_OP_StoreBufferU16) {
            b = emit_with(ctx, DXIL_SHL, b, 1);
        }
        bit = emit_with(ctx, DXIL_SHL, emit_with(ctx, DXIL_AND, b, 3), 3);
        coordinates[0] = emit_with(ctx, DXIL_AND, b, 0xfffffffcu);
        coordinates[1] = coordinates[2] = DXIL_NONE;
        dxil_shader_atomic(
            m, &ctx->ops, a, DXIL_ATOMIC_AND, coordinates,
            emit_with(ctx, DXIL_XOR, dxil_inst_binop(m, DXIL_SHL, emit_i32(ctx, ones), bit),
                      0xffffffffu));
        dxil_shader_atomic(
            m, &ctx->ops, a, DXIL_ATOMIC_OR, coordinates,
            dxil_inst_binop(m, DXIL_SHL, c, bit));
        return dxil_module_ok(m) || emit_refuse(ctx, index);
    }

    /* (value, what to put in it, the first bit, how many) */
    case DXIL_IR_OP_BitFieldInsert32:
    case DXIL_IR_OP_BitFieldInsert64: {
        unsigned bits;
        dxil_value_t first;
        if (inst->arg_count != 4 || !emit_small(&args[3], 64, &bits)) {
            return emit_refuse(ctx, index);
        }
        a = emit_operand(ctx, &args[0], 0);
        b = emit_operand(ctx, &args[1], 0);
        first = emit_operand(ctx, &args[2], 0);
        if (a == DXIL_NONE || b == DXIL_NONE || first == DXIL_NONE) {
            return emit_refuse(ctx, index);
        }
        if (bits == 0) {
            out[0] = a;
        } else if (opcode == DXIL_IR_OP_BitFieldInsert32) {
            dxil_value_t arguments[5];
            if (bits >= 32) {
                out[0] = b;
                return 1;
            }
            arguments[0] = emit_i32(ctx, OP_BFI);
            arguments[1] = emit_i32(ctx, bits);
            arguments[2] = first;
            arguments[3] = b;
            arguments[4] = a;
            out[0] = dxil_inst_call(m, emit_function(ctx, EMIT_FN_QUATERNARY_I32), arguments, 5);
        } else {
            const dxil_value_t ones =
                dxil_const_int(m, ctx->type_i64, ~(uint64_t)0 >> (64u - bits));
            first = dxil_inst_cast(m, DXIL_ZEXT, first, ctx->type_i64);
            c = dxil_inst_binop(m, DXIL_XOR, dxil_inst_binop(m, DXIL_SHL, ones, first),
                                dxil_const_int(m, ctx->type_i64, ~(uint64_t)0));
            b = dxil_inst_binop(m, DXIL_SHL, dxil_inst_binop(m, DXIL_AND, b, ones), first);
            out[0] = dxil_inst_binop(m, DXIL_OR, dxil_inst_binop(m, DXIL_AND, a, c), b);
        }
        return out[0] != DXIL_NONE || emit_refuse(ctx, index);
    }

    case DXIL_IR_OP_PackDouble2x32:
        a = emit_operand(ctx, &args[0], 0);
        b = emit_operand(ctx, &args[0], 1);
        if (a == DXIL_NONE || b == DXIL_NONE) {
            return emit_refuse(ctx, index);
        }
        out[0] = emit_op(ctx, EMIT_FN_MAKE_DOUBLE, OP_MAKE_DOUBLE, a, b);
        return out[0] != DXIL_NONE || emit_refuse(ctx, index);
    case DXIL_IR_OP_UnpackDouble2x32:
        a = emit_operand(ctx, &args[0], 0);
        if (a == DXIL_NONE || components != 2) {
            return emit_refuse(ctx, index);
        }
        c = emit_op(ctx, EMIT_FN_SPLIT_DOUBLE, OP_SPLIT_DOUBLE, a, DXIL_NONE);
        out[0] = dxil_inst_extract(m, c, 0);
        out[1] = dxil_inst_extract(m, c, 1);
        return out[0] != DXIL_NONE || emit_refuse(ctx, index);

    case DXIL_IR_OP_UnpackUfloat10_11_11:
    case DXIL_IR_OP_UnpackUnorm2_10_10_10:
    case DXIL_IR_OP_UnpackSnorm2_10_10_10:
    case DXIL_IR_OP_UnpackUint2_10_10_10:
    case DXIL_IR_OP_UnpackSint2_10_10_10: {
        emit_layout_t layout;
        a = emit_operand(ctx, &args[0], 0);
        if (a == DXIL_NONE || !emit_pack_layout(opcode, &layout) || components != layout.count) {
            return emit_refuse(ctx, index);
        }
        return emit_unpack(ctx, &layout,
                           opcode == DXIL_IR_OP_UnpackSnorm2_10_10_10 ||
                               opcode == DXIL_IR_OP_UnpackSint2_10_10_10,
                           a, out) ||
               emit_refuse(ctx, index);
    }

    case DXIL_IR_OP_Discard:
    case DXIL_IR_OP_DiscardCond: {
        /* The pixel is dropped, always or on a condition; a pixel shader's alone */
        dxil_value_t arguments[2];
        if (ctx->program->stage != DXIL_SHADER_PIXEL) {
            return emit_refuse(ctx, index);
        }
        arguments[0] = dxil_const_int(m, ctx->ops.type_i32, OP_DISCARD);
        arguments[1] = opcode == DXIL_IR_OP_Discard ? dxil_const_int(m, ctx->type_i1, 1)
                                                    : emit_operand(ctx, &args[0], 0);
        if (arguments[1] == DXIL_NONE) {
            return emit_refuse(ctx, index);
        }
        dxil_inst_call(m, emit_function(ctx, EMIT_FN_DISCARD), arguments, 2);
        return 1;
    }
    default:
        break;
    }

    if (opcode == DXIL_IR_OP_LaneId) {
        out[0] = emit_lane_index(ctx);
        return out[0] != DXIL_NONE || emit_refuse(ctx, index);
    }

    if (emit_is_shared(opcode)) {
        return emit_shared(ctx, index);
    }
    {
        emit_layout_t layout;
        if (emit_pack_layout(opcode, &layout) && inst->arg_count == 1) {
            out[0] = emit_pack(ctx, &layout, &args[0]);
            return out[0] != DXIL_NONE || emit_refuse(ctx, index);
        }
    }

    /* The rest give one value from one, two or three */
    if (components != 1 || inst->arg_count < 1 || inst->arg_count > 3) {
        return emit_refuse(ctx, index);
    }
    a = emit_operand(ctx, &args[0], 0);
    b = inst->arg_count > 1 ? emit_operand(ctx, &args[1], 0) : DXIL_NONE;
    c = inst->arg_count > 2 ? emit_operand(ctx, &args[2], 0) : DXIL_NONE;
    if (a == DXIL_NONE || (inst->arg_count > 1 && b == DXIL_NONE) ||
        (inst->arg_count > 2 && c == DXIL_NONE)) {
        return emit_refuse(ctx, index);
    }
    out[0] = DXIL_NONE;
    if ((op = emit_binop_of(opcode)) >= 0 && inst->arg_count == 2) {
        out[0] = dxil_inst_binop(m, (enum dxil_binop)op, a, b);
    } else if ((op = (int)emit_compare_of(opcode)) != 0 && inst->arg_count == 2) {
        out[0] = dxil_inst_compare(m, (enum dxil_compare)op, a, b);
    } else if ((op = emit_cast_of(opcode)) >= 0 && inst->arg_count == 1) {
        out[0] = dxil_inst_cast(m, (enum dxil_cast)op, a, emit_scalar_type(ctx, inst->type));
    } else if ((op = (int)emit_unary_of(opcode)) != 0 && inst->arg_count == 1) {
        out[0] = emit_op(ctx, EMIT_FN_UNARY_F32, (unsigned)op, a, DXIL_NONE);
    } else {
        switch (opcode) {
        case DXIL_IR_OP_SelectU1:
        case DXIL_IR_OP_SelectU32:
        case DXIL_IR_OP_SelectF32:
        case DXIL_IR_OP_SelectU64:
            if (inst->arg_count == 3) {
                out[0] = dxil_inst_select(m, a, b, c);
            }
            break;
        case DXIL_IR_OP_INeg32:
            out[0] = dxil_inst_binop(m, DXIL_SUB, dxil_const_int(m, ctx->ops.type_i32, 0), a);
            break;
        /* The lanes: the pixels or vertices a shader is run on together. Direct3D's lanes
         * are taken for the console's, as the SPIR-V backend takes Vulkan's: a value of
         * this lane's as another lane has it, by that lane's number. */
        case DXIL_IR_OP_Shuffle:
        case DXIL_IR_OP_ReadLane:
            if (inst->arg_count == 2) {
                out[0] = emit_op(ctx, EMIT_FN_READ_LANE_AT, OP_READ_LANE_AT, a, b);
            }
            break;
        case DXIL_IR_OP_ShuffleXor:
            /* The lane whose number is this one's with bits turned over */
            if (inst->arg_count == 2) {
                out[0] = emit_op(
                    ctx, EMIT_FN_READ_LANE_AT, OP_READ_LANE_AT, a,
                    dxil_inst_binop(m, DXIL_XOR, emit_lane_index(ctx), b));
            }
            break;
        case DXIL_IR_OP_ReadFirstLane:
            out[0] = emit_op(ctx, EMIT_FN_READ_LANE_FIRST, OP_READ_LANE_FIRST, a, DXIL_NONE);
            break;
        case DXIL_IR_OP_QuadBroadcast:
            /* One of the four pixels drawn together, by its place among them: a pixel
             * shader's */
            if (inst->arg_count == 2 && ctx->program->stage == DXIL_SHADER_PIXEL) {
                out[0] = emit_op(ctx, EMIT_FN_QUAD_READ_LANE_AT, OP_QUAD_READ_LANE_AT, a, b);
            }
            break;
        /* Between the widths: a narrow value is in 32 bits with nothing above it, so
         * widening one without its sign is nothing to do, and narrowing cuts */
        case DXIL_IR_OP_ConvertU32U8:
        case DXIL_IR_OP_ConvertU32U16:
        case DXIL_IR_OP_BitCastU16F16:
        case DXIL_IR_OP_BitCastF16U16:
            out[0] = a;
            break;
        case DXIL_IR_OP_ConvertU8U32:
            out[0] = dxil_inst_binop(m, DXIL_AND, a, dxil_const_int(m, ctx->ops.type_i32, 0xffu));
            break;
        case DXIL_IR_OP_ConvertU16U32:
            out[0] =
                dxil_inst_binop(m, DXIL_AND, a, dxil_const_int(m, ctx->ops.type_i32, 0xffffu));
            break;
        case DXIL_IR_OP_ConvertS32S8:
        case DXIL_IR_OP_ConvertS32S16: {
            /* With its sign: up to the top of the word and down again */
            const dxil_value_t by = dxil_const_int(
                m, ctx->ops.type_i32, opcode == DXIL_IR_OP_ConvertS32S8 ? 24u : 16u);
            out[0] = dxil_inst_binop(m, DXIL_ASHR, dxil_inst_binop(m, DXIL_SHL, a, by), by);
            break;
        }
        case DXIL_IR_OP_ConvertF32U16:
            out[0] = dxil_inst_cast(m, DXIL_UITOFP, a, ctx->ops.type_float);
            break;
        /* A half float is its 16 bits */
        case DXIL_IR_OP_ConvertF32F16:
            out[0] = emit_op(ctx, EMIT_FN_F16_TO_F32, OP_F16_TO_F32, a, DXIL_NONE);
            break;
        case DXIL_IR_OP_ConvertF16F32:
            out[0] = emit_op(ctx, EMIT_FN_F32_TO_F16, OP_F32_TO_F16, a, DXIL_NONE);
            break;
        case DXIL_IR_OP_INeg64:
            out[0] = dxil_inst_binop(m, DXIL_SUB, dxil_const_int(m, ctx->type_i64, 0), a);
            break;
        case DXIL_IR_OP_IAbs32:
            b = dxil_inst_binop(m, DXIL_SUB, dxil_const_int(m, ctx->ops.type_i32, 0), a);
            c = dxil_inst_compare(m, DXIL_ICMP_SLT, a, dxil_const_int(m, ctx->ops.type_i32, 0));
            out[0] = dxil_inst_select(m, c, b, a);
            break;
        case DXIL_IR_OP_BitwiseNot32:
            out[0] = dxil_inst_binop(m, DXIL_XOR, a,
                                     dxil_const_int(m, ctx->ops.type_i32, 0xffffffffu));
            break;
        case DXIL_IR_OP_BitwiseNot64:
            out[0] = dxil_inst_binop(m, DXIL_XOR, a,
                                     dxil_const_int(m, ctx->type_i64, ~(uint64_t)0));
            break;
        case DXIL_IR_OP_LogicalNot:
            out[0] = dxil_inst_binop(m, DXIL_XOR, a, dxil_const_int(m, ctx->type_i1, 1));
            break;
        case DXIL_IR_OP_SMod32:
            /* The remainder with the divisor's sign: LLVM's has the dividend's, so where
             * the two differ in sign and it is not zero, the divisor is added */
            if (inst->arg_count == 2) {
                const dxil_value_t zero = dxil_const_int(m, ctx->ops.type_i32, 0);
                const dxil_value_t rem = dxil_inst_binop(m, DXIL_SREM, a, b);
                const dxil_value_t differ = dxil_inst_compare(
                    m, DXIL_ICMP_SLT, dxil_inst_binop(m, DXIL_XOR, rem, b), zero);
                const dxil_value_t some = dxil_inst_compare(m, DXIL_ICMP_NE, rem, zero);
                out[0] = dxil_inst_select(m, dxil_inst_binop(m, DXIL_AND, differ, some),
                                          dxil_inst_binop(m, DXIL_ADD, rem, b), rem);
            }
            break;
        case DXIL_IR_OP_FPNeg32:
            /* Minus zero less the value: the sign changed, of a zero and of a NaN too */
            out[0] = dxil_inst_binop(m, DXIL_SUB,
                                     dxil_const_float(m, ctx->ops.type_float, 0x80000000u), a);
            break;
        case DXIL_IR_OP_FPNeg64:
            out[0] = dxil_inst_binop(
                m, DXIL_SUB, dxil_const_float(m, ctx->type_double, (uint64_t)1 << 63), a);
            break;
        case DXIL_IR_OP_FPIsNan32:
            out[0] = emit_op(ctx, EMIT_FN_SPECIAL_F32, OP_IS_NAN, a, DXIL_NONE);
            break;
        case DXIL_IR_OP_FPIsInf32:
            out[0] = emit_op(ctx, EMIT_FN_SPECIAL_F32, OP_IS_INF, a, DXIL_NONE);
            break;
        case DXIL_IR_OP_FPRecip32:
            out[0] = dxil_inst_binop(m, DXIL_SDIV,
                                     dxil_const_float(m, ctx->ops.type_float, 0x3f800000u), a);
            break;
        case DXIL_IR_OP_FPFma32:
            /* a * b + c in one operation: fused or not is the driver's to say, as it is the
             * console's */
            if (inst->arg_count == 3) {
                out[0] = emit_op3(ctx, EMIT_FN_TERTIARY_F32, OP_FMAD, a, b, c);
            }
            break;
        case DXIL_IR_OP_FPMinTri32:
        case DXIL_IR_OP_FPMaxTri32:
            /* A NaN among them is passed over, as DXIL's two do and the console's */
            if (inst->arg_count == 3) {
                const unsigned op2 = opcode == DXIL_IR_OP_FPMinTri32 ? OP_FMIN : OP_FMAX;
                out[0] = emit_op(ctx, EMIT_FN_BINARY_F32, op2, a,
                                 emit_op(ctx, EMIT_FN_BINARY_F32, op2, b, c));
            }
            break;
        case DXIL_IR_OP_FPMedTri32:
            /* The middle one of three: max(min(a, b), min(max(a, b), c)). With a NaN among
             * them DXIL's min and max give what the console's median does not, so there the
             * smallest of the rest is given, as the SPIR-V backend has it. */
            if (inst->arg_count == 3) {
                const dxil_value_t nan = dxil_inst_binop(
                    m, DXIL_OR, emit_op(ctx, EMIT_FN_SPECIAL_F32, OP_IS_NAN, a, DXIL_NONE),
                    dxil_inst_binop(m, DXIL_OR,
                                    emit_op(ctx, EMIT_FN_SPECIAL_F32, OP_IS_NAN, b, DXIL_NONE),
                                    emit_op(ctx, EMIT_FN_SPECIAL_F32, OP_IS_NAN, c, DXIL_NONE)));
                const dxil_value_t upper = emit_op(
                    ctx, EMIT_FN_BINARY_F32, OP_FMIN,
                    emit_op(ctx, EMIT_FN_BINARY_F32, OP_FMAX, a, b), c);
                const dxil_value_t middle = emit_op(
                    ctx, EMIT_FN_BINARY_F32, OP_FMAX,
                    emit_op(ctx, EMIT_FN_BINARY_F32, OP_FMIN, a, b), upper);
                const dxil_value_t least = emit_op(
                    ctx, EMIT_FN_BINARY_F32, OP_FMIN, a,
                    emit_op(ctx, EMIT_FN_BINARY_F32, OP_FMIN, b, c));
                out[0] = dxil_inst_select(m, nan, least, middle);
            }
            break;
        case DXIL_IR_OP_UMulHi:
        case DXIL_IR_OP_SMulHi:
            /* The upper half of the 64-bit product: the first of the two the operation
             * gives */
            if (inst->arg_count == 2) {
                out[0] = dxil_inst_extract(
                    m,
                    emit_op(ctx, EMIT_FN_TWO_OUTS_I32,
                            opcode == DXIL_IR_OP_UMulHi ? OP_UMUL : OP_IMUL, a, b),
                    0);
            }
            break;
        case DXIL_IR_OP_BitReverse32:
            out[0] = emit_op(ctx, EMIT_FN_UNARY_I32, OP_BFREV, a, DXIL_NONE);
            break;
        case DXIL_IR_OP_BitCount32:
            out[0] = emit_op(ctx, EMIT_FN_UNARY_BITS, OP_COUNT_BITS, a, DXIL_NONE);
            break;
        case DXIL_IR_OP_BitCount64: {
            dxil_value_t words[2];
            emit_words(ctx, a, words);
            out[0] = dxil_inst_binop(
                m, DXIL_ADD, emit_op(ctx, EMIT_FN_UNARY_BITS, OP_COUNT_BITS, words[0], DXIL_NONE),
                emit_op(ctx, EMIT_FN_UNARY_BITS, OP_COUNT_BITS, words[1], DXIL_NONE));
            break;
        }
        case DXIL_IR_OP_FindILsb32:
            out[0] = emit_find_bit(ctx, OP_FIRST_BIT_LOW, a);
            break;
        case DXIL_IR_OP_FindUMsb32:
            out[0] = emit_find_bit(ctx, OP_FIRST_BIT_HIGH, a);
            break;
        case DXIL_IR_OP_FindSMsb32:
            out[0] = emit_find_bit(ctx, OP_FIRST_BIT_SIGNED, a);
            break;
        case DXIL_IR_OP_FindILsb64:
        case DXIL_IR_OP_BallotFindLsb:
        case DXIL_IR_OP_FindUMsb64: {
            /* In the word that is looked in first if that has any bit, else in the other;
             * what is found in the upper one is 32 further, but nothing stays nothing */
            const int from_top = opcode == DXIL_IR_OP_FindUMsb64;
            const unsigned find = from_top ? OP_FIRST_BIT_HIGH : OP_FIRST_BIT_LOW;
            const dxil_value_t zero = emit_i32(ctx, 0);
            const dxil_value_t none = emit_i32(ctx, 0xffffffffu);
            dxil_value_t words[2];
            dxil_value_t low;
            dxil_value_t high;
            emit_words(ctx, a, words);
            low = emit_find_bit(ctx, find, words[0]);
            high = emit_with(ctx, DXIL_ADD, emit_find_bit(ctx, find, words[1]), 32);
            if (from_top) {
                out[0] = dxil_inst_select(
                    m, dxil_inst_compare(m, DXIL_ICMP_NE, words[1], zero), high, low);
            } else {
                high = dxil_inst_select(m, dxil_inst_compare(m, DXIL_ICMP_NE, words[1], zero),
                                        high, none);
                out[0] = dxil_inst_select(
                    m, dxil_inst_compare(m, DXIL_ICMP_NE, words[0], zero), low, high);
            }
            break;
        }
        case DXIL_IR_OP_SClamp32:
        case DXIL_IR_OP_UClamp32:
            /* (value, the least, the most) */
            if (inst->arg_count == 3) {
                const int is_signed = opcode == DXIL_IR_OP_SClamp32;
                out[0] = emit_op(
                    ctx, EMIT_FN_BINARY_I32, is_signed ? OP_IMIN : OP_UMIN,
                    emit_op(ctx, EMIT_FN_BINARY_I32, is_signed ? OP_IMAX : OP_UMAX, a, b), c);
            }
            break;
        case DXIL_IR_OP_FPClamp32:
            /* The same: a NaN comes out as the least, as it does on the console */
            if (inst->arg_count == 3) {
                out[0] = args[1].type == DXIL_IR_TYPE_F32 && args[1].payload == 0 &&
                                 args[2].type == DXIL_IR_TYPE_F32 &&
                                 args[2].payload == 0x3f800000u
                             ? emit_op(ctx, EMIT_FN_UNARY_F32, OP_SATURATE, a, DXIL_NONE)
                             : emit_op(ctx, EMIT_FN_BINARY_F32, OP_FMIN,
                                       emit_op(ctx, EMIT_FN_BINARY_F32, OP_FMAX, a, b), c);
            }
            break;
        case DXIL_IR_OP_FPPow:
            /* Two to the power of the exponent times the base's logarithm */
            if (inst->arg_count == 2) {
                out[0] = emit_op(
                    ctx, EMIT_FN_UNARY_F32, OP_EXP,
                    dxil_inst_binop(m, DXIL_MUL, b,
                                    emit_op(ctx, EMIT_FN_UNARY_F32, OP_LOG, a, DXIL_NONE)),
                    DXIL_NONE);
            }
            break;
        case DXIL_IR_OP_FPLdexp:
            /* Times a power of two, which can be more than one float holds: in two halves */
            if (inst->arg_count == 2) {
                dxil_value_t half;
                b = emit_op(ctx, EMIT_FN_BINARY_I32, OP_IMAX, b, emit_i32(ctx, (uint32_t)-252));
                b = emit_op(ctx, EMIT_FN_BINARY_I32, OP_IMIN, b, emit_i32(ctx, 254));
                half = emit_with(ctx, DXIL_ASHR, b, 1);
                out[0] = dxil_inst_binop(m, DXIL_MUL, a, emit_power_of_two(ctx, half));
                out[0] = dxil_inst_binop(
                    m, DXIL_MUL, out[0],
                    emit_power_of_two(ctx, dxil_inst_binop(m, DXIL_SUB, b, half)));
            }
            break;
        case DXIL_IR_OP_FPFrexpSig32:
        case DXIL_IR_OP_FPFrexpExp32: {
            /* The value as a number from a half to one, times a power of two. A zero, an
             * infinity and a NaN are themselves, times two to the power of nought. */
            const dxil_value_t bits = dxil_inst_cast(m, DXIL_BITCAST, a, ctx->ops.type_i32);
            const dxil_value_t exponent =
                emit_with(ctx, DXIL_AND, emit_with(ctx, DXIL_LSHR, bits, 23), 0xffu);
            /* 0 and 255 are the two that are none: less one, those past 253 */
            const dxil_value_t none = dxil_inst_compare(
                m, DXIL_ICMP_UGT, emit_with(ctx, DXIL_SUB, exponent, 1), emit_i32(ctx, 253));
            if (opcode == DXIL_IR_OP_FPFrexpExp32) {
                out[0] = dxil_inst_select(m, none, emit_i32(ctx, 0),
                                          emit_with(ctx, DXIL_SUB, exponent, 126));
            } else {
                b = emit_with(ctx, DXIL_OR, emit_with(ctx, DXIL_AND, bits, 0x807fffffu),
                              0x3f000000u);
                out[0] = dxil_inst_select(
                    m, none, a, dxil_inst_cast(m, DXIL_BITCAST, b, ctx->ops.type_float));
            }
            break;
        }
        /* Lanes as bits of a 64-bit value */
        case DXIL_IR_OP_Ballot:
            b = emit_op(ctx, EMIT_FN_BALLOT, OP_BALLOT, a, DXIL_NONE);
            out[0] = emit_from_words(ctx, dxil_inst_extract(m, b, 0), dxil_inst_extract(m, b, 1));
            break;
        case DXIL_IR_OP_InverseBallot:
            /* This lane's */
            b = dxil_inst_cast(m, DXIL_ZEXT, emit_lane_index(ctx), ctx->type_i64);
            out[0] = dxil_inst_cast(m, DXIL_TRUNC, dxil_inst_binop(m, DXIL_LSHR, a, b),
                                    ctx->type_i1);
            break;
        case DXIL_IR_OP_GroupAny:
            out[0] = emit_op(ctx, EMIT_FN_ANY_TRUE, OP_ANY_TRUE, a, DXIL_NONE);
            break;
        case DXIL_IR_OP_WriteLane:
            /* (what every lane keeps, what one gets, which) */
            if (inst->arg_count == 3) {
                out[0] = dxil_inst_select(
                    m, dxil_inst_compare(m, DXIL_ICMP_EQ, emit_lane_index(ctx), c), b, a);
            }
            break;
        /* Doubles: Direct3D has no roundings of them, nor a square root's */
        case DXIL_IR_OP_FPAbs64:
            out[0] = emit_op(ctx, EMIT_FN_UNARY_F64, OP_FABS, a, DXIL_NONE);
            break;
        case DXIL_IR_OP_FPSaturate64:
            out[0] = emit_op(ctx, EMIT_FN_UNARY_F64, OP_SATURATE, a, DXIL_NONE);
            break;
        case DXIL_IR_OP_FPMax64:
        case DXIL_IR_OP_FPMin64:
            if (inst->arg_count == 2) {
                out[0] = emit_op(ctx, EMIT_FN_BINARY_F64,
                                 opcode == DXIL_IR_OP_FPMax64 ? OP_FMAX : OP_FMIN, a, b);
            }
            break;
        case DXIL_IR_OP_FPClamp64:
            if (inst->arg_count == 3) {
                out[0] = emit_op(ctx, EMIT_FN_BINARY_F64, OP_FMIN,
                                 emit_op(ctx, EMIT_FN_BINARY_F64, OP_FMAX, a, b), c);
            }
            break;
        case DXIL_IR_OP_FPFma64:
            if (inst->arg_count == 3) {
                out[0] = emit_op3(ctx, EMIT_FN_TERTIARY_F64, OP_FMA, a, b, c);
            }
            break;
        case DXIL_IR_OP_FPRecip64:
            out[0] = dxil_inst_binop(
                m, DXIL_SDIV,
                dxil_const_float(m, ctx->type_double, (uint64_t)0x3ff00000u << 32), a);
            break;
        case DXIL_IR_OP_FPIsNan64:
            out[0] = dxil_inst_compare(m, DXIL_FCMP_UNO, a, a);
            break;
        case DXIL_IR_OP_FPIsInf64:
            out[0] = dxil_inst_compare(
                m, DXIL_FCMP_OEQ, emit_op(ctx, EMIT_FN_UNARY_F64, OP_FABS, a, DXIL_NONE),
                dxil_const_float(m, ctx->type_double, (uint64_t)0x7ff00000u << 32));
            break;
        case DXIL_IR_OP_BitFieldUExtract:
        case DXIL_IR_OP_BitFieldSExtract:
            /* (value, first bit, how many): the operation takes how many, the first bit,
             * the value. It looks at the low five bits of how many, so that all 32 are none:
             * a width that is not known to be less is compared. */
            if (inst->arg_count == 3) {
                out[0] = emit_op3(ctx, EMIT_FN_TERTIARY_I32,
                                  opcode == DXIL_IR_OP_BitFieldUExtract ? OP_UBFE : OP_IBFE, c,
                                  b, a);
                if (args[2].type == DXIL_IR_TYPE_OPAQUE &&
                    args[2].payload < ctx->program->inst_count &&
                    ctx->program->insts[args[2].payload].opcode != DXIL_IR_OP_BitwiseAnd32) {
                    const dxil_value_t all = dxil_inst_compare(
                        m, DXIL_ICMP_EQ, c, dxil_const_int(m, ctx->ops.type_i32, 32));
                    out[0] = dxil_inst_select(m, all, a, out[0]);
                }
            }
            break;
        case DXIL_IR_OP_FPMax32:
        case DXIL_IR_OP_FPMin32:
            if (inst->arg_count == 2) {
                out[0] = emit_op(ctx, EMIT_FN_BINARY_F32,
                                 opcode == DXIL_IR_OP_FPMax32 ? OP_FMAX : OP_FMIN, a, b);
            }
            break;
        case DXIL_IR_OP_SMinTri32:
        case DXIL_IR_OP_UMinTri32:
        case DXIL_IR_OP_SMaxTri32:
        case DXIL_IR_OP_UMaxTri32:
            if (inst->arg_count == 3) {
                const unsigned op2 = opcode == DXIL_IR_OP_SMinTri32   ? OP_IMIN
                                     : opcode == DXIL_IR_OP_UMinTri32 ? OP_UMIN
                                     : opcode == DXIL_IR_OP_SMaxTri32 ? OP_IMAX
                                                                      : OP_UMAX;
                out[0] = emit_op(ctx, EMIT_FN_BINARY_I32, op2, a,
                                 emit_op(ctx, EMIT_FN_BINARY_I32, op2, b, c));
            }
            break;
        case DXIL_IR_OP_SMedTri32:
        case DXIL_IR_OP_UMedTri32:
            /* The middle one of three: max(min(a, b), min(max(a, b), c)) */
            if (inst->arg_count == 3) {
                const int is_signed = opcode == DXIL_IR_OP_SMedTri32;
                const unsigned lower = is_signed ? OP_IMIN : OP_UMIN;
                const unsigned upper = is_signed ? OP_IMAX : OP_UMAX;
                out[0] = emit_op(ctx, EMIT_FN_BINARY_I32, upper,
                                 emit_op(ctx, EMIT_FN_BINARY_I32, lower, a, b),
                                 emit_op(ctx, EMIT_FN_BINARY_I32, lower,
                                         emit_op(ctx, EMIT_FN_BINARY_I32, upper, a, b), c));
            }
            break;
        /* A direction (x, y, z) as a cube's face and the place on it: the face is the axis
         * the direction is longest on, z before y before x where they tie, and each of
         * these gives one number of the three axes' by that choice */
        case DXIL_IR_OP_CubeFaceIndex:
        case DXIL_IR_OP_CubeFaceCoordS:
        case DXIL_IR_OP_CubeFaceCoordT:
        case DXIL_IR_OP_CubeFaceMajorAxis:
            if (inst->arg_count == 3) {
                const dxil_type_t f32 = ctx->ops.type_float;
                const dxil_value_t zero = dxil_const_float(m, f32, 0);
                const dxil_value_t minus_zero = dxil_const_float(m, f32, 0x80000000u);
                const dxil_value_t abs_x = emit_op(ctx, EMIT_FN_UNARY_F32, OP_FABS, a, DXIL_NONE);
                const dxil_value_t abs_y = emit_op(ctx, EMIT_FN_UNARY_F32, OP_FABS, b, DXIL_NONE);
                const dxil_value_t abs_z = emit_op(ctx, EMIT_FN_UNARY_F32, OP_FABS, c, DXIL_NONE);
                const dxil_value_t on_z =
                    dxil_inst_binop(m, DXIL_AND,
                                    dxil_inst_compare(m, DXIL_FCMP_OGE, abs_z, abs_x),
                                    dxil_inst_compare(m, DXIL_FCMP_OGE, abs_z, abs_y));
                const dxil_value_t on_y = dxil_inst_compare(m, DXIL_FCMP_OGE, abs_y, abs_x);
                dxil_value_t of_x, of_y, of_z;
                if (opcode == DXIL_IR_OP_CubeFaceIndex) {
                    /* 0 and 1 for x and its negative, 2 and 3 for y, 4 and 5 for z */
                    of_x = dxil_inst_select(m, dxil_inst_compare(m, DXIL_FCMP_OLT, a, zero),
                                            dxil_const_float(m, f32, 0x3f800000u), zero);
                    of_y = dxil_inst_select(m, dxil_inst_compare(m, DXIL_FCMP_OLT, b, zero),
                                            dxil_const_float(m, f32, 0x40400000u),
                                            dxil_const_float(m, f32, 0x40000000u));
                    of_z = dxil_inst_select(m, dxil_inst_compare(m, DXIL_FCMP_OLT, c, zero),
                                            dxil_const_float(m, f32, 0x40a00000u),
                                            dxil_const_float(m, f32, 0x40800000u));
                } else if (opcode == DXIL_IR_OP_CubeFaceCoordS) {
                    of_x = dxil_inst_select(m, dxil_inst_compare(m, DXIL_FCMP_OLT, a, zero), c,
                                            dxil_inst_binop(m, DXIL_SUB, minus_zero, c));
                    of_y = a;
                    of_z = dxil_inst_select(m, dxil_inst_compare(m, DXIL_FCMP_OLT, c, zero),
                                            dxil_inst_binop(m, DXIL_SUB, minus_zero, a), a);
                } else if (opcode == DXIL_IR_OP_CubeFaceCoordT) {
                    of_x = dxil_inst_binop(m, DXIL_SUB, minus_zero, b);
                    of_y = dxil_inst_select(m, dxil_inst_compare(m, DXIL_FCMP_OLT, b, zero),
                                            dxil_inst_binop(m, DXIL_SUB, minus_zero, c), c);
                    of_z = of_x;
                } else {
                    /* Twice the longest axis, with its sign */
                    const dxil_value_t two = dxil_const_float(m, f32, 0x40000000u);
                    of_x = dxil_inst_binop(m, DXIL_MUL, a, two);
                    of_y = dxil_inst_binop(m, DXIL_MUL, b, two);
                    of_z = dxil_inst_binop(m, DXIL_MUL, c, two);
                }
                out[0] = dxil_inst_select(m, on_z, of_z, dxil_inst_select(m, on_y, of_y, of_x));
            }
            break;
        case DXIL_IR_OP_SMax32:
        case DXIL_IR_OP_SMin32:
        case DXIL_IR_OP_UMax32:
        case DXIL_IR_OP_UMin32:
            if (inst->arg_count == 2) {
                out[0] = emit_op(ctx, EMIT_FN_BINARY_I32,
                                 opcode == DXIL_IR_OP_SMax32   ? OP_IMAX
                                 : opcode == DXIL_IR_OP_SMin32 ? OP_IMIN
                                 : opcode == DXIL_IR_OP_UMax32 ? OP_UMAX
                                                               : OP_UMIN,
                                 a, b);
            }
            break;
        default:
            break;
        }
    }
    return out[0] != DXIL_NONE || emit_refuse(ctx, index);
}

/* Every phi's ways in, now that everything they name has been written */
static int emit_phis(emit_context_t* ctx) {
    const dxil_ir_program_t* const program = ctx->program;
    uint32_t index;
    for (index = 0; index < program->inst_count; index++) {
        const dxil_ir_inst_t* const inst = &program->insts[index];
        const dxil_ir_value_t* const args = program->args + inst->first_arg;
        const unsigned components = emit_components(inst->type);
        unsigned way;
        unsigned i;
        if (inst->opcode != DXIL_IR_OP_Phi ||
            (ctx->split_insts && !(ctx->split_insts[index] & ctx->function))) {
            continue;
        }
        for (way = 0; way < inst->arg_count / 2u; way++) {
            const dxil_ir_value_t* const from = &args[way * 2];
            if (from->type != DXIL_IR_TYPE_VOID || from->payload >= program->block_count) {
                return emit_refuse(ctx, index);
            }
            for (i = 0; i < components; i++) {
                const dxil_value_t value = emit_operand(ctx, &args[way * 2 + 1], i);
                if (value == DXIL_NONE) {
                    return emit_refuse(ctx, index);
                }
                dxil_phi_set(ctx->module, ctx->values[(size_t)index * 4 + i], way, value,
                             ctx->labels[from->payload]);
            }
        }
    }
    return 1;
}

/* The instructions that become many of DXIL's: how many more than the others are given */
static uint32_t emit_extra(const dxil_ir_program_t* program) {
    uint32_t extra = 0;
    uint32_t i;
    for (i = 0; i < program->inst_count; i++) {
        const unsigned opcode = program->insts[i].opcode;
        emit_layout_t layout;
        if (emit_pack_layout(opcode, &layout) || opcode == DXIL_IR_OP_FPLdexp ||
            opcode == DXIL_IR_OP_FindUMsb64 || opcode == DXIL_IR_OP_FindILsb64 ||
            opcode == DXIL_IR_OP_ImageSampleImplicitLod ||
            opcode == DXIL_IR_OP_ImageSampleExplicitLod || opcode == DXIL_IR_OP_ImageGradient ||
            opcode == DXIL_IR_OP_BallotFindLsb || opcode == DXIL_IR_OP_BitCount64 ||
            opcode == DXIL_IR_OP_StoreBufferU8 || opcode == DXIL_IR_OP_StoreBufferU16 ||
            emit_is_shared(opcode)) {
            extra += 24;
        }
        if (program->scale_buffer != 0 &&
            (opcode == DXIL_IR_OP_ImageRead || opcode == DXIL_IR_OP_ImageWrite ||
             opcode == DXIL_IR_OP_ImageQueryDimensions || opcode == DXIL_IR_OP_GetAttribute ||
             (opcode >= DXIL_IR_OP_ImageAtomicIAdd32 &&
              opcode <= DXIL_IR_OP_ImageAtomicCmpSwap32))) {
            extra += 64;
        }
    }
    return extra;
}

void dxil_emit_limits(const dxil_ir_program_t* program, dxil_limits_t* limits) {
    /* An instruction of the program is a handful of DXIL's at most (four components, each
     * a call with its operands), and its constants are its operands' */
    const uint32_t extra = emit_extra(program);
    /* and a hull shader is written twice, with what fills its outputs */
    const uint32_t twice = program->stage == DXIL_SHADER_HULL ? 2u : 1u;
    const uint32_t tessellated =
        program->stage == DXIL_SHADER_HULL || program->stage == DXIL_SHADER_DOMAIN ? 1u : 0u;
    limits->types = 96;
    limits->type_members = 256;
    limits->functions = 80;
    limits->constants = (program->inst_count * 4 + program->arg_count + extra) * twice + 256 +
                        tessellated * DXIL_STATE_WORDS_MAX;
    limits->metadata = 1024;
    limits->metadata_operands = 4096;
    limits->named = 16;
    limits->instructions = (program->inst_count * 8 + extra) * twice + 256 + tessellated * 512;
    limits->operands = (program->inst_count * 40 + program->arg_count * 8 + extra * 5) * twice + 2048 +
                       tessellated * 4096;
    limits->labels = program->block_count * twice + 16;
    limits->text = 4096;
}

size_t dxil_emit_container_room(const dxil_ir_program_t* program) {
    return ((size_t)program->inst_count * 256 + (size_t)emit_extra(program) * 16) *
               (program->stage == DXIL_SHADER_HULL ? 2u : 1u) +
           65536;
}

/* A hull shader's: which function each instruction and node is for, and dxil_hull.h's own; a hull
 * and a domain shader's dependencies */
static size_t emit_scratch_split(const dxil_ir_program_t* program) {
    const size_t split = program->stage == DXIL_SHADER_HULL
                             ? dxil_hull_scratch_size(program) + program->inst_count +
                                   program->node_count
                             : 0;
    return program->stage == DXIL_SHADER_HULL || program->stage == DXIL_SHADER_DOMAIN
               ? DXIL_STATE_WORDS_MAX * sizeof(uint32_t) + split
               : 0;
}

size_t dxil_emit_scratch_size(const dxil_ir_program_t* program) {
    return (size_t)program->inst_count * 4 * sizeof(dxil_value_t) +
           (size_t)program->block_count * sizeof(dxil_label_t) + emit_scratch_split(program);
}

/* Whether what is said of the stage is something Direct3D has */
static int emit_stage_valid(const dxil_ir_program_t* program) {
    const uint32_t* const group = program->group_size;
    switch (program->stage) {
    case DXIL_SHADER_VERTEX:
    case DXIL_SHADER_PIXEL:
        return 1;
    case DXIL_SHADER_GEOMETRY:
        /* It is given and gives one of the primitives DXIL has, a vertex at least and no more
         * than Direct3D's 1024, and is run once at least */
        return (program->geometry_input == DXIL_IR_GEOMETRY_INPUT_POINT ||
                program->geometry_input == DXIL_IR_GEOMETRY_INPUT_LINE ||
                program->geometry_input == DXIL_IR_GEOMETRY_INPUT_TRIANGLE ||
                program->geometry_input == DXIL_IR_GEOMETRY_INPUT_LINE_ADJACENCY ||
                program->geometry_input == DXIL_IR_GEOMETRY_INPUT_TRIANGLE_ADJACENCY) &&
               (program->geometry_output == DXIL_IR_GEOMETRY_OUTPUT_POINT_LIST ||
                program->geometry_output == DXIL_IR_GEOMETRY_OUTPUT_LINE_STRIP ||
                program->geometry_output == DXIL_IR_GEOMETRY_OUTPUT_TRIANGLE_STRIP) &&
               program->geometry_max_vertices >= 1 && program->geometry_max_vertices <= 1024 &&
               program->geometry_instances >= 1 && program->geometry_instances <= 32;
    case DXIL_SHADER_HULL:
        if (program->tess_points_out < 1 || program->tess_points_out > DXIL_HULL_POINTS_MAX ||
            program->tess_partitioning < DXIL_IR_TESS_PARTITIONING_INTEGER ||
            program->tess_partitioning > DXIL_IR_TESS_PARTITIONING_EVEN ||
            program->tess_output < DXIL_IR_TESS_OUTPUT_POINT ||
            program->tess_output > DXIL_IR_TESS_OUTPUT_TRIANGLE_CCW ||
            /* Lines are what a line is divided into, triangles what the others are; points any */
            (program->tess_output != DXIL_IR_TESS_OUTPUT_POINT &&
             (program->tess_output == DXIL_IR_TESS_OUTPUT_LINE) !=
                 (program->tess_domain == DXIL_IR_TESS_DOMAIN_ISOLINE)) ||
            program->tess_parameters_out > 31) {
            return 0;
        }
        /* (and what they have in common) */
        return program->tess_points_in >= 1 && program->tess_points_in <= DXIL_HULL_POINTS_MAX &&
               program->tess_domain >= DXIL_IR_TESS_DOMAIN_ISOLINE &&
               program->tess_domain <= DXIL_IR_TESS_DOMAIN_QUAD &&
               program->tess_parameters_in <= 31;
    case DXIL_SHADER_DOMAIN:
        return program->tess_points_in >= 1 && program->tess_points_in <= DXIL_HULL_POINTS_MAX &&
               program->tess_domain >= DXIL_IR_TESS_DOMAIN_ISOLINE &&
               program->tess_domain <= DXIL_IR_TESS_DOMAIN_QUAD &&
               program->tess_parameters_in <= 31;
    case DXIL_SHADER_COMPUTE:
        /* A group of threads is at least one each way, and no more than Direct3D runs: 1024 by
         * 1024 by 64, 1024 in all */
        return group[0] >= 1 && group[1] >= 1 && group[2] >= 1 && group[0] <= 1024 &&
               group[1] <= 1024 && group[2] <= 64 && group[0] * group[1] * group[2] <= 1024;
    default:
        return 0;
    }
}

/* What a hull shader's two functions begin with: every output it may leave unsaid, nought */
static void emit_hull_fill(emit_context_t* ctx) {
    const dxil_ir_program_t* const program = ctx->program;
    const dxil_value_t zero = dxil_const_float(ctx->module, ctx->ops.type_float, 0);
    unsigned component;
    unsigned row;
    unsigned i;
    if (ctx->function == DXIL_HULL_POINT) {
        for (i = 0; i < program->tess_parameters_out; i++) {
            const int rows = ctx->point_rows[1];
            for (component = 0; component < 4; component++) {
                if (rows || (ctx->point_missing[i] >> component & 1u)) {
                    dxil_shader_store_output(
                        ctx->module, &ctx->ops, DXIL_SIGNATURE_FLOAT32,
                        rows ? 0 : ctx->output_of[DXIL_IR_ATTRIBUTE_PARAM0 + i], rows ? i : 0,
                        component, zero);
                }
            }
        }
        return;
    }
    for (i = 0; i < ctx->result->shader.patch_count; i++) {
        const dxil_signature_element_t* const element = &ctx->result->patches[i];
        for (row = 0; row <= element->more_rows; row++) {
            for (component = 0; component < element->columns; component++) {
                dxil_shader_patch_constant(ctx->module, &ctx->ops, i, row, component, zero);
            }
        }
    }
}

/* A condition's value. One of a hull shader that this function has no use for: a branch is not
 * taken, and a loop is left at once. */
static dxil_value_t emit_condition(emit_context_t* ctx, uint32_t index) {
    const dxil_ir_node_t* const node = &ctx->program->nodes[index];
    if (ctx->split_nodes && !(ctx->split_nodes[index] & ctx->function)) {
        return dxil_const_int(ctx->module, ctx->type_i1, node->type == DXIL_IR_NODE_BREAK ? 1 : 0);
    }
    return emit_operand(ctx, &node->condition, 0);
}

/* The program's nodes, in the block that is open, into the function begun. Its ways out return,
 * or go to ctx->run_end if there is one. */
static int emit_nodes(emit_context_t* ctx) {
    const dxil_ir_program_t* const program = ctx->program;
    dxil_module_t* const module = ctx->module;
    uint32_t n;
    uint32_t i;
    ctx->block_open = 1;
    for (n = 0; n < program->node_count; n++) {
        const dxil_ir_node_t* const node = &program->nodes[n];
        dxil_value_t condition = DXIL_NONE;
        if (node->block >= program->block_count || node->merge >= program->block_count ||
            node->other >= program->block_count) {
            return emit_refuse(ctx, program->inst_count);
        }
        if (node->type == DXIL_IR_NODE_IF || node->type == DXIL_IR_NODE_REPEAT ||
            node->type == DXIL_IR_NODE_BREAK) {
            condition = emit_condition(ctx, n);
            if (condition == DXIL_NONE || !ctx->block_open) {
                return emit_refuse(ctx, program->inst_count);
            }
        }
        switch (node->type) {
        case DXIL_IR_NODE_BLOCK: {
            const dxil_ir_block_t* const block = &program->blocks[node->block];
            if (ctx->block_open) {
                dxil_inst_branch(module, ctx->labels[node->block]);
            }
            dxil_label_place(module, ctx->labels[node->block]);
            ctx->block_open = 1;
            if (block->first_inst > program->inst_count ||
                block->inst_count > program->inst_count - block->first_inst) {
                return emit_refuse(ctx, program->inst_count);
            }
            for (i = 0; i < block->inst_count; i++) {
                const dxil_ir_inst_t* const inst = &program->insts[block->first_inst + i];
                if (ctx->split_insts &&
                    !(ctx->split_insts[block->first_inst + i] & ctx->function)) {
                    continue;
                }
                if (inst->first_arg > program->arg_count ||
                    inst->arg_count > program->arg_count - inst->first_arg ||
                    !emit_inst(ctx, block->first_inst + i)) {
                    if (ctx->result->refused_opcode == DXIL_IR_OP_COUNT) {
                        emit_refuse(ctx, block->first_inst + i);
                    }
                    return 0;
                }
            }
            if (ctx->position_set != 0) {
                /* A position set in parts, some of them in another block */
                return emit_refuse(ctx, program->inst_count);
            }
            break;
        }
        case DXIL_IR_NODE_IF:
            dxil_inst_branch_if(module, condition, ctx->labels[node->block],
                                ctx->labels[node->merge]);
            ctx->block_open = 0;
            break;
        case DXIL_IR_NODE_END_IF:
            if (ctx->block_open) {
                dxil_inst_branch(module, ctx->labels[node->merge]);
                ctx->block_open = 0;
            }
            break;
        case DXIL_IR_NODE_LOOP:
            if (!ctx->block_open) {
                return emit_refuse(ctx, program->inst_count);
            }
            dxil_inst_branch(module, ctx->labels[node->block]);
            ctx->block_open = 0;
            break;
        case DXIL_IR_NODE_REPEAT:
            dxil_inst_branch_if(module, condition, ctx->labels[node->block],
                                ctx->labels[node->merge]);
            ctx->block_open = 0;
            break;
        case DXIL_IR_NODE_BREAK:
            dxil_inst_branch_if(module, condition, ctx->labels[node->merge],
                                ctx->labels[node->other]);
            ctx->block_open = 0;
            break;
        case DXIL_IR_NODE_RETURN:
        case DXIL_IR_NODE_UNREACHABLE:
            /* (DXIL has nothing that says the second: the function ends there as anywhere) */
            if (!ctx->block_open) {
                return emit_refuse(ctx, program->inst_count);
            }
            if (ctx->run_end != DXIL_NONE) {
                dxil_inst_branch(module, ctx->run_end);
            } else {
                dxil_inst_ret(module, DXIL_NONE);
            }
            ctx->block_open = 0;
            break;
        default:
            return emit_refuse(ctx, program->inst_count);
        }
    }
    return !ctx->block_open && emit_phis(ctx);
}

/* A function's body: the handles of the resources in its first block, and the program's own
 * after it */
static void emit_begin(emit_context_t* ctx, dxil_value_t function) {
    uint32_t i;
    dxil_body_begin(ctx->module, function);
    for (i = 0; i < ctx->program->block_count; i++) {
        ctx->labels[i] = dxil_label(ctx->module);
    }
    for (i = 0; i < ctx->program->inst_count * 4; i++) {
        ctx->values[i] = DXIL_NONE;
    }
    emit_handles(ctx);
}

/* A hull shader's function for the whole patch: the runs of the console's that write anything for
 * it, one after another, as the last to write a number is the one that counts. Nearly always
 * that is one run, and no loop. */
static int emit_patch_function(emit_context_t* ctx, dxil_value_t function, uint32_t writers) {
    dxil_module_t* const m = ctx->module;
    const dxil_type_t i32 = ctx->ops.type_i32;
    uint32_t first = 0;
    uint32_t end = DXIL_HULL_POINTS_MAX;
    ctx->function = DXIL_HULL_PATCH;
    emit_begin(ctx, function);
    emit_hull_fill(ctx);
    if (writers == 0) {
        dxil_inst_ret(m, DXIL_NONE);
        dxil_body_end(m);
        return dxil_module_ok(m);
    }
    while (!(writers >> first & 1u)) {
        first++;
    }
    while (!(writers >> (end - 1) & 1u)) {
        end--;
    }
    if (end - first == 1) {
        ctx->point = dxil_const_int(m, i32, first);
        if (!emit_nodes(ctx)) {
            return 0;
        }
    } else {
        const dxil_label_t before = dxil_label(m);
        const dxil_label_t head = dxil_label(m);
        const dxil_label_t after = dxil_label(m);
        dxil_value_t next;
        ctx->run_end = dxil_label(m);
        dxil_inst_branch(m, before);
        dxil_label_place(m, before);
        dxil_inst_branch(m, head);
        dxil_label_place(m, head);
        ctx->point = dxil_inst_phi(m, i32, 2);
        if (!emit_nodes(ctx)) {
            return 0;
        }
        dxil_label_place(m, ctx->run_end);
        next = dxil_inst_binop(m, DXIL_ADD, ctx->point, dxil_const_int(m, i32, 1));
        dxil_phi_set(m, ctx->point, 0, dxil_const_int(m, i32, first), before);
        dxil_phi_set(m, ctx->point, 1, next, ctx->run_end);
        dxil_inst_branch_if(
            m, dxil_inst_compare(m, DXIL_ICMP_ULT, next, dxil_const_int(m, i32, end)), head, after);
        dxil_label_place(m, after);
        dxil_inst_ret(m, DXIL_NONE);
    }
    dxil_body_end(m);
    return dxil_module_ok(m);
}

int dxil_emit(const dxil_ir_program_t* program, dxil_module_t* module, void* scratch,
              size_t scratch_size, dxil_emit_result_t* result) {
    const int is_hull = program->stage == DXIL_SHADER_HULL;
    emit_context_t ctx;
    dxil_type_t type;
    dxil_value_t entry;
    dxil_value_t patch_entry = DXIL_NONE;
    uint32_t* state_words;
    uint32_t writers = 0;
    uint32_t i;
    int written;
    result->refused_inst = program->inst_count;
    result->refused_opcode = DXIL_IR_OP_COUNT;
    result->refused_attribute = DXIL_EMIT_NO_ATTRIBUTE;
    result->refused_attribute_output = 0;
    if (!scratch || scratch_size < dxil_emit_scratch_size(program) || !emit_stage_valid(program)) {
        return 0;
    }
    ctx.program = program;
    ctx.module = module;
    ctx.result = result;
    ctx.values = (dxil_value_t*)scratch;
    ctx.labels = (dxil_label_t*)(ctx.values + (size_t)program->inst_count * 4);
    state_words = (uint32_t*)(ctx.labels + program->block_count);
    ctx.split_insts = NULL;
    ctx.split_nodes = NULL;
    ctx.function = 0;
    ctx.point = DXIL_NONE;
    ctx.run_end = DXIL_NONE;
    if (is_hull) {
        void* const working = state_words + DXIL_STATE_WORDS_MAX;
        ctx.split_insts = (uint8_t*)working + dxil_hull_scratch_size(program);
        ctx.split_nodes = ctx.split_insts + program->inst_count;
        ctx.function = DXIL_HULL_POINT;
        if (!dxil_ir_file_check(program) ||
            !dxil_hull_split(program, ctx.split_insts, ctx.split_nodes, working)) {
            return 0;
        }
        writers = dxil_hull_writers(program, ctx.split_insts,
                                    program->tess_one_thread ? 1 : program->tess_points_out,
                                    working);
    }
    for (i = 0; i < EMIT_FN_COUNT; i++) {
        ctx.functions[i] = DXIL_NONE;
    }
    if (!emit_signatures(&ctx)) {
        return 0;
    }
    dxil_shader_ops_init(&ctx.ops, module);
    ctx.type_i1 = dxil_type_int(module, 1);
    ctx.type_i64 = dxil_type_int(module, 64);
    ctx.type_double = dxil_type_float(module, 64);
    ctx.shared = DXIL_NONE;
    if (program->stage == DXIL_SHADER_COMPUTE && program->shared_memory_size != 0 &&
        emit_uses_shared(program)) {
        ctx.shared = dxil_group_shared(
            module, "shared_memory",
            dxil_type_array(module, ctx.ops.type_i32, (program->shared_memory_size + 3) / 4));
    }
    type = dxil_type_function(module, ctx.ops.type_void, NULL, 0);
    entry = dxil_function(module, "main", type, 1);
    if (is_hull) {
        patch_entry = dxil_function(module, "patch", type, 1);
    }
    emit_begin(&ctx, entry);
    if (is_hull) {
        /* The number of the point given on, wherever the program asks for it */
        dxil_value_t operation = dxil_const_int(module, ctx.ops.type_i32, OP_POINT_ID);
        ctx.point = dxil_inst_call(module, emit_function(&ctx, EMIT_FN_POINT_ID), &operation, 1);
        emit_hull_fill(&ctx);
    } else {
        emit_position_fill(&ctx);
    }
    if (!emit_nodes(&ctx)) {
        return 0;
    }
    dxil_body_end(module);
    if (is_hull && !emit_patch_function(&ctx, patch_entry, writers)) {
        return 0;
    }
    if (is_hull || program->stage == DXIL_SHADER_DOMAIN) {
        result->shader.state_words = state_words;
    }
    written = dxil_shader_metadata(module, entry, patch_entry, &result->shader);
    result->shader.state_words = NULL; /* (the working memory is the caller's again) */
    return written;
}
