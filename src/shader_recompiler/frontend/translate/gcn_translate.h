/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef SHADPS4_SHADER_RECOMPILER_FRONTEND_TRANSLATE_GCN_TRANSLATE_H
#define SHADPS4_SHADER_RECOMPILER_FRONTEND_TRANSLATE_GCN_TRANSLATE_H

/* The console's instructions made into the recompiler's. */

#include "shader_recompiler/backend/dxil/dxil_ir_opcodes.h"
#include "shader_recompiler/frontend/gcn_decode.h"
#include "shader_recompiler/ir/ir_make.h"

RETRO_BEGIN_DECLS

typedef struct gcn_translator {
    ir_place_t place;      /* where the instructions made go */
    uint32_t next_address; /* in the code, of the instruction after the one translated */
    uint32_t clamps_nan;   /* what is clamped is 0 where it is no number (DX10_CLAMP) */
} gcn_translator_t;

/* --- Operands (gcn_operands.c). One an instruction cannot have stops the emulator. --- */

/* What @operand reads as a number of @type: IR_VALUE_U32, F32, U64 or F64 */
ir_value_t gcn_source(const gcn_translator_t* translator, const gcn_operand_t* operand,
                      uint32_t type);

/* The half of a register an operand of 16 bits picks, as a whole number or as a float of 32 */
ir_value_t gcn_source_int16(const gcn_translator_t* translator, const gcn_operand_t* operand,
                            int is_signed);
ir_value_t gcn_source_half(const gcn_translator_t* translator, const gcn_operand_t* operand);

/* Two of them, as a packed instruction has them */
void gcn_source_int16_pair(const gcn_translator_t* translator, const gcn_operand_t* operand,
                           int is_signed, ir_value_t* numbers);
void gcn_source_half_pair(const gcn_translator_t* translator, const gcn_operand_t* operand,
                          ir_value_t* numbers);

/* A float of 32 or 16 bits, whichever the operand of a mixing instruction says */
ir_value_t gcn_source_mixed(const gcn_translator_t* translator, const gcn_operand_t* operand);

/* Stores a result, of 32 bits or of 64 by its type. A float is multiplied and clamped first as
 * the operand says. */
void gcn_store(const gcn_translator_t* translator, const gcn_operand_t* operand, ir_value_t value);

/* Stores a number of 32 bits, whole or a float, as the half of a register the operand picks */
void gcn_store_16(const gcn_translator_t* translator, const gcn_operand_t* operand,
                  ir_value_t value, int is_signed);
/* And two, both of one type */
void gcn_store_16_pair(const gcn_translator_t* translator, const gcn_operand_t* operand,
                       const ir_value_t* numbers, int is_signed);

/* --- Instructions. 0 for an opcode there is no translation of. --- */

/* Those of the scalar unit: arithmetic, loads and what steers the program (gcn_scalar.c) */
int gcn_translate_scalar(const gcn_translator_t* translator, const gcn_inst_t* inst);

/* --- */

static INLINE ir_value_t gcn_scalar_register(const gcn_translator_t* translator, uint32_t number) {
    return ir_make_1(translator->place, DXIL_IR_OP_GetScalarRegister,
                     ir_value(IR_VALUE_SCALAR_REG, number));
}

static INLINE ir_value_t gcn_vector_register(const gcn_translator_t* translator, uint32_t number) {
    return ir_make_1(translator->place, DXIL_IR_OP_GetVectorRegister,
                     ir_value(IR_VALUE_VECTOR_REG, number));
}

static INLINE void gcn_set_scalar_register(const gcn_translator_t* translator, uint32_t number,
                                           ir_value_t value) {
    ir_make_2(translator->place, DXIL_IR_OP_SetScalarRegister,
              ir_value(IR_VALUE_SCALAR_REG, number), ir_make_bits(translator->place, value));
}

static INLINE void gcn_set_vector_register(const gcn_translator_t* translator, uint32_t number,
                                           ir_value_t value) {
    ir_make_2(translator->place, DXIL_IR_OP_SetVectorRegister,
              ir_value(IR_VALUE_VECTOR_REG, number), ir_make_bits(translator->place, value));
}

RETRO_END_DECLS

#endif /* SHADPS4_SHADER_RECOMPILER_FRONTEND_TRANSLATE_GCN_TRANSLATE_H */
