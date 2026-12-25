/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The shaders of stages the console has fixed hardware for and Vulkan has not: rectangles and
 * quads, which come as patches of three and four points and are tessellated into two triangles,
 * and clip distances. */

#include "common/c_bridge.h"
#include "shader_recompiler/backend/spirv/spirv_shader.h"
#include "shader_recompiler/backend/spirv/spv_ops.h"
#include "shader_recompiler/frontend/translate/gcn_translate.h"

#define STAND_IN_VERSION 0x00010500u
/* As many control points as any host has */
#define POINTS_MAX 32u
/* The locations a pixel shader can have inputs at, and one before them for clip distances */
#define LOCATIONS 33u

typedef struct stand_in {
    spv_module_t* spv;
    uint32_t f32;
    uint32_t f32x4;
    uint32_t u32;
    uint32_t u1;
    uint32_t function;
    uint32_t count; /* of the variables */
    uint32_t variables[2 * LOCATIONS + 8];
} stand_in_t;

static uint32_t word(const stand_in_t* shader, uint32_t number) {
    return spv_Constant32(shader->spv, shader->u32, number);
}

static uint32_t array_of(const stand_in_t* shader, uint32_t type, uint32_t count) {
    return spv_TypeArray(shader->spv, type, word(shader, count));
}

static void begin(stand_in_t* shader, spv_module_t* spv) {
    uint32_t nothing;

    memset(shader, 0, sizeof(*shader));
    shader->spv = spv;
    C_ASSERT_MSG(spv_module_reset(spv, 1024), "begin", "SPIR-V module: out of memory");
    spv_AddCapability(spv, SpvCapabilityShader);
    spv_SetMemoryModel(spv, SpvAddressingModelLogical, SpvMemoryModelGLSL450);
    shader->f32 = spv_TypeFloat(spv, 32);
    shader->f32x4 = spv_TypeVector(spv, shader->f32, 4);
    shader->u32 = spv_TypeUInt(spv, 32);
    shader->u1 = spv_TypeBool(spv);
    nothing = spv_TypeVoid(spv);
    shader->function =
        spv_OpFunction(spv, nothing, SpvFunctionControlMaskNone, spv_TypeFunction0(spv, nothing));
    spv_AddLabel(spv, spv_OpLabel(spv));
}

static const uint32_t* finish(stand_in_t* shader, uint32_t model, size_t* word_count) {
    const uint32_t* words;

    spv_OpReturn(shader->spv);
    spv_OpFunctionEnd(shader->spv);
    spv_AddEntryPoint(shader->spv, model, shader->function, "main", shader->variables,
                      shader->count);
    words = spv_module_finish(shader->spv, STAND_IN_VERSION, 0, word_count);
    C_ASSERT_MSG(words, "finish", "SPIR-V module: out of memory");
    return words;
}

static uint32_t variable(stand_in_t* shader, uint32_t type, uint32_t storage, uint32_t decoration,
                         uint32_t number) {
    spv_module_t* const spv = shader->spv;
    const uint32_t id = spv_AddGlobalVariable(spv, spv_TypePointer(spv, storage, type), storage, 0);

    if (decoration) {
        spv_Decorate1(spv, id, decoration, number);
    }
    shader->variables[shader->count++] = id;
    return id;
}

/* A pointer to a part of a variable, of @type */
static uint32_t part(const stand_in_t* shader, uint32_t storage, uint32_t type, uint32_t base,
                     uint32_t index) {
    return spv_OpAccessChain1(shader->spv, spv_TypePointer(shader->spv, storage, type), base,
                              index);
}

/* --- Patches --- */

typedef struct patch {
    stand_in_t shader;
    uint32_t inputs[LOCATIONS + 1]; /* arrays of each point's four floats, the positions first */
    uint32_t outputs[LOCATIONS + 1];
    uint32_t place_count; /* of both */
} patch_t;

/* The position, by itself: nothing else of gl_PerVertex is handed on */
static uint32_t position_block(stand_in_t* shader) {
    spv_module_t* const spv = shader->spv;
    const uint32_t block = spv_TypeStruct1(spv, shader->f32x4);

    spv_Decorate0(spv, block, SpvDecorationBlock);
    spv_MemberDecorate1(spv, block, 0, SpvDecorationBuiltIn, SpvBuiltInPosition);
    return block;
}

static uint32_t patch_value(const patch_t* patch, uint32_t place, uint32_t point) {
    const stand_in_t* const shader = &patch->shader;
    const uint32_t type = spv_TypePointer(shader->spv, SpvStorageClassInput, shader->f32x4);

    return spv_OpLoad(
        shader->spv, shader->f32x4,
        place ? spv_OpAccessChain1(shader->spv, type, patch->inputs[place], point)
              : spv_OpAccessChain2(shader->spv, type, patch->inputs[0], point, word(shader, 0)));
}

static void define_patch(patch_t* patch, int is_hull, const uint16_t* inputs, uint32_t input_count,
                         int has_clip_distances) {
    stand_in_t* const shader = &patch->shader;
    const uint32_t block = position_block(shader);
    const uint32_t points = array_of(shader, shader->f32x4, POINTS_MAX);
    const uint32_t out = is_hull ? array_of(shader, shader->f32x4, 4) : shader->f32x4;
    uint8_t is_there[LOCATIONS] = {0};
    uint32_t i;

    /* Several of the pixel shader's inputs may be of one location */
    is_there[0] = has_clip_distances != 0;
    for (i = 0; i < input_count; i++) {
        if ((inputs[i] & (GCN_INPUT_IS_DEFAULT | GCN_INPUT_IS_FLAT)) != GCN_INPUT_IS_DEFAULT) {
            is_there[(inputs[i] & 0x1Fu) + (has_clip_distances ? 1 : 0)] = 1;
        }
    }
    patch->inputs[0] =
        variable(shader, array_of(shader, block, POINTS_MAX), SpvStorageClassInput, 0, 0);
    patch->outputs[0] =
        variable(shader, is_hull ? array_of(shader, block, 4) : block, SpvStorageClassOutput, 0, 0);
    patch->place_count = 1;
    for (i = 0; i < LOCATIONS; i++) {
        if (is_there[i]) {
            patch->inputs[patch->place_count] =
                variable(shader, points, SpvStorageClassInput, SpvDecorationLocation, i);
            patch->outputs[patch->place_count++] =
                variable(shader, out, SpvStorageClassOutput, SpvDecorationLocation, i);
        }
    }
}

/* Of the three corners a rectangle comes with, one has a right angle: the fourth is across from
 * it, the sum of the other two less that one. Which it is, is seen from the positions: it shares
 * its x with one of the others and its y with the other. The four go out around the quad so that
 * the diagonal is between the other two. */
static void hand_on_rectangle(patch_t* patch, uint32_t point) {
    const stand_in_t* const shader = &patch->shader;
    spv_module_t* const spv = shader->spv;
    const uint32_t u1 = shader->u1;
    const uint32_t u32 = shader->u32;
    const uint32_t f32x4 = shader->f32x4;
    const uint32_t one = spv_ConstantF32(spv, shader->f32, 1.0f);
    const uint32_t minus_one = spv_ConstantF32(spv, shader->f32, -1.0f);
    uint32_t is_equal[3][2]; /* the x and the y of corner i and the one after it */
    uint32_t is_corner[3];
    uint32_t weights[3];
    uint32_t coordinates[3][2];
    uint32_t first, corner, is_fourth;
    uint32_t i;
    uint32_t k;

    for (i = 0; i < 3; i++) {
        const uint32_t position = patch_value(patch, 0, word(shader, i));

        for (k = 0; k < 2; k++) {
            coordinates[i][k] = spv_OpCompositeExtract1(spv, shader->f32, position, k);
        }
    }
    for (i = 0; i < 3; i++) {
        for (k = 0; k < 2; k++) {
            is_equal[i][k] =
                spv_OpFOrdEqual(spv, u1, coordinates[i][k], coordinates[(i + 1) % 3][k]);
        }
    }
    for (i = 0; i < 3; i++) {
        const uint32_t* const next = is_equal[i];
        const uint32_t* const before = is_equal[(i + 2) % 3];
        const uint32_t xy = spv_OpLogicalAnd(spv, u1, next[0], before[1]);
        const uint32_t yx = spv_OpLogicalAnd(spv, u1, next[1], before[0]);

        is_corner[i] = spv_OpLogicalOr(spv, u1, xy, yx);
        weights[i] = spv_OpSelect(spv, shader->f32, is_corner[i], minus_one, one);
    }
    first = spv_OpSelect(spv, u32, is_corner[2], word(shader, 2), word(shader, 0));
    first = spv_OpSelect(spv, u32, is_corner[1], word(shader, 1), first);
    is_fourth = spv_OpIEqual(spv, u1, point, word(shader, 3));
    corner = spv_OpUMod(spv, u32, spv_OpIAdd(spv, u32, first, point), word(shader, 3));

    for (i = 0; i < patch->place_count; i++) {
        uint32_t sum = 0;
        uint32_t value;
        uint32_t to;

        for (k = 0; k < 3; k++) {
            value = spv_OpVectorTimesScalar(spv, f32x4, patch_value(patch, i, word(shader, k)),
                                            weights[k]);
            sum = k ? spv_OpFAdd(spv, f32x4, sum, value) : value;
        }
        value = spv_OpSelect(spv, f32x4, is_fourth, sum, patch_value(patch, i, corner));
        to = spv_TypePointer(spv, SpvStorageClassOutput, f32x4);
        to = i ? spv_OpAccessChain1(spv, to, patch->outputs[i], point)
               : spv_OpAccessChain2(spv, to, patch->outputs[0], point, word(shader, 0));
        spv_OpStore(spv, to, value);
    }
}

/* A quad's points go around it, and the domain shader has them row by row */
static void hand_on_quad(patch_t* patch, uint32_t point) {
    const stand_in_t* const shader = &patch->shader;
    spv_module_t* const spv = shader->spv;
    const uint32_t u32 = shader->u32;
    /* 1, 2, 0, 3 */
    const uint32_t shift = spv_OpShiftLeftLogical(spv, u32, point, word(shader, 1));
    const uint32_t from = spv_OpBitwiseAnd(
        spv, u32, spv_OpShiftRightLogical(spv, u32, word(shader, 0xC9), shift), word(shader, 3));
    uint32_t i;

    for (i = 0; i < patch->place_count; i++) {
        const uint32_t value = patch_value(patch, i, from);
        uint32_t to = spv_TypePointer(spv, SpvStorageClassOutput, shader->f32x4);

        to = i ? spv_OpAccessChain1(spv, to, patch->outputs[i], point)
               : spv_OpAccessChain2(spv, to, patch->outputs[0], point, word(shader, 0));
        spv_OpStore(spv, to, value);
    }
}

/* One quad, not divided */
static void write_levels(stand_in_t* shader) {
    static const uint32_t builtins[2] = {SpvBuiltInTessLevelOuter, SpvBuiltInTessLevelInner};
    spv_module_t* const spv = shader->spv;
    const uint32_t one = spv_ConstantF32(spv, shader->f32, 1.0f);
    uint32_t i;
    uint32_t k;

    for (i = 0; i < 2; i++) {
        const uint32_t count = i ? 2 : 4;
        const uint32_t levels = variable(shader, array_of(shader, shader->f32, count),
                                         SpvStorageClassOutput, SpvDecorationBuiltIn, builtins[i]);

        spv_Decorate0(spv, levels, SpvDecorationPatch);
        for (k = 0; k < count; k++) {
            spv_OpStore(spv,
                        part(shader, SpvStorageClassOutput, shader->f32, levels, word(shader, k)),
                        one);
        }
    }
}

const uint32_t* spirv_write_patch_shader(spv_module_t* spv, enum spirv_patch_shader which,
                                         const uint16_t* inputs, uint32_t input_count,
                                         int has_clip_distances, size_t* word_count) {
    const int is_hull = which != SPIRV_PATCH_DOMAIN;
    patch_t patch;
    stand_in_t* const shader = &patch.shader;
    uint32_t point;
    uint32_t i;

    begin(shader, spv);
    spv_AddCapability(spv, SpvCapabilityTessellation);
    define_patch(&patch, is_hull, inputs, input_count, has_clip_distances);
    if (is_hull) {
        spv_AddExecutionMode1(spv, shader->function, SpvExecutionModeOutputVertices, 4);
        point = spv_OpLoad(spv, shader->u32,
                           variable(shader, shader->u32, SpvStorageClassInput, SpvDecorationBuiltIn,
                                    SpvBuiltInInvocationId));
        write_levels(shader);
        if (which == SPIRV_PATCH_RECTANGLE_HULL) {
            hand_on_rectangle(&patch, point);
        } else {
            hand_on_quad(&patch, point);
        }
        return finish(shader, SpvExecutionModelTessellationControl, word_count);
    }

    /* A corner of the quad: point y * 2 + x */
    spv_AddExecutionMode0(spv, shader->function, SpvExecutionModeQuads);
    spv_AddExecutionMode0(spv, shader->function, SpvExecutionModeSpacingEqual);
    spv_AddExecutionMode0(spv, shader->function, SpvExecutionModeVertexOrderCw);
    {
        const uint32_t place =
            spv_OpLoad(spv, spv_TypeVector(spv, shader->f32, 3),
                       variable(shader, spv_TypeVector(spv, shader->f32, 3), SpvStorageClassInput,
                                SpvDecorationBuiltIn, SpvBuiltInTessCoord));
        const uint32_t x = spv_OpConvertFToU(spv, shader->u32,
                                             spv_OpCompositeExtract1(spv, shader->f32, place, 0));
        const uint32_t y = spv_OpConvertFToU(spv, shader->u32,
                                             spv_OpCompositeExtract1(spv, shader->f32, place, 1));

        point = spv_OpIAdd(spv, shader->u32,
                           spv_OpShiftLeftLogical(spv, shader->u32, y, word(shader, 1)), x);
    }
    for (i = 0; i < patch.place_count; i++) {
        const uint32_t value = patch_value(&patch, i, point);

        spv_OpStore(spv,
                    i ? patch.outputs[i]
                      : part(shader, SpvStorageClassOutput, shader->f32x4, patch.outputs[0],
                             word(shader, 0)),
                    value);
    }
    return finish(shader, SpvExecutionModelTessellationEvaluation, word_count);
}

/* --- Clip distances --- */

const uint32_t* spirv_write_clip_shader(spv_module_t* spv, size_t* word_count) {
    stand_in_t shader;
    uint32_t distances;
    uint32_t zeroes;
    uint32_t is_beyond;
    uint32_t drop;
    uint32_t merge;
    uint32_t zero[SPIRV_CLIP_DISTANCES];
    uint32_t i;

    begin(&shader, spv);
    spv_AddExtension(spv, "SPV_EXT_demote_to_helper_invocation");
    spv_AddCapability(spv, SpvCapabilityDemoteToHelperInvocation);
    spv_AddExecutionMode0(spv, shader.function, SpvExecutionModeOriginUpperLeft);
    for (i = 0; i < SPIRV_CLIP_DISTANCES; i++) {
        zero[i] = spv_ConstantF32(spv, shader.f32, 0.0f);
    }
    zeroes = spv_ConstantComposite(spv, shader.f32x4, zero, SPIRV_CLIP_DISTANCES);
    distances =
        spv_OpLoad(spv, shader.f32x4,
                   variable(&shader, shader.f32x4, SpvStorageClassInput, SpvDecorationLocation, 0));
    is_beyond = spv_OpFOrdLessThan(spv, spv_TypeVector(spv, shader.u1, 4), distances, zeroes);
    is_beyond = spv_module_result(spv, SpvOpAny, shader.u1, &is_beyond, 1);
    drop = spv_OpLabel(spv);
    merge = spv_OpLabel(spv);
    spv_OpSelectionMerge(spv, merge, SpvSelectionControlMaskNone);
    spv_OpBranchConditional(spv, is_beyond, drop, merge);
    spv_AddLabel(spv, drop);
    spv_OpDemoteToHelperInvocationEXT(spv);
    spv_OpBranch(spv, merge);
    spv_AddLabel(spv, merge);
    return finish(&shader, SpvExecutionModelFragment, word_count);
}
