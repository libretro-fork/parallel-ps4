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
    DXIL_SEMANTIC_STENCIL_REF = 20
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

/* One input or output: a row of up to four components */
typedef struct dxil_signature_element {
    const char* name;      /* "TEXCOORD", "SV_Position": borrowed for the call */
    uint32_t index;        /* the semantic's index */
    uint8_t semantic;      /* enum dxil_semantic */
    uint8_t type;          /* enum dxil_signature_type */
    uint8_t interpolation; /* enum dxil_interpolation */
    uint8_t row;           /* the register it is in */
    uint8_t first_column;  /* 0 to 3 */
    uint8_t columns;       /* 1 to 4, first_column + columns at most 4 */
    uint8_t used;          /* of its columns' bits: an input's the shader always reads, an
                            * output's the shader writes */
} dxil_signature_element_t;

#define DXIL_SIGNATURE_ELEMENTS_MAX 32u

/* The bytes of an ISG1 or OSG1 part for these elements (@output: an output signature), into
 * @out. Returns its size, or 0 with nothing written if it does not fit or an element is not
 * one. No elements is a part too: a header alone. */
size_t dxil_signature_write(void* out, size_t capacity, const dxil_signature_element_t* elements,
                            unsigned count, int output);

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

typedef struct dxil_resource_binding {
    uint32_t type; /* enum dxil_resource_type */
    uint32_t space;
    uint32_t lower; /* the first register */
    uint32_t upper; /* the last, the same for one resource */
} dxil_resource_binding_t;

typedef struct dxil_validation {
    enum dxil_shader_kind kind; /* vertex and pixel shaders for now */
    const dxil_signature_element_t* inputs;
    unsigned input_count;
    const dxil_signature_element_t* outputs;
    unsigned output_count;
    const dxil_resource_binding_t* resources;
    unsigned resource_count;
    int depth_output;     /* a pixel shader writes depth */
    int sample_frequency; /* a pixel shader runs per sample */
} dxil_validation_t;

/* The bytes of a PSV0 part, into @out. Returns its size, or 0 with nothing written if it does
 * not fit or cannot be made. Which outputs depend on which inputs is given as: every component
 * the shader writes may depend on every component it reads. */
size_t dxil_validation_write(void* out, size_t capacity, const dxil_validation_t* validation);

RETRO_END_DECLS

#endif
