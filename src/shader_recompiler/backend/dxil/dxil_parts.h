/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef SHADPS4_SHADER_RECOMPILER_BACKEND_DXIL_PARTS_H
#define SHADPS4_SHADER_RECOMPILER_BACKEND_DXIL_PARTS_H

/* The parts of a shader's container that are not its code: the input and
 * output signatures (ISG1, OSG1), which Direct3D 12 links one stage's
 * outputs to the next stage's inputs by, and the pipeline state validation
 * data (PSV0), which says the same things again in the form the runtime
 * checks a pipeline with, with the resources the shader binds.
 *
 * Both are laid out as DirectXShaderCompiler's headers give them
 * (DxilContainer.h, DxilPipelineStateValidation.h), the validation data in
 * the form that goes with validator version 1.2 and shader model 6.2:
 * runtime info 1, resource bind info 0, signature element 0.
 *
 * Each is written into the caller's storage; nothing is allocated. */

#include <stddef.h>
#include <stdint.h>

#include <retro_common_api.h>

#include "shader_recompiler/backend/dxil/dxil_container.h"

RETRO_BEGIN_DECLS

/* What an element is to the pipeline (DXIL::SemanticKind) */
enum dxil_semantic {
    DXIL_SEMANTIC_ARBITRARY = 0, /* a name of the shader's own */
    DXIL_SEMANTIC_VERTEX_ID = 1,
    DXIL_SEMANTIC_INSTANCE_ID = 2,
    DXIL_SEMANTIC_POSITION = 3,
    DXIL_SEMANTIC_RENDER_TARGET_ARRAY_INDEX = 4,
    DXIL_SEMANTIC_VIEWPORT_ARRAY_INDEX = 5,
    DXIL_SEMANTIC_CLIP_DISTANCE = 6,
    DXIL_SEMANTIC_CULL_DISTANCE = 7,
    DXIL_SEMANTIC_PRIMITIVE_ID = 10,
    DXIL_SEMANTIC_SAMPLE_INDEX = 12,
    DXIL_SEMANTIC_IS_FRONT_FACE = 13,
    DXIL_SEMANTIC_COVERAGE = 14,
    DXIL_SEMANTIC_TARGET = 16,
    DXIL_SEMANTIC_DEPTH = 17,
    DXIL_SEMANTIC_DEPTH_LESS_EQUAL = 18,
    DXIL_SEMANTIC_DEPTH_GREATER_EQUAL = 19,
    DXIL_SEMANTIC_STENCIL_REF = 20,
    DXIL_SEMANTIC_TESS_FACTOR = 25,
    DXIL_SEMANTIC_INSIDE_TESS_FACTOR = 26,
    DXIL_SEMANTIC_BARYCENTRICS = 28
};

/* An element's component type, as the signature parts number it */
enum dxil_signature_type {
    DXIL_SIGNATURE_UINT32 = 1,
    DXIL_SIGNATURE_SINT32 = 2,
    DXIL_SIGNATURE_FLOAT32 = 3
};

/* How a pixel shader's input is interpolated (DXIL::InterpolationMode) */
enum dxil_interpolation {
    DXIL_INTERPOLATION_UNDEFINED = 0,
    DXIL_INTERPOLATION_CONSTANT = 1,
    DXIL_INTERPOLATION_LINEAR = 2,
    DXIL_INTERPOLATION_LINEAR_CENTROID = 3,
    DXIL_INTERPOLATION_LINEAR_NOPERSPECTIVE = 4,
    DXIL_INTERPOLATION_LINEAR_NOPERSPECTIVE_CENTROID = 5,
    DXIL_INTERPOLATION_LINEAR_SAMPLE = 6,
    DXIL_INTERPOLATION_LINEAR_NOPERSPECTIVE_SAMPLE = 7
};

/* One input or output: a row of up to four components, or some of those below each other, which
 * are its index and those after it */
typedef struct dxil_signature_element {
    const char* name;      /* "TEXCOORD", "SV_Position": borrowed for the call */
    uint32_t index;        /* the semantic's index */
    uint8_t semantic;      /* enum dxil_semantic */
    uint8_t type;          /* enum dxil_signature_type */
    uint8_t interpolation; /* enum dxil_interpolation */
    uint8_t row;           /* the register it is in */
    uint8_t first_column;  /* 0 to 3 */
    uint8_t columns;       /* 1 to 4, first_column + columns at most 4 */
    uint8_t used;          /* a bit a column, the element's first column bit 0: an input's
                            * the shader always reads, an output's the shader writes */
    uint8_t no_register;   /* it is in no register (the barycentric weights, a pixel's depth
                            * or coverage): @row and @first_column say nothing */
    uint8_t more_rows;     /* how many rows it has beside the first */
} dxil_signature_element_t;

#define DXIL_SIGNATURE_ELEMENTS_MAX 32u

/* The bytes of an ISG1 or OSG1 part for these elements (@output: an output signature), into
 * @out. Returns its size, or 0 with nothing written if it does not fit or an element is not
 * one. No elements is a part too: a header alone. The elements can be given in any order:
 * the part has them by register, and a module's metadata numbers them as they are given. */
size_t dxil_signature_write(void* out, size_t capacity, const dxil_signature_element_t* elements,
                            unsigned count, int output);
/* The PSG1 part, of a hull shader's outputs (@output) for the whole patch or a domain shader's
 * inputs of them. @domain: what is divided, 1 a line, 2 a triangle, 3 a quad. */
size_t dxil_patch_signature_write(void* out, size_t capacity,
                                  const dxil_signature_element_t* elements, unsigned count,
                                  int output, unsigned domain);

/* A resource the shader binds, for the validation data */
enum dxil_resource_type {
    DXIL_RESOURCE_SAMPLER = 1,
    DXIL_RESOURCE_CBV = 2,
    DXIL_RESOURCE_SRV_TYPED = 3,
    DXIL_RESOURCE_SRV_RAW = 4,
    DXIL_RESOURCE_SRV_STRUCTURED = 5,
    DXIL_RESOURCE_UAV_TYPED = 6,
    DXIL_RESOURCE_UAV_RAW = 7,
    DXIL_RESOURCE_UAV_STRUCTURED = 8,
    DXIL_RESOURCE_UAV_STRUCTURED_WITH_COUNTER = 9
};

enum dxil_resource_kind {
    DXIL_RESOURCE_KIND_TEXTURE_1D = 1,
    DXIL_RESOURCE_KIND_TEXTURE_2D = 2,
    DXIL_RESOURCE_KIND_TEXTURE_2D_MS = 3,
    DXIL_RESOURCE_KIND_TEXTURE_3D = 4,
    DXIL_RESOURCE_KIND_TEXTURE_CUBE = 5,
    DXIL_RESOURCE_KIND_TEXTURE_1D_ARRAY = 6,
    DXIL_RESOURCE_KIND_TEXTURE_2D_ARRAY = 7,
    DXIL_RESOURCE_KIND_TEXTURE_2D_MS_ARRAY = 8,
    DXIL_RESOURCE_KIND_TEXTURE_CUBE_ARRAY = 9,
    DXIL_RESOURCE_KIND_TYPED_BUFFER = 10,
    DXIL_RESOURCE_KIND_RAW_BUFFER = 11,
    DXIL_RESOURCE_KIND_STRUCTURED_BUFFER = 12,
    DXIL_RESOURCE_KIND_CBUFFER = 13,
    DXIL_RESOURCE_KIND_SAMPLER = 14
};

typedef struct dxil_resource_binding {
    uint32_t type; /* enum dxil_resource_type */
    uint32_t space;
    uint32_t lower; /* the first register */
    uint32_t upper; /* the last, the same for one resource */
    uint32_t kind;  /* enum dxil_resource_kind */
    uint32_t flags; /* 0: nothing special about it */
    /* What a texture holds, for the module's metadata (enum dxil_signature_type); the
     * validation data does not say it. Of a sampler: 1 for one that compares, which
     * Direct3D has as another kind of sampler than one that filters. */
    uint32_t component;
} dxil_resource_binding_t;

/* A shader as the container's parts and the module's metadata describe it. Which outputs
 * depend on which inputs is stated in both and has to be the same in both:
 * dxil_validation_dependencies gives it to each. */
typedef struct dxil_validation {
    enum dxil_shader_kind kind; /* any of them */
    const dxil_signature_element_t* inputs;
    unsigned input_count;
    const dxil_signature_element_t* outputs;
    unsigned output_count;
    const dxil_resource_binding_t* resources;
    unsigned resource_count;
    int depth_output;     /* a pixel shader writes depth */
    int sample_frequency; /* a pixel shader runs per sample */
    int tested_before;    /* the depth and stencil tests come before a pixel shader */
    /* For each input component (its row * 4 + its column, through the last row in use), a
     * mask of the output components (numbered the same way) whose value it goes into: one
     * word an input component for up to 8 output rows, two up to 16, and so on. NULL: every
     * component written is taken to depend on every component read. */
    const uint32_t* dependencies;
    /* What the shader needs said of it beyond its resources: enum dxil_shader_feature */
    uint32_t features;
    /* A compute shader's: how many threads a group is, each way */
    uint32_t group_size[3];
    /* A geometry shader's, in DXIL's numbers: the primitive it is given, the one it gives,
     * the most vertices one run gives, how many times it is run for each primitive */
    uint32_t geometry_input;
    uint32_t geometry_output;
    uint32_t geometry_max_vertices;
    uint32_t geometry_instances;
    /* A hull shader's (its outputs) and a domain shader's (inputs) for the whole patch, */
    const dxil_signature_element_t* patches;
    unsigned patch_count;
    /* and in DXIL's numbers (dxil_ir.h): what is divided, how, into what, the control points
     * given and given on */
    uint32_t tess_domain;
    uint32_t tess_partitioning;
    uint32_t tess_output;
    uint32_t tess_points_in;
    uint32_t tess_points_out;
    /* Room the module's metadata is put together in, of a shader with patches:
     * DXIL_STATE_WORDS_MAX words */
    uint32_t* state_words;
} dxil_validation_t;

/* Each is said twice, as a flag of the shader in the module and as a feature the device has
 * to have in the container; dxil_shader.c writes both from this */
enum dxil_shader_feature {
    DXIL_SHADER_FEATURE_BARYCENTRICS = 1, /* a pixel shader reads SV_Barycentrics */
    /* A texture the shader writes is also read, and holds more than one value a texel */
    DXIL_SHADER_FEATURE_TYPED_UAV_LOAD = 2,
    /* The shader looks at the other pixels or vertices it is run beside */
    DXIL_SHADER_FEATURE_WAVE_OPS = 4,
    /* Another shader than a geometry shader says which layer or viewport what it draws is for */
    DXIL_SHADER_FEATURE_LAYER_FROM_VERTEX = 8,
    /* A pixel shader gives the stencil's value */
    DXIL_SHADER_FEATURE_STENCIL_REF = 16
};

/* The dependency table of @validation into @table (DXIL_DEPENDENCY_WORDS_MAX words of room),
 * as dxil_validation_t::dependencies lays it out. Returns its length in words, 0 for a shader
 * without inputs or without outputs; the components of each side, a multiple of 4, into
 * @input_components and @output_components. */
#define DXIL_DEPENDENCY_WORDS_MAX 512u
unsigned dxil_validation_dependencies(const dxil_validation_t* validation, uint32_t* table,
                                      unsigned* input_components,
                                      unsigned* output_components);

/* The same between the inputs and what a hull shader gives for the patch, or between that and a
 * domain shader's outputs. @patch_components gets the patch's. 0 for another shader. */
unsigned dxil_validation_patch_dependencies(const dxil_validation_t* validation, uint32_t* table,
                                            unsigned* patch_components);
#define DXIL_STATE_WORDS_MAX (2u * DXIL_DEPENDENCY_WORDS_MAX + 6u)

/* The pipeline state validation part (PSV0), in the form of validator 1.7: runtime info 2,
 * resource bind info 1, signature element 0. Returns its size, a multiple of 4, or 0 with
 * nothing written if it does not fit or the shader is not one that can be described yet. */
size_t dxil_validation_write(void* out, size_t capacity, const dxil_validation_t* validation);

RETRO_END_DECLS

#endif
