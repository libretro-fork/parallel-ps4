/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* A translated shader as the Direct3D 12 renderer keeps it: the DXIL container, and what
 * the translator said of it that a pipeline is made with (its resources, what it reads and
 * what it writes). Direct3D 12 has no shader object: a pipeline is made from the bytes.
 * This is what the shader front holds as a permutation's module.
 *
 * One block of memory, made where the shader is translated (the compiler thread, never as
 * a draw is recorded) and read by any thread until it is freed. */

#ifndef SHADPS4_VIDEO_CORE_RENDERER_D3D12_SHADER_H
#define SHADPS4_VIDEO_CORE_RENDERER_D3D12_SHADER_H

#include "shader_recompiler/backend/dxil/dxil_emit.h"
#include "video_core/renderer_d3d12/d3d12_pipeline.h"

RETRO_BEGIN_DECLS

typedef struct d3d12_shader {
    const uint8_t* bytecode;
    const dxil_resource_binding_t* resources;
    const dxil_signature_element_t* inputs;
    const dxil_signature_element_t* outputs;
    uint32_t bytecode_size;
    uint32_t resource_count;
    uint32_t input_count;
    uint32_t output_count;
    uint32_t kind;            /* enum dxil_shader_kind */
    uint8_t depth_output;     /* a pixel shader writes depth */
    uint8_t sample_frequency; /* a pixel shader runs per sample */
    uint8_t vertex_number_added; /* a vertex shader reads the vertex's number only to store its
                                  * position (dxil_ir.h), not for the game */
    uint8_t reserved;
} d3d12_shader_t;

/* A copy of the @size bytes of @container and of what @result says of the shader they are.
 * NULL if there is no memory for it. */
d3d12_shader_t* d3d12_shader_create(const void* container, size_t size,
                                    const dxil_emit_result_t* result);
void d3d12_shader_free(d3d12_shader_t* shader);

/* The shader as it is kept between runs: one stretch of bytes with no pointer in it, the same
 * for equal shaders. d3d12_shader_pack writes it at @out, or nowhere when that is NULL, and
 * returns its size. d3d12_shader_unpack makes the shader of it again; NULL for what is not
 * one, or without memory. The elements' names are not kept: only a container is written with
 * them, and it is here already. */
size_t d3d12_shader_pack(const d3d12_shader_t* shader, void* out);
d3d12_shader_t* d3d12_shader_unpack(const void* packed, size_t size);
/* Whether @shader packs to the @size bytes at @packed */
int d3d12_shader_is_packed(const d3d12_shader_t* shader, const void* packed, size_t size);

/* The shader as a pipeline's stage; @shader NULL is a stage the pipeline has none of */
void d3d12_shader_stage(const d3d12_shader_t* shader, d3d12_pipeline_shader_t* out);

RETRO_END_DECLS

#endif
