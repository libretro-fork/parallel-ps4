/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* A shader's IR to DXIL: the flat program (dxil_ir.h) into a module, with the shader's
 * description for the container's parts. DXIL has no vectors: a vector of the IR is its
 * components, each a value of its own, and making, taking apart and shuffling one costs no
 * instruction. Plain C89, nothing allocated: the working memory is the caller's.
 *
 * What is translated so far is said in docs/d3d12_renderer.md; a program with anything else in
 * it is refused, with the instruction that stopped it. */

#ifndef SHADPS4_SHADER_RECOMPILER_BACKEND_DXIL_EMIT_H
#define SHADPS4_SHADER_RECOMPILER_BACKEND_DXIL_EMIT_H

#include <stddef.h>
#include <stdint.h>

#include <retro_common_api.h>

#include "shader_recompiler/backend/dxil/dxil_ir.h"
#include "shader_recompiler/backend/dxil/dxil_module.h"
#include "shader_recompiler/backend/dxil/dxil_parts.h"

RETRO_BEGIN_DECLS

#define DXIL_EMIT_BUFFERS_MAX 32u
#define DXIL_EMIT_IMAGES_MAX 32u
#define DXIL_EMIT_SAMPLERS_MAX 16u
#define DXIL_EMIT_RESOURCES_MAX                                                               \
    (DXIL_EMIT_BUFFERS_MAX + DXIL_EMIT_IMAGES_MAX + 2u * DXIL_EMIT_SAMPLERS_MAX)

typedef struct dxil_emit_result {
    /* The shader, for dxil_shader_write: its signatures are the arrays below */
    dxil_validation_t shader;
    dxil_signature_element_t inputs[DXIL_SIGNATURE_ELEMENTS_MAX];
    dxil_signature_element_t outputs[DXIL_SIGNATURE_ELEMENTS_MAX];
    /* and what a hull shader gives a domain shader for the whole patch */
    dxil_signature_element_t patches[DXIL_SIGNATURE_ELEMENTS_MAX];
    /* and its resources. A buffer it reads is in the register of its number, in space 0; an
     * image in the register of its place among the program's images, in space 1; a sampler
     * in the register of its number. */
    dxil_resource_binding_t resources[DXIL_EMIT_RESOURCES_MAX];
    /* When it is refused: the instruction (its place in the program) and its opcode, or
     * DXIL_IR_OP_COUNT when it was not an instruction that stopped it */
    uint32_t refused_inst;
    uint32_t refused_opcode;
    /* Or the attribute (IR_ATTRIBUTE_*) the stage cannot read or write here yet, and which of
     * the two; DXIL_EMIT_NO_ATTRIBUTE when it was not that */
    uint32_t refused_attribute;
    int refused_attribute_output;
    /* A vertex shader reads the vertex's number only to store its position: the program does
     * not */
    int vertex_number_added;
} dxil_emit_result_t;

#define DXIL_EMIT_NO_ATTRIBUTE 0xffffffffu

/* The bytes of working memory translating @program takes */
size_t dxil_emit_scratch_size(const dxil_ir_program_t* program);

/* Room in a module that is enough for @program whatever it holds (dxil_module_storage of
 * these is what to give dxil_module_init), and room for the container the module then
 * makes. Generous: for sizing memory once, ahead of translating. */
void dxil_emit_limits(const dxil_ir_program_t* program, dxil_limits_t* limits);
size_t dxil_emit_container_room(const dxil_ir_program_t* program);

/* Translates @program into @module (empty, with room for it), metadata and all: the module is
 * then ready for dxil_shader_write with @result->shader. Returns 0 if the program is refused
 * or the module has no room; @result says which instruction when it was one. */
int dxil_emit(const dxil_ir_program_t* program, dxil_module_t* module, void* scratch,
              size_t scratch_size, dxil_emit_result_t* result);

RETRO_END_DECLS

#endif
