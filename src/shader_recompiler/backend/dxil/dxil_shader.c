/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <string.h>

#include "shader_recompiler/backend/dxil/dxil_shader.h"

/* The dx.op operations' numbers (DirectXShaderCompiler's DxilConstants.h) */
#define DXIL_OP_LOAD_INPUT 4u
#define DXIL_OP_STORE_OUTPUT 5u
#define DXIL_OP_CREATE_HANDLE 57u
#define DXIL_OP_RAW_BUFFER_LOAD 139u

/* A resource's shape as the metadata numbers it */
#define DXIL_SHAPE_RAW_BUFFER 11u

/* The shader's flags, in the entry point's properties (tag 0) */
#define DXIL_FLAG_RAW_AND_STRUCTURED_BUFFERS ((uint64_t)1 << 4)
#define DXIL_FLAG_BARYCENTRICS ((uint64_t)1 << 22)

/* The features a device has to have, in the container's feature part */
#define DXIL_FEATURE_BARYCENTRICS 0x20000u

#define DXIL_OP_ATTRIBUTE_AT_VERTEX 137u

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
        /* What a load gives: four values and a status */
        const dxil_type_t value = is_float ? ops->type_float : ops->type_i32;
        dxil_type_t members[5];
        dxil_type_t parameters[6];
        members[0] = value;
        members[1] = value;
        members[2] = value;
        members[3] = value;
        members[4] = ops->type_i32;
        ops->type_loaded[is_float] = dxil_type_struct(
            module, is_float ? "dx.types.ResRet.f32" : "dx.types.ResRet.i32", members, 5);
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
            dxil_type_function(module, ops->type_loaded[is_float], parameters, 6), 0);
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

dxil_value_t dxil_shader_load_input(dxil_module_t* module, dxil_shader_ops_t* ops, unsigned type,
                                    unsigned element, unsigned row, unsigned column) {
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
    arguments[2] = dxil_const_int(module, ops->type_i32, row);
    arguments[3] = dxil_const_int(module, ops->type_i8, column);
    arguments[4] = dxil_const_undef(module, ops->type_i32);
    return dxil_inst_call(module, ops->load_input[is_float], arguments, 5);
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
    arguments[2] = dxil_const_int(module, ops->type_i32, row);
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
        dxil_md_t index;
        uint32_t component;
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
        index = shader_md_int(module, type_i32, element->index);
        ops[0] = shader_md_int(module, type_i32, i);
        ops[1] = dxil_md_string(module, element->name, strlen(element->name));
        ops[2] = shader_md_int(module, type_i8, component);
        ops[3] = shader_md_int(module, type_i8, element->semantic);
        ops[4] = dxil_md_node(module, &index, 1);
        ops[5] = shader_md_int(module, type_i8, element->interpolation);
        ops[6] = shader_md_int(module, type_i32, 1);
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

/* The resources as metadata: the four classes' lists (shader resources, unordered access,
 * constant buffers, samplers), null where there is none of a class and null altogether where
 * there is no resource. A raw buffer to read is: its place in its class, a pointer of the
 * buffer's type that points nowhere (a shader made here has no globals), a name (none), its
 * space, its first register, how many registers, its shape, a sample count (none), and no
 * more. */
static dxil_md_t shader_resources(dxil_module_t* module, dxil_type_t type_i32,
                                  const dxil_validation_t* shader) {
    dxil_md_t list[64];
    dxil_md_t classes[4];
    dxil_type_t buffer;
    unsigned i;
    if (shader->resource_count == 0) {
        return 0;
    }
    buffer = dxil_type_pointer(
        module, dxil_type_struct(module, "struct.ByteAddressBuffer", &type_i32, 1));
    for (i = 0; i < shader->resource_count; i++) {
        const dxil_resource_binding_t* const resource = &shader->resources[i];
        dxil_md_t ops[9];
        ops[0] = shader_md_int(module, type_i32, i);
        ops[1] = dxil_md_value(module, dxil_const_undef(module, buffer));
        ops[2] = dxil_md_string(module, "", 0);
        ops[3] = shader_md_int(module, type_i32, resource->space);
        ops[4] = shader_md_int(module, type_i32, resource->lower);
        ops[5] = shader_md_int(module, type_i32, resource->upper - resource->lower + 1);
        ops[6] = shader_md_int(module, type_i32, DXIL_SHAPE_RAW_BUFFER);
        ops[7] = shader_md_int(module, type_i32, 0);
        ops[8] = 0;
        list[i] = dxil_md_node(module, ops, 9);
    }
    classes[0] = dxil_md_node(module, list, shader->resource_count);
    classes[1] = 0;
    classes[2] = 0;
    classes[3] = 0;
    return dxil_md_node(module, classes, 4);
}

int dxil_shader_metadata(dxil_module_t* module, dxil_value_t entry,
                         const dxil_validation_t* shader) {
    static const char models[6][3] = {"ps", "vs", "gs", "hs", "ds", "cs"};
    const dxil_type_t type_i8 = dxil_type_int(module, 8);
    const dxil_type_t type_i32 = dxil_type_int(module, 32);
    uint32_t state[2 + DXIL_DEPENDENCY_WORDS_MAX];
    uint64_t flags = 0;
    unsigned input_components;
    unsigned output_components;
    unsigned words;
    unsigned i;
    dxil_md_t ops[5];
    dxil_md_t node;
    dxil_md_t empty;
    for (i = 0; i < shader->resource_count; i++) {
        if (shader->resources[i].type != DXIL_RESOURCE_SRV_RAW ||
            shader->resources[i].kind != DXIL_RESOURCE_KIND_RAW_BUFFER ||
            shader->resources[i].upper < shader->resources[i].lower) {
            return 0;
        }
    }
    if ((unsigned)shader->kind > DXIL_SHADER_COMPUTE || shader->resource_count > 64 ||
        shader->input_count > DXIL_SIGNATURE_ELEMENTS_MAX ||
        shader->output_count > DXIL_SIGNATURE_ELEMENTS_MAX) {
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
    node = dxil_md_node(module, ops, 3);
    dxil_md_named(module, "dx.typeAnnotations", &node, 1);

    /* The entry point: the function, its name, the signatures (inputs, outputs, a patch's
     * constants), the resources and the properties */
    ops[0] = shader_signature(module, type_i8, type_i32, shader->inputs, shader->input_count);
    ops[1] = shader_signature(module, type_i8, type_i32, shader->outputs, shader->output_count);
    ops[2] = 0;
    node = dxil_md_node(module, ops, 3);
    ops[0] = dxil_md_value(module, entry);
    ops[1] = dxil_md_string(module, "main", 4);
    ops[2] = node;
    ops[3] = shader_resources(module, type_i32, shader);
    ops[4] = 0;
    if (shader->resource_count != 0) {
        /* The module names its resources too, the same list */
        dxil_md_named(module, "dx.resources", &ops[3], 1);
        flags |= DXIL_FLAG_RAW_AND_STRUCTURED_BUFFERS;
    }
    if (shader->features & DXIL_SHADER_FEATURE_BARYCENTRICS) {
        flags |= DXIL_FLAG_BARYCENTRICS;
    }
    if (flags != 0) {
        /* The properties: (0) the shader's flags */
        dxil_md_t property[2];
        property[0] = shader_md_int(module, type_i32, 0);
        property[1] =
            dxil_md_value(module, dxil_const_int(module, dxil_type_int(module, 64), flags));
        ops[4] = dxil_md_node(module, property, 2);
    }
    node = dxil_md_node(module, ops, 5);
    dxil_md_named(module, "dx.entryPoints", &node, 1);

    /* Which outputs depend on which inputs, as the validation part has it: the components
     * of each side, then the table. Left out when it is all zeros. */
    words = dxil_validation_dependencies(shader, state + 2, &input_components,
                                         &output_components);
    state[0] = input_components;
    state[1] = output_components;
    for (i = 0; i < words + 2 && state[i] == 0; i++) {
    }
    if (i < words + 2) {
        node = dxil_md_value(module, dxil_const_words(module, state, words + 2));
        node = dxil_md_node(module, &node, 1);
        dxil_md_named(module, "dx.viewIdState", &node, 1);
    }
    return dxil_module_ok(module);
}

#define SHADER_PARTS 5u
#define SHADER_PART_HEADER 8u /* a part's name and size, in front of its data */

size_t dxil_shader_write(void* out, size_t capacity, const dxil_validation_t* shader,
                         dxil_module_t* module) {
    uint8_t* const base = (uint8_t*)out;
    dxil_part_t parts[SHADER_PARTS];
    size_t at = DXIL_CONTAINER_HEADER_SIZE + SHADER_PARTS * 4;
    size_t size;
    unsigned i;
    parts[0].fourcc = DXIL_PART_FEATURES;
    parts[1].fourcc = DXIL_PART_INPUT_SIGNATURE;
    parts[2].fourcc = DXIL_PART_OUTPUT_SIGNATURE;
    parts[3].fourcc = DXIL_PART_VALIDATION;
    parts[4].fourcc = DXIL_PART_DXIL;
    /* Each part's data goes where the container has it: the container is then finished around
     * them */
    for (i = 0; i < SHADER_PARTS; i++) {
        uint8_t* data;
        size_t room;
        if (capacity < at + SHADER_PART_HEADER) {
            return 0;
        }
        data = base + at + SHADER_PART_HEADER;
        room = capacity - at - SHADER_PART_HEADER;
        switch (i) {
        case 0:
            /* The optional features the shader needs of the device, 64 bits of them */
            size = 8;
            if (room >= size) {
                memset(data, 0, size);
                if (shader->features & DXIL_SHADER_FEATURE_BARYCENTRICS) {
                    data[2] = (uint8_t)(DXIL_FEATURE_BARYCENTRICS >> 16);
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
    return dxil_container_write(out, capacity, parts, SHADER_PARTS);
}
