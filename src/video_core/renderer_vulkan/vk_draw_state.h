/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* What is set beside a pipeline for a draw, and what the command buffer has of that from the draws
 * before: only what is other than it has is set. */

#ifndef SHADPS4_RENDERER_VULKAN_VK_DRAW_STATE_H
#define SHADPS4_RENDERER_VULKAN_VK_DRAW_STATE_H

#include <retro_common_api.h>
#include <stdint.h>
#include <vulkan/vulkan.h>

RETRO_BEGIN_DECLS

#define VK_DRAW_STATE_VIEWPORTS 16u
#define VK_DRAW_STATE_TARGETS 8u
#define VK_DRAW_STATE_VERTEX_INPUTS 32u
#define VK_DRAW_STATE_SAMPLE_LOCS 64u

typedef struct vk_draw_stencil {
    VkStencilOp fail;
    VkStencilOp pass;
    VkStencilOp depth_fail;
    VkCompareOp compare;
    uint32_t reference;
    uint32_t write_mask;
    uint32_t compare_mask;
} vk_draw_stencil_t;

typedef struct vk_draw_depth_bias {
    float constant;
    float clamp;
    float slope;
} vk_draw_depth_bias_t;

/* All of it is to be said, but for what is of a test that is off */
typedef struct vk_draw_state {
    uint32_t viewport_count; /* 1 or more */
    VkViewport viewports[VK_DRAW_STATE_VIEWPORTS];
    VkRect2D scissors[VK_DRAW_STATE_VIEWPORTS];
    VkBool32 has_depth_test;
    VkBool32 writes_depth; /* with that */
    VkCompareOp depth_compare;
    VkBool32 has_depth_bounds;
    float depth_bounds[2];
    VkBool32 has_depth_bias;
    vk_draw_depth_bias_t depth_bias;
    VkBool32 has_stencil_test;
    vk_draw_stencil_t stencil[2]; /* the front's, the back's */
    VkBool32 restarts_primitives;
    VkBool32 discards_all;
    VkCullModeFlags cull_mode;
    VkFrontFace front_face;
    float blend_constants[4];
    VkColorComponentFlags write_masks[VK_DRAW_STATE_TARGETS];
    uint32_t blends[VK_DRAW_STATE_TARGETS]; /* amdgpu_blend_of */
    VkPrimitiveTopology topology;           /* of the class the pipeline is for */
    float line_width;
    VkImageAspectFlags loop_aspects;
    /* The samples' places: the side of the block of pixels they are for (0: the device's own),
     * how many a pixel has, and an x and a y for each in sixteenths of a pixel */
    uint8_t sample_grid;
    uint8_t sample_count;
    uint8_t sample_locs[VK_DRAW_STATE_SAMPLE_LOCS];
} vk_draw_state_t;

/* What of a draw's state the registers at @regs say by themselves, into @draw: the depth test,
 * its bounds and its bias, the stencil test, which faces are culled and which way round they
 * are, whether all is discarded, the blend constants, the topology and a line's width. The rest
 * of @draw is left as it is. @depth_bits: of the host's depth buffer (AMDGPU_DEPTH_IS_FLOAT for a
 * float), which the bias is in steps of. Returns 0 where the stencil test is one a host has no
 * equal of, and what is nearest is set. */
int vk_draw_state_of_registers(const uint32_t* regs, uint32_t depth_bits, vk_draw_state_t* draw);

typedef struct vk_draw_vertex_input {
    uint32_t stride;
    uint32_t input_rate;
    uint32_t divisor;
    uint32_t format;
} vk_draw_vertex_input_t;

/* Of a command buffer */
typedef struct vk_draw_states {
    uint32_t known; /* a bit for each thing below that was set */
    vk_draw_state_t had;
    vk_draw_vertex_input_t vertex_inputs[VK_DRAW_STATE_VERTEX_INPUTS];
    uint32_t vertex_input_count;
    VkPipeline pipeline;
    VkBuffer vertex_buffers[VK_DRAW_STATE_VERTEX_INPUTS];
    VkDeviceSize vertex_offsets[VK_DRAW_STATE_VERTEX_INPUTS];
    uint32_t vertex_buffer_count;
    VkBuffer index_buffer;
    VkDeviceSize index_offset;
    VkDeviceSize index_size;
    VkIndexType index_type;
    /* What the device has: the rest is not set */
    uint8_t has_depth_bounds;
    uint8_t has_write_masks;
    uint8_t has_blends;
    uint8_t has_loops;
} vk_draw_states_t;

void vk_draw_states_init(vk_draw_states_t* states, int has_depth_bounds, int has_write_masks,
                         int has_blends, int has_loops);
/* Another command buffer, or something else set things in it */
void vk_draw_states_forget(vk_draw_states_t* states);

void vk_draw_states_set(vk_draw_states_t* states, const vk_draw_state_t* wanted,
                        VkCommandBuffer cmd);

/* Whether these are other than it has. If so it is taken to have them from here on: the caller sets
 * them. Vertex input i is of binding and location i, at offset 0. Of buffers fewer than it has are
 * as good. */
int vk_draw_states_new_vertex_inputs(vk_draw_states_t* states,
                                     const VkVertexInputBindingDescription2EXT* bindings,
                                     const VkVertexInputAttributeDescription2EXT* attributes,
                                     uint32_t count);
int vk_draw_states_new_pipeline(vk_draw_states_t* states, VkPipeline pipeline);
int vk_draw_states_new_vertex_buffers(vk_draw_states_t* states, const VkBuffer* buffers,
                                      const VkDeviceSize* offsets, uint32_t count);
int vk_draw_states_new_index_buffer(vk_draw_states_t* states, VkBuffer buffer, VkDeviceSize offset,
                                    VkDeviceSize size, VkIndexType type);

RETRO_END_DECLS

#endif
