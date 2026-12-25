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
           element->first_column + element->columns <= 4 &&
           element->row + element->more_rows < 32 && element->type >= DXIL_SIGNATURE_UINT32 &&
           element->type <= DXIL_SIGNATURE_FLOAT32 &&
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

/* The system value of row @row of an element for the whole patch, by what is divided */
static uint32_t patch_value(unsigned semantic, unsigned domain, unsigned row) {
    if (semantic == DXIL_SEMANTIC_TESS_FACTOR) {
        /* A quad's edges, a triangle's, how many lines and how long each */
        return domain == 3 ? 11u : domain == 2 ? 13u : row == 0 ? 16u : 15u;
    }
    if (semantic == DXIL_SEMANTIC_INSIDE_TESS_FACTOR) {
        return domain == 3 ? 12u : 14u;
    }
    return system_value(semantic);
}

#define SIGNATURE_HEADER 8u
#define SIGNATURE_ELEMENT 32u

/* A row of an element: the part has each as an element of its own */
typedef struct signature_row {
    uint8_t element;
    uint8_t row;
} signature_row_t;

static size_t signature_write(void* out, size_t capacity, const dxil_signature_element_t* elements,
                              unsigned count, int output, unsigned domain) {
    uint8_t* const base = (uint8_t*)out;
    uint32_t name_at[DXIL_SIGNATURE_ELEMENTS_MAX];
    signature_row_t rows[DXIL_SIGNATURE_ELEMENTS_MAX];
    unsigned row_count = 0;
    uint32_t names;
    uint32_t size;
    unsigned i;
    unsigned j;
    /* Validate first: nothing is written unless all of it will be */
    if (count > DXIL_SIGNATURE_ELEMENTS_MAX) {
        return 0;
    }
    for (i = 0; i < count; i++) {
        if (!element_valid(&elements[i]) ||
            row_count + elements[i].more_rows >= DXIL_SIGNATURE_ELEMENTS_MAX) {
            return 0;
        }
        for (j = 0; j <= elements[i].more_rows; j++) {
            rows[row_count].element = (uint8_t)i;
            rows[row_count++].row = (uint8_t)j;
        }
    }
    names = SIGNATURE_HEADER + row_count * SIGNATURE_ELEMENT;
    for (i = 0; i < count; i++) {
        const unsigned owner = name_owner(elements, i);
        size_t length;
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
    memset(base, 0, size);
    put32(base, row_count);
    put32(base + 4, SIGNATURE_HEADER);
    for (i = 0; i < row_count; i++) {
        const dxil_signature_element_t* const element = &elements[rows[i].element];
        const uint32_t name = name_at[rows[i].element];
        const uint32_t at_register =
            element->no_register ? element_register(element) : element->row + rows[i].row;
        const uint8_t mask = element_mask(element);
        unsigned place = 0;
        uint8_t* at;
        /* The elements are written in the order of their registers, and of their names' places
         * where two share one: the place of each is how many come before it */
        for (j = 0; j < row_count; j++) {
            const dxil_signature_element_t* const other = &elements[rows[j].element];
            const uint32_t other_register =
                other->no_register ? element_register(other) : other->row + rows[j].row;
            const uint32_t other_name = name_at[rows[j].element];
            if (other_register < at_register ||
                (other_register == at_register &&
                 (other_name < name || (other_name == name && j < i)))) {
                place++;
            }
        }
        at = base + SIGNATURE_HEADER + place * SIGNATURE_ELEMENT;
        /* The stream (0), the name, the index, the system value, the type, the register */
        put32(at + 4, name);
        put32(at + 8, element->index + rows[i].row);
        put32(at + 12, patch_value(element->semantic, domain, rows[i].row));
        put32(at + 16, element->type);
        put32(at + 20, at_register);
        at[24] = mask;
        /* An input's columns the shader always reads; of an output's register, all four the
         * shader never writes, the ones that are not the element's among them */
        at[25] = output ? (uint8_t)(element_used(element) ^ 0xfu) : element_used(element);
        /* Two bytes of padding and the minimum precision (default) stay zero */
        if (rows[i].row == 0 && name_owner(elements, rows[i].element) == rows[i].element) {
            memcpy(base + name, element->name, strlen(element->name));
        }
    }
    return size;
}

size_t dxil_signature_write(void* out, size_t capacity, const dxil_signature_element_t* elements,
                            unsigned count, int output) {
    return signature_write(out, capacity, elements, count, output, 0);
}

size_t dxil_patch_signature_write(void* out, size_t capacity,
                                  const dxil_signature_element_t* elements, unsigned count,
                                  int output, unsigned domain) {
    return signature_write(out, capacity, elements, count, output, domain);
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
        const unsigned end = (unsigned)elements[i].row + elements[i].more_rows + 1u;
        if (!elements[i].no_register && end > vectors) {
            vectors = end;
        }
    }
    return vectors;
}

/* The components of a signature the shader touches, a bit each: row * 4 + column */
static void signature_used(const dxil_signature_element_t* elements, unsigned count,
                           uint32_t* used) {
    unsigned i;
    unsigned row;
    for (i = 0; i < count; i++) {
        for (row = elements[i].row;
             row <= (unsigned)elements[i].row + elements[i].more_rows && !elements[i].no_register;
             row++) {
            used[row / 8] |= (uint32_t)element_used(&elements[i]) << row % 8 * 4;
        }
    }
}

/* Every component written may depend on every component read: the table of it, its words, and
 * the components of each side */
static unsigned dependency_table(const dxil_signature_element_t* inputs, unsigned input_count,
                                 const dxil_signature_element_t* outputs, unsigned output_count,
                                 uint32_t* table, unsigned* input_components,
                                 unsigned* output_components) {
    const unsigned input_vectors = signature_vectors(inputs, input_count);
    const unsigned output_vectors = signature_vectors(outputs, output_count);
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
    memset(table, 0, words * sizeof(uint32_t));
    memset(inputs_used, 0, sizeof(inputs_used));
    memset(outputs_used, 0, sizeof(outputs_used));
    signature_used(inputs, input_count, inputs_used);
    signature_used(outputs, output_count, outputs_used);
    for (bit = 0; bit < input_vectors * 4; bit++) {
        if (inputs_used[bit >> 5] & (1u << (bit & 31))) {
            for (i = 0; i < row_words; i++) {
                table[bit * row_words + i] = outputs_used[i];
            }
        }
    }
    return words;
}

unsigned dxil_validation_dependencies(const dxil_validation_t* validation, uint32_t* table,
                                      unsigned* input_components, unsigned* output_components) {
    const unsigned words =
        dependency_table(validation->inputs, validation->input_count, validation->outputs,
                         validation->output_count, table, input_components, output_components);
    if (words != 0 && validation->dependencies) {
        memcpy(table, validation->dependencies, words * sizeof(uint32_t));
    }
    return words;
}

unsigned dxil_validation_patch_dependencies(const dxil_validation_t* validation, uint32_t* table,
                                            unsigned* patch_components) {
    unsigned others;
    if (validation->kind == DXIL_SHADER_HULL) {
        return dependency_table(validation->inputs, validation->input_count, validation->patches,
                                validation->patch_count, table, &others, patch_components);
    }
    *patch_components = 0;
    return validation->kind == DXIL_SHADER_DOMAIN
               ? dependency_table(validation->patches, validation->patch_count, validation->outputs,
                                  validation->output_count, table, patch_components, &others)
               : 0;
}

/* Element @index of the inputs followed by the outputs and those of the patch */
static const dxil_signature_element_t* validation_nth(const dxil_validation_t* validation,
                                                      unsigned index) {
    if (index < validation->input_count) {
        return &validation->inputs[index];
    }
    index -= validation->input_count;
    return index < validation->output_count
               ? &validation->outputs[index]
               : &validation->patches[index - validation->output_count];
}

/* The names of the elements that have one of their own (a system value has none here), and
 * where each is in the string table, which starts with the empty string: @name_at for the
 * elements in validation_nth's order, 0 for an element with no name. A name is kept once. Returns
 * the table's size; @table NULL only measures. */
static uint32_t validation_names(const dxil_validation_t* validation, uint32_t* name_at,
                                 uint8_t* table) {
    const unsigned count =
        validation->input_count + validation->output_count + validation->patch_count;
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
    at[8] = (uint8_t)(element->more_rows + 1u);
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
    uint32_t name_at[DXIL_SIGNATURE_ELEMENTS_MAX * 3];
    uint32_t dependencies[DXIL_DEPENDENCY_WORDS_MAX];
    unsigned input_components;
    unsigned output_components;
    unsigned patch_components;
    const unsigned elements =
        validation->input_count + validation->output_count + validation->patch_count;
    unsigned indices = 0;
    unsigned input_vectors;
    unsigned output_vectors;
    uint32_t strings;
    uint32_t table_dwords;
    uint32_t patch_dwords;
    uint32_t size;
    uint32_t at;
    unsigned i;
    unsigned group;
    if ((unsigned)validation->kind > (unsigned)DXIL_SHADER_COMPUTE ||
        validation->patch_count > DXIL_SIGNATURE_ELEMENTS_MAX ||
        validation->input_count > DXIL_SIGNATURE_ELEMENTS_MAX ||
        validation->output_count > DXIL_SIGNATURE_ELEMENTS_MAX ||
        validation->resource_count > 0x10000u) {
        return 0;
    }
    for (i = 0; i < elements; i++) {
        const dxil_signature_element_t* const element = validation_nth(validation, i);
        if (!element_valid(element) || strlen(element->name) > 63) {
            return 0;
        }
        indices += element->more_rows + 1u;
    }
    input_vectors = signature_vectors(validation->inputs, validation->input_count);
    output_vectors = signature_vectors(validation->outputs, validation->output_count);
    strings = padded(validation_names(validation, name_at, NULL));
    /* For each input component, a mask of the output components that depend on it */
    table_dwords = dxil_validation_dependencies(validation, dependencies, &input_components,
                                                &output_components);
    patch_dwords = dxil_validation_patch_dependencies(validation, dependencies, &patch_components);
    size = 4 + RUNTIME_INFO_SIZE + 4;
    if (validation->resource_count != 0) {
        size += 4 + validation->resource_count * RESOURCE_BIND_SIZE;
    }
    size += 4 + strings + 4 + indices * 4;
    if (elements != 0) {
        size += 4 + elements * VALIDATION_ELEMENT_SIZE;
    }
    size += (table_dwords + patch_dwords) * 4;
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
    } else if (validation->kind == DXIL_SHADER_HULL) {
        put32(base + at, validation->tess_points_in);
        put32(base + at + 4, validation->tess_points_out);
        put32(base + at + 8, validation->tess_domain);
        put32(base + at + 12, validation->tess_output);
    } else if (validation->kind == DXIL_SHADER_DOMAIN) {
        put32(base + at, validation->tess_points_in);
        for (i = 0; i < validation->output_count; i++) {
            if (validation->outputs[i].semantic == DXIL_SEMANTIC_POSITION) {
                base[at + 4] = 1;
            }
        }
        put32(base + at + 8, validation->tess_domain);
    }
    if (validation->patch_count != 0) {
        base[at + 26] = (uint8_t)(patch_components / 4);
        base[at + 30] = (uint8_t)validation->patch_count;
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
    put32(base + at, indices);
    at += 4;
    for (i = 0; i < elements; i++) {
        const dxil_signature_element_t* const element = validation_nth(validation, i);
        for (group = 0; group <= element->more_rows; group++) {
            put32(base + at, element->index + group);
            at += 4;
        }
    }

    if (elements != 0) {
        put32(base + at, VALIDATION_ELEMENT_SIZE);
        at += 4;
        /* The inputs, then the outputs, each with its name and its place in the indices */
        for (i = indices = 0; i < elements; i++) {
            const dxil_signature_element_t* const element = validation_nth(validation, i);
            validation_element(base + at, element, name_at[i], indices);
            indices += element->more_rows + 1u;
            at += VALIDATION_ELEMENT_SIZE;
        }
    }

    table_dwords = dxil_validation_dependencies(validation, dependencies, &input_components,
                                                &output_components);
    for (i = 0; i < table_dwords; i++) {
        put32(base + at + i * 4, dependencies[i]);
    }
    at += table_dwords * 4;
    patch_dwords = dxil_validation_patch_dependencies(validation, dependencies, &patch_components);
    for (i = 0; i < patch_dwords; i++) {
        put32(base + at + i * 4, dependencies[i]);
    }
    at += patch_dwords * 4;
    return at;
}
