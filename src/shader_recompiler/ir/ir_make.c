/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "shader_recompiler/ir/ir_make.h"

#include <stdio.h>

#include "common/c_bridge.h"
#include "shader_recompiler/backend/dxil/dxil_ir_opcodes.h"
#include "shader_recompiler/frontend/gcn_cfg.h"
#include "shader_recompiler/ir/ir_names.h"

/* AmdGpu::NumberFormat */
enum {
    FORMAT_FLOAT = 7, /* the last there are instructions for */
    FORMATS_KNOWN
};

/* Stops the emulator: there is no @what for a value of @type */
static void no_such(int line, const char* what, uint32_t type) {
    char name[IR_NAME_ROOM];
    char message[IR_NAME_ROOM + 64];

    sprintf(message, "no %.40s for %s", what, ir_type_name(type, name, sizeof(name)));
    c_unreachable(__FILE__, line, "ir_make", message);
}

ir_value_t ir_make(ir_place_t place, uint32_t op, uint64_t flags, const ir_value_t* operands,
                   uint32_t count) {
    ir_inst_t* const inst = ir_inst_new(place.block->pool, op, count, flags);
    uint32_t i;

    if (count != ir_op_operand_count(op)) {
        c_unreachable(__FILE__, __LINE__, ir_op_name(op), "not the operands it takes");
    }
    inst->parent = place.block;
    list_hook_link_before(&inst->hook, place.before);
    for (i = 0; i < count; i++) {
        ir_arg_init(&inst->args[i], operands[i].value_type, operands[i].value_bits);
    }
    return ir_value_of(inst);
}

static ir_value_t make_number(ir_place_t place, uint32_t op, ir_value_t value, uint32_t number) {
    ir_value_t operands[2];

    operands[0] = value;
    operands[1] = ir_value_u32(number);
    return ir_make(place, op, 0, operands, 2);
}

ir_value_t ir_make_sized(ir_place_t place, uint32_t op, uint32_t wide_op, uint64_t flags,
                         const ir_value_t* operands, uint32_t count) {
    uint32_t which = 0;
    uint32_t type;
    uint32_t i;

    if (wide_op != IR_OP_NONE) {
        while (which + 1 < count &&
               ir_op_operand_type(op, which) == ir_op_operand_type(wide_op, which)) {
            which++;
        }
    }
    type = ir_value_type_of(operands[which]);
    if (type != ir_op_operand_type(op, which)) {
        if (wide_op == IR_OP_NONE || type != ir_op_operand_type(wide_op, which)) {
            no_such(__LINE__, ir_op_name(op), type);
        }
        op = wide_op;
    }
    for (i = which + 1; i < count; i++) {
        if (ir_op_operand_type(op, i) == type && ir_value_type_of(operands[i]) != type) {
            no_such(__LINE__, ir_op_name(op), ir_value_type_of(operands[i]) | type);
        }
    }
    return ir_make(place, op, flags, operands, count);
}

/* The rows ir_make_row goes along */
typedef char loads_in_a_row[DXIL_IR_OP_LoadBufferU32x4 - DXIL_IR_OP_LoadBufferU32 == 3 &&
                                    DXIL_IR_OP_LoadBufferF32x4 - DXIL_IR_OP_LoadBufferF32 == 3
                                ? 1
                                : -1];
typedef char stores_in_a_row[DXIL_IR_OP_StoreBufferU32x4 - DXIL_IR_OP_StoreBufferU32 == 3 &&
                                     DXIL_IR_OP_StoreBufferF32x4 - DXIL_IR_OP_StoreBufferF32 == 3
                                 ? 1
                                 : -1];

ir_value_t ir_make_row(ir_place_t place, uint32_t op, uint32_t numbers, uint64_t flags,
                       const ir_value_t* operands, uint32_t count) {
    if (numbers < 1 || numbers > 4) {
        no_such(__LINE__, ir_op_name(op), IR_VALUE_NONE);
    }
    return ir_make(place, op + numbers - 1, flags, operands, count);
}

ir_value_t ir_make_branch_taken(ir_place_t place, uint32_t cond) {
    ir_value_t halves[2];
    ir_value_t taken;

    switch (cond) {
    case GCN_COND_FALSE:
    case GCN_COND_TRUE:
        return ir_value(IR_VALUE_U1, cond == GCN_COND_TRUE);
    case GCN_COND_SCC0:
    case GCN_COND_SCC1:
        taken = ir_make_0(place, DXIL_IR_OP_GetScc);
        break;
    case GCN_COND_VCCZ:
    case GCN_COND_VCCNZ:
        halves[0] = ir_make_0(place, DXIL_IR_OP_GetVccLo);
        halves[1] = ir_make_0(place, DXIL_IR_OP_GetVccHi);
        taken = ir_make_1(place, DXIL_IR_OP_PackUint2x32, ir_make_vector(place, halves, 2));
        taken = ir_make_1(place, DXIL_IR_OP_InverseBallot, taken);
        break;
    case GCN_COND_EXECZ:
    case GCN_COND_EXECNZ:
        taken = ir_make_0(place, DXIL_IR_OP_GetExec);
        break;
    default:
        no_such(__LINE__, "branch", IR_VALUE_NONE);
        return ir_value(IR_VALUE_NONE, 0);
    }
    return cond == GCN_COND_SCC0 || cond == GCN_COND_VCCZ || cond == GCN_COND_EXECZ
               ? ir_make_1(place, DXIL_IR_OP_LogicalNot, taken)
               : taken;
}

ir_value_t ir_make_bits(ir_place_t place, ir_value_t value) {
    return ir_value_type_of(value) == IR_VALUE_F32
               ? ir_make_1(place, DXIL_IR_OP_BitCastU32F32, value)
               : value;
}

/* --- Vectors --- */

/* What there is for vectors of a type: of 2, 3 and 4 numbers */
typedef struct vector_ops {
    uint32_t types[3];
    uint16_t extract[3];
    uint16_t construct[3];
    uint16_t construct_pairs;
} vector_ops_t;

#define VECTOR_OPS(name, two, three, four)                                                         \
    {{two, three, four},                                                                           \
     {DXIL_IR_OP_CompositeExtract##name##x2, DXIL_IR_OP_CompositeExtract##name##x3,                \
      DXIL_IR_OP_CompositeExtract##name##x4},                                                      \
     {DXIL_IR_OP_CompositeConstruct##name##x2, DXIL_IR_OP_CompositeConstruct##name##x3,            \
      DXIL_IR_OP_CompositeConstruct##name##x4},                                                    \
     DXIL_IR_OP_CompositeConstruct##name##x2x2}

static const vector_ops_t whole_vectors =
    VECTOR_OPS(U32, IR_VALUE_U32X2, IR_VALUE_U32X3, IR_VALUE_U32X4);
static const vector_ops_t float_vectors =
    VECTOR_OPS(F32, IR_VALUE_F32X2, IR_VALUE_F32X3, IR_VALUE_F32X4);

/* The instructions for vectors of @type, and in @size how many numbers those have */
static const vector_ops_t* ops_of_vector(uint32_t type, uint32_t* size, const char* what) {
    uint32_t i;

    for (i = 0; i < 3; i++) {
        if (type == whole_vectors.types[i] || type == float_vectors.types[i]) {
            *size = i + 2;
            return type == whole_vectors.types[i] ? &whole_vectors : &float_vectors;
        }
    }
    no_such(__LINE__, what, type);
    return NULL;
}

ir_value_t ir_make_vector(ir_place_t place, const ir_value_t* elements, uint32_t count) {
    const uint32_t type = ir_value_type_of(elements[0]);
    const vector_ops_t* const ops =
        type == IR_VALUE_F32 || type == IR_VALUE_F32X2 ? &float_vectors : &whole_vectors;
    uint32_t i;

    for (i = 1; i < count; i++) {
        if (ir_value_type_of(elements[i]) != type) {
            no_such(__LINE__, "vector", ir_value_type_of(elements[i]) | type);
        }
    }
    if (count == 2 && (type == IR_VALUE_U32X2 || type == IR_VALUE_F32X2)) {
        return ir_make(place, ops->construct_pairs, 0, elements, 2);
    }
    if (count < 2 || count > 4 || (type != IR_VALUE_U32 && type != IR_VALUE_F32)) {
        no_such(__LINE__, "vector", type);
    }
    return ir_make(place, ops->construct[count - 2], 0, elements, count);
}

ir_value_t ir_make_extract(ir_place_t place, ir_value_t vector, uint32_t element) {
    const uint32_t type = ir_value_type_of(vector);
    uint32_t size;
    const vector_ops_t* const ops = ops_of_vector(type, &size, "element taken out");

    if (element >= size) {
        no_such(__LINE__, "element that far", type);
    }
    return make_number(place, ops->extract[size - 2], vector, element);
}

ir_value_t ir_make_select(ir_place_t place, ir_value_t condition, ir_value_t yes, ir_value_t no) {
    const uint32_t type = ir_value_type_of(yes);
    uint32_t op = DXIL_IR_OP_SelectU32;

    switch (type) {
    case IR_VALUE_U1:
        op = DXIL_IR_OP_SelectU1;
        break;
    case IR_VALUE_U32:
        break;
    case IR_VALUE_U64:
        op = DXIL_IR_OP_SelectU64;
        break;
    case IR_VALUE_F32:
        op = DXIL_IR_OP_SelectF32;
        break;
    default:
        no_such(__LINE__, "select", type);
    }
    if (ir_value_type_of(no) != type) {
        no_such(__LINE__, "select", ir_value_type_of(no) | type);
    }
    return ir_make_3(place, op, condition, yes, no);
}

/* --- Formats --- */

/* By their number format, 0 (a phi) where there is none */
static const uint16_t pack_ops[FORMATS_KNOWN] = {
    DXIL_IR_OP_PackUnorm2x16, DXIL_IR_OP_PackSnorm2x16, 0, 0,
    DXIL_IR_OP_PackUint2x16,  DXIL_IR_OP_PackSint2x16,  0, DXIL_IR_OP_PackHalf2x16};
static const uint16_t unpack_ops[FORMATS_KNOWN] = {
    DXIL_IR_OP_UnpackUnorm2x16, DXIL_IR_OP_UnpackSnorm2x16, 0, 0,
    DXIL_IR_OP_UnpackUint2x16,  DXIL_IR_OP_UnpackSint2x16,  0, DXIL_IR_OP_UnpackHalf2x16};

static ir_value_t make_packed(ir_place_t place, const uint16_t* ops, uint32_t number_format,
                              ir_value_t value) {
    if (number_format >= FORMATS_KNOWN || !ops[number_format]) {
        c_unreachable(__FILE__, __LINE__, "make_packed", "no such number format for two halves");
    }
    return ir_make_1(place, ops[number_format], value);
}

ir_value_t ir_make_pack_16_16(ir_place_t place, uint32_t number_format, ir_value_t vector) {
    return make_packed(place, pack_ops, number_format, vector);
}

ir_value_t ir_make_unpack_16_16(ir_place_t place, uint32_t number_format, ir_value_t word) {
    return make_packed(place, unpack_ops, number_format, word);
}

/* --- Numbers --- */

ir_value_t ir_make_shift(ir_place_t place, uint32_t op, uint32_t wide_op, ir_value_t value,
                         ir_value_t shift) {
    ir_value_t operands[2];

    if (shift.value_type == IR_VALUE_U32 && shift.value_bits == 0) {
        return value;
    }
    operands[0] = value;
    operands[1] = shift;
    return ir_make_sized(place, op, wide_op, 0, operands, 2);
}

/* The conversions: from a type to so many bits */
typedef struct conversion {
    uint32_t from;
    uint16_t to_bits;
    uint16_t op;
} conversion_t;

static const conversion_t float_to_signed[] = {{IR_VALUE_F32, 32, DXIL_IR_OP_ConvertS32F32},
                                               {IR_VALUE_F64, 32, DXIL_IR_OP_ConvertS32F64}};
static const conversion_t float_to_unsigned[] = {{IR_VALUE_F32, 32, DXIL_IR_OP_ConvertU32F32}};
static const conversion_t unsigned_resized[] = {{IR_VALUE_U32, 8, DXIL_IR_OP_ConvertU8U32},
                                                {IR_VALUE_U32, 16, DXIL_IR_OP_ConvertU16U32},
                                                {IR_VALUE_U8, 32, DXIL_IR_OP_ConvertU32U8},
                                                {IR_VALUE_U16, 32, DXIL_IR_OP_ConvertU32U16},
                                                {IR_VALUE_U32, 64, DXIL_IR_OP_ConvertU64U32}};
static const conversion_t signed_resized[] = {{IR_VALUE_U8, 32, DXIL_IR_OP_ConvertS32S8},
                                              {IR_VALUE_U16, 32, DXIL_IR_OP_ConvertS32S16}};
static const conversion_t float_resized[] = {{IR_VALUE_F32, 16, DXIL_IR_OP_ConvertF16F32},
                                             {IR_VALUE_F16, 32, DXIL_IR_OP_ConvertF32F16},
                                             {IR_VALUE_F64, 32, DXIL_IR_OP_ConvertF32F64},
                                             {IR_VALUE_F32, 64, DXIL_IR_OP_ConvertF64F32}};

static ir_value_t make_converted(ir_place_t place, const conversion_t* conversions, size_t count,
                                 uint32_t bits, ir_value_t value) {
    const uint32_t type = ir_value_type_of(value);
    size_t i;

    for (i = 0; i < count; i++) {
        if (conversions[i].from == type && conversions[i].to_bits == bits) {
            return ir_make_1(place, conversions[i].op, value);
        }
    }
    no_such(__LINE__, "conversion to that many bits", type);
    return value;
}

#define COUNT_OF(array) (sizeof(array) / sizeof((array)[0]))

ir_value_t ir_make_float_to_int(ir_place_t place, uint32_t bits, int is_signed, ir_value_t value) {
    return is_signed
               ? make_converted(place, float_to_signed, COUNT_OF(float_to_signed), bits, value)
               : make_converted(place, float_to_unsigned, COUNT_OF(float_to_unsigned), bits, value);
}

ir_value_t ir_make_int_to_float(ir_place_t place, uint32_t bits, uint32_t from_bits, int is_signed,
                                ir_value_t value) {
    if (from_bits == 32 && bits == 32) {
        return ir_make_1(place, is_signed ? DXIL_IR_OP_ConvertF32S32 : DXIL_IR_OP_ConvertF32U32,
                         value);
    }
    if (from_bits == 32 && bits == 64) {
        return ir_make_1(place, is_signed ? DXIL_IR_OP_ConvertF64S32 : DXIL_IR_OP_ConvertF64U32,
                         value);
    }
    if (from_bits != 16 || bits != 32 || is_signed) {
        no_such(__LINE__, "conversion to a float of that many bits", ir_value_type_of(value));
    }
    return ir_make_1(place, DXIL_IR_OP_ConvertF32U16, value);
}

ir_value_t ir_make_int_resized(ir_place_t place, uint32_t bits, int is_signed, ir_value_t value) {
    return is_signed
               ? make_converted(place, signed_resized, COUNT_OF(signed_resized), bits, value)
               : make_converted(place, unsigned_resized, COUNT_OF(unsigned_resized), bits, value);
}

ir_value_t ir_make_float_resized(ir_place_t place, uint32_t bits, ir_value_t value) {
    return make_converted(place, float_resized, COUNT_OF(float_resized), bits, value);
}
