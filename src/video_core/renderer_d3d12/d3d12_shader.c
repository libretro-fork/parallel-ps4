/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "video_core/renderer_d3d12/d3d12_shader.h"

#include <stdlib.h>
#include <string.h>

/* The arrays follow the header, each at a multiple of 8 bytes */
static size_t d3d12_shader_round(size_t size) {
    return (size + 7u) & ~(size_t)7u;
}

/* A shader's block, its arrays pointed at and nothing in them: what it is, is the caller's to
 * fill in */
static d3d12_shader_t* d3d12_shader_block(uint32_t bytecode_size, uint32_t resource_count,
                                          uint32_t input_count, uint32_t output_count) {
    const size_t resources_at = d3d12_shader_round(sizeof(d3d12_shader_t));
    const size_t inputs_at =
        resources_at + d3d12_shader_round(resource_count * sizeof(dxil_resource_binding_t));
    const size_t outputs_at =
        inputs_at + d3d12_shader_round(input_count * sizeof(dxil_signature_element_t));
    const size_t bytecode_at =
        outputs_at + d3d12_shader_round(output_count * sizeof(dxil_signature_element_t));
    d3d12_shader_t* shader;
    uint8_t* block;
    if (bytecode_size == 0 || resource_count > DXIL_EMIT_RESOURCES_MAX ||
        input_count > DXIL_SIGNATURE_ELEMENTS_MAX || output_count > DXIL_SIGNATURE_ELEMENTS_MAX) {
        return NULL;
    }
    block = (uint8_t*)malloc(bytecode_at + bytecode_size);
    if (!block) {
        return NULL;
    }
    shader = (d3d12_shader_t*)(void*)block;
    memset(shader, 0, sizeof(*shader));
    shader->bytecode = block + bytecode_at;
    shader->resources = (const dxil_resource_binding_t*)(const void*)(block + resources_at);
    shader->inputs = (const dxil_signature_element_t*)(const void*)(block + inputs_at);
    shader->outputs = (const dxil_signature_element_t*)(const void*)(block + outputs_at);
    shader->bytecode_size = bytecode_size;
    shader->resource_count = resource_count;
    shader->input_count = input_count;
    shader->output_count = output_count;
    return shader;
}

/* The arrays, which nobody else has yet */
static void d3d12_shader_fill(const void* array, const void* from, size_t size) {
    if (size) {
        memcpy((void*)(size_t)array, from, size);
    }
}

d3d12_shader_t* d3d12_shader_create(const void* container, size_t size,
                                    const dxil_emit_result_t* result) {
    const dxil_validation_t* const said = &result->shader;
    d3d12_shader_t* shader;
    if (!container || size > 0xffffffffu) {
        return NULL;
    }
    shader = d3d12_shader_block((uint32_t)size, said->resource_count, said->input_count,
                                said->output_count);
    if (!shader) {
        return NULL;
    }
    /* The translator's own arrays, not the pointers in its description, which may be to a
     * result that has since moved */
    d3d12_shader_fill(shader->resources, result->resources,
                      said->resource_count * sizeof(dxil_resource_binding_t));
    d3d12_shader_fill(shader->inputs, result->inputs,
                      said->input_count * sizeof(dxil_signature_element_t));
    d3d12_shader_fill(shader->outputs, result->outputs,
                      said->output_count * sizeof(dxil_signature_element_t));
    d3d12_shader_fill(shader->bytecode, container, size);
    shader->kind = (uint32_t)said->kind;
    shader->depth_output = said->depth_output != 0;
    shader->sample_frequency = said->sample_frequency != 0;
    shader->vertex_number_added = result->vertex_number_added != 0;
    return shader;
}

/* Packed: eight words, then the arrays one after the other, then the container.
 *
 *   magic, the container's size, resources, inputs, outputs, kind,
 *   bits 0 depth_output, 1 sample_frequency and 2 vertex_number_added, 0 */
#define D3D12_SHADER_PACK_MAGIC 0x53323144u /* "D12S" */
#define D3D12_SHADER_PACK_HEAD 32u

static void d3d12_shader_pack_head(const d3d12_shader_t* shader, uint32_t words[8]) {
    words[0] = D3D12_SHADER_PACK_MAGIC;
    words[1] = shader->bytecode_size;
    words[2] = shader->resource_count;
    words[3] = shader->input_count;
    words[4] = shader->output_count;
    words[5] = shader->kind;
    words[6] = (shader->depth_output ? 1u : 0u) | (shader->sample_frequency ? 2u : 0u) |
               (shader->vertex_number_added ? 4u : 0u);
    words[7] = 0;
}

/* One element after the other through @element, without its name */
static const dxil_signature_element_t* d3d12_shader_nameless(const d3d12_shader_t* shader,
                                                             uint32_t number,
                                                             dxil_signature_element_t* element) {
    *element = number < shader->input_count ? shader->inputs[number]
                                            : shader->outputs[number - shader->input_count];
    element->name = NULL;
    return element;
}

size_t d3d12_shader_pack(const d3d12_shader_t* shader, void* out) {
    const uint32_t elements = shader->input_count + shader->output_count;
    const size_t resources_size = shader->resource_count * sizeof(dxil_resource_binding_t);
    const size_t elements_size = elements * sizeof(dxil_signature_element_t);
    uint8_t* at = (uint8_t*)out;
    if (at) {
        uint32_t words[8];
        dxil_signature_element_t element;
        uint32_t i;
        d3d12_shader_pack_head(shader, words);
        memcpy(at, words, D3D12_SHADER_PACK_HEAD);
        at += D3D12_SHADER_PACK_HEAD;
        if (resources_size) {
            memcpy(at, shader->resources, resources_size);
            at += resources_size;
        }
        for (i = 0; i < elements; i++) {
            memcpy(at, d3d12_shader_nameless(shader, i, &element), sizeof(element));
            at += sizeof(element);
        }
        memcpy(at, shader->bytecode, shader->bytecode_size);
    }
    return D3D12_SHADER_PACK_HEAD + resources_size + elements_size + shader->bytecode_size;
}

int d3d12_shader_is_packed(const d3d12_shader_t* shader, const void* packed, size_t size) {
    const uint32_t elements = shader->input_count + shader->output_count;
    const size_t resources_size = shader->resource_count * sizeof(dxil_resource_binding_t);
    const uint8_t* at = (const uint8_t*)packed;
    dxil_signature_element_t element;
    uint32_t words[8];
    uint32_t i;
    if (!packed || size != d3d12_shader_pack(shader, NULL)) {
        return 0;
    }
    d3d12_shader_pack_head(shader, words);
    if (memcmp(at, words, D3D12_SHADER_PACK_HEAD) != 0) {
        return 0;
    }
    at += D3D12_SHADER_PACK_HEAD;
    if (resources_size && memcmp(at, shader->resources, resources_size) != 0) {
        return 0;
    }
    at += resources_size;
    for (i = 0; i < elements; i++) {
        if (memcmp(at, d3d12_shader_nameless(shader, i, &element), sizeof(element)) != 0) {
            return 0;
        }
        at += sizeof(element);
    }
    return memcmp(at, shader->bytecode, shader->bytecode_size) == 0;
}

d3d12_shader_t* d3d12_shader_unpack(const void* packed, size_t size) {
    const uint8_t* at = (const uint8_t*)packed;
    d3d12_shader_t* shader;
    uint32_t words[8];
    if (!packed || size < D3D12_SHADER_PACK_HEAD) {
        return NULL;
    }
    memcpy(words, at, D3D12_SHADER_PACK_HEAD);
    /* The counts first, which the size is worked out of */
    if (words[0] != D3D12_SHADER_PACK_MAGIC || words[2] > DXIL_EMIT_RESOURCES_MAX ||
        words[3] > DXIL_SIGNATURE_ELEMENTS_MAX || words[4] > DXIL_SIGNATURE_ELEMENTS_MAX ||
        size != D3D12_SHADER_PACK_HEAD + words[2] * sizeof(dxil_resource_binding_t) +
                    (words[3] + words[4]) * sizeof(dxil_signature_element_t) + words[1]) {
        return NULL;
    }
    shader = d3d12_shader_block(words[1], words[2], words[3], words[4]);
    if (!shader) {
        return NULL;
    }
    at += D3D12_SHADER_PACK_HEAD;
    d3d12_shader_fill(shader->resources, at, words[2] * sizeof(dxil_resource_binding_t));
    at += words[2] * sizeof(dxil_resource_binding_t);
    d3d12_shader_fill(shader->inputs, at, words[3] * sizeof(dxil_signature_element_t));
    at += words[3] * sizeof(dxil_signature_element_t);
    d3d12_shader_fill(shader->outputs, at, words[4] * sizeof(dxil_signature_element_t));
    at += words[4] * sizeof(dxil_signature_element_t);
    d3d12_shader_fill(shader->bytecode, at, words[1]);
    shader->kind = words[5];
    shader->depth_output = (uint8_t)(words[6] & 1u);
    shader->sample_frequency = (uint8_t)((words[6] >> 1) & 1u);
    shader->vertex_number_added = (uint8_t)((words[6] >> 2) & 1u);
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
