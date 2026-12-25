/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The motion pass: from every visible pixel of a frame, the way back to where it was the frame
 * before, for the frontend's temporal upscaler (docs/temporal_upscaler.md).
 *
 * The game's draws into the frame's depth target store where their vertices landed
 * (spv_positions.h) and are noted here. When the frame is done they are drawn once more, by
 * two shaders of the core's own (host_spirv_motion_vert, _frag), from the positions stored
 * this frame and the ones the matching draws stored the frame before (draw_match.h), where
 * the depth is equal: into an image of two half floats a pixel.
 *
 * One pipeline for each kind of depth buffer and clip space, made when first met. No
 * allocation while frames are drawn. One thread's (the one that records the draws). */

#ifndef SHADPS4_VIDEO_CORE_RENDERER_VULKAN_VK_MOTION_H
#define SHADPS4_VIDEO_CORE_RENDERER_VULKAN_VK_MOTION_H

#include <stdint.h>

#include <vulkan/vulkan.h>

#include "video_core/host_shaders/host_spirv.h"

#ifdef __cplusplus
extern "C" {
#endif

#define VK_MOTION_FORMAT VK_FORMAT_R16G16_SFLOAT
#define VK_MOTION_MAX_PIPELINES 16u

/* A draw as it was made, but for its shaders: what decides which pixels it covers, and their
 * depth to the bit */
typedef struct vk_motion_draw {
    host_motion_push_t push; /* the runs; half the viewport is filled in from @viewport */
    VkViewport viewport;
    VkRect2D scissor;
    VkDeviceSize index_offset;
    VkBuffer index_buffer; /* none: a draw without indices */
    VkIndexType index_type;
    uint32_t count; /* of indices, or of vertices */
    uint32_t instances;
    uint32_t lowest_index; /* whose position is the run's first */
    float bias_constant;
    float bias_clamp;
    float bias_slope;
    uint8_t topology; /* VkPrimitiveTopology: a list, strip or fan of triangles */
    uint8_t cull_mode;
    uint8_t front_face;
    uint8_t restart;
    uint8_t bias;
    /* The pipeline's: these must be the game's pipeline's own */
    uint8_t clip_minus_w_to_w;
    uint8_t depth_clamp;
    uint8_t depth_clip;
} vk_motion_draw_t;

typedef struct vk_motion_pipeline {
    VkPipeline pipeline;
    uint32_t key;
} vk_motion_pipeline_t;

typedef struct vk_motion {
    VkDevice device;
    VkShaderModule vert;
    VkShaderModule frag;
    VkPipelineLayout layout;
    vk_motion_pipeline_t pipelines[VK_MOTION_MAX_PIPELINES];
    uint32_t num_pipelines;
    int has_clip_control; /* VK_EXT_depth_clip_control */
    int has_clip_enable;  /* VK_EXT_depth_clip_enable */
    vk_motion_draw_t* draws;
    uint32_t num_draws;
    uint32_t max_draws;
} vk_motion_t;

/* What the pass draws over and into: the frame's depth buffer (one sample a pixel, in a
 * layout it can be tested in, everything drawn into it done) and the motion image, whose
 * contents go. */
typedef struct vk_motion_target {
    VkImageView depth_view;
    VkImageLayout depth_layout;
    VkFormat depth_format;
    VkImage motion_image;
    VkImageView motion_view;
    uint32_t width;
    uint32_t height;
} vk_motion_target_t;

/* Returns 0, with nothing made, when there is no memory or the device will not make it */
int vk_motion_create(vk_motion_t* motion, VkDevice device, int has_clip_control,
                     int has_clip_enable, uint32_t max_draws);
void vk_motion_destroy(vk_motion_t* motion);

/* Room for another of the frame's draws, zeroed; NULL when there is none left */
vk_motion_draw_t* vk_motion_add(vk_motion_t* motion);

/* The pass, outside any other: the motion image is left to be copied from, nought where none
 * of the draws is seen. The draws stay noted. The stores into the positions before it are
 * waited for, and it is by those after it. Returns 0 when a pipeline could not be made:
 * those draws are left out. */
int vk_motion_record(vk_motion_t* motion, VkCommandBuffer cmd, const vk_motion_target_t* target);

/* The next frame's draws */
void vk_motion_clear(vk_motion_t* motion);

#ifdef __cplusplus
}
#endif

#endif
