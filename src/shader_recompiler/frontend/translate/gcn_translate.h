/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef SHADPS4_SHADER_RECOMPILER_FRONTEND_TRANSLATE_GCN_TRANSLATE_H
#define SHADPS4_SHADER_RECOMPILER_FRONTEND_TRANSLATE_GCN_TRANSLATE_H

/* The console's instructions made into the recompiler's. */

#include "shader_recompiler/backend/dxil/dxil_ir_opcodes.h"
#include "shader_recompiler/frontend/gcn_decode.h"
#include "shader_recompiler/ir/ir_make.h"

RETRO_BEGIN_DECLS

/* A pixel shader's inputs, HwFragmentRuntimeInfo::PsInput's bits */
#define GCN_INPUT_IS_DEFAULT 0x20u
#define GCN_INPUT_IS_FLAT 0x40u
#define GCN_INPUT_DEFAULT_VALUE(input) ((uint32_t)(input) >> 7 & 3u)

/* Qualifier's numbers: how the host is to interpolate an input */
enum gcn_qualifier {
    GCN_QUALIFIER_NONE,
    GCN_QUALIFIER_SMOOTH,
    GCN_QUALIFIER_NO_PERSPECTIVE,
    GCN_QUALIFIER_PER_VERTEX,
    GCN_QUALIFIER_FLAT,
    GCN_QUALIFIER_CENTROID,
    GCN_QUALIFIER_SAMPLE
};

/* A render target as a pixel shader's exports are made for it */
typedef struct gcn_color_target {
    uint8_t export_format;     /* AmdGpu::ShaderExportFormat */
    uint8_t number_conversion; /* AmdGpu::NumberConversion */
    uint8_t rounds_up;         /* the host does, where it should round to the nearest */
    uint8_t component_from[4]; /* the export's component each of the target's is */
} gcn_color_target_t;

#define GCN_COLOR_TARGETS 8
#define GCN_BARYCENTRIC_REGISTERS 16

/* What the translation of a pixel shader goes by */
typedef struct gcn_pixel_stage {
    gcn_color_target_t targets[GCN_COLOR_TARGETS];
    uint32_t depth_format;  /* AmdGpu::ShaderExportFormat */
    uint32_t depth_mask;    /* the components of a depth export that are looked at */
    int has_dual_source;    /* target 1 is target 0's second source */
    int reads_vertices;     /* the host gives an input's value at each of the three vertices */
    int is_by_hand;         /* and has to have it interpolated by the shader */
    const uint16_t* inputs; /* GCN_INPUT_* of each of the 32 */
    /* By vector register, how it interpolates: the two qualifiers, or GCN_QUALIFIER_NONE twice */
    uint8_t register_qualifiers[GCN_BARYCENTRIC_REGISTERS][2];
    /* What comes of it: each input's two qualifiers, and the targets exported to, a bit each */
    uint8_t (*input_qualifiers)[2];
    uint8_t* target_mask;
} gcn_pixel_stage_t;

/* The registers that stand for a pixel shader's local memory, which the console puts registers
 * into that do not fit: one for each 256 bytes, or 0 */
typedef struct gcn_spilled {
    uint32_t next_register; /* that the shader has not itself */
    uint8_t registers[256];
} gcn_spilled_t;

typedef struct gcn_translator {
    ir_place_t place;                /* where the instructions made go */
    uint32_t next_address;           /* in the code, of the instruction after the one translated */
    uint32_t clamps_nan;             /* what is clamped is 0 where it is no number (DX10_CLAMP) */
    const gcn_pixel_stage_t* pixel;  /* of a pixel shader, and */
    gcn_spilled_t* spilled;          /* this too. NULL for any other. */
    const uint8_t* position_outputs; /* ir_export_position's */
    uint32_t vector_count;           /* how many vector registers the shader has */
    int has_float16;                 /* the host works with floats of 16 bits */
    int is_before_tessellation;      /* a vertex shader the host tessellates after */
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

/* Those of the vector unit (gcn_vector.c) */
int gcn_translate_vector(const gcn_translator_t* translator, const gcn_inst_t* inst);

/* Those on the memory a workgroup shares and all of the GPU does, and swizzles of the lanes; and
 * V_READLANE_B32, V_READFIRSTLANE_B32 and V_WRITELANE_B32 (gcn_data_share.c) */
int gcn_translate_data_share(const gcn_translator_t* translator, const gcn_inst_t* inst);
int gcn_translate_lane(const gcn_translator_t* translator, const gcn_inst_t* inst);

/* Buffers and images (gcn_memory.c) */
int gcn_translate_memory(const gcn_translator_t* translator, const gcn_inst_t* inst);

/* What goes on to the next stage, and what comes from the one before (gcn_export.c) */
int gcn_translate_export(const gcn_translator_t* translator, const gcn_inst_t* inst);
int gcn_translate_interpolation(const gcn_translator_t* translator, const gcn_inst_t* inst);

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

/* What is asked for of the uppermost of some bits, found at @highest: the console counts from bit
 * @top down, the host from the lowest up. Both say -1 where there is none. */
static INLINE ir_value_t gcn_from_top(ir_place_t place, ir_value_t highest, uint32_t top) {
    const ir_value_t none = ir_value_u32(0xFFFFFFFFu);
    const ir_value_t count = ir_make_2(place, DXIL_IR_OP_ISub32, ir_value_u32(top), highest);

    return ir_make_select(place, ir_make_2(place, DXIL_IR_OP_INotEqual32, highest, none), count,
                          none);
}

/* A vector register's float */
static INLINE ir_value_t gcn_vector_float(const gcn_translator_t* translator, uint32_t number) {
    return ir_make_1(translator->place, DXIL_IR_OP_BitCastF32U32,
                     gcn_vector_register(translator, number));
}

/* @count scalar registers from @number on, as a vector */
static INLINE ir_value_t gcn_scalar_vector(const gcn_translator_t* translator, uint32_t number,
                                           uint32_t count) {
    ir_value_t words[4];
    uint32_t i;

    for (i = 0; i < count; i++) {
        words[i] = gcn_scalar_register(translator, number + i);
    }
    return ir_make_vector(translator->place, words, count);
}

RETRO_END_DECLS

#endif /* SHADPS4_SHADER_RECOMPILER_FRONTEND_TRANSLATE_GCN_TRANSLATE_H */
