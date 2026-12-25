/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <string.h>

#include "shader_recompiler/backend/dxil/dxil_host.h"
#include "shader_recompiler/backend/dxil/dxil_shader.h"

/* Room for the largest of the shaders here */
static const dxil_limits_t host_limits = {16, 32, 8, 64, 96, 192, 8, 32, 160, 4, 512};

#define FLOAT_ZERO 0x00000000u
#define FLOAT_ONE 0x3f800000u
#define FLOAT_TWO 0x40000000u
#define FLOAT_THREE 0x40400000u
#define FLOAT_MINUS_ONE 0xbf800000u

size_t dxil_host_scratch_size(void) {
    return dxil_module_storage(&host_limits);
}

static dxil_signature_element_t host_element(const char* name, unsigned semantic, unsigned type,
                                             unsigned interpolation, unsigned row,
                                             unsigned columns) {
    dxil_signature_element_t element;
    memset(&element, 0, sizeof(element));
    element.name = name;
    element.semantic = (uint8_t)semantic;
    element.type = (uint8_t)type;
    element.interpolation = (uint8_t)interpolation;
    element.row = (uint8_t)row;
    element.columns = (uint8_t)columns;
    element.used = (uint8_t)((1u << columns) - 1);
    return element;
}

/* The vertex's number goes into x and y of the position and into both coordinates */
static const uint32_t host_fullscreen_dependencies[4] = {0x33u, 0, 0, 0};

size_t dxil_host_fullscreen_vertex(void* out, size_t capacity, void* scratch,
                                   size_t scratch_size) {
    dxil_module_t* const module = dxil_module_init(scratch, scratch_size, &host_limits);
    dxil_signature_element_t input;
    dxil_signature_element_t outputs[2];
    dxil_validation_t shader;
    dxil_shader_ops_t ops;
    dxil_value_t entry;
    dxil_value_t id;
    dxil_value_t second;
    dxil_value_t third;
    dxil_value_t zero;
    dxil_value_t one;
    dxil_value_t minus_one;
    if (!module) {
        return 0;
    }
    input = host_element("SV_VertexID", DXIL_SEMANTIC_VERTEX_ID, DXIL_SIGNATURE_UINT32,
                         DXIL_INTERPOLATION_UNDEFINED, 0, 1);
    outputs[0] = host_element("SV_Position", DXIL_SEMANTIC_POSITION, DXIL_SIGNATURE_FLOAT32,
                              DXIL_INTERPOLATION_LINEAR_NOPERSPECTIVE, 0, 4);
    /* All four, as the translator's pixel shaders read any: the last two nought and one */
    outputs[1] = host_element("TEXCOORD", DXIL_SEMANTIC_ARBITRARY, DXIL_SIGNATURE_FLOAT32,
                              DXIL_INTERPOLATION_LINEAR, 1, 4);
    memset(&shader, 0, sizeof(shader));
    shader.kind = DXIL_SHADER_VERTEX;
    shader.inputs = &input;
    shader.input_count = 1;
    shader.outputs = outputs;
    shader.output_count = 2;
    shader.dependencies = host_fullscreen_dependencies;

    dxil_shader_ops_init(&ops, module);
    entry = dxil_function(module, "main", dxil_type_function(module, ops.type_void, NULL, 0), 1);
    zero = dxil_const_float(module, ops.type_float, FLOAT_ZERO);
    one = dxil_const_float(module, ops.type_float, FLOAT_ONE);
    minus_one = dxil_const_float(module, ops.type_float, FLOAT_MINUS_ONE);

    dxil_body_begin(module, entry);
    id = dxil_shader_load_input(module, &ops, DXIL_SIGNATURE_UINT32, 0, 0, 0);
    second = dxil_inst_compare(module, DXIL_ICMP_EQ, id, dxil_const_int(module, ops.type_i32, 1));
    third = dxil_inst_compare(module, DXIL_ICMP_EQ, id, dxil_const_int(module, ops.type_i32, 2));
    /* The second vertex is the one off to the right, the third the one off the top */
    dxil_shader_store_output(
        module, &ops, DXIL_SIGNATURE_FLOAT32, 0, 0, 0,
        dxil_inst_select(module, second, dxil_const_float(module, ops.type_float, FLOAT_THREE),
                         minus_one));
    dxil_shader_store_output(
        module, &ops, DXIL_SIGNATURE_FLOAT32, 0, 0, 1,
        dxil_inst_select(module, third, dxil_const_float(module, ops.type_float, FLOAT_THREE),
                         minus_one));
    dxil_shader_store_output(module, &ops, DXIL_SIGNATURE_FLOAT32, 0, 0, 2, zero);
    dxil_shader_store_output(module, &ops, DXIL_SIGNATURE_FLOAT32, 0, 0, 3, one);
    dxil_shader_store_output(
        module, &ops, DXIL_SIGNATURE_FLOAT32, 1, 0, 0,
        dxil_inst_select(module, second, dxil_const_float(module, ops.type_float, FLOAT_TWO),
                         zero));
    dxil_shader_store_output(module, &ops, DXIL_SIGNATURE_FLOAT32, 1, 0, 1,
                             dxil_inst_select(module, third, minus_one, one));
    dxil_shader_store_output(module, &ops, DXIL_SIGNATURE_FLOAT32, 1, 0, 2, zero);
    dxil_shader_store_output(module, &ops, DXIL_SIGNATURE_FLOAT32, 1, 0, 3, one);
    dxil_inst_ret(module, DXIL_NONE);
    dxil_body_end(module);

    if (!dxil_shader_metadata(module, entry, DXIL_NONE, &shader)) {
        return 0;
    }
    return dxil_shader_write(out, capacity, &shader, module);
}

size_t dxil_host_colour_pixel(void* out, size_t capacity, void* scratch, size_t scratch_size,
                              const uint32_t* colour) {
    dxil_module_t* const module = dxil_module_init(scratch, scratch_size, &host_limits);
    dxil_signature_element_t output;
    dxil_validation_t shader;
    dxil_shader_ops_t ops;
    dxil_value_t entry;
    unsigned i;
    if (!module) {
        return 0;
    }
    output = host_element("SV_Target", DXIL_SEMANTIC_TARGET, DXIL_SIGNATURE_FLOAT32,
                          DXIL_INTERPOLATION_UNDEFINED, 0, 4);
    memset(&shader, 0, sizeof(shader));
    shader.kind = DXIL_SHADER_PIXEL;
    shader.outputs = &output;
    shader.output_count = 1;

    dxil_shader_ops_init(&ops, module);
    entry = dxil_function(module, "main", dxil_type_function(module, ops.type_void, NULL, 0), 1);
    dxil_body_begin(module, entry);
    for (i = 0; i < 4; i++) {
        dxil_shader_store_output(module, &ops, DXIL_SIGNATURE_FLOAT32, 0, 0, i,
                                 dxil_const_float(module, ops.type_float, colour[i]));
    }
    dxil_inst_ret(module, DXIL_NONE);
    dxil_body_end(module);

    if (!dxil_shader_metadata(module, entry, DXIL_NONE, &shader)) {
        return 0;
    }
    return dxil_shader_write(out, capacity, &shader, module);
}
