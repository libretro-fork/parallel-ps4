/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <string.h>

#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include <vulkan/vulkan_symbol_wrapper.h>

#include "video_core/amdgpu/blend.h"
#include "video_core/renderer_vulkan/liverpool_vk.h"
#include "video_core/renderer_vulkan/vk_draw_state.h"

enum {
    KNOWN_VIEWPORTS = 1u << 0,
    KNOWN_SCISSORS = 1u << 1,
    KNOWN_DEPTH_TEST = 1u << 2,
    KNOWN_DEPTH_WRITE = 1u << 3,
    KNOWN_DEPTH_COMPARE = 1u << 4,
    KNOWN_BOUNDS_TEST = 1u << 5,
    KNOWN_BOUNDS = 1u << 6,
    KNOWN_BIAS_ON = 1u << 7,
    KNOWN_BIAS = 1u << 8,
    KNOWN_STENCIL_TEST = 1u << 9,
    KNOWN_STENCIL = 1u << 10,
    KNOWN_RESTART = 1u << 11,
    KNOWN_DISCARD = 1u << 12,
    KNOWN_CULL_MODE = 1u << 13,
    KNOWN_FRONT_FACE = 1u << 14,
    KNOWN_BLEND = 1u << 15,
    KNOWN_WRITE_MASKS = 1u << 16,
    KNOWN_LINE_WIDTH = 1u << 17,
    KNOWN_LOOPS = 1u << 18,
    KNOWN_SAMPLES = 1u << 19,
    KNOWN_VERTEX_INPUTS = 1u << 20,
    KNOWN_PIPELINE = 1u << 21,
    KNOWN_VERTEX_BUFFERS = 1u << 22,
    KNOWN_INDEX_BUFFER = 1u << 23,
    KNOWN_TOPOLOGY = 1u << 24,
    KNOWN_BLENDS = 1u << 25
};

void vk_draw_states_init(vk_draw_states_t* states, int has_depth_bounds, int has_write_masks,
                         int has_blends, int has_loops) {
    memset(states, 0, sizeof(*states));
    states->has_depth_bounds = has_depth_bounds != 0;
    states->has_write_masks = has_write_masks != 0;
    states->has_blends = has_blends != 0;
    states->has_loops = has_loops != 0;
}

void vk_draw_states_forget(vk_draw_states_t* states) {
    states->known = 0;
}

/* Whether @had, of the kind @bit, is not known to be @wanted. It is after. */
static int draw_state_differs(vk_draw_states_t* states, uint32_t bit, void* had, const void* wanted,
                              size_t size) {
    if ((states->known & bit) && memcmp(had, wanted, size) == 0) {
        return 0;
    }
    memcpy(had, wanted, size);
    states->known |= bit;
    return 1;
}
#define DIFFERS(bit, field)                                                                        \
    draw_state_differs(states, bit, &states->had.field, &wanted->field, sizeof(wanted->field))

/* The faces a value is to be set for: those it is new for, or both when it is the same then */
static VkStencilFaceFlags draw_state_faces(int is_known, const uint32_t had[2],
                                           const uint32_t wanted[2]) {
    return (!is_known || had[0] != wanted[0] ? (VkStencilFaceFlags)VK_STENCIL_FACE_FRONT_BIT : 0) |
           (!is_known || had[1] != wanted[1] ? (VkStencilFaceFlags)VK_STENCIL_FACE_BACK_BIT : 0);
}

typedef void(VKAPI_PTR* draw_state_stencil_fn)(VkCommandBuffer cmd, VkStencilFaceFlags faces,
                                               uint32_t value);

static void draw_state_stencil_value(VkCommandBuffer cmd, draw_state_stencil_fn set, int is_known,
                                     uint32_t had_front, uint32_t had_back, uint32_t front,
                                     uint32_t back) {
    uint32_t had[2];
    uint32_t wanted[2];
    VkStencilFaceFlags faces;
    had[0] = had_front;
    had[1] = had_back;
    wanted[0] = front;
    wanted[1] = back;
    faces = draw_state_faces(is_known, had, wanted);
    if (faces == 0) {
        return;
    }
    if (front == back) {
        set(cmd, faces, front);
        return;
    }
    if (faces & VK_STENCIL_FACE_FRONT_BIT) {
        set(cmd, VK_STENCIL_FACE_FRONT_BIT, front);
    }
    if (faces & VK_STENCIL_FACE_BACK_BIT) {
        set(cmd, VK_STENCIL_FACE_BACK_BIT, back);
    }
}

static int draw_state_same_ops(const vk_draw_stencil_t* a, const vk_draw_stencil_t* b) {
    return a->fail == b->fail && a->pass == b->pass && a->depth_fail == b->depth_fail &&
           a->compare == b->compare;
}

static void draw_state_stencil(vk_draw_states_t* states, const vk_draw_stencil_t* wanted,
                               VkCommandBuffer cmd) {
    vk_draw_stencil_t* const had = states->had.stencil;
    const int is_known = (states->known & KNOWN_STENCIL) != 0;
    VkStencilFaceFlags faces;
    if (is_known && memcmp(had, wanted, 2u * sizeof(*wanted)) == 0) {
        return;
    }
    faces = (!is_known || !draw_state_same_ops(&had[0], &wanted[0])
                 ? (VkStencilFaceFlags)VK_STENCIL_FACE_FRONT_BIT
                 : 0) |
            (!is_known || !draw_state_same_ops(&had[1], &wanted[1])
                 ? (VkStencilFaceFlags)VK_STENCIL_FACE_BACK_BIT
                 : 0);
    if (faces == VK_STENCIL_FACE_FRONT_AND_BACK && draw_state_same_ops(&wanted[0], &wanted[1])) {
        vkCmdSetStencilOp(cmd, faces, wanted[0].fail, wanted[0].pass, wanted[0].depth_fail,
                          wanted[0].compare);
    } else {
        if (faces & VK_STENCIL_FACE_FRONT_BIT) {
            vkCmdSetStencilOp(cmd, VK_STENCIL_FACE_FRONT_BIT, wanted[0].fail, wanted[0].pass,
                              wanted[0].depth_fail, wanted[0].compare);
        }
        if (faces & VK_STENCIL_FACE_BACK_BIT) {
            vkCmdSetStencilOp(cmd, VK_STENCIL_FACE_BACK_BIT, wanted[1].fail, wanted[1].pass,
                              wanted[1].depth_fail, wanted[1].compare);
        }
    }
    draw_state_stencil_value(cmd, vkCmdSetStencilReference, is_known, had[0].reference,
                             had[1].reference, wanted[0].reference, wanted[1].reference);
    draw_state_stencil_value(cmd, vkCmdSetStencilWriteMask, is_known, had[0].write_mask,
                             had[1].write_mask, wanted[0].write_mask, wanted[1].write_mask);
    draw_state_stencil_value(cmd, vkCmdSetStencilCompareMask, is_known, had[0].compare_mask,
                             had[1].compare_mask, wanted[0].compare_mask, wanted[1].compare_mask);
    memcpy(had, wanted, 2u * sizeof(*wanted));
    states->known |= KNOWN_STENCIL;
}

static void draw_state_samples(vk_draw_states_t* states, const vk_draw_state_t* wanted,
                               VkCommandBuffer cmd) {
    vk_draw_state_t* const had = &states->had;
    const uint32_t count =
        (uint32_t)wanted->sample_grid * wanted->sample_grid * wanted->sample_count;
    VkSampleLocationEXT locations[VK_DRAW_STATE_SAMPLE_LOCS / 2u];
    VkSampleLocationsInfoEXT info;
    uint32_t i;
    if (count == 0 || count > VK_DRAW_STATE_SAMPLE_LOCS / 2u ||
        ((states->known & KNOWN_SAMPLES) && had->sample_grid == wanted->sample_grid &&
         had->sample_count == wanted->sample_count &&
         memcmp(had->sample_locs, wanted->sample_locs, count * 2u) == 0)) {
        return;
    }
    for (i = 0; i < count; i++) {
        locations[i].x = wanted->sample_locs[i * 2u] / 16.0f;
        locations[i].y = wanted->sample_locs[i * 2u + 1u] / 16.0f;
    }
    memset(&info, 0, sizeof(info));
    info.sType = VK_STRUCTURE_TYPE_SAMPLE_LOCATIONS_INFO_EXT;
    info.sampleLocationsPerPixel = (VkSampleCountFlagBits)wanted->sample_count;
    info.sampleLocationGridSize.width = wanted->sample_grid;
    info.sampleLocationGridSize.height = wanted->sample_grid;
    info.sampleLocationsCount = count;
    info.pSampleLocations = locations;
    vkCmdSetSampleLocationsEXT(cmd, &info);
    had->sample_grid = wanted->sample_grid;
    had->sample_count = wanted->sample_count;
    memcpy(had->sample_locs, wanted->sample_locs, count * 2u);
    states->known |= KNOWN_SAMPLES;
}

/* Each target's blend. Of one that is off only that is said, once it was given another. */
static void draw_state_blends(vk_draw_states_t* states, const vk_draw_state_t* wanted,
                              VkCommandBuffer cmd) {
    VkBool32 enables[VK_DRAW_STATE_TARGETS];
    VkColorBlendEquationEXT equations[VK_DRAW_STATE_TARGETS];
    uint32_t i;
    int is_on = !(states->known & KNOWN_BLENDS);
    for (i = 0; i < VK_DRAW_STATE_TARGETS; i++) {
        VkPipelineColorBlendAttachmentState blend;
        liverpool_vk_blend(wanted->blends[i], 0, &blend);
        enables[i] = blend.blendEnable;
        equations[i].srcColorBlendFactor = blend.srcColorBlendFactor;
        equations[i].dstColorBlendFactor = blend.dstColorBlendFactor;
        equations[i].colorBlendOp = blend.colorBlendOp;
        equations[i].srcAlphaBlendFactor = blend.srcAlphaBlendFactor;
        equations[i].dstAlphaBlendFactor = blend.dstAlphaBlendFactor;
        equations[i].alphaBlendOp = blend.alphaBlendOp;
        is_on |= AMDGPU_BLEND_IS_ON(wanted->blends[i]) != 0;
    }
    vkCmdSetColorBlendEnableEXT(cmd, 0, VK_DRAW_STATE_TARGETS, enables);
    if (is_on) {
        vkCmdSetColorBlendEquationEXT(cmd, 0, VK_DRAW_STATE_TARGETS, equations);
    }
}

void vk_draw_states_set(vk_draw_states_t* states, const vk_draw_state_t* wanted,
                        VkCommandBuffer cmd) {
    const uint32_t count = wanted->viewport_count;
    if (states->had.viewport_count != count) {
        states->had.viewport_count = count;
        states->known &= ~(uint32_t)(KNOWN_VIEWPORTS | KNOWN_SCISSORS);
    }
    if (draw_state_differs(states, KNOWN_VIEWPORTS, states->had.viewports, wanted->viewports,
                           count * sizeof(wanted->viewports[0]))) {
        vkCmdSetViewportWithCount(cmd, count, wanted->viewports);
    }
    if (draw_state_differs(states, KNOWN_SCISSORS, states->had.scissors, wanted->scissors,
                           count * sizeof(wanted->scissors[0]))) {
        vkCmdSetScissorWithCount(cmd, count, wanted->scissors);
    }
    if (DIFFERS(KNOWN_DEPTH_TEST, has_depth_test)) {
        vkCmdSetDepthTestEnable(cmd, wanted->has_depth_test);
    }
    if (wanted->has_depth_test) {
        if (DIFFERS(KNOWN_DEPTH_WRITE, writes_depth)) {
            vkCmdSetDepthWriteEnable(cmd, wanted->writes_depth);
        }
        if (DIFFERS(KNOWN_DEPTH_COMPARE, depth_compare)) {
            vkCmdSetDepthCompareOp(cmd, wanted->depth_compare);
        }
    } else if (!(states->known & KNOWN_DEPTH_WRITE)) {
        /* It has to be set, if to nothing */
        states->had.writes_depth = VK_FALSE;
        states->known |= KNOWN_DEPTH_WRITE;
        vkCmdSetDepthWriteEnable(cmd, VK_FALSE);
    }
    if (states->has_depth_bounds) {
        if (DIFFERS(KNOWN_BOUNDS_TEST, has_depth_bounds)) {
            vkCmdSetDepthBoundsTestEnable(cmd, wanted->has_depth_bounds);
        }
        if (wanted->has_depth_bounds && DIFFERS(KNOWN_BOUNDS, depth_bounds)) {
            vkCmdSetDepthBounds(cmd, wanted->depth_bounds[0], wanted->depth_bounds[1]);
        }
    }
    if (DIFFERS(KNOWN_BIAS_ON, has_depth_bias)) {
        vkCmdSetDepthBiasEnable(cmd, wanted->has_depth_bias);
    }
    if (wanted->has_depth_bias && DIFFERS(KNOWN_BIAS, depth_bias)) {
        vkCmdSetDepthBias(cmd, wanted->depth_bias.constant, wanted->depth_bias.clamp,
                          wanted->depth_bias.slope);
    }
    if (DIFFERS(KNOWN_STENCIL_TEST, has_stencil_test)) {
        vkCmdSetStencilTestEnable(cmd, wanted->has_stencil_test);
    }
    if (wanted->has_stencil_test) {
        draw_state_stencil(states, wanted->stencil, cmd);
    }
    if (DIFFERS(KNOWN_RESTART, restarts_primitives)) {
        vkCmdSetPrimitiveRestartEnable(cmd, wanted->restarts_primitives);
    }
    if (DIFFERS(KNOWN_DISCARD, discards_all)) {
        vkCmdSetRasterizerDiscardEnable(cmd, wanted->discards_all);
    }
    if (DIFFERS(KNOWN_CULL_MODE, cull_mode)) {
        vkCmdSetCullMode(cmd, wanted->cull_mode);
    }
    if (DIFFERS(KNOWN_FRONT_FACE, front_face)) {
        vkCmdSetFrontFace(cmd, wanted->front_face);
    }
    if (DIFFERS(KNOWN_BLEND, blend_constants)) {
        vkCmdSetBlendConstants(cmd, wanted->blend_constants);
    }
    if (states->has_write_masks && DIFFERS(KNOWN_WRITE_MASKS, write_masks)) {
        vkCmdSetColorWriteMaskEXT(cmd, 0, VK_DRAW_STATE_TARGETS, wanted->write_masks);
    }
    if (states->has_blends) {
        const uint32_t known = states->known & KNOWN_BLENDS;
        if (!known || memcmp(states->had.blends, wanted->blends, sizeof(wanted->blends)) != 0) {
            draw_state_blends(states, wanted, cmd);
            memcpy(states->had.blends, wanted->blends, sizeof(wanted->blends));
            states->known |= KNOWN_BLENDS;
        }
    }
    if (DIFFERS(KNOWN_TOPOLOGY, topology)) {
        vkCmdSetPrimitiveTopology(cmd, wanted->topology);
    }
    if (DIFFERS(KNOWN_LINE_WIDTH, line_width)) {
        vkCmdSetLineWidth(cmd, wanted->line_width);
    }
    if (states->has_loops && DIFFERS(KNOWN_LOOPS, loop_aspects)) {
        vkCmdSetAttachmentFeedbackLoopEnableEXT(cmd, wanted->loop_aspects);
    }
    draw_state_samples(states, wanted, cmd);
}

int vk_draw_states_new_vertex_inputs(vk_draw_states_t* states,
                                     const VkVertexInputBindingDescription2EXT* bindings,
                                     const VkVertexInputAttributeDescription2EXT* attributes,
                                     uint32_t count) {
    int is_new = !(states->known & KNOWN_VERTEX_INPUTS) || states->vertex_input_count != count;
    uint32_t i;
    for (i = 0; i < count; i++) {
        vk_draw_vertex_input_t* const had = &states->vertex_inputs[i];
        vk_draw_vertex_input_t input;
        input.stride = bindings[i].stride;
        input.input_rate = (uint32_t)bindings[i].inputRate;
        input.divisor = bindings[i].divisor;
        input.format = (uint32_t)attributes[i].format;
        if (memcmp(had, &input, sizeof(input)) != 0) {
            *had = input;
            is_new = 1;
        }
    }
    states->vertex_input_count = count;
    states->known |= KNOWN_VERTEX_INPUTS;
    return is_new;
}

int vk_draw_states_new_pipeline(vk_draw_states_t* states, VkPipeline pipeline) {
    return draw_state_differs(states, KNOWN_PIPELINE, &states->pipeline, &pipeline,
                              sizeof(pipeline));
}

int vk_draw_states_new_vertex_buffers(vk_draw_states_t* states, const VkBuffer* buffers,
                                      const VkDeviceSize* offsets, uint32_t count) {
    const int is_known = (states->known & KNOWN_VERTEX_BUFFERS) != 0;
    if (is_known && count <= states->vertex_buffer_count &&
        memcmp(states->vertex_buffers, buffers, count * sizeof(*buffers)) == 0 &&
        memcmp(states->vertex_offsets, offsets, count * sizeof(*offsets)) == 0) {
        return 0;
    }
    memcpy(states->vertex_buffers, buffers, count * sizeof(*buffers));
    memcpy(states->vertex_offsets, offsets, count * sizeof(*offsets));
    if (!is_known || states->vertex_buffer_count < count) {
        states->vertex_buffer_count = count;
    }
    states->known |= KNOWN_VERTEX_BUFFERS;
    return 1;
}

int vk_draw_states_new_index_buffer(vk_draw_states_t* states, VkBuffer buffer, VkDeviceSize offset,
                                    VkDeviceSize size, VkIndexType type) {
    if ((states->known & KNOWN_INDEX_BUFFER) && states->index_buffer == buffer &&
        states->index_offset == offset && states->index_size == size &&
        states->index_type == type) {
        return 0;
    }
    states->index_buffer = buffer;
    states->index_offset = offset;
    states->index_size = size;
    states->index_type = type;
    states->known |= KNOWN_INDEX_BUFFER;
    return 1;
}
