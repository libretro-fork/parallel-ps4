/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "video_core/renderer_d3d12/d3d12_shader.h"

#include <stdlib.h>
#include <string.h>

/* The arrays follow the header, each at a multiple of 8 bytes */
static size_t d3d12_shader_round(size_t size) {
    return (size + 7u) & ~(size_t)7u;
}

d3d12_shader_t* d3d12_shader_create(const void* container, size_t size,
                                    const dxil_emit_result_t* result) {
    const dxil_validation_t* const said = &result->shader;
    const size_t resources_size = said->resource_count * sizeof(dxil_resource_binding_t);
    const size_t inputs_size = said->input_count * sizeof(dxil_signature_element_t);
    const size_t outputs_size = said->output_count * sizeof(dxil_signature_element_t);
    const size_t resources_at = d3d12_shader_round(sizeof(d3d12_shader_t));
    const size_t inputs_at = resources_at + d3d12_shader_round(resources_size);
    const size_t outputs_at = inputs_at + d3d12_shader_round(inputs_size);
    const size_t bytecode_at = outputs_at + d3d12_shader_round(outputs_size);
    d3d12_shader_t* shader;
    uint8_t* block;
    if (!container || size == 0 || size > 0xffffffffu ||
        said->resource_count > DXIL_EMIT_RESOURCES_MAX ||
        said->input_count > DXIL_SIGNATURE_ELEMENTS_MAX ||
        said->output_count > DXIL_SIGNATURE_ELEMENTS_MAX) {
        return NULL;
    }
    block = (uint8_t*)malloc(bytecode_at + size);
    if (!block) {
        return NULL;
    }
    shader = (d3d12_shader_t*)block;
    memset(shader, 0, sizeof(*shader));
    /* The translator's own arrays, not the pointers in its description, which may be to a
     * result that has since moved */
    if (resources_size) {
        memcpy(block + resources_at, result->resources, resources_size);
    }
    if (inputs_size) {
        memcpy(block + inputs_at, result->inputs, inputs_size);
    }
    if (outputs_size) {
        memcpy(block + outputs_at, result->outputs, outputs_size);
    }
    memcpy(block + bytecode_at, container, size);
    shader->bytecode = block + bytecode_at;
    shader->resources = (const dxil_resource_binding_t*)(block + resources_at);
    shader->inputs = (const dxil_signature_element_t*)(block + inputs_at);
    shader->outputs = (const dxil_signature_element_t*)(block + outputs_at);
    shader->bytecode_size = (uint32_t)size;
    shader->resource_count = said->resource_count;
    shader->input_count = said->input_count;
    shader->output_count = said->output_count;
    shader->kind = (uint32_t)said->kind;
    shader->depth_output = said->depth_output != 0;
    shader->sample_frequency = said->sample_frequency != 0;
    return shader;
}

void d3d12_shader_free(d3d12_shader_t* shader) {
    free(shader);
}

void d3d12_shader_stage(const d3d12_shader_t* shader, d3d12_pipeline_shader_t* out) {
    memset(out, 0, sizeof(*out));
    if (!shader) {
        return;
    }
    out->bytecode = shader->bytecode;
    out->bytecode_size = shader->bytecode_size;
    out->resources = shader->resources;
    out->resource_count = shader->resource_count;
    out->inputs = shader->inputs;
    out->input_count = shader->input_count;
}
