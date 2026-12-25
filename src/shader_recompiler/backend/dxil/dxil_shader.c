/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <string.h>

#include "shader_recompiler/backend/dxil/dxil_shader.h"

/* The dx.op operations' numbers (DirectXShaderCompiler's DxilConstants.h) */
#define DXIL_OP_LOAD_INPUT 4u
#define DXIL_OP_STORE_OUTPUT 5u
#define DXIL_OP_CREATE_HANDLE 57u
#define DXIL_OP_ATOMIC 78u /* then the compare and exchange */
#define DXIL_OP_EMIT_STREAM 97u /* then the cut */
#define DXIL_OP_RAW_BUFFER_LOAD 139u
#define DXIL_OP_RAW_BUFFER_STORE 140u
#define DXIL_OP_SAMPLE 60u /* then with a bias, then at a level */
#define DXIL_OP_SAMPLE_GRADIENT 63u
#define DXIL_OP_SAMPLE_COMPARE 64u /* then at level zero */
#define DXIL_OP_TEXTURE_LOAD 66u
#define DXIL_OP_TEXTURE_STORE 67u
#define DXIL_OP_DIMENSIONS 72u
#define DXIL_OP_GATHER 73u /* then with a comparison */
#define DXIL_OP_LEVEL_OF_DETAIL 81u

/* A resource's shape as the metadata numbers it */
#define DXIL_SHAPE_RAW_BUFFER 11u

/* The shader's flags, in the entry point's properties (tag 0) */
#define DXIL_FLAG_RAW_AND_STRUCTURED_BUFFERS ((uint64_t)1 << 4)
#define DXIL_FLAG_DOUBLES ((uint64_t)1 << 2)
#define DXIL_FLAG_DOUBLE_EXTENSIONS ((uint64_t)1 << 6)
#define DXIL_FLAG_TESTED_BEFORE ((uint64_t)1 << 3)
#define DXIL_FLAG_LAYER_FROM_VERTEX ((uint64_t)1 << 9)
#define DXIL_FLAG_STENCIL_REF ((uint64_t)1 << 11)
#define DXIL_FLAG_WAVE_OPS ((uint64_t)1 << 19)
#define DXIL_FLAG_INT64 ((uint64_t)1 << 20)
#define DXIL_FLAG_TYPED_UAV_LOAD ((uint64_t)1 << 13)
#define DXIL_FLAG_UAVS_AT_EVERY_STAGE ((uint64_t)1 << 16)
#define DXIL_FLAG_64_UAVS ((uint64_t)1 << 15)
#define DXIL_FLAG_BARYCENTRICS ((uint64_t)1 << 22)

/* The features a device has to have, in the container's feature part */
#define DXIL_FEATURE_BARYCENTRICS 0x20000u
#define DXIL_FEATURE_DOUBLES 0x1u
#define DXIL_FEATURE_DOUBLE_EXTENSIONS 0x20u
#define DXIL_FEATURE_STENCIL_REF 0x200u
#define DXIL_FEATURE_LAYER_FROM_VERTEX 0x2000u
#define DXIL_FEATURE_WAVE_OPS 0x4000u
#define DXIL_FEATURE_INT64 0x8000u
#define DXIL_FEATURE_UAVS_AT_EVERY_STAGE 0x4u
#define DXIL_FEATURE_64_UAVS 0x8u
#define DXIL_FEATURE_TYPED_UAV_LOAD 0x800u
/* More written resources than this and a device has to say it has room for 64 */
#define DXIL_SMALL_UAV_COUNT 8u

#define DXIL_OP_ATTRIBUTE_AT_VERTEX 137u
#define DXIL_OP_LOAD_POINT_OUTPUT 103u /* then a patch's number loaded, */
#define DXIL_OP_STORE_PATCH 106u

/* A component's type as the metadata numbers it: not the signature parts' numbers */
#define DXIL_COMPONENT_I32 4u
#define DXIL_COMPONENT_U32 5u
#define DXIL_COMPONENT_F32 9u

void dxil_shader_ops_init(dxil_shader_ops_t* ops, dxil_module_t* module) {
    ops->type_void = dxil_type_void(module);
    ops->type_i8 = dxil_type_int(module, 8);
    ops->type_i32 = dxil_type_int(module, 32);
    ops->type_float = dxil_type_float(module, 32);
    ops->load_input[0] = DXIL_NONE;
    ops->load_input[1] = DXIL_NONE;
    ops->store_output[0] = DXIL_NONE;
    ops->store_output[1] = DXIL_NONE;
    ops->type_i1 = dxil_type_int(module, 1);
    ops->type_handle = DXIL_NONE;
    ops->type_loaded[0] = DXIL_NONE;
    ops->type_loaded[1] = DXIL_NONE;
    ops->create_handle = DXIL_NONE;
    ops->raw_buffer_load[0] = DXIL_NONE;
    ops->raw_buffer_load[1] = DXIL_NONE;
    ops->attribute_at_vertex = DXIL_NONE;
    ops->sample[0] = DXIL_NONE;
    ops->sample[1] = DXIL_NONE;
    ops->sample[2] = DXIL_NONE;
    ops->texture_load[0] = DXIL_NONE;
    ops->texture_load[1] = DXIL_NONE;
    ops->sample_compare[0] = DXIL_NONE;
    ops->sample_compare[1] = DXIL_NONE;
    ops->sample_gradient = DXIL_NONE;
    ops->gather[0] = DXIL_NONE;
    ops->gather[1] = DXIL_NONE;
    ops->gather_compare = DXIL_NONE;
    ops->type_dimensions = DXIL_NONE;
    ops->dimensions = DXIL_NONE;
    ops->level_of_detail = DXIL_NONE;
    ops->texture_store[0] = DXIL_NONE;
    ops->texture_store[1] = DXIL_NONE;
    ops->raw_buffer_store[0] = DXIL_NONE;
    ops->raw_buffer_store[1] = DXIL_NONE;
    ops->atomic = DXIL_NONE;
    ops->atomic_compare_exchange = DXIL_NONE;
    ops->stream[0] = DXIL_NONE;
    ops->stream[1] = DXIL_NONE;
    ops->patch[0] = DXIL_NONE;
    ops->patch[1] = DXIL_NONE;
    ops->patch[2] = DXIL_NONE;
}

/* What a load or a sample gives: four values and a status */
static dxil_type_t shader_loaded_type(dxil_module_t* module, dxil_shader_ops_t* ops,
                                      unsigned is_float) {
    if (ops->type_loaded[is_float] == DXIL_NONE) {
        const dxil_type_t value = is_float ? ops->type_float : ops->type_i32;
        dxil_type_t members[5];
        members[0] = value;
        members[1] = value;
        members[2] = value;
        members[3] = value;
        members[4] = ops->type_i32;
        ops->type_loaded[is_float] = dxil_type_struct(
            module, is_float ? "dx.types.ResRet.f32" : "dx.types.ResRet.i32", members, 5);
    }
    return ops->type_loaded[is_float];
}

static dxil_type_t shader_handle_type(dxil_module_t* module, dxil_shader_ops_t* ops) {
    if (ops->type_handle == DXIL_NONE) {
        const dxil_type_t pointer = dxil_type_pointer(module, ops->type_i8);
        ops->type_handle = dxil_type_struct(module, "dx.types.Handle", &pointer, 1);
    }
    return ops->type_handle;
}

dxil_value_t dxil_shader_create_handle(dxil_module_t* module, dxil_shader_ops_t* ops,
                                       unsigned resource_class, unsigned range,
                                       unsigned index) {
    dxil_value_t arguments[5];
    if (ops->create_handle == DXIL_NONE) {
        /* The operation, the class, which of that class, the register, and whether the
         * register is not the same for every pixel */
        dxil_type_t parameters[5];
        parameters[0] = ops->type_i32;
        parameters[1] = ops->type_i8;
        parameters[2] = ops->type_i32;
        parameters[3] = ops->type_i32;
        parameters[4] = ops->type_i1;
        ops->create_handle = dxil_function(
            module, "dx.op.createHandle",
            dxil_type_function(module, shader_handle_type(module, ops), parameters, 5), 0);
        dxil_function_attributes(module, ops->create_handle,
                                 DXIL_FUNCTION_NOUNWIND | DXIL_FUNCTION_READONLY);
    }
    arguments[0] = dxil_const_int(module, ops->type_i32, DXIL_OP_CREATE_HANDLE);
    arguments[1] = dxil_const_int(module, ops->type_i8, resource_class);
    arguments[2] = dxil_const_int(module, ops->type_i32, range);
    arguments[3] = dxil_const_int(module, ops->type_i32, index);
    arguments[4] = dxil_const_int(module, ops->type_i1, 0);
    return dxil_inst_call(module, ops->create_handle, arguments, 5);
}

dxil_value_t dxil_shader_raw_buffer_load(dxil_module_t* module, dxil_shader_ops_t* ops,
                                         unsigned type, dxil_value_t handle,
                                         dxil_value_t offset, unsigned mask) {
    const unsigned is_float = type == DXIL_SIGNATURE_FLOAT32;
    dxil_value_t arguments[6];
    if (ops->raw_buffer_load[is_float] == DXIL_NONE) {
        dxil_type_t parameters[6];
        /* The operation, the buffer, the byte to start at, the place in an element (none: a
         * raw buffer has no elements), which values, and how the bytes are aligned */
        parameters[0] = ops->type_i32;
        parameters[1] = shader_handle_type(module, ops);
        parameters[2] = ops->type_i32;
        parameters[3] = ops->type_i32;
        parameters[4] = ops->type_i8;
        parameters[5] = ops->type_i32;
        ops->raw_buffer_load[is_float] = dxil_function(
            module, is_float ? "dx.op.rawBufferLoad.f32" : "dx.op.rawBufferLoad.i32",
            dxil_type_function(module, shader_loaded_type(module, ops, is_float), parameters,
                               6),
            0);
        dxil_function_attributes(module, ops->raw_buffer_load[is_float],
                                 DXIL_FUNCTION_NOUNWIND | DXIL_FUNCTION_READONLY);
    }
    arguments[0] = dxil_const_int(module, ops->type_i32, DXIL_OP_RAW_BUFFER_LOAD);
    arguments[1] = handle;
    arguments[2] = offset;
    arguments[3] = dxil_const_undef(module, ops->type_i32);
    arguments[4] = dxil_const_int(module, ops->type_i8, mask & 0xfu);
    arguments[5] = dxil_const_int(module, ops->type_i32, 4);
    return dxil_inst_call(module, ops->raw_buffer_load[is_float], arguments, 6);
}

/* @vertex: DXIL_NONE for the stages that read one vertex's */
static dxil_value_t shader_load_input(dxil_module_t* module, dxil_shader_ops_t* ops, unsigned type,
                                      unsigned element, dxil_value_t row, unsigned column,
                                      dxil_value_t vertex) {
    const unsigned is_float = type == DXIL_SIGNATURE_FLOAT32;
    const dxil_type_t value_type = is_float ? ops->type_float : ops->type_i32;
    dxil_value_t arguments[5];
    if (ops->load_input[is_float] == DXIL_NONE) {
        /* The operation, the input, its row, its column, and a vertex for the stages that
         * read several */
        dxil_type_t parameters[5];
        parameters[0] = ops->type_i32;
        parameters[1] = ops->type_i32;
        parameters[2] = ops->type_i32;
        parameters[3] = ops->type_i8;
        parameters[4] = ops->type_i32;
        ops->load_input[is_float] = dxil_function(
            module, is_float ? "dx.op.loadInput.f32" : "dx.op.loadInput.i32",
            dxil_type_function(module, value_type, parameters, 5), 0);
        dxil_function_attributes(module, ops->load_input[is_float],
                                 DXIL_FUNCTION_NOUNWIND | DXIL_FUNCTION_READNONE);
    }
    arguments[0] = dxil_const_int(module, ops->type_i32, DXIL_OP_LOAD_INPUT);
    arguments[1] = dxil_const_int(module, ops->type_i32, element);
    arguments[2] = row;
    arguments[3] = dxil_const_int(module, ops->type_i8, column);
    arguments[4] = vertex != DXIL_NONE ? vertex : dxil_const_undef(module, ops->type_i32);
    return dxil_inst_call(module, ops->load_input[is_float], arguments, 5);
}

dxil_value_t dxil_shader_load_input(dxil_module_t* module, dxil_shader_ops_t* ops, unsigned type,
                                    unsigned element, unsigned row, unsigned column) {
    return shader_load_input(module, ops, type, element, dxil_const_int(module, ops->type_i32, row),
                             column, DXIL_NONE);
}

dxil_value_t dxil_shader_load_input_of_vertex(dxil_module_t* module, dxil_shader_ops_t* ops,
                                              unsigned type, unsigned element, unsigned row,
                                              unsigned column, unsigned vertex) {
    return shader_load_input(module, ops, type, element, dxil_const_int(module, ops->type_i32, row),
                             column, dxil_const_int(module, ops->type_i32, vertex));
}

dxil_value_t dxil_shader_load_point(dxil_module_t* module, dxil_shader_ops_t* ops, int written,
                                    unsigned element, dxil_value_t row, unsigned column,
                                    dxil_value_t point) {
    dxil_value_t arguments[5];
    if (!written) {
        return shader_load_input(module, ops, DXIL_SIGNATURE_FLOAT32, element, row, column, point);
    }
    if (ops->patch[0] == DXIL_NONE) {
        /* The operation, the output, its row, its column, and which control point's */
        dxil_type_t parameters[5];
        parameters[0] = ops->type_i32;
        parameters[1] = ops->type_i32;
        parameters[2] = ops->type_i32;
        parameters[3] = ops->type_i8;
        parameters[4] = ops->type_i32;
        ops->patch[0] =
            dxil_function(module, "dx.op.loadOutputControlPoint.f32",
                          dxil_type_function(module, ops->type_float, parameters, 5), 0);
        dxil_function_attributes(module, ops->patch[0],
                                 DXIL_FUNCTION_NOUNWIND | DXIL_FUNCTION_READNONE);
    }
    arguments[0] = dxil_const_int(module, ops->type_i32, DXIL_OP_LOAD_POINT_OUTPUT);
    arguments[1] = dxil_const_int(module, ops->type_i32, element);
    arguments[2] = row;
    arguments[3] = dxil_const_int(module, ops->type_i8, column);
    arguments[4] = point;
    return dxil_inst_call(module, ops->patch[0], arguments, 5);
}

dxil_value_t dxil_shader_patch_constant(dxil_module_t* module, dxil_shader_ops_t* ops,
                                        unsigned element, unsigned row, unsigned column,
                                        dxil_value_t value) {
    const unsigned store = value != DXIL_NONE ? 1u : 0u;
    dxil_value_t* const function = &ops->patch[1 + store];
    dxil_value_t arguments[5];
    if (*function == DXIL_NONE) {
        /* The operation, the element, its row, its column, and what is stored */
        dxil_type_t parameters[5];
        parameters[0] = ops->type_i32;
        parameters[1] = ops->type_i32;
        parameters[2] = ops->type_i32;
        parameters[3] = ops->type_i8;
        parameters[4] = ops->type_float;
        *function = dxil_function(
            module, store ? "dx.op.storePatchConstant.f32" : "dx.op.loadPatchConstant.f32",
            dxil_type_function(module, store ? ops->type_void : ops->type_float, parameters,
                               4 + store),
            0);
        dxil_function_attributes(module, *function,
                                 DXIL_FUNCTION_NOUNWIND | (store ? 0u : DXIL_FUNCTION_READNONE));
    }
    arguments[0] = dxil_const_int(module, ops->type_i32,
                                  store ? DXIL_OP_STORE_PATCH : DXIL_OP_LOAD_POINT_OUTPUT + 1u);
    arguments[1] = dxil_const_int(module, ops->type_i32, element);
    arguments[2] = dxil_const_int(module, ops->type_i32, row);
    arguments[3] = dxil_const_int(module, ops->type_i8, column);
    arguments[4] = value;
    return dxil_inst_call(module, *function, arguments, 4 + store);
}

dxil_value_t dxil_shader_stream(dxil_module_t* module, dxil_shader_ops_t* ops, int end_strip) {
    const unsigned which = end_strip ? 1u : 0u;
    dxil_value_t arguments[2];
    if (ops->stream[which] == DXIL_NONE) {
        /* The operation and the stream */
        dxil_type_t parameters[2];
        parameters[0] = ops->type_i32;
        parameters[1] = ops->type_i8;
        ops->stream[which] =
            dxil_function(module, end_strip ? "dx.op.cutStream" : "dx.op.emitStream",
                          dxil_type_function(module, ops->type_void, parameters, 2), 0);
        dxil_function_attributes(module, ops->stream[which], DXIL_FUNCTION_NOUNWIND);
    }
    arguments[0] = dxil_const_int(module, ops->type_i32, DXIL_OP_EMIT_STREAM + which);
    arguments[1] = dxil_const_int(module, ops->type_i8, 0);
    return dxil_inst_call(module, ops->stream[which], arguments, 2);
}

dxil_value_t dxil_shader_attribute_at_vertex(dxil_module_t* module, dxil_shader_ops_t* ops,
                                             unsigned element, unsigned row, unsigned column,
                                             unsigned vertex) {
    dxil_value_t arguments[5];
    if (ops->attribute_at_vertex == DXIL_NONE) {
        /* The operation, the input, its row, its column, and which of the triangle's
         * vertices */
        dxil_type_t parameters[5];
        parameters[0] = ops->type_i32;
        parameters[1] = ops->type_i32;
        parameters[2] = ops->type_i32;
        parameters[3] = ops->type_i8;
        parameters[4] = ops->type_i8;
        ops->attribute_at_vertex = dxil_function(
            module, "dx.op.attributeAtVertex.f32",
            dxil_type_function(module, ops->type_float, parameters, 5), 0);
        dxil_function_attributes(module, ops->attribute_at_vertex,
                                 DXIL_FUNCTION_NOUNWIND | DXIL_FUNCTION_READNONE);
    }
    arguments[0] = dxil_const_int(module, ops->type_i32, DXIL_OP_ATTRIBUTE_AT_VERTEX);
    arguments[1] = dxil_const_int(module, ops->type_i32, element);
    arguments[2] = dxil_const_int(module, ops->type_i32, row);
    arguments[3] = dxil_const_int(module, ops->type_i8, column);
    arguments[4] = dxil_const_int(module, ops->type_i8, vertex);
    return dxil_inst_call(module, ops->attribute_at_vertex, arguments, 5);
}

void dxil_shader_store_output(dxil_module_t* module, dxil_shader_ops_t* ops, unsigned type,
                              unsigned element, unsigned row, unsigned column,
                              dxil_value_t value) {
    dxil_shader_store_output_at(module, ops, type, element,
                                dxil_const_int(module, ops->type_i32, row), column, value);
}

void dxil_shader_store_output_at(dxil_module_t* module, dxil_shader_ops_t* ops, unsigned type,
                                 unsigned element, dxil_value_t row, unsigned column,
                                 dxil_value_t value) {
    const unsigned is_float = type == DXIL_SIGNATURE_FLOAT32;
    dxil_value_t arguments[5];
    if (ops->store_output[is_float] == DXIL_NONE) {
        dxil_type_t parameters[5];
        parameters[0] = ops->type_i32;
        parameters[1] = ops->type_i32;
        parameters[2] = ops->type_i32;
        parameters[3] = ops->type_i8;
        parameters[4] = is_float ? ops->type_float : ops->type_i32;
        ops->store_output[is_float] = dxil_function(
            module, is_float ? "dx.op.storeOutput.f32" : "dx.op.storeOutput.i32",
            dxil_type_function(module, ops->type_void, parameters, 5), 0);
        dxil_function_attributes(module, ops->store_output[is_float], DXIL_FUNCTION_NOUNWIND);
    }
    arguments[0] = dxil_const_int(module, ops->type_i32, DXIL_OP_STORE_OUTPUT);
    arguments[1] = dxil_const_int(module, ops->type_i32, element);
    arguments[2] = row;
    arguments[3] = dxil_const_int(module, ops->type_i8, column);
    arguments[4] = value;
    dxil_inst_call(module, ops->store_output[is_float], arguments, 5);
}

static dxil_md_t shader_md_int(dxil_module_t* module, dxil_type_t type, uint32_t value) {
    return dxil_md_value(module, dxil_const_int(module, type, value));
}

/* One signature as metadata: a node of its elements, null if it has none. An element is its
 * id, name, component type, semantic, the semantic's indices (one a row), interpolation, rows,
 * columns, first row and first column, and then its properties. */
static dxil_md_t shader_signature(dxil_module_t* module, dxil_type_t type_i8,
                                  dxil_type_t type_i32,
                                  const dxil_signature_element_t* elements, unsigned count) {
    dxil_md_t list[DXIL_SIGNATURE_ELEMENTS_MAX];
    unsigned i;
    if (count == 0) {
        return 0;
    }
    for (i = 0; i < count; i++) {
        const dxil_signature_element_t* const element = &elements[i];
        dxil_md_t ops[11];
        dxil_md_t indices[32];
        uint32_t component;
        unsigned row;
        const uint32_t used =
            (uint32_t)(element->used & ((1u << element->columns) - 1u));
        switch (element->type) {
        case DXIL_SIGNATURE_UINT32:
            component = DXIL_COMPONENT_U32;
            break;
        case DXIL_SIGNATURE_SINT32:
            component = DXIL_COMPONENT_I32;
            break;
        default:
            component = DXIL_COMPONENT_F32;
            break;
        }
        for (row = 0; row <= element->more_rows && row < 32; row++) {
            indices[row] = shader_md_int(module, type_i32, element->index + row);
        }
        ops[0] = shader_md_int(module, type_i32, i);
        ops[1] = dxil_md_string(module, element->name, strlen(element->name));
        ops[2] = shader_md_int(module, type_i8, component);
        ops[3] = shader_md_int(module, type_i8, element->semantic);
        ops[4] = dxil_md_node(module, indices, row);
        ops[5] = shader_md_int(module, type_i8, element->interpolation);
        ops[6] = shader_md_int(module, type_i32, row);
        ops[7] = shader_md_int(module, type_i8, element->columns);
        /* An element in no register says so with -1 for both */
        ops[8] = shader_md_int(module, type_i32, element->no_register ? 0xffffffffu : element->row);
        ops[9] = shader_md_int(module, type_i8,
                               element->no_register ? 0xffu : element->first_column);
        /* Its one property, said only when it is not nothing: (3) the columns the shader
         * reads of an input or writes of an output, counted from the element's first */
        ops[10] = 0;
        if (used != 0) {
            dxil_md_t property[2];
            property[0] = shader_md_int(module, type_i32, 3);
            property[1] = shader_md_int(module, type_i32, used);
            ops[10] = dxil_md_node(module, property, 2);
        }
        list[i] = dxil_md_node(module, ops, 11);
    }
    return dxil_md_node(module, list, count);
}

dxil_value_t dxil_shader_sample(dxil_module_t* module, dxil_shader_ops_t* ops,
                                enum dxil_sample how, dxil_value_t texture,
                                dxil_value_t sampler, const dxil_value_t* coordinates,
                                const dxil_value_t* offsets, dxil_value_t extra) {
    static const char* const names[3] = {"dx.op.sample.f32", "dx.op.sampleBias.f32",
                                         "dx.op.sampleLevel.f32"};
    dxil_value_t arguments[12];
    unsigned count = 0;
    unsigned i;
    if (ops->sample[how] == DXIL_NONE) {
        /* The operation, the texture, the sampler, four coordinates, three offsets, then:
         * a least level (sample); a bias and a least level (bias); the level (level) */
        dxil_type_t parameters[12];
        unsigned n = 0;
        parameters[n++] = ops->type_i32;
        parameters[n++] = shader_handle_type(module, ops);
        parameters[n++] = shader_handle_type(module, ops);
        for (i = 0; i < 4; i++) {
            parameters[n++] = ops->type_float;
        }
        for (i = 0; i < 3; i++) {
            parameters[n++] = ops->type_i32;
        }
        parameters[n++] = ops->type_float;
        if (how == DXIL_SAMPLE_BIAS) {
            parameters[n++] = ops->type_float;
        }
        ops->sample[how] = dxil_function(
            module, names[how],
            dxil_type_function(module, shader_loaded_type(module, ops, 1), parameters, n), 0);
        dxil_function_attributes(module, ops->sample[how],
                                 DXIL_FUNCTION_NOUNWIND | DXIL_FUNCTION_READONLY);
    }
    arguments[count++] = dxil_const_int(module, ops->type_i32, DXIL_OP_SAMPLE + (unsigned)how);
    arguments[count++] = texture;
    arguments[count++] = sampler;
    for (i = 0; i < 4; i++) {
        arguments[count++] = coordinates[i] != DXIL_NONE
                                 ? coordinates[i]
                                 : dxil_const_undef(module, ops->type_float);
    }
    for (i = 0; i < 3; i++) {
        arguments[count++] =
            offsets[i] != DXIL_NONE ? offsets[i] : dxil_const_undef(module, ops->type_i32);
    }
    if (how != DXIL_SAMPLE) {
        arguments[count++] = extra;
    }
    if (how != DXIL_SAMPLE_LEVEL) {
        /* No least level */
        arguments[count++] = dxil_const_undef(module, ops->type_float);
    }
    return dxil_inst_call(module, ops->sample[how], arguments, count);
}

dxil_value_t dxil_shader_texture_load(dxil_module_t* module, dxil_shader_ops_t* ops,
                                      unsigned type, dxil_value_t texture,
                                      dxil_value_t level_or_sample,
                                      const dxil_value_t* coordinates) {
    const unsigned is_float = type == DXIL_SIGNATURE_FLOAT32;
    dxil_value_t arguments[9];
    unsigned i;
    if (ops->texture_load[is_float] == DXIL_NONE) {
        /* The operation, the texture, the level or sample, three coordinates, three
         * offsets */
        dxil_type_t parameters[9];
        parameters[0] = ops->type_i32;
        parameters[1] = shader_handle_type(module, ops);
        for (i = 2; i < 9; i++) {
            parameters[i] = ops->type_i32;
        }
        ops->texture_load[is_float] = dxil_function(
            module, is_float ? "dx.op.textureLoad.f32" : "dx.op.textureLoad.i32",
            dxil_type_function(module, shader_loaded_type(module, ops, is_float), parameters,
                               9),
            0);
        dxil_function_attributes(module, ops->texture_load[is_float],
                                 DXIL_FUNCTION_NOUNWIND | DXIL_FUNCTION_READONLY);
    }
    arguments[0] = dxil_const_int(module, ops->type_i32, DXIL_OP_TEXTURE_LOAD);
    arguments[1] = texture;
    arguments[2] = level_or_sample != DXIL_NONE ? level_or_sample
                                                : dxil_const_undef(module, ops->type_i32);
    for (i = 0; i < 3; i++) {
        arguments[3 + i] = coordinates[i] != DXIL_NONE
                               ? coordinates[i]
                               : dxil_const_undef(module, ops->type_i32);
        /* No offset */
        arguments[6 + i] = dxil_const_undef(module, ops->type_i32);
    }
    return dxil_inst_call(module, ops->texture_load[is_float], arguments, 9);
}

dxil_value_t dxil_shader_raw_buffer_store(dxil_module_t* module, dxil_shader_ops_t* ops,
                                          unsigned type, dxil_value_t handle,
                                          dxil_value_t offset, const dxil_value_t* values,
                                          unsigned mask) {
    const unsigned is_float = type == DXIL_SIGNATURE_FLOAT32;
    const dxil_type_t value_type = is_float ? ops->type_float : ops->type_i32;
    dxil_value_t arguments[10];
    unsigned i;
    if (ops->raw_buffer_store[is_float] == DXIL_NONE) {
        /* The operation, the buffer, the byte to start at, the place in an element (none),
         * four values, which of them, and how the bytes are aligned */
        dxil_type_t parameters[10];
        parameters[0] = ops->type_i32;
        parameters[1] = shader_handle_type(module, ops);
        parameters[2] = ops->type_i32;
        parameters[3] = ops->type_i32;
        for (i = 0; i < 4; i++) {
            parameters[4 + i] = value_type;
        }
        parameters[8] = ops->type_i8;
        parameters[9] = ops->type_i32;
        ops->raw_buffer_store[is_float] = dxil_function(
            module, is_float ? "dx.op.rawBufferStore.f32" : "dx.op.rawBufferStore.i32",
            dxil_type_function(module, ops->type_void, parameters, 10), 0);
        dxil_function_attributes(module, ops->raw_buffer_store[is_float],
                                 DXIL_FUNCTION_NOUNWIND);
    }
    arguments[0] = dxil_const_int(module, ops->type_i32, DXIL_OP_RAW_BUFFER_STORE);
    arguments[1] = handle;
    arguments[2] = offset;
    arguments[3] = dxil_const_undef(module, ops->type_i32);
    for (i = 0; i < 4; i++) {
        arguments[4 + i] =
            (mask & (1u << i)) ? values[i] : dxil_const_undef(module, value_type);
    }
    arguments[8] = dxil_const_int(module, ops->type_i8, mask & 0xfu);
    arguments[9] = dxil_const_int(module, ops->type_i32, 4);
    return dxil_inst_call(module, ops->raw_buffer_store[is_float], arguments, 10);
}

dxil_value_t dxil_shader_atomic(dxil_module_t* module, dxil_shader_ops_t* ops,
                                dxil_value_t handle, enum dxil_atomic operation,
                                const dxil_value_t* coordinates, dxil_value_t value) {
    dxil_value_t arguments[7];
    unsigned i;
    if (ops->atomic == DXIL_NONE) {
        /* The operation, the resource, what to do, three coordinates, the value */
        dxil_type_t parameters[7];
        parameters[0] = ops->type_i32;
        parameters[1] = shader_handle_type(module, ops);
        for (i = 2; i < 7; i++) {
            parameters[i] = ops->type_i32;
        }
        ops->atomic = dxil_function(module, "dx.op.atomicBinOp.i32",
                                    dxil_type_function(module, ops->type_i32, parameters, 7), 0);
        dxil_function_attributes(module, ops->atomic, DXIL_FUNCTION_NOUNWIND);
    }
    arguments[0] = dxil_const_int(module, ops->type_i32, DXIL_OP_ATOMIC);
    arguments[1] = handle;
    arguments[2] = dxil_const_int(module, ops->type_i32, (unsigned)operation);
    for (i = 0; i < 3; i++) {
        arguments[3 + i] = coordinates[i] != DXIL_NONE
                               ? coordinates[i]
                               : dxil_const_undef(module, ops->type_i32);
    }
    arguments[6] = value;
    return dxil_inst_call(module, ops->atomic, arguments, 7);
}

dxil_value_t dxil_shader_atomic_compare_exchange(dxil_module_t* module, dxil_shader_ops_t* ops,
                                                 dxil_value_t handle,
                                                 const dxil_value_t* coordinates,
                                                 dxil_value_t compare, dxil_value_t value) {
    dxil_value_t arguments[7];
    unsigned i;
    if (ops->atomic_compare_exchange == DXIL_NONE) {
        /* The operation, the resource, three coordinates, what to find, what to put */
        dxil_type_t parameters[7];
        parameters[0] = ops->type_i32;
        parameters[1] = shader_handle_type(module, ops);
        for (i = 2; i < 7; i++) {
            parameters[i] = ops->type_i32;
        }
        ops->atomic_compare_exchange =
            dxil_function(module, "dx.op.atomicCompareExchange.i32",
                          dxil_type_function(module, ops->type_i32, parameters, 7), 0);
        dxil_function_attributes(module, ops->atomic_compare_exchange, DXIL_FUNCTION_NOUNWIND);
    }
    arguments[0] = dxil_const_int(module, ops->type_i32, DXIL_OP_ATOMIC + 1u);
    arguments[1] = handle;
    for (i = 0; i < 3; i++) {
        arguments[2 + i] = coordinates[i] != DXIL_NONE
                               ? coordinates[i]
                               : dxil_const_undef(module, ops->type_i32);
    }
    arguments[5] = compare;
    arguments[6] = value;
    return dxil_inst_call(module, ops->atomic_compare_exchange, arguments, 7);
}

dxil_value_t dxil_shader_texture_store(dxil_module_t* module, dxil_shader_ops_t* ops,
                                       unsigned type, dxil_value_t texture,
                                       const dxil_value_t* coordinates,
                                       const dxil_value_t* values) {
    const unsigned is_float = type == DXIL_SIGNATURE_FLOAT32;
    const dxil_type_t value_type = is_float ? ops->type_float : ops->type_i32;
    dxil_value_t arguments[10];
    unsigned i;
    if (ops->texture_store[is_float] == DXIL_NONE) {
        /* The operation, the texture, three coordinates, four values, which of them are
         * written */
        dxil_type_t parameters[10];
        parameters[0] = ops->type_i32;
        parameters[1] = shader_handle_type(module, ops);
        for (i = 0; i < 3; i++) {
            parameters[2 + i] = ops->type_i32;
        }
        for (i = 0; i < 4; i++) {
            parameters[5 + i] = value_type;
        }
        parameters[9] = ops->type_i8;
        ops->texture_store[is_float] = dxil_function(
            module, is_float ? "dx.op.textureStore.f32" : "dx.op.textureStore.i32",
            dxil_type_function(module, ops->type_void, parameters, 10), 0);
        dxil_function_attributes(module, ops->texture_store[is_float],
                                 DXIL_FUNCTION_NOUNWIND);
    }
    arguments[0] = dxil_const_int(module, ops->type_i32, DXIL_OP_TEXTURE_STORE);
    arguments[1] = texture;
    for (i = 0; i < 3; i++) {
        arguments[2 + i] = coordinates[i] != DXIL_NONE
                               ? coordinates[i]
                               : dxil_const_undef(module, ops->type_i32);
    }
    for (i = 0; i < 4; i++) {
        arguments[5 + i] = values[i];
    }
    /* All four */
    arguments[9] = dxil_const_int(module, ops->type_i8, 15);
    return dxil_inst_call(module, ops->texture_store[is_float], arguments, 10);
}

/* The operands every sampling operation starts with: the operation, the texture, the
 * sampler, four coordinates. Gives how many. */
static unsigned shader_sample_start(dxil_module_t* module, dxil_shader_ops_t* ops,
                                    unsigned operation, dxil_value_t texture,
                                    dxil_value_t sampler, const dxil_value_t* coordinates,
                                    dxil_value_t* arguments) {
    unsigned i;
    arguments[0] = dxil_const_int(module, ops->type_i32, operation);
    arguments[1] = texture;
    arguments[2] = sampler;
    for (i = 0; i < 4; i++) {
        arguments[3 + i] = coordinates[i] != DXIL_NONE
                               ? coordinates[i]
                               : dxil_const_undef(module, ops->type_float);
    }
    return 7;
}

/* And their types */
static unsigned shader_sample_start_types(dxil_module_t* module, dxil_shader_ops_t* ops,
                                          dxil_type_t* parameters) {
    unsigned i;
    parameters[0] = ops->type_i32;
    parameters[1] = shader_handle_type(module, ops);
    parameters[2] = parameters[1];
    for (i = 0; i < 4; i++) {
        parameters[3 + i] = ops->type_float;
    }
    return 7;
}

dxil_value_t dxil_shader_sample_compare(dxil_module_t* module, dxil_shader_ops_t* ops,
                                        int level_zero, dxil_value_t texture,
                                        dxil_value_t sampler, const dxil_value_t* coordinates,
                                        const dxil_value_t* offsets, dxil_value_t reference) {
    const unsigned which = level_zero ? 1u : 0u;
    dxil_value_t arguments[12];
    unsigned count;
    unsigned i;
    if (ops->sample_compare[which] == DXIL_NONE) {
        /* Three offsets, the value to compare with, and at the filter's level a least
         * level */
        dxil_type_t parameters[12];
        unsigned n = shader_sample_start_types(module, ops, parameters);
        for (i = 0; i < 3; i++) {
            parameters[n++] = ops->type_i32;
        }
        parameters[n++] = ops->type_float;
        if (!level_zero) {
            parameters[n++] = ops->type_float;
        }
        ops->sample_compare[which] = dxil_function(
            module, level_zero ? "dx.op.sampleCmpLevelZero.f32" : "dx.op.sampleCmp.f32",
            dxil_type_function(module, shader_loaded_type(module, ops, 1), parameters, n), 0);
        dxil_function_attributes(module, ops->sample_compare[which],
                                 DXIL_FUNCTION_NOUNWIND | DXIL_FUNCTION_READONLY);
    }
    count = shader_sample_start(module, ops, DXIL_OP_SAMPLE_COMPARE + which, texture, sampler,
                                coordinates, arguments);
    for (i = 0; i < 3; i++) {
        arguments[count++] =
            offsets[i] != DXIL_NONE ? offsets[i] : dxil_const_undef(module, ops->type_i32);
    }
    arguments[count++] = reference;
    if (!level_zero) {
        arguments[count++] = dxil_const_undef(module, ops->type_float);
    }
    return dxil_inst_call(module, ops->sample_compare[which], arguments, count);
}

dxil_value_t dxil_shader_sample_gradient(dxil_module_t* module, dxil_shader_ops_t* ops,
                                         dxil_value_t texture, dxil_value_t sampler,
                                         const dxil_value_t* coordinates,
                                         const dxil_value_t* offsets, const dxil_value_t* ddx,
                                         const dxil_value_t* ddy, dxil_value_t least_level) {
    dxil_value_t arguments[17];
    unsigned count;
    unsigned i;
    if (ops->sample_gradient == DXIL_NONE) {
        /* Three offsets, the rates of change across and down, a least level */
        dxil_type_t parameters[17];
        unsigned n = shader_sample_start_types(module, ops, parameters);
        for (i = 0; i < 3; i++) {
            parameters[n++] = ops->type_i32;
        }
        for (i = 0; i < 7; i++) {
            parameters[n++] = ops->type_float;
        }
        ops->sample_gradient = dxil_function(
            module, "dx.op.sampleGrad.f32",
            dxil_type_function(module, shader_loaded_type(module, ops, 1), parameters, n), 0);
        dxil_function_attributes(module, ops->sample_gradient,
                                 DXIL_FUNCTION_NOUNWIND | DXIL_FUNCTION_READONLY);
    }
    count = shader_sample_start(module, ops, DXIL_OP_SAMPLE_GRADIENT, texture, sampler,
                                coordinates, arguments);
    for (i = 0; i < 3; i++) {
        arguments[count++] =
            offsets[i] != DXIL_NONE ? offsets[i] : dxil_const_undef(module, ops->type_i32);
    }
    for (i = 0; i < 3; i++) {
        arguments[count++] =
            ddx[i] != DXIL_NONE ? ddx[i] : dxil_const_undef(module, ops->type_float);
    }
    for (i = 0; i < 3; i++) {
        arguments[count++] =
            ddy[i] != DXIL_NONE ? ddy[i] : dxil_const_undef(module, ops->type_float);
    }
    arguments[count++] =
        least_level != DXIL_NONE ? least_level : dxil_const_undef(module, ops->type_float);
    return dxil_inst_call(module, ops->sample_gradient, arguments, count);
}

dxil_value_t dxil_shader_gather(dxil_module_t* module, dxil_shader_ops_t* ops, unsigned type,
                                dxil_value_t texture, dxil_value_t sampler,
                                const dxil_value_t* coordinates, const dxil_value_t* offsets,
                                unsigned channel, dxil_value_t reference) {
    const unsigned is_float = type == DXIL_SIGNATURE_FLOAT32;
    const int compare = reference != DXIL_NONE;
    dxil_value_t* const function = compare ? &ops->gather_compare : &ops->gather[is_float];
    dxil_value_t arguments[11];
    unsigned count;
    unsigned i;
    if (*function == DXIL_NONE) {
        /* Two offsets, the channel, and the value to compare with */
        dxil_type_t parameters[11];
        unsigned n = shader_sample_start_types(module, ops, parameters);
        parameters[n++] = ops->type_i32;
        parameters[n++] = ops->type_i32;
        parameters[n++] = ops->type_i32;
        if (compare) {
            parameters[n++] = ops->type_float;
        }
        *function = dxil_function(
            module,
            compare    ? "dx.op.textureGatherCmp.f32"
            : is_float ? "dx.op.textureGather.f32"
                       : "dx.op.textureGather.i32",
            dxil_type_function(module, shader_loaded_type(module, ops, compare || is_float),
                               parameters, n),
            0);
        dxil_function_attributes(module, *function,
                                 DXIL_FUNCTION_NOUNWIND | DXIL_FUNCTION_READONLY);
    }
    count = shader_sample_start(module, ops, DXIL_OP_GATHER + (compare ? 1u : 0u), texture,
                                sampler, coordinates, arguments);
    for (i = 0; i < 2; i++) {
        arguments[count++] =
            offsets[i] != DXIL_NONE ? offsets[i] : dxil_const_undef(module, ops->type_i32);
    }
    arguments[count++] = dxil_const_int(module, ops->type_i32, channel);
    if (compare) {
        arguments[count++] = reference;
    }
    return dxil_inst_call(module, *function, arguments, count);
}

dxil_value_t dxil_shader_dimensions(dxil_module_t* module, dxil_shader_ops_t* ops,
                                    dxil_value_t texture, dxil_value_t level) {
    dxil_value_t arguments[3];
    if (ops->dimensions == DXIL_NONE) {
        dxil_type_t members[4];
        dxil_type_t parameters[3];
        members[0] = ops->type_i32;
        members[1] = ops->type_i32;
        members[2] = ops->type_i32;
        members[3] = ops->type_i32;
        ops->type_dimensions = dxil_type_struct(module, "dx.types.Dimensions", members, 4);
        parameters[0] = ops->type_i32;
        parameters[1] = shader_handle_type(module, ops);
        parameters[2] = ops->type_i32;
        ops->dimensions =
            dxil_function(module, "dx.op.getDimensions",
                          dxil_type_function(module, ops->type_dimensions, parameters, 3), 0);
        dxil_function_attributes(module, ops->dimensions,
                                 DXIL_FUNCTION_NOUNWIND | DXIL_FUNCTION_READONLY);
    }
    arguments[0] = dxil_const_int(module, ops->type_i32, DXIL_OP_DIMENSIONS);
    arguments[1] = texture;
    arguments[2] = level;
    return dxil_inst_call(module, ops->dimensions, arguments, 3);
}

dxil_value_t dxil_shader_level_of_detail(dxil_module_t* module, dxil_shader_ops_t* ops,
                                         dxil_value_t texture, dxil_value_t sampler,
                                         const dxil_value_t* coordinates, int clamped) {
    dxil_value_t arguments[7];
    unsigned i;
    if (ops->level_of_detail == DXIL_NONE) {
        dxil_type_t parameters[7];
        parameters[0] = ops->type_i32;
        parameters[1] = shader_handle_type(module, ops);
        parameters[2] = parameters[1];
        parameters[3] = ops->type_float;
        parameters[4] = ops->type_float;
        parameters[5] = ops->type_float;
        parameters[6] = ops->type_i1;
        ops->level_of_detail =
            dxil_function(module, "dx.op.calculateLOD.f32",
                          dxil_type_function(module, ops->type_float, parameters, 7), 0);
        dxil_function_attributes(module, ops->level_of_detail,
                                 DXIL_FUNCTION_NOUNWIND | DXIL_FUNCTION_READONLY);
    }
    arguments[0] = dxil_const_int(module, ops->type_i32, DXIL_OP_LEVEL_OF_DETAIL);
    arguments[1] = texture;
    arguments[2] = sampler;
    for (i = 0; i < 3; i++) {
        arguments[3 + i] = coordinates[i] != DXIL_NONE
                               ? coordinates[i]
                               : dxil_const_undef(module, ops->type_float);
    }
    arguments[6] = dxil_const_int(module, ops->type_i1, clamped ? 1 : 0);
    return dxil_inst_call(module, ops->level_of_detail, arguments, 7);
}

/* How many registers of resources the shader writes */
static unsigned shader_written_count(const dxil_validation_t* shader) {
    unsigned count = 0;
    unsigned i;
    for (i = 0; i < shader->resource_count; i++) {
        const dxil_resource_binding_t* const resource = &shader->resources[i];
        if (resource->type >= DXIL_RESOURCE_UAV_TYPED && resource->upper >= resource->lower) {
            count += resource->upper - resource->lower + 1;
        }
    }
    return count;
}

unsigned dxil_shader_resource_class(const dxil_resource_binding_t* resource) {
    switch (resource->type) {
    case DXIL_RESOURCE_SAMPLER:
        return DXIL_RESOURCE_CLASS_SAMPLER;
    case DXIL_RESOURCE_CBV:
        return DXIL_RESOURCE_CLASS_CBV;
    case DXIL_RESOURCE_SRV_TYPED:
    case DXIL_RESOURCE_SRV_RAW:
    case DXIL_RESOURCE_SRV_STRUCTURED:
        return DXIL_RESOURCE_CLASS_SRV;
    default:
        return DXIL_RESOURCE_CLASS_UAV;
    }
}

unsigned dxil_shader_resource_range(const dxil_validation_t* shader, unsigned index) {
    const unsigned resource_class = dxil_shader_resource_class(&shader->resources[index]);
    unsigned range = 0;
    unsigned i;
    for (i = 0; i < index; i++) {
        range += dxil_shader_resource_class(&shader->resources[i]) == resource_class;
    }
    return range;
}

/* The type a texture is declared with: named for its kind and what it holds. Nothing reads
 * the name; one type a kind and content keeps a module's types apart. */
static dxil_type_t shader_texture_type(dxil_module_t* module, dxil_type_t* made,
                                       const dxil_resource_binding_t* resource,
                                       dxil_type_t type_i32, dxil_type_t type_float) {
    static const char* const kinds[10] = {
        "",          "Texture1D",      "Texture2D",      "Texture2DMS",      "Texture3D",
        "TextureCube", "Texture1DArray", "Texture2DArray", "Texture2DMSArray",
        "TextureCubeArray"};
    static const char* const contents[4] = {"", "<uint>", "<int>", "<float>"};
    static const char* const written_contents[4] = {"", "<vector<uint, 4> >",
                                                    "<vector<int, 4> >",
                                                    "<vector<float, 4> >"};
    const int written = resource->type == DXIL_RESOURCE_UAV_TYPED;
    const unsigned slot = (written ? 40u : 0u) + resource->kind * 4 + resource->component;
    if (made[slot] == DXIL_NONE) {
        char name[64];
        dxil_type_t member =
            resource->component == DXIL_SIGNATURE_FLOAT32 ? type_float : type_i32;
        strcpy(name, written ? "class.RW" : "class.");
        strcat(name, kinds[resource->kind]);
        if (written) {
            /* Four values a texel: the type is where a reader of the module learns that a
             * load from it is of more than one (the feature a device must have for it) */
            strcat(name, written_contents[resource->component]);
            member = dxil_type_vector(module, member, 4);
        } else {
            strcat(name, contents[resource->component]);
        }
        made[slot] = dxil_type_pointer(module, dxil_type_struct(module, name, &member, 1));
    }
    return made[slot];
}

/* The resources as metadata: the four classes' lists (shader resources, unordered access,
 * constant buffers, samplers), null where there is none of a class and null altogether where
 * there is no resource. A raw buffer to read is: its place in its class, a pointer of the
 * buffer's type that points nowhere (a shader made here has no globals), a name (none), its
 * space, its first register, how many registers, its shape, a sample count (none), and no
 * more. */
static dxil_md_t shader_resources(dxil_module_t* module, dxil_type_t type_i32,
                                  const dxil_validation_t* shader) {
    dxil_md_t list[DXIL_SHADER_RESOURCES_MAX];
    dxil_md_t classes[4];
    dxil_type_t textures[80];
    dxil_type_t buffer = DXIL_NONE;
    dxil_type_t written_buffer = DXIL_NONE;
    dxil_type_t sampler = DXIL_NONE;
    const dxil_type_t type_float = dxil_type_float(module, 32);
    unsigned resource_class;
    unsigned i;
    if (shader->resource_count == 0) {
        return 0;
    }
    for (i = 0; i < 80; i++) {
        textures[i] = DXIL_NONE;
    }
    for (resource_class = 0; resource_class < 4; resource_class++) {
        unsigned count = 0;
        for (i = 0; i < shader->resource_count; i++) {
            const dxil_resource_binding_t* const resource = &shader->resources[i];
            dxil_md_t ops[11];
            unsigned n = 0;
            if (dxil_shader_resource_class(resource) != resource_class) {
                continue;
            }
            /* Its place in its class, a pointer of its type that points nowhere (a shader
             * made here has no globals), a name (none), its space, its first register and
             * how many registers */
            ops[n++] = shader_md_int(module, type_i32, count);
            if (resource->type == DXIL_RESOURCE_SAMPLER) {
                if (sampler == DXIL_NONE) {
                    sampler = dxil_type_pointer(
                        module, dxil_type_struct(module, "struct.SamplerState", &type_i32, 1));
                }
                ops[n++] = dxil_md_value(module, dxil_const_undef(module, sampler));
            } else if (resource->type == DXIL_RESOURCE_SRV_RAW) {
                if (buffer == DXIL_NONE) {
                    buffer = dxil_type_pointer(
                        module,
                        dxil_type_struct(module, "struct.ByteAddressBuffer", &type_i32, 1));
                }
                ops[n++] = dxil_md_value(module, dxil_const_undef(module, buffer));
            } else if (resource->type == DXIL_RESOURCE_UAV_RAW) {
                if (written_buffer == DXIL_NONE) {
                    written_buffer = dxil_type_pointer(
                        module,
                        dxil_type_struct(module, "struct.RWByteAddressBuffer", &type_i32, 1));
                }
                ops[n++] = dxil_md_value(module, dxil_const_undef(module, written_buffer));
            } else {
                ops[n++] = dxil_md_value(
                    module, dxil_const_undef(module, shader_texture_type(module, textures,
                                                                         resource, type_i32,
                                                                         type_float)));
            }
            ops[n++] = dxil_md_string(module, "", 0);
            ops[n++] = shader_md_int(module, type_i32, resource->space);
            ops[n++] = shader_md_int(module, type_i32, resource->lower);
            ops[n++] = shader_md_int(module, type_i32, resource->upper - resource->lower + 1);
            if (resource->type == DXIL_RESOURCE_SAMPLER) {
                /* A sampler's kind (0: one that filters, 1: one that compares), and no
                 * more */
                ops[n++] = shader_md_int(module, type_i32, resource->component ? 1 : 0);
                ops[n++] = 0;
            } else {
                /* Its shape, a sample count (none), and for a texture what it holds: (0)
                 * the component's type */
                ops[n++] = shader_md_int(module, type_i32, resource->kind);
                if (resource->type == DXIL_RESOURCE_UAV_TYPED ||
                    resource->type == DXIL_RESOURCE_UAV_RAW) {
                    /* Of what is written, in the sample count's place: not coherent across
                     * the whole device, no counter, not ordered by the rasterizer */
                    const dxil_type_t type_i1 = dxil_type_int(module, 1);
                    ops[n++] = shader_md_int(module, type_i1, 0);
                    ops[n++] = shader_md_int(module, type_i1, 0);
                    ops[n++] = shader_md_int(module, type_i1, 0);
                } else {
                    ops[n++] = shader_md_int(module, type_i32, 0);
                }
                ops[n] = 0;
                if (resource->type == DXIL_RESOURCE_SRV_TYPED ||
                    resource->type == DXIL_RESOURCE_UAV_TYPED) {
                    dxil_md_t holds[2];
                    holds[0] = shader_md_int(module, type_i32, 0);
                    holds[1] = shader_md_int(
                        module, type_i32,
                        resource->component == DXIL_SIGNATURE_FLOAT32  ? DXIL_COMPONENT_F32
                        : resource->component == DXIL_SIGNATURE_SINT32 ? DXIL_COMPONENT_I32
                                                                       : DXIL_COMPONENT_U32);
                    ops[n] = dxil_md_node(module, holds, 2);
                }
                n++;
            }
            list[count++] = dxil_md_node(module, ops, n);
        }
        classes[resource_class] = count != 0 ? dxil_md_node(module, list, count) : 0;
    }
    return dxil_md_node(module, classes, 4);
}

/* Whether every one of @count words is nought */
static int shader_words_zero(const uint32_t* words, unsigned count) {
    while (count != 0 && words[count - 1] == 0) {
        count--;
    }
    return count == 0;
}

int dxil_shader_metadata(dxil_module_t* module, dxil_value_t entry, dxil_value_t patch_entry,
                         const dxil_validation_t* shader) {
    static const char models[6][3] = {"ps", "vs", "gs", "hs", "ds", "cs"};
    const dxil_type_t type_i8 = dxil_type_int(module, 8);
    const dxil_type_t type_i32 = dxil_type_int(module, 32);
    uint32_t state_of_one[2 + DXIL_DEPENDENCY_WORDS_MAX + 3];
    uint32_t* const state = shader->state_words ? shader->state_words : state_of_one;
    uint64_t flags = 0;
    int any_buffer = 0;
    unsigned input_components;
    unsigned output_components;
    unsigned words;
    unsigned i;
    dxil_md_t ops[5];
    dxil_md_t node;
    dxil_md_t empty;
    for (i = 0; i < shader->resource_count; i++) {
        const dxil_resource_binding_t* const resource = &shader->resources[i];
        const int raw = (resource->type == DXIL_RESOURCE_SRV_RAW ||
                         resource->type == DXIL_RESOURCE_UAV_RAW) &&
                        resource->kind == DXIL_RESOURCE_KIND_RAW_BUFFER;
        const int texture = (resource->type == DXIL_RESOURCE_SRV_TYPED ||
                             resource->type == DXIL_RESOURCE_UAV_TYPED) &&
                            resource->kind >= DXIL_RESOURCE_KIND_TEXTURE_1D &&
                            resource->kind <= DXIL_RESOURCE_KIND_TEXTURE_CUBE_ARRAY &&
                            resource->component >= DXIL_SIGNATURE_UINT32 &&
                            resource->component <= DXIL_SIGNATURE_FLOAT32;
        const int sampler = resource->type == DXIL_RESOURCE_SAMPLER &&
                            resource->kind == DXIL_RESOURCE_KIND_SAMPLER;
        if ((!raw && !texture && !sampler) || resource->upper < resource->lower) {
            return 0;
        }
        any_buffer |= raw;
    }
    if ((unsigned)shader->kind > DXIL_SHADER_COMPUTE ||
        shader->resource_count > DXIL_SHADER_RESOURCES_MAX ||
        shader->input_count > DXIL_SIGNATURE_ELEMENTS_MAX ||
        shader->output_count > DXIL_SIGNATURE_ELEMENTS_MAX ||
        shader->patch_count > DXIL_SIGNATURE_ELEMENTS_MAX ||
        ((shader->kind == DXIL_SHADER_HULL || shader->kind == DXIL_SHADER_DOMAIN) &&
         !shader->state_words) ||
        (shader->kind == DXIL_SHADER_HULL) != (patch_entry != DXIL_NONE)) {
        return 0;
    }

    /* DXIL 1.x, x the shader model's minor; and the validator whose rules the container's
     * parts are written to */
    ops[0] = shader_md_int(module, type_i32, 1);
    ops[1] = shader_md_int(module, type_i32, DXIL_SHADER_MODEL_MINOR);
    node = dxil_md_node(module, ops, 2);
    dxil_md_named(module, "dx.version", &node, 1);
    ops[1] = shader_md_int(module, type_i32, DXIL_SHADER_VALIDATOR_MINOR);
    node = dxil_md_node(module, ops, 2);
    dxil_md_named(module, "dx.valver", &node, 1);

    ops[0] = dxil_md_string(module, models[shader->kind], 2);
    ops[1] = shader_md_int(module, type_i32, DXIL_SHADER_MODEL_MAJOR);
    ops[2] = shader_md_int(module, type_i32, DXIL_SHADER_MODEL_MINOR);
    node = dxil_md_node(module, ops, 3);
    dxil_md_named(module, "dx.shaderModel", &node, 1);

    /* The functions' annotations (1), of which the entry point's say: it returns nothing and
     * takes nothing */
    empty = dxil_md_node(module, NULL, 0);
    ops[0] = shader_md_int(module, type_i32, 0);
    ops[1] = empty;
    ops[2] = empty;
    node = dxil_md_node(module, ops, 3);
    node = dxil_md_node(module, &node, 1);
    ops[0] = shader_md_int(module, type_i32, 1);
    ops[1] = dxil_md_value(module, entry);
    ops[2] = node;
    if (patch_entry != DXIL_NONE) {
        /* and so does the one for the whole patch */
        ops[3] = dxil_md_value(module, patch_entry);
        ops[4] = node;
    }
    node = dxil_md_node(module, ops, patch_entry != DXIL_NONE ? 5 : 3);
    dxil_md_named(module, "dx.typeAnnotations", &node, 1);

    /* The entry point: the function, its name, the signatures (inputs, outputs, a patch's
     * constants), the resources and the properties */
    ops[0] = shader_signature(module, type_i8, type_i32, shader->inputs, shader->input_count);
    ops[1] = shader_signature(module, type_i8, type_i32, shader->outputs, shader->output_count);
    ops[2] = shader_signature(module, type_i8, type_i32, shader->patches, shader->patch_count);
    node = dxil_md_node(module, ops, 3);
    ops[0] = dxil_md_value(module, entry);
    ops[1] = dxil_md_string(module, "main", 4);
    ops[2] = node;
    ops[3] = shader_resources(module, type_i32, shader);
    ops[4] = 0;
    if (shader->resource_count != 0) {
        /* The module names its resources too, the same list */
        dxil_md_named(module, "dx.resources", &ops[3], 1);
    }
    if (any_buffer) {
        flags |= DXIL_FLAG_RAW_AND_STRUCTURED_BUFFERS;
    }
    if (shader->features & DXIL_SHADER_FEATURE_BARYCENTRICS) {
        flags |= DXIL_FLAG_BARYCENTRICS;
    }
    if (shader->features & DXIL_SHADER_FEATURE_TYPED_UAV_LOAD) {
        flags |= DXIL_FLAG_TYPED_UAV_LOAD;
    }
    if (shader->features & DXIL_SHADER_FEATURE_WAVE_OPS) {
        flags |= DXIL_FLAG_WAVE_OPS;
    }
    if (shader->features & DXIL_SHADER_FEATURE_LAYER_FROM_VERTEX) {
        flags |= DXIL_FLAG_LAYER_FROM_VERTEX;
    }
    if (shader->features & DXIL_SHADER_FEATURE_STENCIL_REF) {
        flags |= DXIL_FLAG_STENCIL_REF;
    }
    if (shader->tested_before) {
        flags |= DXIL_FLAG_TESTED_BEFORE;
    }
    /* What the code computes with beyond 32 bits: read off the code itself */
    {
        const unsigned computes = dxil_module_computes(module);
        if (computes & DXIL_MODULE_COMPUTES_INT64) {
            flags |= DXIL_FLAG_INT64;
        }
        if (computes & DXIL_MODULE_COMPUTES_DOUBLE) {
            flags |= DXIL_FLAG_DOUBLES;
        }
        if (computes & DXIL_MODULE_COMPUTES_DOUBLE_EXTENSION) {
            flags |= DXIL_FLAG_DOUBLE_EXTENSIONS;
        }
    }
    if (shader_written_count(shader) > DXIL_SMALL_UAV_COUNT) {
        flags |= DXIL_FLAG_64_UAVS;
    }
    if (shader_written_count(shader) != 0 && shader->kind != DXIL_SHADER_PIXEL &&
        shader->kind != DXIL_SHADER_COMPUTE) {
        flags |= DXIL_FLAG_UAVS_AT_EVERY_STAGE;
    }
    {
        /* The properties: (0) the shader's flags, (1) a geometry shader's primitives,
         * (2) a domain shader's patch, (3) a hull shader's, (4) a compute shader's group size */
        dxil_md_t property[6];
        unsigned count = 0;
        if (flags != 0) {
            property[count++] = shader_md_int(module, type_i32, 0);
            property[count++] =
                dxil_md_value(module, dxil_const_int(module, dxil_type_int(module, 64), flags));
        }
        if (shader->kind == DXIL_SHADER_GEOMETRY) {
            /* What it is given, the most vertices, the streams written (the first), what
             * it gives, how many times it is run */
            dxil_md_t geometry[5];
            geometry[0] = shader_md_int(module, type_i32, shader->geometry_input);
            geometry[1] = shader_md_int(module, type_i32, shader->geometry_max_vertices);
            geometry[2] = shader_md_int(module, type_i32, 1);
            geometry[3] = shader_md_int(module, type_i32, shader->geometry_output);
            geometry[4] = shader_md_int(module, type_i32, shader->geometry_instances);
            property[count++] = shader_md_int(module, type_i32, 1);
            property[count++] = dxil_md_node(module, geometry, 5);
        }
        if (shader->kind == DXIL_SHADER_DOMAIN) {
            dxil_md_t patch[2];
            patch[0] = shader_md_int(module, type_i32, shader->tess_domain);
            patch[1] = shader_md_int(module, type_i32, shader->tess_points_in);
            property[count++] = shader_md_int(module, type_i32, 2);
            property[count++] = dxil_md_node(module, patch, 2);
        }
        if (shader->kind == DXIL_SHADER_HULL) {
            /* The function for the whole patch, the points given and given on, what is
             * divided, how and into what, and the most an edge is divided into: 64 */
            dxil_md_t patch[7];
            patch[0] = dxil_md_value(module, patch_entry);
            patch[1] = shader_md_int(module, type_i32, shader->tess_points_in);
            patch[2] = shader_md_int(module, type_i32, shader->tess_points_out);
            patch[3] = shader_md_int(module, type_i32, shader->tess_domain);
            patch[4] = shader_md_int(module, type_i32, shader->tess_partitioning);
            patch[5] = shader_md_int(module, type_i32, shader->tess_output);
            patch[6] = dxil_md_value(
                module, dxil_const_float(module, dxil_type_float(module, 32), 0x42800000u));
            property[count++] = shader_md_int(module, type_i32, 3);
            property[count++] = dxil_md_node(module, patch, 7);
        }
        if (shader->kind == DXIL_SHADER_COMPUTE) {
            dxil_md_t size[3];
            size[0] = shader_md_int(module, type_i32, shader->group_size[0]);
            size[1] = shader_md_int(module, type_i32, shader->group_size[1]);
            size[2] = shader_md_int(module, type_i32, shader->group_size[2]);
            property[count++] = shader_md_int(module, type_i32, 4);
            property[count++] = dxil_md_node(module, size, 3);
        }
        if (count != 0) {
            ops[4] = dxil_md_node(module, property, count);
        }
    }
    node = dxil_md_node(module, ops, 5);
    dxil_md_named(module, "dx.entryPoints", &node, 1);

    /* Which outputs depend on which inputs, as the validation part has it: the components
     * of each side, then the table. Left out when it is all zeros. */
    words = dxil_validation_dependencies(shader, state + 2, &input_components,
                                         &output_components);
    state[0] = input_components;
    state[1] = output_components;
    words += 2;
    if (shader->kind == DXIL_SHADER_HULL || shader->kind == DXIL_SHADER_DOMAIN) {
        /* The same of the patch's: a hull shader's outputs too, a domain shader's inputs */
        unsigned patch_components;
        const unsigned more =
            dxil_validation_patch_dependencies(shader, state + words + 1, &patch_components);
        state[words] = patch_components;
        words += 1 + more;
    }
    if (!shader_words_zero(state, words)) {
        if (shader->kind == DXIL_SHADER_GEOMETRY) {
            /* A geometry shader has four streams: the other three have no outputs */
            state[words] = 0;
            state[words + 1] = 0;
            state[words + 2] = 0;
            words += 3;
        }
        node = dxil_md_value(module, dxil_const_words(module, state, words));
        node = dxil_md_node(module, &node, 1);
        dxil_md_named(module, "dx.viewIdState", &node, 1);
    }
    return dxil_module_ok(module);
}

#define SHADER_PARTS 6u       /* a patch's signature only where there is one */
#define SHADER_PART_HEADER 8u /* a part's name and size, in front of its data */

size_t dxil_shader_write(void* out, size_t capacity, const dxil_validation_t* shader,
                         dxil_module_t* module) {
    uint8_t* const base = (uint8_t*)out;
    dxil_part_t parts[SHADER_PARTS];
    const unsigned part_count =
        shader->kind == DXIL_SHADER_HULL || shader->kind == DXIL_SHADER_DOMAIN ? SHADER_PARTS
                                                                               : SHADER_PARTS - 1;
    size_t at = DXIL_CONTAINER_HEADER_SIZE + part_count * 4;
    size_t size;
    unsigned i;
    parts[0].fourcc = DXIL_PART_FEATURES;
    parts[1].fourcc = DXIL_PART_INPUT_SIGNATURE;
    parts[2].fourcc = DXIL_PART_OUTPUT_SIGNATURE;
    parts[3].fourcc = DXIL_PART_VALIDATION;
    parts[part_count - 1].fourcc = DXIL_PART_DXIL;
    if (part_count == SHADER_PARTS) {
        parts[4].fourcc = DXIL_PART_PATCH_SIGNATURE;
    }
    /* Each part's data goes where the container has it: the container is then finished around
     * them */
    for (i = 0; i < part_count; i++) {
        uint8_t* data;
        size_t room;
        if (capacity < at + SHADER_PART_HEADER) {
            return 0;
        }
        data = base + at + SHADER_PART_HEADER;
        room = capacity - at - SHADER_PART_HEADER;
        switch (i == part_count - 1 ? SHADER_PARTS : i) {
        case 0:
            /* The optional features the shader needs of the device, 64 bits of them */
            size = 8;
            if (room >= size) {
                memset(data, 0, size);
                if (shader->features & DXIL_SHADER_FEATURE_BARYCENTRICS) {
                    data[2] = (uint8_t)(DXIL_FEATURE_BARYCENTRICS >> 16);
                }
                if (shader->features & DXIL_SHADER_FEATURE_TYPED_UAV_LOAD) {
                    data[1] |= (uint8_t)(DXIL_FEATURE_TYPED_UAV_LOAD >> 8);
                }
                if (shader->features & DXIL_SHADER_FEATURE_WAVE_OPS) {
                    data[1] |= (uint8_t)(DXIL_FEATURE_WAVE_OPS >> 8);
                }
                if (shader->features & DXIL_SHADER_FEATURE_LAYER_FROM_VERTEX) {
                    data[1] |= (uint8_t)(DXIL_FEATURE_LAYER_FROM_VERTEX >> 8);
                }
                if (shader->features & DXIL_SHADER_FEATURE_STENCIL_REF) {
                    data[1] |= (uint8_t)(DXIL_FEATURE_STENCIL_REF >> 8);
                }
                {
                    const unsigned computes = dxil_module_computes(module);
                    if (computes & DXIL_MODULE_COMPUTES_INT64) {
                        data[1] |= (uint8_t)(DXIL_FEATURE_INT64 >> 8);
                    }
                    if (computes & DXIL_MODULE_COMPUTES_DOUBLE) {
                        data[0] |= (uint8_t)DXIL_FEATURE_DOUBLES;
                    }
                    if (computes & DXIL_MODULE_COMPUTES_DOUBLE_EXTENSION) {
                        data[0] |= (uint8_t)DXIL_FEATURE_DOUBLE_EXTENSIONS;
                    }
                }
                if (shader_written_count(shader) > DXIL_SMALL_UAV_COUNT) {
                    data[0] |= (uint8_t)DXIL_FEATURE_64_UAVS;
                }
                if (shader_written_count(shader) != 0 && shader->kind != DXIL_SHADER_PIXEL &&
                    shader->kind != DXIL_SHADER_COMPUTE) {
                    data[0] |= (uint8_t)DXIL_FEATURE_UAVS_AT_EVERY_STAGE;
                }
            }
            break;
        case 1:
            size = dxil_signature_write(data, room, shader->inputs, shader->input_count, 0);
            break;
        case 2:
            size = dxil_signature_write(data, room, shader->outputs, shader->output_count, 1);
            break;
        case 3:
            size = dxil_validation_write(data, room, shader);
            break;
        case 4:
            size =
                dxil_patch_signature_write(data, room, shader->patches, shader->patch_count,
                                           shader->kind == DXIL_SHADER_HULL, shader->tess_domain);
            break;
        default:
            if (room < DXIL_PROGRAM_HEADER_SIZE) {
                return 0;
            }
            size = dxil_module_write(module, data + DXIL_PROGRAM_HEADER_SIZE,
                                     room - DXIL_PROGRAM_HEADER_SIZE);
            if (size == 0 || size > 0xffffffffu - DXIL_PROGRAM_HEADER_SIZE ||
                !dxil_program_header_write(data, shader->kind, DXIL_SHADER_MODEL_MAJOR,
                                           DXIL_SHADER_MODEL_MINOR, DXIL_SHADER_MODEL_MINOR,
                                           (uint32_t)size)) {
                return 0;
            }
            size += DXIL_PROGRAM_HEADER_SIZE;
            break;
        }
        if (size == 0 || size > room || (size & 3) != 0) {
            return 0;
        }
        parts[i].data = data;
        parts[i].size = (uint32_t)size;
        at += SHADER_PART_HEADER + size;
    }
    return dxil_container_write(out, capacity, parts, part_count);
}
