/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Reads and writes of what a shader is given and gives, and what it does before and after its
 * own code. */

#include <stdio.h>

#include "common/c_bridge.h"
#include "shader_recompiler/backend/spirv/spirv_writer.h"
#include "shader_recompiler/backend/spirv/spv_positions.h"
#include "shader_recompiler/frontend/translate/gcn_translate.h"
#include "shader_recompiler/ir/ir_names.h"

#define TYPE(name) (writer->type_ids[SPIRV_TYPE_##name])
#define TYPE_F32X3 (writer->type_ids[SPIRV_TYPE_F32X2 + 1])
#define TYPE_F32X4 (writer->type_ids[SPIRV_TYPE_F32X2 + 2])
#define TYPE_U32X3 (writer->type_ids[SPIRV_TYPE_U32X2 + 1])

/* PushData's members */
enum push_member { PUSH_X_OFFSET, PUSH_Y_OFFSET, PUSH_X_SCALE, PUSH_Y_SCALE };

static void refuse(const char* what, uint32_t attribute) {
    char text[IR_NAME_ROOM + 64];
    char name[IR_NAME_ROOM];

    sprintf(text, "%.40s %s", what, ir_attribute_name(attribute, name, sizeof(name)));
    c_unreachable(__FILE__, __LINE__, "spirv_write_attribute", text);
}

static uint32_t kind_of(uint32_t place) {
    return place == SPIRV_TYPE_U32   ? SPIRV_NUMBER_U32
           : place == SPIRV_TYPE_S32 ? SPIRV_NUMBER_S32
                                     : SPIRV_NUMBER_F32;
}

/* The variable of an input or output the shader has */
static uint32_t variable_of(const uint32_t* variables, uint32_t attribute, const char* what) {
    if (attribute >= IR_ATTRIBUTE_COUNT || !variables[attribute]) {
        refuse(what, attribute);
    }
    return variables[attribute];
}

static uint32_t load_float(spirv_writer_t* writer, uint32_t variable, uint32_t component) {
    return spirv_load_input(writer, SPIRV_NUMBER_F32, TYPE(F32), variable,
                            spirv_constant_u32(writer, component));
}

/* --- Read --- */

/* Component @component of what the stage before gives, of one of the primitive's vertices where
 * the shader has them apart */
static uint32_t get_parameter(spirv_writer_t* writer, uint32_t attribute, uint32_t component,
                              uint32_t vertex) {
    const spirv_shader_t* const shader = writer->shader;
    const uint32_t number = attribute - IR_ATTRIBUTE_PARAMETER_0;
    const uint32_t variable = variable_of(writer->inputs, attribute, "Read attribute");
    const uint32_t place = writer->input_places[number];
    spv_module_t* const spv = writer->spv;
    uint32_t value;

    if (writer->vertex_values[number][0]) {
        return spv_OpCompositeExtract1(spv, TYPE(F32), writer->vertex_values[number][vertex],
                                       component);
    }
    if (shader->shader_stage == GCN_STAGE_GEOMETRY ||
        (shader->shader_stage == GCN_STAGE_PIXEL &&
         shader->input_qualifiers[number][0] == GCN_QUALIFIER_PER_VERTEX)) {
        const uint32_t vertex_id = spirv_constant_u32(writer, vertex);
        const uint32_t component_id = spirv_constant_u32(writer, component);

        return spv_OpLoad(spv, TYPE(F32),
                          spv_OpAccessChain2(spv, writer->input_pointers[SPIRV_NUMBER_F32],
                                             variable, vertex_id, component_id));
    }
    value = spirv_load_input(writer, kind_of(place), writer->type_ids[place], variable,
                             spirv_constant_u32(writer, component));
    return place == SPIRV_TYPE_F32 ? value : spv_OpBitcast(spv, TYPE(F32), value);
}

/* How much of the second vertex and of the third there is in a pixel. The host has it of the
 * first too, before them, but for AMD's extension. */
static uint32_t get_weight(spirv_writer_t* writer, uint32_t attribute, uint32_t component) {
    spv_module_t* const spv = writer->spv;
    const int is_smooth = attribute >= IR_ATTRIBUTE_BARYCENTRIC_SMOOTH;
    const uint32_t weights = is_smooth ? writer->smooth_weights : writer->linear_weights;
    const uint32_t from = (attribute - IR_ATTRIBUTE_BARYCENTRIC_NO_PERSPECTIVE) % 3;
    uint32_t value;

    if (writer->inputs[attribute]) {
        return load_float(writer, writer->inputs[attribute], component);
    }
    if (!weights) {
        refuse("Read attribute", attribute);
    }
    if (from == 0) {
        return load_float(writer, weights, component + 1);
    }
    if (from == 1) {
        value = spv_OpInterpolateAtCentroid(spv, TYPE_F32X3, weights);
    } else {
        const uint32_t sample =
            spv_OpLoad(spv, TYPE(U32), writer->inputs[IR_ATTRIBUTE_SAMPLE_INDEX]);

        value = spv_OpInterpolateAtSample(spv, TYPE_F32X3, weights, sample);
    }
    return spv_OpCompositeExtract1(spv, TYPE(F32), value, component + 1);
}

/* I/W, J/W and 1/W: what the console's shader makes the weights of where it likes */
static uint32_t get_pull_model(spirv_writer_t* writer, uint32_t component) {
    const uint32_t amd = writer->inputs[IR_ATTRIBUTE_BARYCENTRIC_PULL_MODEL];
    uint32_t per_w;
    uint32_t weight;

    C_ASSERT(component < 3, "get_pull_model");
    if (amd) {
        return load_float(writer, amd, component);
    }
    if (!writer->smooth_weights) {
        refuse("Read attribute", IR_ATTRIBUTE_BARYCENTRIC_PULL_MODEL);
    }
    per_w = load_float(writer, writer->inputs[IR_ATTRIBUTE_PIXEL_PLACE], 3);
    if (component == 2) {
        return per_w;
    }
    weight = load_float(writer, writer->smooth_weights, component + 1);
    return spv_OpFMul(writer->spv, TYPE(F32), weight, per_w);
}

static uint32_t get_float(spirv_writer_t* writer, uint32_t attribute, uint32_t component,
                          uint32_t vertex) {
    if (attribute >= IR_ATTRIBUTE_PARAMETER_0 &&
        attribute < IR_ATTRIBUTE_PARAMETER_0 + SPIRV_INPUTS) {
        return get_parameter(writer, attribute, component, vertex);
    }
    if (attribute >= IR_ATTRIBUTE_BARYCENTRIC_NO_PERSPECTIVE &&
        attribute < IR_ATTRIBUTE_BARYCENTRIC_SMOOTH + 3) {
        return get_weight(writer, attribute, component);
    }
    switch (attribute) {
    case IR_ATTRIBUTE_POSITION_0: {
        const uint32_t vertices = variable_of(writer->inputs, attribute, "Read attribute");
        const uint32_t vertex_id = spirv_constant_u32(writer, vertex);
        const uint32_t component_id = spirv_constant_u32(writer, component);

        return spv_OpLoad(writer->spv, TYPE(F32),
                          spv_OpAccessChain3(writer->spv, writer->input_pointers[SPIRV_NUMBER_F32],
                                             vertices, vertex_id, writer->zero_u32_id,
                                             component_id));
    }
    case IR_ATTRIBUTE_PIXEL_PLACE:
        return spirv_unscaled_pixel(
            writer,
            load_float(writer, variable_of(writer->inputs, attribute, "Read attribute"), component),
            component);
    case IR_ATTRIBUTE_TESS_POINT_U:
    case IR_ATTRIBUTE_TESS_POINT_V:
        return load_float(writer,
                          variable_of(writer->inputs, IR_ATTRIBUTE_TESS_POINT_U, "Read attribute"),
                          attribute - IR_ATTRIBUTE_TESS_POINT_U);
    case IR_ATTRIBUTE_BARYCENTRIC_PULL_MODEL:
        return get_pull_model(writer, component);
    default:
        refuse("Read attribute", attribute);
        return 0;
    }
}

static uint32_t get_word(spirv_writer_t* writer, uint32_t attribute, uint32_t component) {
    spv_module_t* const spv = writer->spv;
    uint32_t variable;

    switch (attribute) {
    case IR_ATTRIBUTE_WORKGROUP_INDEX:
        return writer->group_index;
    case IR_ATTRIBUTE_PACKED_HULL_INVOCATION:
        /* The point's number is from bit 8 on. The patch's, below, is only to find its place in
         * memory by, which the host's shaders do not. A shader that runs once for all its points
         * is run for each here, and all of them are to do the same. */
        if (writer->shader->is_one_thread) {
            return writer->zero_u32_id;
        }
        variable =
            spv_OpLoad(spv, TYPE(U32),
                       variable_of(writer->inputs, IR_ATTRIBUTE_INVOCATION_ID, "Read attribute"));
        return spv_OpShiftLeftLogical(spv, TYPE(U32), variable, spirv_constant_u32(writer, 8));
    default:
        break;
    }
    variable = variable_of(writer->inputs, attribute, "Read attribute");
    switch (attribute) {
    case IR_ATTRIBUTE_WORKGROUP_ID:
    case IR_ATTRIBUTE_LOCAL_INVOCATION_ID:
        return spv_OpCompositeExtract1(spv, TYPE(U32), spv_OpLoad(spv, TYPE_U32X3, variable),
                                       component);
    case IR_ATTRIBUTE_SAMPLE_MASK:
    case IR_ATTRIBUTE_SUBGROUP_LT_MASK:
        return spirv_load_input(writer, SPIRV_NUMBER_U32, TYPE(U32), variable,
                                spirv_constant_u32(writer, component));
    default:
        return spv_OpLoad(spv, TYPE(U32), variable);
    }
}

/* --- Written --- */

static uint32_t output_at(spirv_writer_t* writer, uint32_t kind, uint32_t variable,
                          uint32_t component) {
    return spv_OpAccessChain1(writer->spv, writer->output_pointers[kind], variable,
                              spirv_constant_u32(writer, component));
}

static void set_attribute(spirv_writer_t* writer, uint32_t attribute, uint32_t value,
                          uint32_t component) {
    const spirv_shader_t* const shader = writer->shader;
    spv_module_t* const spv = writer->spv;
    uint32_t place = SPIRV_TYPE_F32;
    uint32_t pointer;

    if (attribute >= IR_ATTRIBUTE_PARAMETER_0 &&
        attribute < IR_ATTRIBUTE_PARAMETER_0 + SPIRV_INPUTS) {
        if (shader->hardware_stage == SPIRV_HARDWARE_LOCAL) {
            const uint32_t number =
                spirv_constant_u32(writer, attribute - IR_ATTRIBUTE_PARAMETER_0);
            const uint32_t component_id = spirv_constant_u32(writer, component);

            C_ASSERT(writer->output_array, "set_attribute");
            pointer = spv_OpAccessChain2(spv, writer->output_pointers[SPIRV_NUMBER_F32],
                                         writer->output_array, number, component_id);
        } else {
            pointer =
                output_at(writer, SPIRV_NUMBER_F32,
                          variable_of(writer->outputs, attribute, "Write attribute"), component);
        }
        spv_OpStore(spv, pointer, value);
        return;
    }
    if (attribute <= IR_ATTRIBUTE_RENDER_TARGET_7) {
        place = spirv_number_place(shader->target_formats[attribute]);
        if (component < 3 && shader->squared_targets >> attribute & 1) {
            /* The console scales both sides of a min or max blend by themselves */
            value = spv_OpFMul(spv, TYPE(F32), value, value);
        }
        pointer = output_at(writer, kind_of(place),
                            variable_of(writer->outputs, attribute, "Write attribute"), component);
    } else {
        switch (attribute) {
        case IR_ATTRIBUTE_CLIP_DISTANCE:
            if (component >= SPIRV_CLIP_DISTANCES &&
                spirv_hands_on_clip_distances(writer->host, shader->shader_stage,
                                              shader->hardware_stage, shader->stores)) {
                return;
            }
            break;
        case IR_ATTRIBUTE_POSITION_0:
        case IR_ATTRIBUTE_CULL_DISTANCE:
        case IR_ATTRIBUTE_POINT_SIZE:
        case IR_ATTRIBUTE_DEPTH:
            break;
        case IR_ATTRIBUTE_RENDER_TARGET_INDEX:
        case IR_ATTRIBUTE_VIEWPORT_INDEX:
        case IR_ATTRIBUTE_SAMPLE_MASK:
            place = SPIRV_TYPE_U32;
            break;
        case IR_ATTRIBUTE_STENCIL_REFERENCE:
            if (!writer->outputs[attribute]) {
                return; /* the host has no way to */
            }
            place = SPIRV_TYPE_S32;
            break;
        default:
            refuse("Write attribute", attribute);
            return;
        }
        pointer = variable_of(writer->outputs, attribute, "Write attribute");
        if (attribute == IR_ATTRIBUTE_POSITION_0 || attribute == IR_ATTRIBUTE_CLIP_DISTANCE ||
            attribute == IR_ATTRIBUTE_CULL_DISTANCE) {
            pointer = output_at(writer, SPIRV_NUMBER_F32, pointer, component);
        } else if (attribute == IR_ATTRIBUTE_SAMPLE_MASK) {
            pointer = output_at(writer, SPIRV_NUMBER_U32, pointer, 0);
        }
    }
    if (place != SPIRV_TYPE_F32) {
        value = spv_OpBitcast(spv, writer->type_ids[place], value);
    }
    spv_OpStore(spv, pointer, value);
}

/* --- Of a patch --- */

static uint32_t patch_component(spirv_writer_t* writer, uint32_t patch, uint32_t pointer_type) {
    const uint32_t number = (patch - IR_PATCH_COMPONENT_0) / 4;
    const uint32_t component = spirv_constant_u32(writer, (patch - IR_PATCH_COMPONENT_0) % 4);

    C_ASSERT(patch - IR_PATCH_COMPONENT_0 < IR_PATCH_COMPONENTS && writer->patches[number],
             "patch_component");
    return spv_OpAccessChain1(writer->spv, pointer_type, writer->patches[number], component);
}

static uint32_t patch_output(spirv_writer_t* writer, uint32_t patch) {
    const uint32_t is_inside = patch >= IR_PATCH_LEVEL_INSIDE;
    const uint32_t levels = is_inside ? writer->inner_levels : writer->outer_levels;

    if (patch >= IR_PATCH_COMPONENT_0) {
        return patch_component(writer, patch, writer->output_pointers[SPIRV_NUMBER_F32]);
    }
    C_ASSERT(levels, "patch_output");
    return output_at(writer, SPIRV_NUMBER_F32, levels,
                     is_inside ? patch - IR_PATCH_LEVEL_INSIDE : patch);
}

/* --- Before the shader's own code, and after it --- */

static void write_prologue(spirv_writer_t* writer) {
    const spirv_shader_t* const shader = writer->shader;
    spv_module_t* const spv = writer->spv;
    uint32_t i;
    uint32_t k;

    if (shader->shader_stage == GCN_STAGE_PIXEL &&
        writer->host->supports_amd_shader_explicit_vertex_parameter) {
        for (i = 0; i < shader->input_count; i++) {
            const uint32_t variable = writer->inputs[IR_ATTRIBUTE_PARAMETER_0 + i];

            if (variable && shader->input_qualifiers[i][0] == GCN_QUALIFIER_PER_VERTEX) {
                for (k = 0; k < 3; k++) {
                    writer->vertex_values[i][k] = spv_OpInterpolateAtVertexAMD(
                        spv, TYPE_F32X4, variable, spirv_constant_u32(writer, k));
                }
            }
        }
    }
    if (shader->loads[IR_ATTRIBUTE_WORKGROUP_INDEX]) {
        const uint32_t type = TYPE(U32);
        const uint32_t group =
            spv_OpLoad(spv, TYPE_U32X3, writer->inputs[IR_ATTRIBUTE_WORKGROUP_ID]);
        const uint32_t x = spv_OpCompositeExtract1(spv, type, group, 0);
        const uint32_t y = spv_OpCompositeExtract1(spv, type, group, 1);
        const uint32_t z = spv_OpCompositeExtract1(spv, type, group, 2);
        const uint32_t counts =
            spv_OpLoad(spv, TYPE_U32X3, writer->inputs[IR_ATTRIBUTE_WORKGROUP_INDEX]);
        const uint32_t across = spv_OpCompositeExtract1(spv, type, counts, 0);
        const uint32_t down = spv_OpCompositeExtract1(spv, type, counts, 1);
        /* (z * down + y) * across + x */
        uint32_t number = spv_OpIAdd(spv, type, spv_OpIMul(spv, type, z, down), y);

        number = spv_OpIAdd(spv, type, spv_OpIMul(spv, type, number, across), x);
        writer->group_index = spv_Name(spv, number, "workgroup_index");
    }
    spirv_write_buffer_offsets(writer);
}

/* The console's depth goes from -w to w, the host's from 0 */
static void narrow_depth(spirv_writer_t* writer) {
    spv_module_t* const spv = writer->spv;
    const uint32_t type = TYPE(F32);
    const uint32_t variable = writer->outputs[IR_ATTRIBUTE_POSITION_0];
    const uint32_t position = spv_OpLoad(spv, TYPE_F32X4, variable);
    const uint32_t z = spv_OpCompositeExtract1(spv, type, position, 2);
    const uint32_t w = spv_OpCompositeExtract1(spv, type, position, 3);
    const uint32_t sum = spv_OpFAdd(spv, type, z, w);
    const uint32_t depth = spv_OpFMul(spv, type, sum, spirv_constant_f32(writer, 0.5f));

    spv_OpStore(spv, variable, spv_OpCompositeInsert1(spv, TYPE_F32X4, depth, position, 2));
}

/* A place in the window made one in the host's viewport, which has its corner at 0 and is so
 * many pixels wide or high */
static uint32_t to_viewport(spirv_writer_t* writer, uint32_t number, uint32_t offset_member,
                            uint32_t scale_member, uint32_t most_pixels) {
    spv_module_t* const spv = writer->spv;
    const uint32_t type = TYPE(F32);
    const uint32_t pointer = spv_TypePointer(spv, SpvStorageClassPushConstant, type);
    const uint32_t half = most_pixels / 2 < 8192 ? most_pixels / 2 : 8192;
    const uint32_t offset_id = spirv_constant_u32(writer, offset_member);
    const uint32_t scale_id = spirv_constant_u32(writer, scale_member);
    const uint32_t offset =
        spv_OpLoad(spv, type, spv_OpAccessChain1(spv, pointer, writer->push_data, offset_id));
    const uint32_t scale =
        spv_OpLoad(spv, type, spv_OpAccessChain1(spv, pointer, writer->push_data, scale_id));

    number = spv_OpFAdd(spv, type, spv_OpFMul(spv, type, number, scale), offset);
    number = spv_OpFDiv(spv, type, number, spirv_constant_f32(writer, (float)half));
    return spv_OpFSub(spv, type, number, writer->one_f32_id);
}

static void place_in_viewport(spirv_writer_t* writer) {
    spv_module_t* const spv = writer->spv;
    const uint32_t variable = writer->outputs[IR_ATTRIBUTE_POSITION_0];
    const uint32_t position = spv_OpLoad(spv, TYPE_F32X4, variable);
    uint32_t parts[4];
    uint32_t i;

    C_ASSERT_MSG(!writer->shader->stores[IR_ATTRIBUTE_VIEWPORT_INDEX], "place_in_viewport",
                 "Multi-viewport with shader clip space conversion not yet implemented.");
    for (i = 0; i < 4; i++) {
        parts[i] = spv_OpCompositeExtract1(spv, TYPE(F32), position, i);
    }
    parts[0] = to_viewport(writer, parts[0], PUSH_X_OFFSET, PUSH_X_SCALE,
                           writer->host->max_viewport_width);
    parts[1] = to_viewport(writer, parts[1], PUSH_Y_OFFSET, PUSH_Y_SCALE,
                           writer->host->max_viewport_height);
    spv_OpStore(spv, variable, spv_OpCompositeConstruct(spv, TYPE_F32X4, parts, 4));
}

static void write_epilogue(spirv_writer_t* writer) {
    const spirv_shader_t* const shader = writer->shader;

    if (shader->has_wide_depth) {
        narrow_depth(writer);
    }
    if (shader->has_window_places) {
        place_in_viewport(writer);
    }
    /* Last: the position as the rasterizer gets it */
    if (shader->stores_positions) {
        spv_positions_store(writer->spv, writer->push_data, writer->positions_member,
                            writer->inputs[IR_ATTRIBUTE_VERTEX_ID],
                            writer->inputs[IR_ATTRIBUTE_INSTANCE_ID],
                            writer->outputs[IR_ATTRIBUTE_POSITION_0]);
    }
}

/* --- */

int spirv_write_attribute(spirv_writer_t* writer, ir_inst_t* inst) {
    spv_module_t* const spv = writer->spv;
    const uint32_t number = inst->num_args ? (uint32_t)inst->args[0].value_bits : 0;
    const uint32_t float_input = writer->input_pointers[SPIRV_NUMBER_F32];
    const uint32_t float_output = writer->output_pointers[SPIRV_NUMBER_F32];
    uint32_t x[3];
    uint32_t i;

    switch (inst->op) {
    case DXIL_IR_OP_Prologue:
        write_prologue(writer);
        return 1;
    case DXIL_IR_OP_Epilogue:
        write_epilogue(writer);
        return 1;
    case DXIL_IR_OP_GetAttribute:
        inst->definition = get_float(writer, number, (uint32_t)inst->args[1].value_bits,
                                     (uint32_t)inst->args[2].value_bits);
        return 1;
    case DXIL_IR_OP_GetAttributeU1:
        inst->definition =
            spv_OpLoad(spv, TYPE(U1), variable_of(writer->inputs, number, "Read attribute"));
        return 1;
    case DXIL_IR_OP_GetAttributeU32:
        inst->definition = get_word(writer, number, (uint32_t)inst->args[1].value_bits);
        return 1;
    case DXIL_IR_OP_SetAttribute:
        set_attribute(writer, number, spirv_operand(writer, inst, 1),
                      (uint32_t)inst->args[2].value_bits);
        return 1;
    case DXIL_IR_OP_GetPatch:
        inst->definition = spv_OpLoad(
            spv, TYPE(F32),
            patch_component(writer, number, writer->is_hull ? float_output : float_input));
        return 1;
    case DXIL_IR_OP_SetPatch:
        x[0] = spirv_operand(writer, inst, 1);
        spv_OpStore(spv, patch_output(writer, number), x[0]);
        return 1;
    case DXIL_IR_OP_GetTessGenericAttribute:
    case DXIL_IR_OP_ReadTcsGenericOuputAttribute:
    case DXIL_IR_OP_SetTcsGenericAttribute:
        break;
    default:
        return 0;
    }
    /* A parameter of a control point, which the shader works out */
    for (i = 0; i < 3; i++) {
        x[i] = spirv_operand(writer, inst, i);
    }
    if (inst->op == DXIL_IR_OP_SetTcsGenericAttribute) {
        /* Its own point's */
        const uint32_t point =
            spv_OpLoad(spv, TYPE(U32), writer->inputs[IR_ATTRIBUTE_INVOCATION_ID]);

        C_ASSERT(writer->output_array, "spirv_write_attribute");
        spv_OpStore(spv,
                    spv_OpAccessChain3(spv, float_output, writer->output_array, point, x[1], x[2]),
                    x[0]);
    } else {
        const int is_output = inst->op == DXIL_IR_OP_ReadTcsGenericOuputAttribute;
        const uint32_t variable = is_output ? writer->output_array : writer->input_array;

        C_ASSERT(variable, "spirv_write_attribute");
        inst->definition =
            spv_OpLoad(spv, TYPE(F32),
                       spv_OpAccessChain3(spv, is_output ? float_output : float_input, variable,
                                          x[0], x[1], x[2]));
    }
    return 1;
}
