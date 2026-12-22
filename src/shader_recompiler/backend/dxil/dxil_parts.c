/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <string.h>

#include "shader_recompiler/backend/dxil/dxil_parts.h"

static void put32(uint8_t* out, uint32_t value) {
    out[0] = (uint8_t)value;
    out[1] = (uint8_t)(value >> 8);
    out[2] = (uint8_t)(value >> 16);
    out[3] = (uint8_t)(value >> 24);
}

static uint32_t padded(uint32_t size) {
    return (size + 3u) & ~3u;
}

static int element_valid(const dxil_signature_element_t* element) {
    return element->name && element->first_column < 4 && element->columns >= 1 &&
           element->first_column + element->columns <= 4 && element->row < 32 &&
           element->type >= DXIL_SIGNATURE_UINT32 && element->type <= DXIL_SIGNATURE_FLOAT32 &&
           element->interpolation <= DXIL_INTERPOLATION_LINEAR_NOPERSPECTIVE_SAMPLE;
}

/* The register an element is in, past every real one for an element in none */
static uint32_t element_register(const dxil_signature_element_t* element) {
    return element->no_register ? 0xffffffffu : element->row;
}

static unsigned element_first(const dxil_signature_element_t* element) {
    return element->no_register ? 0u : element->first_column;
}

static uint8_t element_mask(const dxil_signature_element_t* element) {
    return (uint8_t)(((1u << element->columns) - 1u) << element_first(element));
}

/* The columns of the register the shader reads or writes of it */
static uint8_t element_used(const dxil_signature_element_t* element) {
    return (uint8_t)(((unsigned)element->used << element_first(element)) &
                     element_mask(element));
}

/* The system value a semantic is in the signature parts (D3D_NAME), 0 for a name of the
 * shader's own */
static uint32_t system_value(unsigned semantic) {
    switch (semantic) {
    case DXIL_SEMANTIC_POSITION:
        return 1;
    case DXIL_SEMANTIC_CLIP_DISTANCE:
        return 2;
    case DXIL_SEMANTIC_CULL_DISTANCE:
        return 3;
    case DXIL_SEMANTIC_RENDER_TARGET_ARRAY_INDEX:
        return 4;
    case DXIL_SEMANTIC_VIEWPORT_ARRAY_INDEX:
        return 5;
    case DXIL_SEMANTIC_VERTEX_ID:
        return 6;
    case DXIL_SEMANTIC_PRIMITIVE_ID:
        return 7;
    case DXIL_SEMANTIC_INSTANCE_ID:
        return 8;
    case DXIL_SEMANTIC_IS_FRONT_FACE:
        return 9;
    case DXIL_SEMANTIC_SAMPLE_INDEX:
        return 10;
    case DXIL_SEMANTIC_TARGET:
        return 64;
    case DXIL_SEMANTIC_DEPTH:
        return 65;
    case DXIL_SEMANTIC_COVERAGE:
        return 66;
    case DXIL_SEMANTIC_DEPTH_GREATER_EQUAL:
        return 67;
    case DXIL_SEMANTIC_DEPTH_LESS_EQUAL:
        return 68;
    case DXIL_SEMANTIC_BARYCENTRICS:
        return 23;
    case DXIL_SEMANTIC_STENCIL_REF:
        return 69;
    default:
        return 0;
    }
}

/* Where the name of element @index is among the names kept so far: an earlier element with the
 * same name has kept it already. Returns that element's index, @index if it is the first. */
static unsigned name_owner(const dxil_signature_element_t* elements, unsigned index) {
    unsigned i;
    for (i = 0; i < index; i++) {
        if (strcmp(elements[i].name, elements[index].name) == 0) {
            return i;
        }
    }
    return index;
}

#define SIGNATURE_HEADER 8u
#define SIGNATURE_ELEMENT 32u

size_t dxil_signature_write(void* out, size_t capacity, const dxil_signature_element_t* elements,
                            unsigned count, int output) {
    uint8_t* const base = (uint8_t*)out;
    uint32_t name_at[DXIL_SIGNATURE_ELEMENTS_MAX];
    uint8_t place[DXIL_SIGNATURE_ELEMENTS_MAX];
    uint32_t names = SIGNATURE_HEADER + count * SIGNATURE_ELEMENT;
    uint32_t size;
    unsigned i;
    unsigned j;
    /* Validate first: nothing is written unless all of it will be */
    if (count > DXIL_SIGNATURE_ELEMENTS_MAX) {
        return 0;
    }
    for (i = 0; i < count; i++) {
        const unsigned owner = name_owner(elements, i);
        size_t length;
        if (!element_valid(&elements[i])) {
            return 0;
        }
        if (owner != i) {
            name_at[i] = name_at[owner];
            continue;
        }
        length = strlen(elements[i].name);
        if (length == 0 || length > 63) {
            return 0;
        }
        name_at[i] = names;
        names += (uint32_t)length + 1;
    }
    size = padded(names);
    if (size > capacity) {
        return 0;
    }
    /* The elements are written in the order of their registers, and of their names' places
     * where two share one: the place of each is how many come before it */
    for (i = 0; i < count; i++) {
        place[i] = 0;
        for (j = 0; j < count; j++) {
            if (element_register(&elements[j]) < element_register(&elements[i]) ||
                (element_register(&elements[j]) == element_register(&elements[i]) &&
                 (name_at[j] < name_at[i] || (name_at[j] == name_at[i] && j < i)))) {
                place[i]++;
            }
        }
    }
    memset(base, 0, size);
    put32(base, count);
    put32(base + 4, SIGNATURE_HEADER);
    for (i = 0; i < count; i++) {
        const dxil_signature_element_t* const element = &elements[i];
        uint8_t* const at = base + SIGNATURE_HEADER + place[i] * SIGNATURE_ELEMENT;
        const uint8_t mask = element_mask(element);
        /* The stream (0), the name, the index, the system value, the type, the register */
        put32(at + 4, name_at[i]);
        put32(at + 8, element->index);
        put32(at + 12, system_value(element->semantic));
        put32(at + 16, element->type);
        put32(at + 20, element_register(element));
        at[24] = mask;
        /* An input's columns the shader always reads; of an output's register, all four the
         * shader never writes, the ones that are not the element's among them */
        at[25] = output ? (uint8_t)(element_used(element) ^ 0xfu) : element_used(element);
        /* Two bytes of padding and the minimum precision (default) stay zero */
        if (name_owner(elements, i) == i) {
            memcpy(base + name_at[i], element->name, strlen(element->name));
        }
    }
    return size;
}

/* The validation data */

#define RUNTIME_INFO_SIZE 48u /* PSVRuntimeInfo2: the last 12 bytes a compute shader's */
#define RESOURCE_BIND_SIZE 24u /* PSVResourceBindInfo1 */
#define VALIDATION_ELEMENT_SIZE 16u /* PSVSignatureElement0 */

/* The rows a signature takes: one past its highest register */
static unsigned signature_vectors(const dxil_signature_element_t* elements, unsigned count) {
    unsigned vectors = 0;
    unsigned i;
    for (i = 0; i < count; i++) {
        if (!elements[i].no_register && (unsigned)elements[i].row + 1 > vectors) {
            vectors = (unsigned)elements[i].row + 1;
        }
    }
    return vectors;
}

/* The components of a signature the shader touches, a bit each: row * 4 + column */
static void signature_used(const dxil_signature_element_t* elements, unsigned count,
                           uint32_t* used) {
    unsigned i;
    unsigned column;
    for (i = 0; i < count; i++) {
        for (column = 0; column < 4 && !elements[i].no_register; column++) {
            if (element_used(&elements[i]) & (1u << column)) {
                const unsigned bit = (unsigned)elements[i].row * 4 + column;
                used[bit >> 5] |= 1u << (bit & 31);
            }
        }
    }
}

unsigned dxil_validation_dependencies(const dxil_validation_t* validation, uint32_t* table,
                                      unsigned* input_components,
                                      unsigned* output_components) {
    const unsigned input_vectors =
        signature_vectors(validation->inputs, validation->input_count);
    const unsigned output_vectors =
        signature_vectors(validation->outputs, validation->output_count);
    const unsigned row_words = (output_vectors + 7) >> 3;
    const unsigned words = input_vectors * 4 * row_words;
    uint32_t inputs_used[4];
    uint32_t outputs_used[4];
    unsigned bit;
    unsigned i;
    *input_components = input_vectors * 4;
    *output_components = output_vectors * 4;
    if (words == 0) {
        return 0;
    }
    if (validation->dependencies) {
        memcpy(table, validation->dependencies, words * sizeof(uint32_t));
        return words;
    }
    /* Every component written may depend on every component read */
    memset(table, 0, words * sizeof(uint32_t));
    memset(inputs_used, 0, sizeof(inputs_used));
    memset(outputs_used, 0, sizeof(outputs_used));
    signature_used(validation->inputs, validation->input_count, inputs_used);
    signature_used(validation->outputs, validation->output_count, outputs_used);
    for (bit = 0; bit < input_vectors * 4; bit++) {
        if (inputs_used[bit >> 5] & (1u << (bit & 31))) {
            for (i = 0; i < row_words; i++) {
                table[bit * row_words + i] = outputs_used[i];
            }
        }
    }
    return words;
}

/* Element @index of the inputs followed by the outputs */
static const dxil_signature_element_t* validation_nth(const dxil_validation_t* validation,
                                                      unsigned index) {
    return index < validation->input_count ? &validation->inputs[index]
                                           : &validation->outputs[index - validation->input_count];
}

/* The names of the elements that have one of their own (a system value has none here), and
 * where each is in the string table, which starts with the empty string: @name_at for the
 * inputs followed by the outputs, 0 for an element with no name. A name is kept once. Returns
 * the table's size; @table NULL only measures. */
static uint32_t validation_names(const dxil_validation_t* validation, uint32_t* name_at,
                                 uint8_t* table) {
    const unsigned count = validation->input_count + validation->output_count;
    uint32_t size = 1;
    unsigned i;
    unsigned j;
    if (table) {
        table[0] = 0;
    }
    for (i = 0; i < count; i++) {
        const dxil_signature_element_t* const element = validation_nth(validation, i);
        size_t length;
        name_at[i] = 0;
        if (element->semantic != DXIL_SEMANTIC_ARBITRARY) {
            continue;
        }
        for (j = 0; j < i && name_at[i] == 0; j++) {
            if (name_at[j] != 0 &&
                strcmp(validation_nth(validation, j)->name, element->name) == 0) {
                name_at[i] = name_at[j];
            }
        }
        if (name_at[i] != 0) {
            continue;
        }
        length = strlen(element->name);
        name_at[i] = size;
        if (table) {
            memcpy(table + size, element->name, length + 1);
        }
        size += (uint32_t)length + 1;
    }
    return size;
}

/* A PSVSignatureElement0 */
static void validation_element(uint8_t* at, const dxil_signature_element_t* element,
                               uint32_t name, uint32_t index_at) {
    put32(at, name);
    put32(at + 4, index_at);
    at[8] = 1; /* one row */
    /* The columns, and for one in a register: where they start and that it has a place */
    if (element->no_register) {
        at[10] = element->columns;
    } else {
        at[9] = element->row;
        at[10] = (uint8_t)(element->columns | element->first_column << 4 | 1u << 6);
    }
    at[11] = element->semantic;
    at[12] = element->type;
    at[13] = element->interpolation;
    /* No dynamically indexed components, stream 0, and a reserved byte: zero */
}

size_t dxil_validation_write(void* out, size_t capacity, const dxil_validation_t* validation) {
    uint8_t* const base = (uint8_t*)out;
    uint32_t name_at[DXIL_SIGNATURE_ELEMENTS_MAX * 2];
    uint32_t dependencies[DXIL_DEPENDENCY_WORDS_MAX];
    unsigned input_components;
    unsigned output_components;
    const unsigned elements = validation->input_count + validation->output_count;
    unsigned input_vectors;
    unsigned output_vectors;
    uint32_t strings;
    uint32_t table_dwords;
    uint32_t size;
    uint32_t at;
    unsigned i;
    unsigned group;
    if ((validation->kind != DXIL_SHADER_VERTEX && validation->kind != DXIL_SHADER_PIXEL &&
         validation->kind != DXIL_SHADER_COMPUTE && validation->kind != DXIL_SHADER_GEOMETRY) ||
        validation->input_count > DXIL_SIGNATURE_ELEMENTS_MAX ||
        validation->output_count > DXIL_SIGNATURE_ELEMENTS_MAX ||
        validation->resource_count > 0x10000u) {
        return 0;
    }
    for (i = 0; i < validation->input_count; i++) {
        if (!element_valid(&validation->inputs[i]) || strlen(validation->inputs[i].name) > 63) {
            return 0;
        }
    }
    for (i = 0; i < validation->output_count; i++) {
        if (!element_valid(&validation->outputs[i]) || strlen(validation->outputs[i].name) > 63) {
            return 0;
        }
    }
    input_vectors = signature_vectors(validation->inputs, validation->input_count);
    output_vectors = signature_vectors(validation->outputs, validation->output_count);
    strings = padded(validation_names(validation, name_at, NULL));
    /* For each input component, a mask of the output components that depend on it */
    table_dwords = dxil_validation_dependencies(validation, dependencies, &input_components,
                                                &output_components);
    size = 4 + RUNTIME_INFO_SIZE + 4;
    if (validation->resource_count != 0) {
        size += 4 + validation->resource_count * RESOURCE_BIND_SIZE;
    }
    size += 4 + strings + 4 + elements * 4;
    if (elements != 0) {
        size += 4 + elements * VALIDATION_ELEMENT_SIZE;
    }
    size += table_dwords * 4;
    if (size > capacity) {
        return 0;
    }
    memset(base, 0, size);

    /* The runtime info: what the stage is and how big its signatures are */
    put32(base, RUNTIME_INFO_SIZE);
    at = 4;
    if (validation->kind == DXIL_SHADER_VERTEX) {
        /* Whether it writes a position */
        for (i = 0; i < validation->output_count; i++) {
            if (validation->outputs[i].semantic == DXIL_SEMANTIC_POSITION) {
                base[at] = 1;
            }
        }
    } else if (validation->kind == DXIL_SHADER_PIXEL) {
        base[at] = validation->depth_output != 0;
        base[at + 1] = validation->sample_frequency != 0;
    } else if (validation->kind == DXIL_SHADER_GEOMETRY) {
        /* What it is given and gives, the streams it writes (the first alone), whether it
         * writes a position; the most vertices further on */
        put32(base + at, validation->geometry_input);
        put32(base + at + 4, validation->geometry_output);
        put32(base + at + 8, 1);
        for (i = 0; i < validation->output_count; i++) {
            if (validation->outputs[i].semantic == DXIL_SEMANTIC_POSITION) {
                base[at + 12] = 1;
            }
        }
        base[at + 26] = (uint8_t)validation->geometry_max_vertices;
        base[at + 27] = (uint8_t)(validation->geometry_max_vertices >> 8);
    }
    /* No wave operations: any lane count will do */
    put32(base + at + 16, 0);
    put32(base + at + 20, 0xffffffffu);
    base[at + 24] = (uint8_t)validation->kind;
    base[at + 28] = (uint8_t)validation->input_count;
    base[at + 29] = (uint8_t)validation->output_count;
    base[at + 31] = (uint8_t)input_vectors;
    base[at + 32] = (uint8_t)output_vectors;
    if (validation->kind == DXIL_SHADER_COMPUTE) {
        put32(base + at + 36, validation->group_size[0]);
        put32(base + at + 40, validation->group_size[1]);
        put32(base + at + 44, validation->group_size[2]);
    }
    at += RUNTIME_INFO_SIZE;

    put32(base + at, validation->resource_count);
    at += 4;
    if (validation->resource_count != 0) {
        put32(base + at, RESOURCE_BIND_SIZE);
        at += 4;
        /* By class, in the order the part has them: constant buffers, samplers, what is
         * read, what is written; within a class as given */
        for (group = 0; group < 4; group++) {
            for (i = 0; i < validation->resource_count; i++) {
                const dxil_resource_binding_t* const resource = &validation->resources[i];
                const unsigned of = resource->type == DXIL_RESOURCE_CBV       ? 0u
                                    : resource->type == DXIL_RESOURCE_SAMPLER ? 1u
                                    : resource->type <= DXIL_RESOURCE_SRV_STRUCTURED ? 2u
                                                                                     : 3u;
                if (of != group) {
                    continue;
                }
                put32(base + at, resource->type);
                put32(base + at + 4, resource->space);
                put32(base + at + 8, resource->lower);
                put32(base + at + 12, resource->upper);
                put32(base + at + 16, resource->kind);
                put32(base + at + 20, resource->flags);
                at += RESOURCE_BIND_SIZE;
            }
        }
    }

    /* The names, then the semantic indices: one each, in the elements' order */
    put32(base + at, strings);
    at += 4;
    validation_names(validation, name_at, base + at);
    at += strings;
    put32(base + at, elements);
    at += 4;
    for (i = 0; i < validation->input_count; i++) {
        put32(base + at + i * 4, validation->inputs[i].index);
    }
    for (i = 0; i < validation->output_count; i++) {
        put32(base + at + (validation->input_count + i) * 4, validation->outputs[i].index);
    }
    at += elements * 4;

    if (elements != 0) {
        put32(base + at, VALIDATION_ELEMENT_SIZE);
        at += 4;
        /* The inputs, then the outputs, each with its name and its place in the indices */
        for (i = 0; i < elements; i++) {
            validation_element(base + at, validation_nth(validation, i), name_at[i], i);
            at += VALIDATION_ELEMENT_SIZE;
        }
    }

    for (i = 0; i < table_dwords; i++) {
        put32(base + at + i * 4, dependencies[i]);
    }
    at += table_dwords * 4;
    return at;
}
