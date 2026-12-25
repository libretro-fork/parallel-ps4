/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* A pipeline of every translated shader in a list, as the Direct3D 12 renderer makes one
 * (d3d12_pipeline.c): what tells whether a Direct3D 12 takes the translator's shaders with
 * the root signatures and the input layouts the renderer gives them, a whole game's worth
 * at a time.
 *
 *   dxil_d3d12_corpus <list>
 *
 * The list names one container a line; beside each is its description, <container>.txt,
 * as tools/dxil_ir_text.c writes it (stage, resources, signatures). A shader is no pipeline
 * by itself, so each is given the least company that makes one:
 *   - a vertex shader, a pixel shader that reads nothing and writes one colour;
 *   - a pixel shader, a vertex shader made here that writes a position and every input
 *     the pixel shader reads from a register, as noughts of the type it reads;
 *   - a geometry shader, both;
 *   - a compute shader, nothing.
 * A hull or a domain shader is counted and not tried: each needs the other, made for the same
 * patch, which a description does not say. d3d12_draws_test draws with a pair.
 * Its targets are of the types the pixel shader writes, its vertex inputs of the types the
 * vertex shader reads.
 *
 * A Windows program. tools/d3d12_wine_rig.sh builds it and runs it on vkd3d-proton under
 * wine; on Windows itself it is what says the most. What it cannot say anywhere: that a
 * game's own vertex and pixel shaders fit each other, since each is tried in company made
 * to fit it. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "shader_recompiler/backend/dxil/dxil_host.h"
#include "shader_recompiler/backend/dxil/dxil_shader.h"
#include "video_core/renderer_d3d12/d3d12_pipeline.h"
#include "video_core/renderer_d3d12/liverpool_to_d3d12.h"

#define CORPUS_ELEMENTS 40u
#define CORPUS_NAME 64u

typedef struct corpus_shader {
    unsigned stage;
    dxil_resource_binding_t resources[DXIL_EMIT_RESOURCES_MAX];
    unsigned resource_count;
    dxil_signature_element_t inputs[CORPUS_ELEMENTS];
    dxil_signature_element_t outputs[CORPUS_ELEMENTS];
    char input_names[CORPUS_ELEMENTS][CORPUS_NAME];
    char output_names[CORPUS_ELEMENTS][CORPUS_NAME];
    unsigned input_count;
    unsigned output_count;
    unsigned char* bytecode;
    size_t bytecode_size;
} corpus_shader_t;

static corpus_shader_t corpus_shader;

static unsigned char* corpus_read(const char* path, size_t* size) {
    FILE* const file = fopen(path, "rb");
    unsigned char* bytes;
    long length;
    if (!file) {
        return NULL;
    }
    fseek(file, 0, SEEK_END);
    length = ftell(file);
    fseek(file, 0, SEEK_SET);
    bytes = length > 0 ? (unsigned char*)malloc((size_t)length) : NULL;
    if (bytes && fread(bytes, 1, (size_t)length, file) != (size_t)length) {
        free(bytes);
        bytes = NULL;
    }
    fclose(file);
    *size = bytes ? (size_t)length : 0;
    return bytes;
}

static int corpus_element(const char* line, dxil_signature_element_t* element, char* name) {
    unsigned v[9];
    if (sscanf(line, "%63s %u %u %u %u %u %u %u %u %u", name, &v[0], &v[1], &v[2], &v[3], &v[4],
               &v[5], &v[6], &v[7], &v[8]) != 10) {
        return 0;
    }
    memset(element, 0, sizeof(*element));
    element->name = name;
    element->index = v[0];
    element->semantic = (uint8_t)v[1];
    element->type = (uint8_t)v[2];
    element->interpolation = (uint8_t)v[3];
    element->row = (uint8_t)v[4];
    element->first_column = (uint8_t)v[5];
    element->columns = (uint8_t)v[6];
    element->used = (uint8_t)v[7];
    element->no_register = (uint8_t)v[8];
    return 1;
}

/* Reads a container and its description. 0 if either is not there or not what it should be */
static int corpus_load(const char* container) {
    char path[600];
    char line[256];
    FILE* file;
    corpus_shader_t* const shader = &corpus_shader;
    free(shader->bytecode);
    memset(shader, 0, sizeof(*shader));
    if (strlen(container) > sizeof(path) - 8) {
        return 0;
    }
    shader->bytecode = corpus_read(container, &shader->bytecode_size);
    sprintf(path, "%s.txt", container);
    file = fopen(path, "r");
    if (!shader->bytecode || !file) {
        if (file) {
            fclose(file);
        }
        return 0;
    }
    while (fgets(line, sizeof(line), file)) {
        unsigned v[5];
        if (sscanf(line, "stage %u", &v[0]) == 1) {
            shader->stage = v[0];
        } else if (sscanf(line, "resource %u %u %u %u %u", &v[0], &v[1], &v[2], &v[3], &v[4]) ==
                   5) {
            if (shader->resource_count < DXIL_EMIT_RESOURCES_MAX) {
                dxil_resource_binding_t* const resource =
                    &shader->resources[shader->resource_count++];
                resource->type = v[0];
                resource->space = v[1];
                resource->lower = v[2];
                resource->upper = v[3];
                resource->kind = v[4];
            }
        } else if (strncmp(line, "input ", 6) == 0 && shader->input_count < CORPUS_ELEMENTS) {
            if (corpus_element(line + 6, &shader->inputs[shader->input_count],
                               shader->input_names[shader->input_count])) {
                shader->input_count++;
            }
        } else if (strncmp(line, "output ", 7) == 0 && shader->output_count < CORPUS_ELEMENTS) {
            if (corpus_element(line + 7, &shader->outputs[shader->output_count],
                               shader->output_names[shader->output_count])) {
                shader->output_count++;
            }
        }
    }
    fclose(file);
    return shader->stage != 0 || shader->input_count != 0 || shader->output_count != 0 ||
           shader->bytecode_size != 0;
}

/* What the stage before a shader has to write for it: the inputs it reads from registers
 * that a stage writes (the rest the rasterizer makes) */
static int corpus_written_before(const dxil_signature_element_t* element) {
    if (element->no_register) {
        return 0;
    }
    switch (element->semantic) {
    case DXIL_SEMANTIC_ARBITRARY:
    case DXIL_SEMANTIC_POSITION:
    case DXIL_SEMANTIC_RENDER_TARGET_ARRAY_INDEX:
    case DXIL_SEMANTIC_VIEWPORT_ARRAY_INDEX:
    case DXIL_SEMANTIC_CLIP_DISTANCE:
    case DXIL_SEMANTIC_CULL_DISTANCE:
        return 1;
    default:
        return 0;
    }
}

/* Room for a vertex shader that writes every register there is */
static const dxil_limits_t corpus_limits = {48, 128, 32, 256, 1024, 4096, 8, 512, 4096, 16, 4096};
static unsigned char corpus_vertex[32768];
static unsigned char corpus_pixel[4096];

/* A vertex shader that writes a position and each of @wanted that a stage writes, as
 * noughts of its type. Its container's size, 0 if it cannot be made. */
static size_t corpus_vertex_for(const dxil_signature_element_t* wanted, unsigned count) {
    static dxil_signature_element_t outputs[CORPUS_ELEMENTS + 1];
    const size_t storage_size = dxil_module_storage(&corpus_limits);
    void* const storage = malloc(storage_size);
    dxil_module_t* module;
    dxil_validation_t shader;
    dxil_shader_ops_t ops;
    dxil_value_t entry;
    unsigned output_count = 0;
    unsigned rows_used[32];
    unsigned has_position = 0;
    unsigned i;
    unsigned column;
    size_t size = 0;
    if (!storage) {
        return 0;
    }
    memset(rows_used, 0, sizeof(rows_used));
    for (i = 0; i < count; i++) {
        if (!corpus_written_before(&wanted[i])) {
            continue;
        }
        outputs[output_count] = wanted[i];
        /* All of the row's columns from its first: a stage writes whole what it writes */
        outputs[output_count].used = (uint8_t)((1u << wanted[i].columns) - 1u);
        if (wanted[i].semantic == DXIL_SEMANTIC_POSITION) {
            has_position = 1;
            outputs[output_count].first_column = 0;
            outputs[output_count].columns = 4;
            outputs[output_count].used = 0xf;
            outputs[output_count].interpolation = DXIL_INTERPOLATION_LINEAR_NOPERSPECTIVE;
        }
        if (wanted[i].row < 32) {
            rows_used[wanted[i].row] = 1;
        }
        output_count++;
    }
    if (!has_position) {
        dxil_signature_element_t* const position = &outputs[output_count];
        unsigned row = 0;
        while (row < 32 && rows_used[row]) {
            row++;
        }
        if (row == 32) {
            free(storage);
            return 0;
        }
        memset(position, 0, sizeof(*position));
        position->name = "SV_Position";
        position->semantic = DXIL_SEMANTIC_POSITION;
        position->type = DXIL_SIGNATURE_FLOAT32;
        position->interpolation = DXIL_INTERPOLATION_LINEAR_NOPERSPECTIVE;
        position->row = (uint8_t)row;
        position->columns = 4;
        position->used = 0xf;
        output_count++;
    }
    module = dxil_module_init(storage, storage_size, &corpus_limits);
    if (module) {
        memset(&shader, 0, sizeof(shader));
        shader.kind = DXIL_SHADER_VERTEX;
        shader.outputs = outputs;
        shader.output_count = output_count;
        dxil_shader_ops_init(&ops, module);
        entry =
            dxil_function(module, "main", dxil_type_function(module, ops.type_void, NULL, 0), 1);
        dxil_body_begin(module, entry);
        for (i = 0; i < output_count; i++) {
            for (column = 0; column < outputs[i].columns; column++) {
                const int is_float = outputs[i].type == DXIL_SIGNATURE_FLOAT32;
                const int last_of_position =
                    outputs[i].semantic == DXIL_SEMANTIC_POSITION && column == 3;
                dxil_shader_store_output(
                    module, &ops, outputs[i].type, i, 0, outputs[i].first_column + column,
                    is_float ? dxil_const_float(module, ops.type_float,
                                                last_of_position ? 0x3f800000u : 0u)
                             : dxil_const_int(module, ops.type_i32, 0));
            }
        }
        dxil_inst_ret(module, DXIL_NONE);
        dxil_body_end(module);
        if (dxil_shader_metadata(module, entry, DXIL_NONE, &shader)) {
            size = dxil_shader_write(corpus_vertex, sizeof(corpus_vertex), &shader, module);
        }
    }
    free(storage);
    return size;
}

static DXGI_FORMAT corpus_format_of(unsigned type) {
    return type == DXIL_SIGNATURE_UINT32   ? DXGI_FORMAT_R32G32B32A32_UINT
           : type == DXIL_SIGNATURE_SINT32 ? DXGI_FORMAT_R32G32B32A32_SINT
                                           : DXGI_FORMAT_R32G32B32A32_FLOAT;
}

static d3d12_pipeline_layout_scratch_t corpus_layout_scratch;

/* Makes the pipeline of the shader loaded. D3D12_PIPELINE_OK or why not; -1 for company
 * that could not be made. */
static int corpus_try(d3d12_device_t* device) {
    static d3d12_pipeline_t pipeline;
    static const uint32_t colour[4] = {0x3f800000u, 0, 0, 0x3f800000u};
    corpus_shader_t* const shader = &corpus_shader;
    d3d12_pipeline_shader_t stages[D3D12_PIPELINE_STAGES];
    d3d12_pipeline_shader_t* own;
    d3d12_pipeline_key_t key;
    const dxil_signature_element_t* pixel_outputs = NULL;
    unsigned pixel_output_count = 0;
    const dxil_signature_element_t* vertex_inputs = NULL;
    unsigned vertex_input_count = 0;
    size_t size;
    void* scratch;
    unsigned i;
    int made;
    memset(stages, 0, sizeof(stages));
    if (shader->stage == DXIL_SHADER_COMPUTE) {
        stages[0].bytecode = shader->bytecode;
        stages[0].bytecode_size = shader->bytecode_size;
        stages[0].resources = shader->resources;
        stages[0].resource_count = shader->resource_count;
        made = d3d12_pipeline_create_compute(&pipeline, device, &stages[0], NULL,
                                             &corpus_layout_scratch);
        if (made == D3D12_PIPELINE_OK) {
            d3d12_pipeline_destroy(&pipeline);
        }
        return made;
    }
    d3d12_pipeline_key_init(&key);
    key.primitive_type = LIVERPOOL_PRIMITIVE_TRIANGLE_LIST;
    key.depth_clip_enable = 1;
    key.sample_count = 1;
    switch (shader->stage) {
    case DXIL_SHADER_VERTEX:
        own = &stages[D3D12_PIPELINE_STAGE_VERTEX];
        vertex_inputs = shader->inputs;
        vertex_input_count = shader->input_count;
        break;
    case DXIL_SHADER_PIXEL:
        own = &stages[D3D12_PIPELINE_STAGE_PIXEL];
        pixel_outputs = shader->outputs;
        pixel_output_count = shader->output_count;
        break;
    case DXIL_SHADER_GEOMETRY:
        own = &stages[D3D12_PIPELINE_STAGE_GEOMETRY];
        break;
    default:
        return -1;
    }
    own->bytecode = shader->bytecode;
    own->bytecode_size = shader->bytecode_size;
    own->resources = shader->resources;
    own->resource_count = shader->resource_count;
    own->inputs = shader->inputs;
    own->input_count = shader->input_count;
    if (shader->stage != DXIL_SHADER_VERTEX) {
        size = corpus_vertex_for(shader->inputs, shader->input_count);
        if (size == 0) {
            return -1;
        }
        stages[D3D12_PIPELINE_STAGE_VERTEX].bytecode = corpus_vertex;
        stages[D3D12_PIPELINE_STAGE_VERTEX].bytecode_size = size;
    }
    if (shader->stage != DXIL_SHADER_PIXEL) {
        scratch = malloc(dxil_host_scratch_size());
        size = scratch ? dxil_host_colour_pixel(corpus_pixel, sizeof(corpus_pixel), scratch,
                                                dxil_host_scratch_size(), colour)
                       : 0;
        free(scratch);
        if (size == 0) {
            return -1;
        }
        stages[D3D12_PIPELINE_STAGE_PIXEL].bytecode = corpus_pixel;
        stages[D3D12_PIPELINE_STAGE_PIXEL].bytecode_size = size;
        key.target_count = 1;
        key.target_formats[0] = DXGI_FORMAT_R32G32B32A32_FLOAT;
        key.target_number_formats[0] = LIVERPOOL_NUMBER_FLOAT;
        key.target_write_masks[0] = 0xf;
    }
    /* The targets a pixel shader writes, each of the type it writes there */
    for (i = 0; i < pixel_output_count; i++) {
        const dxil_signature_element_t* const output = &pixel_outputs[i];
        if (output->semantic == DXIL_SEMANTIC_TARGET && output->index < D3D12_PIPELINE_TARGETS) {
            unsigned filled;
            for (filled = key.target_count; filled <= output->index; filled++) {
                /* A target between two that are written: there, and not written */
                key.target_formats[filled] = DXGI_FORMAT_R32G32B32A32_FLOAT;
                key.target_number_formats[filled] = LIVERPOOL_NUMBER_FLOAT;
            }
            if (key.target_count <= output->index) {
                key.target_count = (uint8_t)(output->index + 1u);
            }
            key.target_formats[output->index] = (uint16_t)corpus_format_of(output->type);
            key.target_number_formats[output->index] =
                output->type == DXIL_SIGNATURE_FLOAT32   ? LIVERPOOL_NUMBER_FLOAT
                : output->type == DXIL_SIGNATURE_UINT32 ? LIVERPOOL_NUMBER_UINT
                                                        : LIVERPOOL_NUMBER_SINT;
            key.target_write_masks[output->index] = 0xf;
        } else if (output->semantic == DXIL_SEMANTIC_DEPTH ||
                   output->semantic == DXIL_SEMANTIC_DEPTH_LESS_EQUAL ||
                   output->semantic == DXIL_SEMANTIC_DEPTH_GREATER_EQUAL) {
            key.depth_format = DXGI_FORMAT_D32_FLOAT;
            key.depth_present = 1;
            key.depth_control = 1u << 1 | 1u << 2 | (uint32_t)LIVERPOOL_COMPARE_ALWAYS << 4;
        }
    }
    /* A vertex buffer for each input the vertex shader reads from one */
    for (i = 0; i < vertex_input_count; i++) {
        const dxil_signature_element_t* const input = &vertex_inputs[i];
        if (input->semantic == DXIL_SEMANTIC_ARBITRARY && !input->no_register &&
            key.vertex_input_count < D3D12_PIPELINE_VERTEX_INPUTS) {
            d3d12_pipeline_vertex_input_t* const vertex_input =
                &key.vertex_inputs[key.vertex_input_count];
            vertex_input->semantic_index = (uint8_t)input->index;
            vertex_input->format = (uint16_t)corpus_format_of(input->type);
            vertex_input->offset = key.vertex_input_count * 16u;
            key.vertex_input_count++;
        }
    }
    made = d3d12_pipeline_create(&pipeline, device, &key, stages, 0, NULL, &corpus_layout_scratch);
    if (made == D3D12_PIPELINE_OK) {
        d3d12_pipeline_destroy(&pipeline);
    }
    return made;
}

int main(int argc, char** argv) {
    static const char* const stage_names[] = {"pixel",   "vertex", "geometry",
                                              "hull",    "domain", "compute"};
    d3d12_device_t device;
    char line[600];
    char why[96];
    FILE* list;
    unsigned tried = 0;
    unsigned made_count = 0;
    unsigned unread = 0;
    unsigned no_barycentrics = 0;
    unsigned tessellation = 0;
    unsigned i;
    why[0] = 0;
    if (argc < 2 || !(list = fopen(argv[1], "r"))) {
        printf("usage: dxil_d3d12_corpus <list of containers>\n");
        return 2;
    }
    if (!d3d12_device_create(&device, NULL, why, sizeof(why))) {
        printf("dxil_d3d12_corpus: no device: %s\n", why);
        return 2;
    }
    while (fgets(line, sizeof(line), list)) {
        size_t length = strlen(line);
        int made;
        while (length && (line[length - 1] == '\n' || line[length - 1] == '\r')) {
            line[--length] = 0;
        }
        if (length == 0) {
            continue;
        }
        if (!corpus_load(line)) {
            printf("unread   %s\n", line);
            unread++;
            continue;
        }
        /* A pixel shader that takes the barycentric weights, on a device that has none (a
         * software driver): no pipeline of it can be made there, and that says nothing of
         * the shader. The renderer asks the recompiler for shaders without them there. */
        if (!device.caps.barycentrics) {
            int takes_weights = 0;
            for (i = 0; i < corpus_shader.input_count; i++) {
                if (corpus_shader.inputs[i].semantic == DXIL_SEMANTIC_BARYCENTRICS) {
                    takes_weights = 1;
                }
            }
            if (takes_weights) {
                no_barycentrics++;
                continue;
            }
        }
        if (corpus_shader.stage == DXIL_SHADER_HULL || corpus_shader.stage == DXIL_SHADER_DOMAIN) {
            tessellation++;
            continue;
        }
        tried++;
        made = corpus_try(&device);
        if (made == D3D12_PIPELINE_OK) {
            made_count++;
        } else {
            printf("FAIL %2d  %-8s %s\n", made,
                   corpus_shader.stage < 6 ? stage_names[corpus_shader.stage] : "?", line);
        }
        fflush(stdout);
    }
    fclose(list);
    d3d12_device_destroy(&device);
    printf("dxil_d3d12_corpus: %u of %u pipelines made%s\n", made_count, tried,
           unread ? ", and some shaders could not be read" : "");
    if (tessellation) {
        printf("dxil_d3d12_corpus: %u more are half of a tessellation: not tried\n", tessellation);
    }
    if (no_barycentrics) {
        printf("dxil_d3d12_corpus: %u more take the barycentric weights, which this device "
               "has not: not tried\n",
               no_barycentrics);
    }
    return made_count == tried && unread == 0 ? 0 : 1;
}
