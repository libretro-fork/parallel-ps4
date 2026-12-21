/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <string.h>

#include "shader_recompiler/backend/dxil/dxil_emit.h"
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
#define OP_FMAX 35u
#define OP_FMIN 36u
#define OP_IMAX 37u
#define OP_IMIN 38u
#define OP_UMAX 39u
#define OP_UMIN 40u
#define OP_FMAD 46u
#define OP_UMUL 42u
#define OP_IBFE 51u
#define OP_UBFE 52u
#define OP_DISCARD 82u

#define EMIT_ATTRIBUTES 104u /* IR::Attribute::Max and a little */
#define EMIT_NO_ELEMENT 0xffu
#define EMIT_BUFFERS DXIL_EMIT_BUFFERS_MAX
#define EMIT_IMAGES DXIL_EMIT_IMAGES_MAX
#define EMIT_SAMPLERS DXIL_EMIT_SAMPLERS_MAX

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
    /* The buffers read, by the number the program has them under: each one's handle, made
     * in the function's first block */
    dxil_value_t buffers[EMIT_BUFFERS];
    /* And the images and samplers it samples with */
    dxil_value_t images[EMIT_IMAGES];
    dxil_value_t samplers[EMIT_SAMPLERS];
    dxil_type_t type_two_i32;
    /* A pixel shader that reads the barycentric weights reads its parameters as they are at
     * each vertex and interpolates them itself */
    int per_vertex;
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
    case DXIL_IR_TYPE_U32:
    case DXIL_IR_TYPE_U64:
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
        "dx.op.tertiary.i32", "dx.op.binaryWithTwoOuts.i32"};
    dxil_type_t parameters[4];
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
    case EMIT_FN_TWO_OUTS_I32: {
        /* Two results at once: a product's two halves */
        dxil_type_t members[2];
        members[0] = ctx->ops.type_i32;
        members[1] = ctx->ops.type_i32;
        ctx->type_two_i32 = dxil_type_struct(ctx->module, "dx.types.twoi32", members, 2);
        parameters[1] = ctx->ops.type_i32;
        parameters[2] = ctx->ops.type_i32;
        result = ctx->type_two_i32;
        count = 3;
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

/* A signature element for attribute @attribute, read (@output 0) or written: what it is
 * called, what it holds and the register it is in. Returns 0 for an attribute this stage does
 * not have that way yet.
 *
 * The registers are the same in the stage that writes and the stage that reads: the position
 * in 0, parameter n in n + 1, target n in n. (A vertex shader's inputs are numbered apart, by
 * emit_signatures.) */
static int emit_element(const emit_context_t* ctx, unsigned attribute, int output,
                        dxil_signature_element_t* element) {
    const enum dxil_shader_kind stage = ctx->program->stage;
    memset(element, 0, sizeof(*element));
    element->type = DXIL_SIGNATURE_FLOAT32;
    element->columns = 4;
    if (attribute >= DXIL_IR_ATTRIBUTE_PARAM0 && attribute < DXIL_IR_ATTRIBUTE_PARAM0 + 32 &&
        (stage == DXIL_SHADER_VERTEX || (stage == DXIL_SHADER_PIXEL && !output))) {
        element->name = "TEXCOORD";
        element->index = attribute - DXIL_IR_ATTRIBUTE_PARAM0;
        element->semantic = DXIL_SEMANTIC_ARBITRARY;
        element->row = (uint8_t)(attribute - DXIL_IR_ATTRIBUTE_PARAM0 + 1);
        /* Between stages it is interpolated, unless the pixel shader does that itself; a
         * vertex's own inputs are not */
        if (stage == DXIL_SHADER_PIXEL || output) {
            element->interpolation =
                (uint8_t)(stage == DXIL_SHADER_PIXEL && ctx->per_vertex
                              ? DXIL_INTERPOLATION_CONSTANT
                              : DXIL_INTERPOLATION_LINEAR);
        }
        return element->row < 32;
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
    if (stage == DXIL_SHADER_VERTEX && output && attribute == DXIL_IR_ATTRIBUTE_POSITION0) {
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

/* The signatures, from what the program reads and writes: an element for each attribute, in
 * the order of the attributes' numbers */
static int emit_signatures(emit_context_t* ctx) {
    const dxil_ir_program_t* const program = ctx->program;
    dxil_emit_result_t* const result = ctx->result;
    unsigned inputs = 0;
    unsigned outputs = 0;
    unsigned resources = 0;
    unsigned weights = 0;
    uint32_t buffers_read = 0;
    uint32_t images_read = 0;
    uint32_t samplers_read = 0;
    unsigned attribute;
    unsigned component;
    uint32_t i;
    memset(&result->shader, 0, sizeof(result->shader));
    memset(ctx->input_of, EMIT_NO_ELEMENT, sizeof(ctx->input_of));
    memset(ctx->output_of, EMIT_NO_ELEMENT, sizeof(ctx->output_of));
    memset(ctx->input_used, 0, sizeof(ctx->input_used));
    memset(ctx->output_used, 0, sizeof(ctx->output_used));
    ctx->per_vertex = 0;
    for (i = 0; i < program->inst_count; i++) {
        const dxil_ir_inst_t* const inst = &program->insts[i];
        const dxil_ir_value_t* const args = program->args + inst->first_arg;
        switch (inst->opcode) {
        case DXIL_IR_OP_GetAttribute:
        case DXIL_IR_OP_GetAttributeU32:
            if (inst->arg_count < 2 || !emit_attribute(ctx, &args[0], &attribute) ||
                !emit_small(&args[1], 4, &component)) {
                return emit_refuse(ctx, i);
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
                !emit_small(&args[2], 4, &component)) {
                return emit_refuse(ctx, i);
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
            if (inst->arg_count != 2 || !emit_small(&args[0], EMIT_BUFFERS, &component)) {
                return emit_refuse(ctx, i);
            }
            buffers_read |= 1u << component;
            break;
        case DXIL_IR_OP_ImageSampleImplicitLod:
        case DXIL_IR_OP_ImageSampleExplicitLod:
            /* The image in the low half of the first operand, the sampler in the high */
            if (inst->arg_count != 4 || args[0].type != DXIL_IR_TYPE_U32 ||
                (args[0].payload & 0xffffu) >= EMIT_IMAGES ||
                (args[0].payload & 0xffffu) >= program->image_count ||
                (args[0].payload >> 16) >= EMIT_SAMPLERS) {
                return emit_refuse(ctx, i);
            }
            images_read |= 1u << (args[0].payload & 0xffffu);
            samplers_read |= 1u << (args[0].payload >> 16);
            break;
        default:
            break;
        }
    }
    /* A buffer read is a raw buffer in the register of its number */
    for (i = 0; i < EMIT_BUFFERS; i++) {
        if (buffers_read & (1u << i)) {
            dxil_resource_binding_t* const resource = &result->resources[resources];
            resource->type = DXIL_RESOURCE_SRV_RAW;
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
    /* An image is a texture in the register of its place, in a space of the images' own */
    for (i = 0; i < EMIT_IMAGES; i++) {
        if (images_read & (1u << i)) {
            dxil_resource_binding_t* const resource = &result->resources[resources];
            resource->type = DXIL_RESOURCE_SRV_TYPED;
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
    for (attribute = 0; attribute < EMIT_ATTRIBUTES; attribute++) {
        if (ctx->input_used[attribute] != 0) {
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
            ctx->input_of[attribute] = (uint8_t)inputs++;
        }
        if (ctx->output_used[attribute] != 0) {
            if (outputs >= DXIL_SIGNATURE_ELEMENTS_MAX ||
                !emit_element(ctx, attribute, 1, &result->outputs[outputs])) {
                result->refused_attribute = attribute;
                result->refused_attribute_output = 1;
                return emit_refuse(ctx, program->inst_count);
            }
            result->outputs[outputs].used = ctx->output_used[attribute];
            ctx->output_of[attribute] = (uint8_t)outputs++;
        }
    }
    result->shader.kind = program->stage;
    result->shader.inputs = result->inputs;
    result->shader.input_count = inputs;
    result->shader.outputs = result->outputs;
    result->shader.output_count = outputs;
    result->shader.resources = result->resources;
    result->shader.resource_count = resources;
    return 1;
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
    for (i = 0; i < EMIT_BUFFERS; i++) {
        if (ctx->buffers[i] != DXIL_NONE) {
            ctx->buffers[i] = emit_handle(ctx, ctx->buffers[i]);
        }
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
    case DXIL_IR_OP_UndefU32:
    case DXIL_IR_OP_UndefU32x2:
    case DXIL_IR_OP_UndefU32x3:
    case DXIL_IR_OP_UndefU32x4:
    case DXIL_IR_OP_UndefF32:
    case DXIL_IR_OP_UndefU64:
        for (i = 0; i < components; i++) {
            out[i] = dxil_const_undef(m, emit_scalar_type(ctx, inst->type));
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
        if (!emit_attribute(ctx, &args[0], &attribute) || !emit_small(&args[1], 4, &component) ||
            ctx->input_of[attribute] == EMIT_NO_ELEMENT ||
            component >= ctx->result->inputs[ctx->input_of[attribute]].columns) {
            return emit_refuse(ctx, index);
        }
        if (emit_barycentric(attribute)) {
            component++;
        }
        if (ctx->per_vertex && attribute >= DXIL_IR_ATTRIBUTE_PARAM0 &&
            attribute < DXIL_IR_ATTRIBUTE_PARAM0 + 32) {
            /* The parameter as it is at one of the triangle's vertices */
            unsigned vertex;
            if (inst->arg_count < 3 || !emit_small(&args[2], 3, &vertex)) {
                return emit_refuse(ctx, index);
            }
            out[0] = dxil_shader_attribute_at_vertex(m, &ctx->ops, ctx->input_of[attribute], 0,
                                                     component, vertex);
        } else {
            out[0] = dxil_shader_load_input(m, &ctx->ops,
                                            ctx->result->inputs[ctx->input_of[attribute]].type,
                                            ctx->input_of[attribute], 0, component);
        }
        /* A number asked for as a float, or the other way round, is its bits */
        if (out[0] != DXIL_NONE &&
            dxil_value_type(m, out[0]) != emit_scalar_type(ctx, inst->type)) {
            out[0] = dxil_inst_cast(m, DXIL_BITCAST, out[0], emit_scalar_type(ctx, inst->type));
        }
        return out[0] != DXIL_NONE || emit_refuse(ctx, index);
    case DXIL_IR_OP_SetAttribute:
        if (!emit_attribute(ctx, &args[0], &attribute) || !emit_small(&args[2], 4, &component) ||
            ctx->output_of[attribute] == EMIT_NO_ELEMENT) {
            return emit_refuse(ctx, index);
        }
        a = emit_operand(ctx, &args[1], 0);
        if (a == DXIL_NONE) {
            return emit_refuse(ctx, index);
        }
        dxil_shader_store_output(m, &ctx->ops, DXIL_SIGNATURE_FLOAT32,
                                 ctx->output_of[attribute], 0, component, a);
        return 1;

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
        /* A texture of integers is not sampled in Direct3D: not translated yet */
        if (coordinate_count == 0 || described->component != DXIL_SIGNATURE_FLOAT32 ||
            components != 4) {
            return emit_refuse(ctx, index);
        }
        for (i = 0; i < 4; i++) {
            coordinates[i] = i < coordinate_count ? emit_operand(ctx, &args[1], i) : DXIL_NONE;
            if (i < coordinate_count && coordinates[i] == DXIL_NONE) {
                return emit_refuse(ctx, index);
            }
        }
        if (opcode == DXIL_IR_OP_ImageSampleExplicitLod) {
            how = DXIL_SAMPLE_LEVEL;
            extra = emit_operand(ctx, &args[2], 0);
            if (extra == DXIL_NONE) {
                return emit_refuse(ctx, index);
            }
        } else {
            /* The level from how the coordinates change between pixels: a pixel shader's */
            if (ctx->program->stage != DXIL_SHADER_PIXEL) {
                return emit_refuse(ctx, index);
            }
            how = DXIL_SAMPLE;
            if (args[2].type != DXIL_IR_TYPE_VOID) {
                how = DXIL_SAMPLE_BIAS;
                extra = emit_operand(ctx, &args[2], 0);
                if (extra == DXIL_NONE) {
                    return emit_refuse(ctx, index);
                }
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
            /* The upper half of the 64-bit product: the first of the two the operation
             * gives */
            if (inst->arg_count == 2) {
                out[0] = dxil_inst_extract(
                    m, emit_op(ctx, EMIT_FN_TWO_OUTS_I32, OP_UMUL, a, b), 0);
            }
            break;
        case DXIL_IR_OP_BitFieldUExtract:
        case DXIL_IR_OP_BitFieldSExtract:
            /* (value, first bit, how many): the operation takes how many, the first bit,
             * the value */
            if (inst->arg_count == 3) {
                out[0] = emit_op3(ctx, EMIT_FN_TERTIARY_I32,
                                  opcode == DXIL_IR_OP_BitFieldUExtract ? OP_UBFE : OP_IBFE, c,
                                  b, a);
            }
            break;
        case DXIL_IR_OP_FPMax32:
        case DXIL_IR_OP_FPMin32:
            if (inst->arg_count == 2) {
                out[0] = emit_op(ctx, EMIT_FN_BINARY_F32,
                                 opcode == DXIL_IR_OP_FPMax32 ? OP_FMAX : OP_FMIN, a, b);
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
        if (inst->opcode != DXIL_IR_OP_Phi) {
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

size_t dxil_emit_scratch_size(const dxil_ir_program_t* program) {
    return (size_t)program->inst_count * 4 * sizeof(dxil_value_t) +
           (size_t)program->block_count * sizeof(dxil_label_t);
}

int dxil_emit(const dxil_ir_program_t* program, dxil_module_t* module, void* scratch,
              size_t scratch_size, dxil_emit_result_t* result) {
    emit_context_t ctx;
    dxil_value_t entry;
    uint32_t n;
    uint32_t i;
    result->refused_inst = program->inst_count;
    result->refused_opcode = DXIL_IR_OP_COUNT;
    result->refused_attribute = DXIL_EMIT_NO_ATTRIBUTE;
    result->refused_attribute_output = 0;
    if (!scratch || scratch_size < dxil_emit_scratch_size(program) ||
        (program->stage != DXIL_SHADER_VERTEX && program->stage != DXIL_SHADER_PIXEL)) {
        return 0;
    }
    ctx.program = program;
    ctx.module = module;
    ctx.result = result;
    ctx.values = (dxil_value_t*)scratch;
    ctx.labels = (dxil_label_t*)(ctx.values + (size_t)program->inst_count * 4);
    for (i = 0; i < program->inst_count * 4; i++) {
        ctx.values[i] = DXIL_NONE;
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
    ctx.type_two_i32 = DXIL_NONE;
    entry = dxil_function(module, "main",
                          dxil_type_function(module, ctx.ops.type_void, NULL, 0), 1);
    dxil_body_begin(module, entry);
    for (i = 0; i < program->block_count; i++) {
        ctx.labels[i] = dxil_label(module);
    }
    /* The function's first block is open, and holds the resources' handles: the program's
     * first block follows it */
    emit_handles(&ctx);
    ctx.block_open = 1;
    for (n = 0; n < program->node_count; n++) {
        const dxil_ir_node_t* const node = &program->nodes[n];
        dxil_value_t condition = DXIL_NONE;
        if (node->block >= program->block_count || node->merge >= program->block_count ||
            node->other >= program->block_count) {
            return emit_refuse(&ctx, program->inst_count);
        }
        if (node->type == DXIL_IR_NODE_IF || node->type == DXIL_IR_NODE_REPEAT ||
            node->type == DXIL_IR_NODE_BREAK) {
            condition = emit_operand(&ctx, &node->condition, 0);
            if (condition == DXIL_NONE || !ctx.block_open) {
                return emit_refuse(&ctx, program->inst_count);
            }
        }
        switch (node->type) {
        case DXIL_IR_NODE_BLOCK: {
            const dxil_ir_block_t* const block = &program->blocks[node->block];
            if (ctx.block_open) {
                dxil_inst_branch(module, ctx.labels[node->block]);
            }
            dxil_label_place(module, ctx.labels[node->block]);
            ctx.block_open = 1;
            if (block->first_inst > program->inst_count ||
                block->inst_count > program->inst_count - block->first_inst) {
                return emit_refuse(&ctx, program->inst_count);
            }
            for (i = 0; i < block->inst_count; i++) {
                const dxil_ir_inst_t* const inst = &program->insts[block->first_inst + i];
                if (inst->first_arg > program->arg_count ||
                    inst->arg_count > program->arg_count - inst->first_arg ||
                    !emit_inst(&ctx, block->first_inst + i)) {
                    if (result->refused_opcode == DXIL_IR_OP_COUNT) {
                        emit_refuse(&ctx, block->first_inst + i);
                    }
                    return 0;
                }
            }
            break;
        }
        case DXIL_IR_NODE_IF:
            dxil_inst_branch_if(module, condition, ctx.labels[node->block],
                                ctx.labels[node->merge]);
            ctx.block_open = 0;
            break;
        case DXIL_IR_NODE_END_IF:
            if (ctx.block_open) {
                dxil_inst_branch(module, ctx.labels[node->merge]);
                ctx.block_open = 0;
            }
            break;
        case DXIL_IR_NODE_LOOP:
            if (!ctx.block_open) {
                return emit_refuse(&ctx, program->inst_count);
            }
            dxil_inst_branch(module, ctx.labels[node->block]);
            ctx.block_open = 0;
            break;
        case DXIL_IR_NODE_REPEAT:
            dxil_inst_branch_if(module, condition, ctx.labels[node->block],
                                ctx.labels[node->merge]);
            ctx.block_open = 0;
            break;
        case DXIL_IR_NODE_BREAK:
            dxil_inst_branch_if(module, condition, ctx.labels[node->merge],
                                ctx.labels[node->other]);
            ctx.block_open = 0;
            break;
        case DXIL_IR_NODE_RETURN:
            if (!ctx.block_open) {
                return emit_refuse(&ctx, program->inst_count);
            }
            dxil_inst_ret(module, DXIL_NONE);
            ctx.block_open = 0;
            break;
        case DXIL_IR_NODE_UNREACHABLE:
            if (!ctx.block_open) {
                return emit_refuse(&ctx, program->inst_count);
            }
            dxil_inst_unreachable(module);
            ctx.block_open = 0;
            break;
        default:
            return emit_refuse(&ctx, program->inst_count);
        }
    }
    if (ctx.block_open || !emit_phis(&ctx)) {
        return 0;
    }
    dxil_body_end(module);
    return dxil_shader_metadata(module, entry, &result->shader);
}
