/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* What is set beside the pipelines of draws (vk_draw_state.h), on a command buffer that is a model
 * of one: after each of many random draws it has all that the draw needs, and it was told nothing
 * it had. */

#include <stdio.h>
#include <string.h>

#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include <vulkan/vulkan_symbol_wrapper.h>

#include "video_core/amdgpu/depth_stencil.h"
#include "video_core/amdgpu/liverpool_values.h"
#include "video_core/amdgpu/registers.h"
#include "video_core/renderer_vulkan/liverpool_vk.h"
#include "video_core/renderer_vulkan/vk_draw_state.h"

static int failures;
static uint32_t seed = 3;

static void check(int ok, const char* what) {
    if (!ok) {
        if (failures < 20) {
            printf("vk_draw_state_test: FAILED: %s\n", what);
        }
        failures++;
    }
}

static uint32_t pick(uint32_t below) {
    seed = seed * 1664525u + 1013904223u;
    return (seed >> 8) % below;
}

/* The model: everything is unknown (0xee) in a new one */
static vk_draw_state_t model;
static uint32_t calls;

/* @to is given @from: it had something else */
static void take(void* to, const void* from, size_t size) {
    check(memcmp(to, from, size) != 0, "nothing is set to what it is");
    memcpy(to, from, size);
    calls++;
}
#define TAKE(field, value)                                                                         \
    do {                                                                                           \
        const vk_draw_state_t* const none = NULL;                                                  \
        check(sizeof(none->field) == sizeof(value), "a size");                                     \
        take(&model.field, &(value), sizeof(value));                                               \
    } while (0)

static VKAPI_ATTR void VKAPI_CALL set_viewports(VkCommandBuffer cmd, uint32_t count,
                                                const VkViewport* viewports) {
    (void)cmd;
    model.viewport_count = count;
    memcpy(model.viewports, viewports, count * sizeof(*viewports));
    calls++;
}
static uint32_t scissor_count;
static VKAPI_ATTR void VKAPI_CALL set_scissors(VkCommandBuffer cmd, uint32_t count,
                                               const VkRect2D* scissors) {
    (void)cmd;
    scissor_count = count;
    memcpy(model.scissors, scissors, count * sizeof(*scissors));
    calls++;
}
#define SETS_ONE(name, type, field)                                                                \
    static VKAPI_ATTR void VKAPI_CALL name(VkCommandBuffer cmd, type value) {                      \
        (void)cmd;                                                                                 \
        TAKE(field, value);                                                                        \
    }
SETS_ONE(set_depth_test, VkBool32, has_depth_test)
SETS_ONE(set_depth_write, VkBool32, writes_depth)
SETS_ONE(set_depth_compare, VkCompareOp, depth_compare)
SETS_ONE(set_bounds_test, VkBool32, has_depth_bounds)
SETS_ONE(set_bias_on, VkBool32, has_depth_bias)
SETS_ONE(set_stencil_test, VkBool32, has_stencil_test)
SETS_ONE(set_restart, VkBool32, restarts_primitives)
SETS_ONE(set_discard, VkBool32, discards_all)
SETS_ONE(set_cull_mode, VkCullModeFlags, cull_mode)
SETS_ONE(set_front_face, VkFrontFace, front_face)
SETS_ONE(set_line_width, float, line_width)
SETS_ONE(set_loops, VkImageAspectFlags, loop_aspects)
SETS_ONE(set_topology, VkPrimitiveTopology, topology)

static VkBool32 model_enables[VK_DRAW_STATE_TARGETS];
static VkColorBlendEquationEXT model_equations[VK_DRAW_STATE_TARGETS];
static int has_equations;
static int has_enables;
static VKAPI_ATTR void VKAPI_CALL set_blend_enables(VkCommandBuffer cmd, uint32_t first,
                                                    uint32_t count, const VkBool32* enables) {
    (void)cmd;
    check(first == 0 && count == VK_DRAW_STATE_TARGETS, "blends of all targets");
    memcpy(model_enables, enables, sizeof(model_enables));
    has_enables = 1;
    calls++;
}
static VKAPI_ATTR void VKAPI_CALL set_blend_equations(VkCommandBuffer cmd, uint32_t first,
                                                      uint32_t count,
                                                      const VkColorBlendEquationEXT* equations) {
    (void)cmd;
    check(first == 0 && count == VK_DRAW_STATE_TARGETS, "equations of all targets");
    memcpy(model_equations, equations, sizeof(model_equations));
    has_equations = 1;
    calls++;
}

static VKAPI_ATTR void VKAPI_CALL set_bounds(VkCommandBuffer cmd, float least, float most) {
    float bounds[2];
    (void)cmd;
    bounds[0] = least;
    bounds[1] = most;
    TAKE(depth_bounds, bounds);
}
static VKAPI_ATTR void VKAPI_CALL set_bias(VkCommandBuffer cmd, float constant, float clamp,
                                           float slope) {
    vk_draw_depth_bias_t bias;
    (void)cmd;
    bias.constant = constant;
    bias.clamp = clamp;
    bias.slope = slope;
    TAKE(depth_bias, bias);
}
static VKAPI_ATTR void VKAPI_CALL set_blend(VkCommandBuffer cmd, const float constants[4]) {
    (void)cmd;
    take(model.blend_constants, constants, sizeof(model.blend_constants));
}
static VKAPI_ATTR void VKAPI_CALL set_write_masks(VkCommandBuffer cmd, uint32_t first,
                                                  uint32_t count,
                                                  const VkColorComponentFlags* masks) {
    (void)cmd;
    check(first == 0 && count == VK_DRAW_STATE_TARGETS, "of all targets");
    take(model.write_masks, masks, sizeof(model.write_masks));
}
static VKAPI_ATTR void VKAPI_CALL set_stencil_ops(VkCommandBuffer cmd, VkStencilFaceFlags faces,
                                                  VkStencilOp fail, VkStencilOp pass,
                                                  VkStencilOp depth_fail, VkCompareOp compare) {
    int is_new = 0;
    unsigned i;
    (void)cmd;
    for (i = 0; i < 2u; i++) {
        if (faces & (VK_STENCIL_FACE_FRONT_BIT << i)) {
            vk_draw_stencil_t* const face = &model.stencil[i];
            is_new |= face->fail != fail || face->pass != pass || face->depth_fail != depth_fail ||
                      face->compare != compare;
            face->fail = fail;
            face->pass = pass;
            face->depth_fail = depth_fail;
            face->compare = compare;
        }
    }
    check(is_new, "stencil operations it has not");
    calls++;
}
#define SETS_STENCIL(name, field)                                                                  \
    static VKAPI_ATTR void VKAPI_CALL name(VkCommandBuffer cmd, VkStencilFaceFlags faces,          \
                                           uint32_t value) {                                       \
        int is_new = 0;                                                                            \
        unsigned i;                                                                                \
        (void)cmd;                                                                                 \
        for (i = 0; i < 2u; i++) {                                                                 \
            if (faces & (VK_STENCIL_FACE_FRONT_BIT << i)) {                                        \
                is_new |= model.stencil[i].field != value;                                         \
                model.stencil[i].field = value;                                                    \
            }                                                                                      \
        }                                                                                          \
        check(is_new, "a stencil value it has not");                                               \
        calls++;                                                                                   \
    }
SETS_STENCIL(set_reference, reference)
SETS_STENCIL(set_stencil_write, write_mask)
SETS_STENCIL(set_stencil_compare, compare_mask)
static VKAPI_ATTR void VKAPI_CALL set_samples(VkCommandBuffer cmd,
                                              const VkSampleLocationsInfoEXT* info) {
    uint32_t i;
    (void)cmd;
    model.sample_grid = (uint8_t)info->sampleLocationGridSize.width;
    model.sample_count = (uint8_t)info->sampleLocationsPerPixel;
    for (i = 0; i < info->sampleLocationsCount; i++) {
        model.sample_locs[i * 2u] = (uint8_t)(info->pSampleLocations[i].x * 16.0f);
        model.sample_locs[i * 2u + 1u] = (uint8_t)(info->pSampleLocations[i].y * 16.0f);
    }
    calls++;
}

PFN_vkCmdSetViewportWithCount vkCmdSetViewportWithCount = set_viewports;
PFN_vkCmdSetScissorWithCount vkCmdSetScissorWithCount = set_scissors;
PFN_vkCmdSetDepthTestEnable vkCmdSetDepthTestEnable = set_depth_test;
PFN_vkCmdSetDepthWriteEnable vkCmdSetDepthWriteEnable = set_depth_write;
PFN_vkCmdSetDepthCompareOp vkCmdSetDepthCompareOp = set_depth_compare;
PFN_vkCmdSetDepthBoundsTestEnable vkCmdSetDepthBoundsTestEnable = set_bounds_test;
PFN_vkCmdSetDepthBounds vkCmdSetDepthBounds = set_bounds;
PFN_vkCmdSetDepthBiasEnable vkCmdSetDepthBiasEnable = set_bias_on;
PFN_vkCmdSetDepthBias vkCmdSetDepthBias = set_bias;
PFN_vkCmdSetStencilTestEnable vkCmdSetStencilTestEnable = set_stencil_test;
PFN_vkCmdSetStencilOp vkCmdSetStencilOp = set_stencil_ops;
PFN_vkCmdSetStencilReference vkCmdSetStencilReference = set_reference;
PFN_vkCmdSetStencilWriteMask vkCmdSetStencilWriteMask = set_stencil_write;
PFN_vkCmdSetStencilCompareMask vkCmdSetStencilCompareMask = set_stencil_compare;
PFN_vkCmdSetPrimitiveRestartEnable vkCmdSetPrimitiveRestartEnable = set_restart;
PFN_vkCmdSetRasterizerDiscardEnable vkCmdSetRasterizerDiscardEnable = set_discard;
PFN_vkCmdSetCullMode vkCmdSetCullMode = set_cull_mode;
PFN_vkCmdSetFrontFace vkCmdSetFrontFace = set_front_face;
PFN_vkCmdSetBlendConstants vkCmdSetBlendConstants = set_blend;
PFN_vkCmdSetColorWriteMaskEXT vkCmdSetColorWriteMaskEXT = set_write_masks;
PFN_vkCmdSetLineWidth vkCmdSetLineWidth = set_line_width;
PFN_vkCmdSetPrimitiveTopology vkCmdSetPrimitiveTopology = set_topology;
PFN_vkCmdSetColorBlendEnableEXT vkCmdSetColorBlendEnableEXT = set_blend_enables;
PFN_vkCmdSetColorBlendEquationEXT vkCmdSetColorBlendEquationEXT = set_blend_equations;
PFN_vkCmdSetAttachmentFeedbackLoopEnableEXT vkCmdSetAttachmentFeedbackLoopEnableEXT = set_loops;
PFN_vkCmdSetSampleLocationsEXT vkCmdSetSampleLocationsEXT = set_samples;

/* Some of the draw is other than the last's. What it need not say is left as nonsense. */
static void change(vk_draw_state_t* draw) {
    unsigned i;
    unsigned k;
    if (pick(4) == 0) {
        draw->viewport_count = 1u + pick(3);
        for (i = 0; i < 3u; i++) {
            draw->viewports[i].x = (float)pick(2);
            draw->scissors[i].offset.x = (int32_t)pick(2);
        }
    }
    draw->has_depth_test = pick(2);
    draw->writes_depth = draw->has_depth_test ? pick(2) : 77u;
    draw->depth_compare = (VkCompareOp)(draw->has_depth_test ? pick(3) : 77u);
    draw->has_depth_bounds = pick(2);
    draw->depth_bounds[0] = draw->has_depth_bounds ? (float)pick(2) : -5.0f;
    draw->has_depth_bias = pick(2);
    draw->depth_bias.slope = draw->has_depth_bias ? (float)pick(2) : -5.0f;
    draw->has_stencil_test = pick(3) != 0;
    k = pick(2); /* both faces the same */
    for (i = 0; i < 2u; i++) {
        vk_draw_stencil_t* const face = &draw->stencil[i];
        if (i == 1 && k) {
            draw->stencil[1] = draw->stencil[0];
            break;
        }
        if (pick(3) == 0) {
            face->pass = (VkStencilOp)pick(3);
        }
        if (pick(3) == 0) {
            face->reference = pick(3);
        }
        if (pick(3) == 0) {
            face->write_mask = pick(3);
        }
        if (pick(3) == 0) {
            face->compare_mask = pick(3);
        }
    }
    draw->restarts_primitives = pick(2);
    draw->discards_all = pick(8) == 0;
    draw->cull_mode = pick(4);
    draw->front_face = (VkFrontFace)pick(2);
    draw->blend_constants[pick(4)] = (float)pick(2);
    draw->write_masks[pick(8)] = pick(2) ? 15u : 0;
    draw->blends[pick(8)] = pick(2) ? 1u << 30 | pick(2) << 8 | (1u + pick(2)) << 16 : 0;
    draw->topology = (VkPrimitiveTopology)pick(3);
    draw->line_width = pick(8) ? 1.0f : 2.0f;
    draw->loop_aspects = pick(8) == 0;
    draw->sample_grid = (uint8_t)pick(3);
    draw->sample_count = 2;
    draw->sample_locs[pick(8)] = (uint8_t)pick(16);
}

static void has_blends(const vk_draw_state_t* draw) {
    uint32_t i;
    check(has_enables && has_equations, "the blends were set");
    for (i = 0; i < VK_DRAW_STATE_TARGETS; i++) {
        VkPipelineColorBlendAttachmentState blend;
        const VkColorBlendEquationEXT* const has = &model_equations[i];
        liverpool_vk_blend(draw->blends[i], 0, &blend);
        check(model_enables[i] == blend.blendEnable &&
                  (!blend.blendEnable || (has->srcColorBlendFactor == blend.srcColorBlendFactor &&
                                          has->dstColorBlendFactor == blend.dstColorBlendFactor &&
                                          has->colorBlendOp == blend.colorBlendOp &&
                                          has->srcAlphaBlendFactor == blend.srcAlphaBlendFactor &&
                                          has->dstAlphaBlendFactor == blend.dstAlphaBlendFactor &&
                                          has->alphaBlendOp == blend.alphaBlendOp)),
              "each target's blend");
    }
}

/* Every primitive is drawn as one of its class: of Vulkan's own classes, and a class is its own */
static void test_classes(void) {
    static const uint8_t kinds[11] = {0, 1, 1, 2, 2, 2, 1, 1, 2, 2, 3};
    uint32_t type;
    for (type = 0; type < 32u; type++) {
        const uint32_t of = liverpool_vk_primitive_class(type);
        check(kinds[liverpool_vk_topology(of)] == kinds[liverpool_vk_topology(type)],
              "a primitive's class");
        check(liverpool_vk_primitive_class(of) == of, "a class is of itself");
        /* Those with stages of the renderer's own are by themselves */
        check((of == LIVERPOOL_PRIMITIVE_RECT_LIST) == (type == LIVERPOOL_PRIMITIVE_RECT_LIST) &&
                  (of == LIVERPOOL_PRIMITIVE_QUAD_LIST) == (type == LIVERPOOL_PRIMITIVE_QUAD_LIST),
              "what is made triangles of");
    }
    check(liverpool_vk_primitive_class(LIVERPOOL_PRIMITIVE_TRIANGLE_STRIP) ==
              liverpool_vk_primitive_class(LIVERPOOL_PRIMITIVE_TRIANGLE_FAN),
          "strips and fans are the same");
}

static void has_all(const vk_draw_state_t* draw, int has_optional) {
    const uint32_t samples = (uint32_t)draw->sample_grid * draw->sample_grid * draw->sample_count;
    check(model.viewport_count == draw->viewport_count && scissor_count == draw->viewport_count &&
              memcmp(model.viewports, draw->viewports,
                     draw->viewport_count * sizeof(draw->viewports[0])) == 0 &&
              memcmp(model.scissors, draw->scissors,
                     draw->viewport_count * sizeof(draw->scissors[0])) == 0,
          "the viewports");
    check(model.has_depth_test == draw->has_depth_test && model.writes_depth <= 1u &&
              (!draw->has_depth_test || (model.writes_depth == draw->writes_depth &&
                                         model.depth_compare == draw->depth_compare)),
          "the depth test");
    check(!has_optional ||
              (model.has_depth_bounds == draw->has_depth_bounds &&
               (!draw->has_depth_bounds ||
                memcmp(model.depth_bounds, draw->depth_bounds, sizeof(draw->depth_bounds)) == 0)),
          "the depth's bounds");
    check(model.has_depth_bias == draw->has_depth_bias &&
              (!draw->has_depth_bias ||
               memcmp(&model.depth_bias, &draw->depth_bias, sizeof(draw->depth_bias)) == 0),
          "the bias");
    check(model.has_stencil_test == draw->has_stencil_test &&
              (!draw->has_stencil_test ||
               memcmp(model.stencil, draw->stencil, sizeof(draw->stencil)) == 0),
          "the stencil test");
    check(model.restarts_primitives == draw->restarts_primitives &&
              model.discards_all == draw->discards_all && model.cull_mode == draw->cull_mode &&
              model.front_face == draw->front_face && model.topology == draw->topology &&
              model.line_width == draw->line_width &&
              memcmp(model.blend_constants, draw->blend_constants, sizeof(model.blend_constants)) ==
                  0,
          "the rest");
    check(!has_optional ||
              (memcmp(model.write_masks, draw->write_masks, sizeof(model.write_masks)) == 0 &&
               model.loop_aspects == draw->loop_aspects),
          "what a device can do without");
    if (has_optional) {
        has_blends(draw);
    } else {
        check(!has_enables && !has_equations, "no blends where they are the pipeline's");
    }
    check(samples == 0 ||
              (model.sample_grid == draw->sample_grid && model.sample_count == draw->sample_count &&
               memcmp(model.sample_locs, draw->sample_locs, samples * 2u) == 0),
          "where the samples are");
}

static void test_draws(void) {
    static vk_draw_states_t states;
    vk_draw_state_t draw;
    int has_optional;
    for (has_optional = 0; has_optional < 2; has_optional++) {
        uint32_t round;
        vk_draw_states_init(&states, has_optional, has_optional, has_optional, has_optional);
        memset(&model, 0xee, sizeof(model));
        memset(&draw, 0, sizeof(draw));
        draw.viewport_count = 1;
        for (round = 0; round < 50000u; round++) {
            if (pick(50) == 0) {
                vk_draw_states_forget(&states);
                memset(&model, 0xee, sizeof(model));
                has_enables = has_equations = 0;
            }
            change(&draw);
            vk_draw_states_set(&states, &draw, NULL);
            has_all(&draw, has_optional);
            calls = 0;
            vk_draw_states_set(&states, &draw, NULL);
            check(calls == 0, "the same draw again sets nothing");
        }
    }
}

static void test_bound(void) {
    static vk_draw_states_t states;
    VkVertexInputBindingDescription2EXT bindings[2];
    VkVertexInputAttributeDescription2EXT attributes[2];
    VkBuffer buffers[3];
    VkDeviceSize offsets[3] = {0, 16, 32};
    int names[4];
    memset(bindings, 0, sizeof(bindings));
    memset(attributes, 0, sizeof(attributes));
    memset(buffers, 0, sizeof(buffers));
    vk_draw_states_init(&states, 1, 1, 1, 1);
    check(vk_draw_states_new_vertex_inputs(&states, bindings, attributes, 0) &&
              !vk_draw_states_new_vertex_inputs(&states, bindings, attributes, 0),
          "no inputs, once");
    check(vk_draw_states_new_vertex_inputs(&states, bindings, attributes, 2), "two inputs");
    bindings[1].stride = 12;
    check(vk_draw_states_new_vertex_inputs(&states, bindings, attributes, 2) &&
              !vk_draw_states_new_vertex_inputs(&states, bindings, attributes, 2),
          "another stride");
    check(vk_draw_states_new_pipeline(&states, (VkPipeline)(void*)&names[0]) &&
              !vk_draw_states_new_pipeline(&states, (VkPipeline)(void*)&names[0]) &&
              vk_draw_states_new_pipeline(&states, (VkPipeline)(void*)&names[1]),
          "a pipeline");
    check(vk_draw_states_new_vertex_buffers(&states, buffers, offsets, 3) &&
              !vk_draw_states_new_vertex_buffers(&states, buffers, offsets, 2) &&
              !vk_draw_states_new_vertex_buffers(&states, buffers, offsets, 3),
          "fewer buffers than it has");
    offsets[0] = 4;
    check(vk_draw_states_new_vertex_buffers(&states, buffers, offsets, 1) &&
              !vk_draw_states_new_vertex_buffers(&states, buffers, offsets, 3),
          "one of them moved");
    check(vk_draw_states_new_index_buffer(&states, buffers[0], 0, 64, VK_INDEX_TYPE_UINT16) &&
              !vk_draw_states_new_index_buffer(&states, buffers[0], 0, 64, VK_INDEX_TYPE_UINT16) &&
              vk_draw_states_new_index_buffer(&states, buffers[0], 0, 64, VK_INDEX_TYPE_UINT32),
          "indices");
    vk_draw_states_forget(&states);
    check(vk_draw_states_new_vertex_inputs(&states, bindings, attributes, 2) &&
              vk_draw_states_new_pipeline(&states, (VkPipeline)(void*)&names[1]) &&
              vk_draw_states_new_vertex_buffers(&states, buffers, offsets, 1) &&
              vk_draw_states_new_vertex_buffers(&states, buffers, offsets, 3) &&
              vk_draw_states_new_index_buffer(&states, buffers[0], 0, 64, VK_INDEX_TYPE_UINT32),
          "all of it in another command buffer");
}

/* What the registers say of a draw by themselves */
static uint32_t state_regs[0x10000];

static void set_float(uint32_t at, float value) {
    memcpy(&state_regs[at], &value, sizeof(value));
}

static void test_registers(void) {
    uint32_t* const depth = state_regs + AMDGPU_REG_DEPTH_BUFFER;
    vk_draw_state_t draw;
    memset(state_regs, 0, sizeof(state_regs));
    memset(&draw, 0x55, sizeof(draw));
    state_regs[AMDGPU_REG_PRIMITIVE_TYPE] = LIVERPOOL_PRIMITIVE_TRIANGLE_LIST;
    state_regs[AMDGPU_REG_DEPTH_CONTROL] =
        1u | 2u | 4u | 8u | (uint32_t)LIVERPOOL_COMPARE_GREATER << 4;
    /* With no depth buffer no test of it is on, but that it is written is as the game says */
    check(vk_draw_state_of_registers(state_regs, AMDGPU_DEPTH_IS_FLOAT, &draw) &&
              !draw.has_depth_test && !draw.has_depth_bounds && !draw.has_stencil_test &&
              draw.writes_depth && draw.depth_compare == VK_COMPARE_OP_GREATER,
          "no tests without a depth buffer");
    check(!draw.has_depth_bias && draw.cull_mode == VK_CULL_MODE_NONE &&
              draw.front_face == VK_FRONT_FACE_COUNTER_CLOCKWISE && !draw.discards_all &&
              draw.topology == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST && draw.line_width == 0.0f,
          "and the rest as registers of nothing say");
    check(draw.viewport_count == 0x55555555u && draw.restarts_primitives == 0x55555555u &&
              draw.write_masks[0] == 0x55555555u && draw.sample_count == 0x55u,
          "what is not the registers' alone is left");
    depth[0] = 3;
    depth[1] = 1;
    depth[2] = 0x3000;
    depth[3] = 0x3100;
    set_float(AMDGPU_REG_DEPTH_BOUNDS, 0.25f);
    set_float(AMDGPU_REG_DEPTH_BOUNDS + 1, 0.75f);
    state_regs[AMDGPU_REG_STENCIL_REF_FRONT] = 0x21u | 0xF0u << 8 | 0x0Fu << 16 | 0x21u << 24;
    state_regs[AMDGPU_REG_STENCIL_REF_BACK] = 0x21u | 0xF0u << 8 | 0x0Fu << 16 | 0x21u << 24;
    check(vk_draw_state_of_registers(state_regs, AMDGPU_DEPTH_IS_FLOAT, &draw) &&
              draw.has_depth_test && draw.has_depth_bounds && draw.has_stencil_test &&
              draw.depth_bounds[0] == 0.25f && draw.depth_bounds[1] == 0.75f,
          "the tests with one, and the bounds");
    check(draw.stencil[0].reference == 0x21u && draw.stencil[0].compare_mask == 0xF0u &&
              draw.stencil[0].write_mask == 0x0Fu && draw.stencil[1].reference == 0x21u,
          "the stencil test's values");
    /* A depth clear: not written by the draw */
    state_regs[AMDGPU_REG_DEPTH_RENDER_CONTROL] = 1;
    (void)vk_draw_state_of_registers(state_regs, AMDGPU_DEPTH_IS_FLOAT, &draw);
    check(!draw.writes_depth, "depth is not written by the draw that clears it");
    state_regs[AMDGPU_REG_DEPTH_RENDER_CONTROL] = 0;

    /* Faces: the back culled, fronts clockwise; lines have none */
    state_regs[AMDGPU_REG_POLYGON_CONTROL] = 2u | 4u;
    (void)vk_draw_state_of_registers(state_regs, AMDGPU_DEPTH_IS_FLOAT, &draw);
    check(draw.cull_mode == VK_CULL_MODE_BACK_BIT && draw.front_face == VK_FRONT_FACE_CLOCKWISE,
          "the back culled, fronts clockwise");
    state_regs[AMDGPU_REG_PRIMITIVE_TYPE] = LIVERPOOL_PRIMITIVE_LINE_LIST;
    (void)vk_draw_state_of_registers(state_regs, AMDGPU_DEPTH_IS_FLOAT, &draw);
    check(draw.cull_mode == VK_CULL_MODE_NONE && draw.topology == VK_PRIMITIVE_TOPOLOGY_LINE_LIST,
          "lines have no face to cull");
    state_regs[AMDGPU_REG_PRIMITIVE_TYPE] = LIVERPOOL_PRIMITIVE_TRIANGLE_LIST;

    /* The bias, as amdgpu_depth_bias has it of the same registers */
    {
        amdgpu_depth_bias_t bias;
        float offsets[5];
        state_regs[AMDGPU_REG_POLYGON_CONTROL] = 2u | 1u << 11 | 1u << 12;
        set_float(AMDGPU_REG_POLYGON_OFFSETS, 0.5f);
        set_float(AMDGPU_REG_POLYGON_OFFSETS + 1, 32.0f);
        set_float(AMDGPU_REG_POLYGON_OFFSETS + 2, 4.0f);
        set_float(AMDGPU_REG_POLYGON_OFFSETS + 3, 32.0f);
        set_float(AMDGPU_REG_POLYGON_OFFSETS + 4, 4.0f);
        memcpy(offsets, &state_regs[AMDGPU_REG_POLYGON_OFFSETS], sizeof(offsets));
        check(amdgpu_depth_bias(state_regs[AMDGPU_REG_POLYGON_CONTROL], 0, offsets, 24, &bias),
              "(a bias)");
        (void)vk_draw_state_of_registers(state_regs, 24, &draw);
        check(draw.has_depth_bias && draw.depth_bias.constant == bias.constant &&
                  draw.depth_bias.clamp == bias.clamp && draw.depth_bias.slope == bias.slope,
              "the bias");
        state_regs[AMDGPU_REG_POLYGON_CONTROL] = 2u;
        (void)vk_draw_state_of_registers(state_regs, 24, &draw);
        check(!draw.has_depth_bias, "no bias that is not on");
    }
    state_regs[AMDGPU_REG_CLIPPER_CONTROL] = 1u << 22;
    state_regs[AMDGPU_REG_LINE_CONTROL] = 20;
    set_float(AMDGPU_REG_BLEND_CONSTANTS + 2, 0.5f);
    (void)vk_draw_state_of_registers(state_regs, 24, &draw);
    check(draw.discards_all == 1u && draw.line_width == 2.5f && draw.blend_constants[2] == 0.5f &&
              draw.blend_constants[0] == 0.0f,
          "all discarded, a line's width, the blend constants");
}

/* Which primitives an index restarts on a host */
static void test_restarts(void) {
    check(liverpool_vk_restarts(LIVERPOOL_PRIMITIVE_TRIANGLE_STRIP, 0, 0) &&
              liverpool_vk_restarts(LIVERPOOL_PRIMITIVE_LINE_STRIP, 0, 0) &&
              liverpool_vk_restarts(LIVERPOOL_PRIMITIVE_TRIANGLE_FAN, 0, 0),
          "strips and fans restart on any host");
    check(!liverpool_vk_restarts(LIVERPOOL_PRIMITIVE_TRIANGLE_LIST, 0, 1) &&
              !liverpool_vk_restarts(LIVERPOOL_PRIMITIVE_POINT_LIST, 0, 1) &&
              !liverpool_vk_restarts(LIVERPOOL_PRIMITIVE_ADJ_LINE_LIST, 0, 1) &&
              liverpool_vk_restarts(LIVERPOOL_PRIMITIVE_TRIANGLE_LIST, 1, 0),
          "lists where the host restarts lists");
    check(!liverpool_vk_restarts(LIVERPOOL_PRIMITIVE_PATCH, 1, 0) &&
              !liverpool_vk_restarts(LIVERPOOL_PRIMITIVE_QUAD_LIST, 1, 0) &&
              !liverpool_vk_restarts(LIVERPOOL_PRIMITIVE_RECT_LIST, 1, 0) &&
              liverpool_vk_restarts(LIVERPOOL_PRIMITIVE_RECT_LIST, 0, 1),
          "patches, and what is drawn as them, where it restarts patches");
}

int main(void) {
    test_restarts();
    test_registers();
    test_classes();
    test_draws();
    test_bound();
    if (failures) {
        printf("vk_draw_state_test: %d failed\n", failures);
        return 1;
    }
    printf("vk_draw_state_test: passed\n");
    return 0;
}
