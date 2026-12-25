/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef SHADPS4_SHADER_RECOMPILER_BACKEND_DXIL_DXIL_FLATTEN_H
#define SHADPS4_SHADER_RECOMPILER_BACKEND_DXIL_DXIL_FLATTEN_H

/* The recompiler's program laid flat for the DXIL backend (dxil_ir.h), and the container made
 * of it. All of it is in the scratch memory of the program's own pool, which is kept from one
 * shader to the next: a shader like those before it takes nothing from the heap. */

#include "shader_recompiler/backend/dxil/dxil_emit.h"
#include "shader_recompiler/backend/dxil/dxil_ir.h"
#include "shader_recompiler/ir/ir_block.h"

RETRO_BEGIN_DECLS

/* Fills in @flat's nodes, blocks, instructions and operands, numbered in the order the program
 * lists them, from the program as it is after the recompiler's passes. What a value or a node
 * names that is not in @blocks has a number past every other, which no backend takes. The
 * instructions' and blocks' marks are changed. */
void dxil_flatten(dxil_ir_program_t* flat, ir_block_t* const* blocks, uint32_t count,
                  const ir_syntax_node_t* nodes, uint32_t node_count);

/* What the translator makes of a program */
typedef struct dxil_translation {
    uint8_t* container; /* NULL if it does not take it */
    size_t container_size;
    dxil_emit_result_t* result;
    const dxil_module_t* module; /* NULL if there is no room for one */
} dxil_translation_t;

/* Gives whether there is a container */
int dxil_translate(dxil_translation_t* translation, const dxil_ir_program_t* program,
                   ir_inst_pool_t* pool);

/* Puts into the @room bytes at @reason what stopped the translation of @program, in a line */
#define DXIL_REASON_ROOM 128
void dxil_translation_refusal(const dxil_translation_t* translation,
                              const dxil_ir_program_t* program, char reason[DXIL_REASON_ROOM]);

RETRO_END_DECLS

#endif /* SHADPS4_SHADER_RECOMPILER_BACKEND_DXIL_DXIL_FLATTEN_H */
