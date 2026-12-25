/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef SHADPS4_SHADER_RECOMPILER_BACKEND_SPIRV_WRITER_H
#define SHADPS4_SHADER_RECOMPILER_BACKEND_SPIRV_WRITER_H

/* A program of the recompiler's written as SPIR-V, on spv_module.h: the types and constants all
 * of it uses (spirv_types.c), the way through its blocks (spirv_code.c), and the instructions
 * that need nothing but their operands (spirv_inst.c). What goes to the shader's buffers,
 * images and attributes is EmitContext's (spirv_emit_context.h), which has one of these as its
 * base. An id is a plain word, 0 for none, and an instruction's is its definition. */

#include "shader_recompiler/backend/dxil/dxil_ir.h"
#include "shader_recompiler/backend/spirv/spv_ops.h"
#include "shader_recompiler/ir/ir_block.h"

RETRO_BEGIN_DECLS

/* A type's place among the ids: that of its bit in enum ir_value_type, and behind those what
 * only SPIR-V has */
enum spirv_type {
    SPIRV_TYPE_U1 = 6,
    SPIRV_TYPE_U8,
    SPIRV_TYPE_U16,
    SPIRV_TYPE_U32,
    SPIRV_TYPE_U64,
    SPIRV_TYPE_F16,
    SPIRV_TYPE_F32,
    SPIRV_TYPE_F64,
    SPIRV_TYPE_U32X2,                        /* and of three and four */
    SPIRV_TYPE_F32X2 = SPIRV_TYPE_U32X2 + 6, /* (between them halves', which nothing has) */
    SPIRV_TYPE_S32X2 = SPIRV_TYPE_F32X2 + 3,
    SPIRV_TYPE_S32 = SPIRV_TYPE_S32X2 + 3,
    SPIRV_TYPE_VOID,
    SPIRV_TYPE_COUNT
};

/* Shared memory is there as words of 16, 32 and 64 bits */
#define SPIRV_SHARED_WIDTHS 3

typedef struct spirv_writer spirv_writer_t;

/* Writes an instruction this has nothing for */
typedef void (*spirv_other_fn)(spirv_writer_t* writer, ir_inst_t* inst);

struct spirv_writer {
    spv_module_t* spv; /* what is written into, the caller's */
    spirv_other_fn write_other;
    uint32_t last_label; /* the block the code is in. Whoever starts one says so here. */

    uint32_t type_ids[SPIRV_TYPE_COUNT]; /* 0 for doubles and halves the shader does not use */
    uint32_t signed_product_type;        /* the two halves of a product */
    uint32_t unsigned_product_type;
    uint32_t fraction_f32_type; /* a float taken apart: the fraction and the exponent */
    uint32_t fraction_f64_type;
    uint32_t false_id;
    uint32_t true_id;
    uint32_t zero_u32_id;
    uint32_t zero_f32_id;
    uint32_t one_f32_id;
    uint32_t two_pi_id;
    uint32_t glsl_set; /* GLSL.std.450's id, once it is asked for */

    /* The caller's to say: */
    int is_contracted;     /* the host may make one instruction of a product and a sum */
    int has_broken_clamp;  /* the host's clamp of integers is wrong */
    int has_three_operand; /* the least, the greatest and the middle of three */
    int has_clock;
    int is_hull;
    int is_shared_aliased; /* there is more than one width: each variable is a struct */
    uint32_t shared_variables[SPIRV_SHARED_WIDTHS];
    uint32_t shared_pointers[SPIRV_SHARED_WIDTHS]; /* the types of pointers to its words */
    uint32_t lane_variable;
    uint32_t pack_uf11_function; /* small floats, on their own functions */
    uint32_t pack_uf10_function;
    uint32_t unpack_uf11_function;
    uint32_t unpack_uf10_function;

    /* spirv_write_code's */
    uint32_t loop_counter;  /* the variable that counts passes of loops, or 0. It is one more of
                               the shader's interface. */
    ir_scratch_list_t phis; /* in the order they are written */
    uint32_t phi_index;
};

/* The types and constants, in a module just reset */
void spirv_define_types(spirv_writer_t* writer, int has_f16, int has_f64);

/* The id of a value: an instruction's result, or a constant */
uint32_t spirv_value(spirv_writer_t* writer, uint32_t value_type, uint64_t value_bits);
uint32_t spirv_constant_u32(spirv_writer_t* writer, uint32_t number);
uint32_t spirv_constant_f32(spirv_writer_t* writer, float number);

/* A pointer to the word of 2 << @width bytes that is @offset bytes into shared memory */
uint32_t spirv_shared_pointer(spirv_writer_t* writer, uint32_t width, uint32_t offset);

/* Places @label: what follows is its block's */
void spirv_begin_block(spirv_writer_t* writer, uint32_t label);

/* Writes the instruction and sets its definition. 0 if it is not one of those here. */
int spirv_write_inst(spirv_writer_t* writer, ir_inst_t* inst);

/* The code of the program with these nodes and blocks, from its first label to the last
 * return: the caller's function is around it */
void spirv_write_code(spirv_writer_t* writer, const ir_syntax_node_t* nodes, uint32_t node_count,
                      ir_block_t* const* blocks, uint32_t block_count);

static INLINE uint32_t spirv_operand(spirv_writer_t* writer, const ir_inst_t* inst,
                                     uint32_t index) {
    const ir_arg_t* const arg = &inst->args[index];

    return arg->value_type == IR_VALUE_INST
               ? ((const ir_inst_t*)(uintptr_t)arg->value_bits)->definition
               : spirv_value(writer, arg->value_type, arg->value_bits);
}

RETRO_END_DECLS

#endif /* SHADPS4_SHADER_RECOMPILER_BACKEND_SPIRV_WRITER_H */
