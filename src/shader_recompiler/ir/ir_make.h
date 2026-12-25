/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef SHADPS4_SHADER_RECOMPILER_IR_IR_MAKE_H
#define SHADPS4_SHADER_RECOMPILER_IR_IR_MAKE_H

/* Instructions made where which one it is goes by its operands' types, by a format or by a
 * number: ir_make_1 and the like (ir_block.h) make one that is known. What there is no
 * instruction for stops the emulator. The C++ has all of them as IR::IREmitter. */

#include "shader_recompiler/ir/ir_block.h"

RETRO_BEGIN_DECLS

/* No other opcode than the first */
#define IR_OP_NONE 0xFFFFFFFFu

/* IR::Type's number of a value, an instruction's result by what it is */
static INLINE uint32_t ir_value_type_of(ir_value_t value) {
    return value.value_type == IR_VALUE_INST ? ir_inst_result_type(ir_value_inst(value))
                                             : value.value_type;
}

/* @op of @count operands, as many as it takes */
ir_value_t ir_make(ir_place_t place, uint32_t op, uint64_t flags, const ir_value_t* operands,
                   uint32_t count);

/* @op or @wide_op, which are the same but for the size of what they take: the one that the first
 * operand they differ in is of. The operands that are to be of one type have to be. */
ir_value_t ir_make_sized(ir_place_t place, uint32_t op, uint32_t wide_op, uint64_t flags,
                         const ir_value_t* operands, uint32_t count);

/* One of @op and the three after it, for 1 to 4 numbers at once (LoadBufferU32 to U32x4) */
ir_value_t ir_make_row(ir_place_t place, uint32_t op, uint32_t numbers, uint64_t flags,
                       const ir_value_t* operands, uint32_t count);

/* Whether a branch is taken: GCN_COND_* (gcn_cfg.h) */
ir_value_t ir_make_branch_taken(ir_place_t place, uint32_t cond);

/* A float's bits, or the whole number as it is */
ir_value_t ir_make_bits(ir_place_t place, ir_value_t value);

/* --- Vectors --- */

/* Of 2 to 4 numbers of a type, or of two pairs */
ir_value_t ir_make_vector(ir_place_t place, const ir_value_t* elements, uint32_t count);
ir_value_t ir_make_extract(ir_place_t place, ir_value_t vector, uint32_t element);

ir_value_t ir_make_select(ir_place_t place, ir_value_t condition, ir_value_t yes, ir_value_t no);

/* --- Formats --- */

/* Two numbers as the halves of a word, and back. @number_format: AmdGpu::NumberFormat */
ir_value_t ir_make_pack_16_16(ir_place_t place, uint32_t number_format, ir_value_t vector);
ir_value_t ir_make_unpack_16_16(ir_place_t place, uint32_t number_format, ir_value_t word);

/* --- Numbers --- */

/* A shift, @op or @wide_op by what is shifted, unless it is one by nothing */
ir_value_t ir_make_shift(ir_place_t place, uint32_t op, uint32_t wide_op, ir_value_t value,
                         ir_value_t shift);

/* Conversions, to so many bits: a float to a whole number; one of @from_bits to a float; whole
 * numbers, with their sign kept or not; floats */
ir_value_t ir_make_float_to_int(ir_place_t place, uint32_t bits, int is_signed, ir_value_t value);
ir_value_t ir_make_int_to_float(ir_place_t place, uint32_t bits, uint32_t from_bits, int is_signed,
                                ir_value_t value);
ir_value_t ir_make_int_resized(ir_place_t place, uint32_t bits, int is_signed, ir_value_t value);
ir_value_t ir_make_float_resized(ir_place_t place, uint32_t bits, ir_value_t value);

RETRO_END_DECLS

#endif /* SHADPS4_SHADER_RECOMPILER_IR_IR_MAKE_H */
