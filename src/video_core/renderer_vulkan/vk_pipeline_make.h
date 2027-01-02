/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VK_PIPELINE_MAKE_H
#define VK_PIPELINE_MAKE_H

/* Making a pipeline's Vulkan objects: its descriptor set layout and pipeline
 * layout, which shader stages a graphics pipeline has, and the calls that
 * make a compute or a graphics pipeline of state that is already filled
 * (vk_pipeline_state.h). Vulkan's functions come from the caller. */

#include <stdint.h>

#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include <vulkan/vulkan.h>

#include "video_core/renderer_vulkan/vk_pipeline_state.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct vk_pipeline_make_fns {
    PFN_vkCreateDescriptorSetLayout set_layout;
    PFN_vkCreatePipelineLayout pipeline_layout;
    PFN_vkCreateComputePipelines compute;
    PFN_vkCreateGraphicsPipelines graphics;
} vk_pipeline_make_fns_t;

/* How far vk_pipeline_layouts_make got */
enum vk_pipeline_layouts_made {
    VK_PIPELINE_LAYOUTS_MADE,
    VK_PIPELINE_LAYOUTS_NO_SET_LAYOUT,
    VK_PIPELINE_LAYOUTS_NO_PIPELINE_LAYOUT
};

/* Whether a pipeline with @descriptor_count descriptors is bound with push
 * descriptors, of which the device takes fewer than @max_push_descriptors */
int vk_pipeline_pushes_descriptors(uint32_t descriptor_count, uint32_t max_push_descriptors);

/* The descriptor set layout of @bindings, one pushed if @pushes_descriptors,
 * and the pipeline layout with it and one range of @push_size bytes of push
 * constants for @stage_flags. Returns which was not made, its result in
 * *@result; a set layout made before a pipeline layout that was not is left
 * in *@set_layout for the caller to destroy. */
enum vk_pipeline_layouts_made vk_pipeline_layouts_make(
    const vk_pipeline_make_fns_t* fns, VkDevice device,
    const VkDescriptorSetLayoutBinding* bindings, uint32_t binding_count, int pushes_descriptors,
    VkShaderStageFlags stage_flags, uint32_t push_size, VkDescriptorSetLayout* set_layout,
    VkPipelineLayout* pipeline_layout, VkResult* result);

/* The compute pipeline of @module with @layout. @has_subgroup_size_64: the
 * device can be held to subgroups of 64, as the console's are. */
VkResult vk_pipeline_compute_make(const vk_pipeline_make_fns_t* fns, VkDevice device,
                                  VkPipelineCache cache, VkShaderModule module,
                                  VkPipelineLayout layout, int has_subgroup_size_64,
                                  VkPipeline* pipeline);

/* Where a graphics pipeline's stage comes from */
enum vk_pipeline_shader_from {
    /* The stage is not there */
    VK_PIPELINE_SHADER_FROM_NONE,
    /* The game's shader */
    VK_PIPELINE_SHADER_FROM_GAME,
    /* One the core writes: the hull and domain shaders that make the console's
     * rectangles and quads, the pixel shader of a draw with none whose vertex
     * shader writes clip distances */
    VK_PIPELINE_SHADER_FROM_CORE
};

/* A graphics pipeline's stages in the order they are given to Vulkan */
enum vk_pipeline_graphics_stage {
    VK_PIPELINE_GRAPHICS_VERTEX,
    VK_PIPELINE_GRAPHICS_GEOMETRY,
    VK_PIPELINE_GRAPHICS_HULL,
    VK_PIPELINE_GRAPHICS_DOMAIN,
    VK_PIPELINE_GRAPHICS_PIXEL,
    VK_PIPELINE_GRAPHICS_STAGES
};

typedef struct vk_pipeline_stage_plan {
    /* enum vk_pipeline_shader_from of each */
    uint8_t sources[VK_PIPELINE_GRAPHICS_STAGES];
} vk_pipeline_stage_plan_t;

/* Which stages a graphics pipeline has. @has_*: the game has a shader for the
 * stage. @is_patch_list: the primitives are rectangles or quads, which the
 * host draws as patches. @has_clip_distances: the vertex shader hands on clip
 * distances. */
void vk_pipeline_stage_plan(vk_pipeline_stage_plan_t* plan, int has_vertex, int has_geometry,
                            int has_hull, int has_domain, int has_pixel, int is_patch_list,
                            int has_clip_distances);

/* The stage bit of a enum vk_pipeline_graphics_stage */
VkShaderStageFlagBits vk_pipeline_graphics_stage_bit(uint32_t stage);

/* The stages a graphics pipeline is made with */
typedef struct vk_pipeline_stages {
    VkPipelineShaderStageCreateInfo stages[VK_PIPELINE_GRAPHICS_STAGES];
    uint32_t count;
    VkPipelineShaderStageRequiredSubgroupSizeCreateInfo subgroup_size;
} vk_pipeline_stages_t;

/* Begins with none. @has_subgroup_size_64 as for a compute pipeline. The
 * stages point into @stages: it stays where it is until the pipeline is made. */
void vk_pipeline_stages_begin(vk_pipeline_stages_t* stages, int has_subgroup_size_64);
/* Adds @module as the stage @stage_bit; its entry point is "main" */
void vk_pipeline_stages_add(vk_pipeline_stages_t* stages, VkShaderStageFlagBits stage_bit,
                            VkShaderModule module);

/* The vertex input a pipeline is made with where the device cannot set it at
 * each draw */
typedef struct vk_pipeline_vertex_input {
    VkPipelineVertexInputStateCreateInfo state;
    VkPipelineVertexInputDivisorStateCreateInfo divisor_state;
} vk_pipeline_vertex_input_t;

/* Of what vk_pipeline_vertex_inputs_fixed wrote, which is pointed at, not
 * copied. The divisors are left out where there are none. */
void vk_pipeline_vertex_input_fill(vk_pipeline_vertex_input_t* input,
                                   const VkVertexInputAttributeDescription* attributes,
                                   const VkVertexInputBindingDescription* bindings, uint32_t count,
                                   const VkVertexInputBindingDivisorDescriptionEXT* divisors,
                                   uint32_t divisor_count);

/* The graphics pipeline of @state (vk_pipeline_state_fill), @stages and
 * @layout. @vertex_input is null where the device sets the vertex input at
 * each draw. */
VkResult vk_pipeline_graphics_make(const vk_pipeline_make_fns_t* fns, VkDevice device,
                                   VkPipelineCache cache, const vk_pipeline_state_t* state,
                                   const vk_pipeline_host_t* host,
                                   const vk_pipeline_stages_t* stages,
                                   const vk_pipeline_vertex_input_t* vertex_input,
                                   VkPipelineLayout layout, VkPipeline* pipeline);

#ifdef __cplusplus
}
#endif

#endif /* VK_PIPELINE_MAKE_H */
