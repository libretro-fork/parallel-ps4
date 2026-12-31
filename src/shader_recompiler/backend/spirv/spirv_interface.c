/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* What a shader is given and gives, as variables: by the hardware, by the stage before it, to
 * the one after it, and the push constants. */

#include <stdio.h>

#include "common/c_bridge.h"
#include "shader_recompiler/backend/spirv/spirv_scale.h"
#include "shader_recompiler/backend/spirv/spirv_writer.h"
#include "shader_recompiler/backend/spirv/spv_positions.h"
#include "shader_recompiler/frontend/translate/gcn_translate.h"
#include "shader_recompiler/ir/passes/resources.h"

#define TYPE(name) (writer->type_ids[SPIRV_TYPE_##name])
#define TYPE_F32X3 (writer->type_ids[SPIRV_TYPE_F32X2 + 1])
#define TYPE_F32X4 (writer->type_ids[SPIRV_TYPE_F32X2 + 2])

uint32_t spirv_name_number(spirv_writer_t* writer, uint32_t id, const char* name, uint32_t number) {
    if (writer->spv->names) {
        char text[64];

        sprintf(text, "%.40s%u", name, (unsigned)number);
        spv_Name(writer->spv, id, text);
    }
    return id;
}

uint32_t spirv_number_place(uint32_t number_format) {
    return number_format == IR_NUMBER_UINT   ? SPIRV_TYPE_U32
           : number_format == IR_NUMBER_SINT ? SPIRV_TYPE_S32
                                             : SPIRV_TYPE_F32;
}

int spirv_hands_on_clip_distances(const shader_profile_t* host, uint32_t shader_stage,
                                  uint32_t hardware_stage, const uint8_t* stores) {
    return host->needs_clip_distance_emulation && shader_stage == GCN_STAGE_VERTEX &&
           hardware_stage == SPIRV_HARDWARE_VERTEX && stores[IR_ATTRIBUTE_CLIP_DISTANCE] != 0;
}

uint32_t spirv_define_variable(spirv_writer_t* writer, uint32_t type, uint32_t storage,
                               uint32_t initializer) {
    spv_module_t* const spv = writer->spv;
    const uint32_t variable =
        spv_AddGlobalVariable(spv, spv_TypePointer(spv, storage, type), storage, initializer);

    C_ASSERT(writer->interface_count < SPIRV_INTERFACES_MAX, "spirv_define_variable");
    writer->interfaces[writer->interface_count++] = variable;
    return variable;
}

/* One the hardware fills or reads */
static uint32_t define_builtin(spirv_writer_t* writer, uint32_t type, uint32_t storage,
                               uint32_t builtin, uint32_t initializer) {
    const uint32_t variable = spirv_define_variable(writer, type, storage, initializer);

    spv_Decorate1(writer->spv, variable, SpvDecorationBuiltIn, builtin);
    return variable;
}

/* One that is of the stage before or after */
static uint32_t define_located(spirv_writer_t* writer, uint32_t type, uint32_t storage,
                               uint32_t location, uint32_t initializer) {
    const uint32_t variable = spirv_define_variable(writer, type, storage, initializer);

    spv_Decorate1(writer->spv, variable, SpvDecorationLocation, location);
    return variable;
}

static uint32_t array_of(spirv_writer_t* writer, uint32_t type, uint32_t count) {
    return spv_TypeArray(writer->spv, type, spirv_constant_u32(writer, count));
}

/* --- Given by the hardware --- */

#define BUILTIN_IS_FLAT 1 /* Vulkan wants whole numbers so in a pixel shader */
#define BUILTIN_ALWAYS 2  /* whether the shader reads it or not */
#define BUILTIN_IS_AMD 4  /* only where the host has AMD's extension */

typedef struct builtin_input {
    uint8_t shader_stage;
    uint8_t attribute;
    uint8_t place; /* SPIRV_TYPE_* */
    uint8_t rules;
    uint32_t builtin;
} builtin_input_t;

#define F32X2 SPIRV_TYPE_F32X2
#define F32X3 (SPIRV_TYPE_F32X2 + 1)
#define F32X4 (SPIRV_TYPE_F32X2 + 2)
#define U32X3 (SPIRV_TYPE_U32X2 + 1)
#define SMOOTH IR_ATTRIBUTE_BARYCENTRIC_SMOOTH
#define LINEAR IR_ATTRIBUTE_BARYCENTRIC_NO_PERSPECTIVE
#define PIXEL(attribute, place, rules, builtin)                                                    \
    {GCN_STAGE_PIXEL, attribute, place, rules, SpvBuiltIn##builtin}

static const builtin_input_t builtin_inputs[] = {
    {GCN_STAGE_VERTEX, IR_ATTRIBUTE_VERTEX_ID, SPIRV_TYPE_U32, BUILTIN_ALWAYS,
     SpvBuiltInVertexIndex},
    {GCN_STAGE_VERTEX, IR_ATTRIBUTE_INSTANCE_ID, SPIRV_TYPE_U32, BUILTIN_ALWAYS,
     SpvBuiltInInstanceIndex},
    {GCN_STAGE_VERTEX, IR_ATTRIBUTE_BASE_VERTEX, SPIRV_TYPE_U32, 0, SpvBuiltInBaseVertex},
    {GCN_STAGE_VERTEX, IR_ATTRIBUTE_BASE_INSTANCE, SPIRV_TYPE_U32, 0, SpvBuiltInBaseInstance},
    PIXEL(IR_ATTRIBUTE_PIXEL_PLACE, F32X4, 0, FragCoord),
    PIXEL(IR_ATTRIBUTE_IS_FRONT_FACE, SPIRV_TYPE_U1, 0, FrontFacing),
    PIXEL(IR_ATTRIBUTE_RENDER_TARGET_INDEX, SPIRV_TYPE_U32, BUILTIN_IS_FLAT, Layer),
    PIXEL(IR_ATTRIBUTE_SAMPLE_INDEX, SPIRV_TYPE_U32, BUILTIN_IS_FLAT, SampleId),
    PIXEL(IR_ATTRIBUTE_IS_HELPER, SPIRV_TYPE_U1, 0, HelperInvocation),
    PIXEL(IR_ATTRIBUTE_SAMPLE_MASK, SPIRV_TYPE_U32, 0, SampleMask),
    PIXEL(SMOOTH, F32X2, BUILTIN_IS_AMD, BaryCoordSmoothAMD),
    PIXEL(IR_ATTRIBUTE_BARYCENTRIC_PULL_MODEL, F32X3, BUILTIN_IS_AMD, BaryCoordPullModelAMD),
    PIXEL(SMOOTH + 1, F32X2, BUILTIN_IS_AMD, BaryCoordSmoothCentroidAMD),
    PIXEL(SMOOTH + 2, F32X2, BUILTIN_IS_AMD, BaryCoordSmoothSampleAMD),
    PIXEL(LINEAR, F32X2, BUILTIN_IS_AMD, BaryCoordNoPerspAMD),
    PIXEL(LINEAR + 1, F32X2, BUILTIN_IS_AMD, BaryCoordNoPerspCentroidAMD),
    PIXEL(LINEAR + 2, F32X2, BUILTIN_IS_AMD, BaryCoordNoPerspSampleAMD),
    {GCN_STAGE_COMPUTE, IR_ATTRIBUTE_WORKGROUP_ID, U32X3, 0, SpvBuiltInWorkgroupId},
    {GCN_STAGE_COMPUTE, IR_ATTRIBUTE_WORKGROUP_INDEX, U32X3, 0, SpvBuiltInNumWorkgroups},
    {GCN_STAGE_COMPUTE, IR_ATTRIBUTE_LOCAL_INVOCATION_ID, U32X3, 0, SpvBuiltInLocalInvocationId},
    {GCN_STAGE_COMPUTE, IR_ATTRIBUTE_LOCAL_INVOCATION_INDEX, SPIRV_TYPE_U32, 0,
     SpvBuiltInLocalInvocationIndex},
    {GCN_STAGE_GEOMETRY, IR_ATTRIBUTE_PRIMITIVE_ID, SPIRV_TYPE_U32, BUILTIN_ALWAYS,
     SpvBuiltInPrimitiveId},
    {GCN_STAGE_HULL, IR_ATTRIBUTE_INVOCATION_ID, SPIRV_TYPE_U32, BUILTIN_ALWAYS,
     SpvBuiltInInvocationId},
    {GCN_STAGE_HULL, IR_ATTRIBUTE_PATCH_VERTICES, SPIRV_TYPE_U32, BUILTIN_ALWAYS,
     SpvBuiltInPatchVertices},
    {GCN_STAGE_HULL, IR_ATTRIBUTE_PRIMITIVE_ID, SPIRV_TYPE_U32, BUILTIN_ALWAYS,
     SpvBuiltInPrimitiveId},
    {GCN_STAGE_DOMAIN, IR_ATTRIBUTE_TESS_POINT_U, F32X3, BUILTIN_ALWAYS, SpvBuiltInTessCoord},
    {GCN_STAGE_DOMAIN, IR_ATTRIBUTE_PRIMITIVE_ID, SPIRV_TYPE_U32, BUILTIN_ALWAYS,
     SpvBuiltInPrimitiveId},
};

/* Whether the shader is to have an input, for itself or to work out another from */
static int is_wanted(const spirv_writer_t* writer, uint32_t attribute) {
    const uint8_t* const loads = writer->shader->loads;
    const int has_amd_weights = writer->host->supports_amd_shader_explicit_vertex_parameter;

    switch (attribute) {
    case IR_ATTRIBUTE_PIXEL_PLACE:
        return loads[attribute] || (loads[IR_ATTRIBUTE_BARYCENTRIC_PULL_MODEL] && !has_amd_weights);
    case IR_ATTRIBUTE_SAMPLE_INDEX:
        return loads[attribute] ||
               (!has_amd_weights && writer->host->supports_fragment_shader_barycentric &&
                (loads[SMOOTH + 2] || loads[LINEAR + 2]));
    case IR_ATTRIBUTE_WORKGROUP_ID:
        return loads[attribute] || loads[IR_ATTRIBUTE_WORKGROUP_INDEX];
    default:
        return loads[attribute];
    }
}

static void define_given(spirv_writer_t* writer) {
    const spirv_shader_t* const shader = writer->shader;
    const uint8_t* const loads = shader->loads;
    spv_module_t* const spv = writer->spv;
    const int is_pixel = shader->shader_stage == GCN_STAGE_PIXEL;
    const int has_amd_weights = writer->host->supports_amd_shader_explicit_vertex_parameter;
    uint32_t i;

    if (shader->usage_bits & IR_USES_LANE_ID) {
        writer->lane_variable = define_builtin(writer, TYPE(U32), SpvStorageClassInput,
                                               SpvBuiltInSubgroupLocalInvocationId, 0);
        if (is_pixel) {
            spv_Decorate0(spv, writer->lane_variable, SpvDecorationFlat);
        }
    }
    if (loads[IR_ATTRIBUTE_SUBGROUP_LT_MASK]) {
        const uint32_t mask = define_builtin(writer, writer->type_ids[SPIRV_TYPE_U32X2 + 2],
                                             SpvStorageClassInput, SpvBuiltInSubgroupLtMask, 0);

        writer->inputs[IR_ATTRIBUTE_SUBGROUP_LT_MASK] = mask;
        if (is_pixel) {
            spv_Decorate0(spv, mask, SpvDecorationFlat);
        }
    }
    for (i = 0; i < sizeof(builtin_inputs) / sizeof(builtin_inputs[0]); i++) {
        const builtin_input_t* const input = &builtin_inputs[i];
        uint32_t type = writer->type_ids[input->place];
        uint32_t variable;

        if (input->shader_stage != shader->shader_stage ||
            (input->rules & BUILTIN_IS_AMD && !has_amd_weights) ||
            !(input->rules & BUILTIN_ALWAYS || is_wanted(writer, input->attribute))) {
            continue;
        }
        if (input->attribute == IR_ATTRIBUTE_SAMPLE_MASK) {
            type = array_of(writer, type, 1);
        }
        variable = define_builtin(writer, type, SpvStorageClassInput, input->builtin, 0);
        if (input->rules & BUILTIN_IS_FLAT) {
            spv_Decorate0(spv, variable, SpvDecorationFlat);
        }
        writer->inputs[input->attribute] = variable;
    }
    if (!is_pixel || has_amd_weights || !writer->host->supports_fragment_shader_barycentric) {
        return;
    }
    /* One variable has them for the pixel, its centroid and its samples */
    if (loads[SMOOTH] || loads[SMOOTH + 1] || loads[SMOOTH + 2] ||
        loads[IR_ATTRIBUTE_BARYCENTRIC_PULL_MODEL]) {
        writer->smooth_weights =
            define_builtin(writer, TYPE_F32X3, SpvStorageClassInput, SpvBuiltInBaryCoordKHR, 0);
    }
    if (loads[LINEAR] || loads[LINEAR + 1] || loads[LINEAR + 2]) {
        writer->linear_weights = define_builtin(writer, TYPE_F32X3, SpvStorageClassInput,
                                                SpvBuiltInBaryCoordNoPerspKHR, 0);
    }
}

/* --- Of the stage before --- */

static void define_vertex_inputs(spirv_writer_t* writer) {
    const spirv_shader_t* const shader = writer->shader;
    uint32_t i;

    for (i = 0; i < shader->input_count; i++) {
        const uint32_t place = spirv_number_place(shader->input_formats[i]);
        const uint32_t variable =
            define_located(writer, spirv_vector_type(writer, place, 4), SpvStorageClassInput, i, 0);

        writer->inputs[IR_ATTRIBUTE_PARAMETER_0 + i] = spirv_name_number(
            writer, variable, shader->is_input_by_instance[i] ? "vs_instance_attr" : "vs_in_attr",
            i);
        writer->input_places[i] = (uint8_t)place;
    }
}

static void define_pixel_inputs(spirv_writer_t* writer) {
    const spirv_shader_t* const shader = writer->shader;
    spv_module_t* const spv = writer->spv;
    const int has_amd_weights = writer->host->supports_amd_shader_explicit_vertex_parameter;
    const uint32_t first_location = shader->reads_clip_distances ? 1 : 0;
    const uint32_t count = shader->input_count - first_location;
    uint32_t i;

    for (i = 0; i < count; i++) {
        const uint32_t primary = shader->input_qualifiers[i][0];
        const uint32_t auxiliary = shader->input_qualifiers[i][1];
        const uint32_t location = (shader->inputs[i] & 0x1Fu) + first_location;
        uint32_t type = TYPE_F32X4;
        uint32_t variable;

        if ((shader->inputs[i] & (GCN_INPUT_IS_DEFAULT | GCN_INPUT_IS_FLAT)) ==
            GCN_INPUT_IS_DEFAULT) {
            continue;
        }
        if (primary == GCN_QUALIFIER_PER_VERTEX && !has_amd_weights) {
            type = array_of(writer, type, 3);
        }
        variable = define_located(writer, type, SpvStorageClassInput, location, 0);
        spirv_name_number(writer, variable, "fs_in_attr", i);
        if (primary != GCN_QUALIFIER_SMOOTH) {
            spv_Decorate0(spv, variable,
                          primary == GCN_QUALIFIER_FLAT         ? SpvDecorationFlat
                          : primary != GCN_QUALIFIER_PER_VERTEX ? SpvDecorationNoPerspective
                          : has_amd_weights                     ? SpvDecorationExplicitInterpAMD
                                                                : SpvDecorationPerVertexKHR);
        }
        if (auxiliary != GCN_QUALIFIER_NONE) {
            spv_Decorate0(spv, variable,
                          auxiliary == GCN_QUALIFIER_CENTROID ? SpvDecorationCentroid
                                                              : SpvDecorationSample);
        }
        writer->inputs[IR_ATTRIBUTE_PARAMETER_0 + i] = variable;
    }
    if (shader->reads_clip_distances) {
        writer->inputs[IR_ATTRIBUTE_PARAMETER_0 + count] = spv_Name(
            spv, define_located(writer, TYPE_F32X4, SpvStorageClassInput, 0, 0), "clip_distances");
    }
}

/* How many vertices the primitives of a type have: liverpool_primitive_type (liverpool_values.h) */
static uint32_t vertices_of(uint32_t primitive_type) {
    static const uint8_t counts[18] = {0, 1, 2, 2, 3, 0, 3, 0, 0, 0, 4, 4, 6, 6, 0, 0, 0, 3};
    const uint32_t count = primitive_type < 18 ? counts[primitive_type] : 0;

    C_ASSERT_MSG(count, "vertices_of", "A geometry shader of primitives the host has none of");
    return count;
}

static void define_geometry_inputs(spirv_writer_t* writer) {
    static const uint8_t builtins[3] = {SpvBuiltInPosition, SpvBuiltInPointSize,
                                        SpvBuiltInClipDistance};
    static const char* const names[3] = {"gl_Position", "gl_PointSize", "gl_ClipDistance"};
    const spirv_shader_t* const shader = writer->shader;
    spv_module_t* const spv = writer->spv;
    const uint32_t vertex_count = vertices_of(shader->input_primitive);
    uint32_t members[3];
    uint32_t vertex;
    uint32_t i;

    members[0] = TYPE_F32X4;
    members[1] = TYPE(F32);
    members[2] = array_of(writer, TYPE(F32), 1);
    vertex = spv_Name(spv, spv_TypeStruct(spv, members, 3), "gl_PerVertex");
    for (i = 0; i < 3; i++) {
        spv_MemberName(spv, vertex, i, names[i]);
        spv_MemberDecorate1(spv, vertex, i, SpvDecorationBuiltIn, builtins[i]);
    }
    spv_Decorate0(spv, vertex, SpvDecorationBlock);
    writer->inputs[IR_ATTRIBUTE_POSITION_0] =
        spv_Name(spv,
                 spirv_define_variable(writer, array_of(writer, vertex, vertex_count),
                                       SpvStorageClassInput, 0),
                 "gl_in");
    for (i = 0; i < shader->vertex_inputs; i++) {
        writer->inputs[IR_ATTRIBUTE_PARAMETER_0 + i] =
            spirv_name_number(writer,
                              define_located(writer, array_of(writer, TYPE_F32X4, vertex_count),
                                             SpvStorageClassInput, i, 0),
                              "gs_in_attr", i);
    }
}

/* All parameters of all control points in one */
static uint32_t define_point_array(spirv_writer_t* writer, uint32_t storage, uint32_t per_point,
                                   uint32_t points, const char* name) {
    const uint32_t point = array_of(writer, TYPE_F32X4, per_point);

    return spv_Name(writer->spv,
                    define_located(writer, array_of(writer, point, points), storage, 0, 0), name);
}

static void define_patches(spirv_writer_t* writer, uint32_t storage, uint32_t first_location,
                           const char* name) {
    uint32_t i;

    for (i = 0; i < SPIRV_PATCHES; i++) {
        if (writer->shader->patches_used >> i & 1) {
            writer->patches[i] = spirv_name_number(
                writer, define_located(writer, TYPE_F32X4, storage, first_location + i, 0), name,
                i);
            spv_Decorate0(writer->spv, writer->patches[i], SpvDecorationPatch);
        }
    }
}

/* How many points a patch comes with is not known here: as many as any host has */
#define INPUT_POINTS 32u

static void define_inputs(spirv_writer_t* writer) {
    const spirv_shader_t* const shader = writer->shader;

    define_given(writer);
    switch (shader->shader_stage) {
    case GCN_STAGE_VERTEX:
        define_vertex_inputs(writer);
        break;
    case GCN_STAGE_PIXEL:
        define_pixel_inputs(writer);
        break;
    case GCN_STAGE_GEOMETRY:
        define_geometry_inputs(writer);
        break;
    case GCN_STAGE_HULL:
    case GCN_STAGE_DOMAIN:
        if (shader->vertex_inputs) {
            writer->input_array = define_point_array(
                writer, SpvStorageClassInput, shader->vertex_inputs, INPUT_POINTS, "in_attrs");
        }
        if (shader->shader_stage == GCN_STAGE_DOMAIN) {
            define_patches(writer, SpvStorageClassInput, shader->vertex_inputs, "patch_in");
        }
        break;
    default:
        break;
    }
}

/* --- To the stage after --- */

static uint32_t zeroes(spirv_writer_t* writer, uint32_t type, uint32_t count) {
    uint32_t zero[8];
    uint32_t i;

    for (i = 0; i < count; i++) {
        zero[i] = writer->zero_f32_id;
    }
    return spv_ConstantComposite(writer->spv, type, zero, count);
}

/* What the hardware takes of a vertex. Distances the shader does not write are 0: inside. */
static void define_vertex_outputs(spirv_writer_t* writer, int hands_on_distances) {
    static const uint8_t distances[2][2] = {{IR_ATTRIBUTE_CLIP_DISTANCE, SpvBuiltInClipDistance},
                                            {IR_ATTRIBUTE_CULL_DISTANCE, SpvBuiltInCullDistance}};
    static const uint8_t numbers[3][2] = {{IR_ATTRIBUTE_POINT_SIZE, SpvBuiltInPointSize},
                                          {IR_ATTRIBUTE_RENDER_TARGET_INDEX, SpvBuiltInLayer},
                                          {IR_ATTRIBUTE_VIEWPORT_INDEX, SpvBuiltInViewportIndex}};
    const uint8_t* const stores = writer->shader->stores;
    uint32_t* const outputs = writer->outputs;
    uint32_t i;

    outputs[IR_ATTRIBUTE_POSITION_0] =
        define_builtin(writer, TYPE_F32X4, SpvStorageClassOutput, SpvBuiltInPosition, 0);
    for (i = hands_on_distances ? 1 : 0; i < 2; i++) {
        if (stores[distances[i][0]]) {
            const uint32_t type = array_of(writer, TYPE(F32), 8);

            outputs[distances[i][0]] = define_builtin(writer, type, SpvStorageClassOutput,
                                                      distances[i][1], zeroes(writer, type, 8));
        }
    }
    for (i = 0; i < 3; i++) {
        if (stores[numbers[i][0]]) {
            outputs[numbers[i][0]] = define_builtin(writer, i ? TYPE(U32) : TYPE(F32),
                                                    SpvStorageClassOutput, numbers[i][1], 0);
        }
    }
}

static void define_parameter_output(spirv_writer_t* writer, uint32_t number, uint32_t location) {
    writer->outputs[IR_ATTRIBUTE_PARAMETER_0 + number] = spirv_name_number(
        writer, define_located(writer, TYPE_F32X4, SpvStorageClassOutput, location, 0), "out_attr",
        number);
}

/* Those the shader writes, at their numbers */
static void define_parameter_outputs(spirv_writer_t* writer, uint32_t first_location) {
    uint32_t i;

    for (i = 0; i < SPIRV_INPUTS; i++) {
        if (writer->shader->stores[IR_ATTRIBUTE_PARAMETER_0 + i]) {
            define_parameter_output(writer, i, first_location + i);
        }
    }
}

static void define_levels(spirv_writer_t* writer, uint32_t* variable, uint32_t count,
                          uint32_t builtin) {
    *variable = define_builtin(writer, array_of(writer, TYPE(F32), count), SpvStorageClassOutput,
                               builtin, 0);
    spv_Decorate0(writer->spv, *variable, SpvDecorationPatch);
}

static void define_pixel_outputs(spirv_writer_t* writer) {
    const spirv_shader_t* const shader = writer->shader;
    const uint8_t* const stores = shader->stores;
    uint32_t count = 0;
    uint32_t i;

    if (stores[IR_ATTRIBUTE_DEPTH] & 1) {
        writer->outputs[IR_ATTRIBUTE_DEPTH] =
            define_builtin(writer, TYPE(F32), SpvStorageClassOutput, SpvBuiltInFragDepth, 0);
    }
    if (stores[IR_ATTRIBUTE_SAMPLE_MASK] & 1) {
        writer->outputs[IR_ATTRIBUTE_SAMPLE_MASK] = define_builtin(
            writer, array_of(writer, TYPE(U32), 1), SpvStorageClassOutput, SpvBuiltInSampleMask, 0);
    }
    if (stores[IR_ATTRIBUTE_STENCIL_REFERENCE] & 1 &&
        writer->host->supports_shader_stencil_export) {
        writer->outputs[IR_ATTRIBUTE_STENCIL_REFERENCE] = define_builtin(
            writer, TYPE(S32), SpvStorageClassOutput, SpvBuiltInFragStencilRefEXT, 0);
    }
    for (i = 0; i < SPIRV_TARGETS; i++) {
        uint32_t type;
        uint32_t variable;

        if (!stores[IR_ATTRIBUTE_RENDER_TARGET_0 + i]) {
            continue;
        }
        type = spirv_vector_type(writer, spirv_number_place(shader->target_formats[i]), 4);
        variable =
            define_located(writer, type, SpvStorageClassOutput, shader->has_dual_source ? 0 : i, 0);
        if (shader->has_dual_source) {
            spv_Decorate1(writer->spv, variable, SpvDecorationIndex, i);
        }
        writer->outputs[IR_ATTRIBUTE_RENDER_TARGET_0 + i] =
            spirv_name_number(writer, variable, "frag_color", i);
        count++;
    }
    /* Of one source fewer the other is whatever it is */
    C_ASSERT_MSG(!shader->has_dual_source || count <= 2, "define_pixel_outputs",
                 "Dual source blending enabled, there must be at most two MRT exports");
}

static void define_outputs(spirv_writer_t* writer) {
    const spirv_shader_t* const shader = writer->shader;
    const int hands_on_distances = spirv_hands_on_clip_distances(
        writer->host, shader->shader_stage, shader->hardware_stage, shader->stores);
    uint32_t i;

    switch (shader->shader_stage) {
    case GCN_STAGE_VERTEX:
        define_vertex_outputs(writer, hands_on_distances);
        if (shader->hardware_stage == SPIRV_HARDWARE_LOCAL) {
            if (shader->vertex_outputs) {
                writer->output_array = spv_Name(
                    writer->spv,
                    define_located(writer, array_of(writer, TYPE_F32X4, shader->vertex_outputs),
                                   SpvStorageClassOutput, 0, 0),
                    "out_attrs");
            }
            break;
        }
        define_parameter_outputs(writer, hands_on_distances ? 1 : 0);
        if (hands_on_distances) {
            writer->outputs[IR_ATTRIBUTE_CLIP_DISTANCE] =
                spv_Name(writer->spv,
                         define_located(writer, TYPE_F32X4, SpvStorageClassOutput, 0,
                                        zeroes(writer, TYPE_F32X4, SPIRV_CLIP_DISTANCES)),
                         "clip_distances");
        }
        break;
    case GCN_STAGE_HULL:
        if (shader->usage_bits & IR_USES_TESS_LEVEL_OUTER) {
            define_levels(writer, &writer->outer_levels, 4, SpvBuiltInTessLevelOuter);
        }
        if (shader->usage_bits & IR_USES_TESS_LEVEL_INNER) {
            define_levels(writer, &writer->inner_levels, 2, SpvBuiltInTessLevelInner);
        }
        if (shader->vertex_outputs) {
            writer->output_array =
                define_point_array(writer, SpvStorageClassOutput, shader->vertex_outputs,
                                   shader->point_count, "out_attrs");
        }
        define_patches(writer, SpvStorageClassOutput, shader->vertex_outputs, "patch_out");
        break;
    case GCN_STAGE_DOMAIN:
        define_vertex_outputs(writer, 0);
        define_parameter_outputs(writer, 0);
        break;
    case GCN_STAGE_PIXEL:
        define_pixel_outputs(writer);
        break;
    case GCN_STAGE_GEOMETRY:
        define_vertex_outputs(writer, 0);
        for (i = 0; i < shader->vertex_outputs; i++) {
            define_parameter_output(writer, i, i);
        }
        break;
    default:
        break;
    }
}

/* --- Push constants: Shader::PushData, spv_positions_push_t behind it and spirv_scale_push_t ---
 */

static void define_push_data(spirv_writer_t* writer) {
    static const char* const names[8] = {"xoffset",      "yoffset",      "xscale",
                                         "yscale",       "buf_offsets0", "buf_offsets1",
                                         "buf_offsets2", "buf_offsets3"};
    static const uint8_t places[5] = {
        offsetof(spv_positions_push_t, run), offsetof(spv_positions_push_t, base_vertex),
        offsetof(spv_positions_push_t, base_instance), offsetof(spv_positions_push_t, count),
        offsetof(spv_positions_push_t, reserved)};
    const spirv_shader_t* const shader = writer->shader;
    spv_module_t* const spv = writer->spv;
    /* All of the buffers' offsets only in a shader that has the last of them, or the positions
     * behind them: every other's binary stays what the cache has of it */
    const int has_all =
        shader->stores_positions ||
        (writer->host->needs_buffer_offsets && shader->first_buffer + shader->buffer_count > 40);
    uint32_t members[8 + SPV_POSITIONS_PUSH_MEMBERS + SPIRV_SCALE_PUSH_MEMBERS];
    uint32_t count = 7;
    uint32_t total;
    uint32_t block;
    uint32_t i;

    for (i = 0; i < 4; i++) {
        members[i] = TYPE(F32);
        members[4 + i] = writer->type_ids[SPIRV_TYPE_U32X2 + 2];
    }
    if (has_all) {
        members[count++] = TYPE(U32X2);
    } else {
        members[6] = TYPE(U32X2);
    }
    if (shader->stores_positions) {
        spv_positions_push_types(spv, &members[count]);
    }
    total = count + (shader->stores_positions ? SPV_POSITIONS_PUSH_MEMBERS : 0);
    if (shader->knows_scale) {
        writer->scale_member = total;
        for (i = 0; i < SPIRV_SCALE_PUSH_MEMBERS; i++) {
            members[total++] =
                i < SPIRV_SCALE_PUSH_MEMBERS - SPIRV_SCALE_IMAGE_WORDS ? TYPE(F32) : TYPE(U32);
        }
    }
    block = spv_Name(spv, spv_TypeStruct(spv, members, total), "AuxData");
    spv_Decorate0(spv, block, SpvDecorationBlock);
    for (i = 0; i < count; i++) {
        spv_MemberName(spv, block, i, names[i]);
        spv_MemberDecorate1(spv, block, i, SpvDecorationOffset, i < 4 ? i * 4 : (i - 3) * 16);
    }
    if (shader->stores_positions) {
        writer->positions_member = count;
        for (i = 0; i < SPV_POSITIONS_PUSH_MEMBERS; i++) {
            spv_MemberDecorate1(spv, block, count + i, SpvDecorationOffset,
                                SPV_POSITIONS_PUSH_OFFSET + places[i]);
        }
    }
    for (i = 0; i < (shader->knows_scale ? SPIRV_SCALE_PUSH_MEMBERS : 0); i++) {
        spv_MemberDecorate1(spv, block, writer->scale_member + i, SpvDecorationOffset,
                            SPIRV_SCALE_PUSH_OFFSET + i * 4);
    }
    writer->push_data = spv_Name(
        spv, spirv_define_variable(writer, block, SpvStorageClassPushConstant, 0), "push_data");
}

void spirv_define_interface(spirv_writer_t* writer) {
    static const uint8_t places[SPIRV_NUMBER_KINDS] = {SPIRV_TYPE_F32, SPIRV_TYPE_U32,
                                                       SPIRV_TYPE_S32};
    spv_module_t* const spv = writer->spv;
    uint32_t i;

    memset(writer->input_places, SPIRV_TYPE_F32, sizeof(writer->input_places));
    for (i = 0; i < SPIRV_NUMBER_KINDS; i++) {
        writer->input_pointers[i] =
            spv_TypePointer(spv, SpvStorageClassInput, writer->type_ids[places[i]]);
    }
    for (i = 0; i < SPIRV_NUMBER_KINDS; i++) {
        writer->output_pointers[i] =
            spv_TypePointer(spv, SpvStorageClassOutput, writer->type_ids[places[i]]);
    }
    define_push_data(writer);
    define_inputs(writer);
    define_outputs(writer);
}
