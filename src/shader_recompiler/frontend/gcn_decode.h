/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef SHADPS4_SHADER_RECOMPILER_FRONTEND_GCN_DECODE_H
#define SHADPS4_SHADER_RECOMPILER_FRONTEND_GCN_DECODE_H

/* The decoder of the console's shader code. An instruction is decoded straight into the
 * caller's gcn_inst_t: 64 bytes, a cache line, holding what the translator reads. */

#include <stddef.h>

#include <retro_common_api.h>

#include "shader_recompiler/frontend/gcn_encoding.h"

#ifdef __cplusplus
/* The same members, as the enums the translator switches on */
#include "shader_recompiler/frontend/instruction.h"
typedef Shader::Gcn::Opcode gcn_opcode_t;
typedef Shader::Gcn::InstEncoding gcn_encoding_t;
typedef Shader::Gcn::InstCategory gcn_category_t;
typedef Shader::Gcn::OperandField gcn_field_t;
typedef Shader::Gcn::InstControl gcn_control_t;
#else
#include <stdint.h>
typedef uint16_t gcn_opcode_t;
typedef uint8_t gcn_encoding_t;
typedef uint8_t gcn_category_t;
typedef uint16_t gcn_field_t;
typedef uint64_t gcn_control_t;
#endif

RETRO_BEGIN_DECLS

#define GCN_MAX_SRC 4
#define GCN_MAX_DST 2

/* gcn_operand_t::flags. The first three are applied to what is read, the next two pick the
 * half of a packed 16-bit operand, the last is applied to what is stored */
#define GCN_OPERAND_NEG 0x01u
#define GCN_OPERAND_NEG_HI 0x02u
#define GCN_OPERAND_ABS 0x04u
#define GCN_OPERAND_OP_SEL 0x08u
#define GCN_OPERAND_OP_SEL_HI 0x10u
#define GCN_OPERAND_CLAMP 0x20u

typedef struct gcn_operand {
    uint32_t code; /* the register, a constant's code or the literal */
    gcn_field_t field;
    uint8_t flags;
    uint8_t omod; /* what a result is multiplied by: gcn_omod_scale[omod], unless 0 */
} gcn_operand_t;

typedef struct gcn_inst {
    gcn_control_t control; /* the instruction's first two words (the second 0 if it has one) */
    gcn_operand_t src[GCN_MAX_SRC];
    gcn_operand_t dst[GCN_MAX_DST];
    gcn_opcode_t opcode;
    gcn_encoding_t encoding;
    gcn_category_t category;
    uint8_t length; /* in bytes, with its literal */
    uint8_t src_count;
    uint8_t dst_count;
} gcn_inst_t;

/* The multipliers of a result, by gcn_operand_t::omod */
extern const float gcn_omod_scale[4];

/* The encoding of the instruction whose first word is @word, GCN_ENC_ILLEGAL if it is none */
gcn_encoding_t gcn_encoding_of(uint32_t word);

/* Decodes the instruction at @code, which ends before @end, into @out. Gives where the next
 * one is, never past @end: a word missing at the end reads as 0. Code that is no instruction
 * stops the emulator. */
const uint32_t* gcn_decode(const uint32_t* code, const uint32_t* end, gcn_inst_t* out);

/* How many words the instruction whose first is @word takes, without decoding it */
unsigned gcn_inst_words(uint32_t word);

/* Whether the @num_words words of @code store to memory: a buffer or an image written (MUBUF,
 * MTBUF and MIMG stores and atomics) */
int gcn_code_writes_memory(const uint32_t* code, size_t num_words);

/* A shader's instructions, in storage kept from one shader to the next */
typedef struct gcn_inst_list {
    gcn_inst_t* insts;
    size_t count;
    size_t capacity;
} gcn_inst_list_t;

/* Fills @list (zeroed before its first use) with the instructions of @code. 0 if there is no
 * memory for them */
int gcn_inst_list_decode(gcn_inst_list_t* list, const uint32_t* code, size_t num_words);
void gcn_inst_list_free(gcn_inst_list_t* list);

/* For the decoder: each encoding's opcodes (gcn_format.c), a byte each: the category, how
 * many operands are read (<< 4), GCN_FORMAT_VALID; 0 where there is no such opcode */
#define GCN_FORMAT_VALID 0x80u
typedef struct gcn_encoding_formats {
    const uint8_t* formats;
    uint16_t map; /* GCN_OP_MAP_* */
    uint16_t count;
} gcn_encoding_formats_t;
extern const gcn_encoding_formats_t gcn_encoding_formats[GCN_ENC_COUNT];

RETRO_END_DECLS

#ifdef __cplusplus
static_assert(sizeof(gcn_operand_t) == 8 && sizeof(gcn_inst_t) == 64);

namespace Shader::Gcn {
using GcnInst = gcn_inst_t;
using InstOperand = gcn_operand_t;
} // namespace Shader::Gcn
#endif

#endif /* SHADPS4_SHADER_RECOMPILER_FRONTEND_GCN_DECODE_H */
