/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef VK_PIPELINE_STATE_H
#define VK_PIPELINE_STATE_H

/* The state a graphics pipeline is made with that is not its shaders or its
 * vertex input: how primitives are assembled and rasterized, the samples,
 * what is set for each draw instead, the targets' formats and the blends.
 * All of it follows from the pipeline's key and from what the device has. */

#include <stdint.h>

#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include <vulkan/vulkan.h>

#include "video_core/amdgpu/graphics_key.h"

#ifdef __cplusplus
extern "C" {
#endif

/* What the device has that a pipeline's state goes by */
typedef struct vk_pipeline_host {
    uint8_t has_provoking_vertex;
    uint8_t has_depth_clip_enable;
    uint8_t has_depth_clip_control;
    uint8_t has_depth_bounds;
    uint8_t has_dynamic_write_mask;
    uint8_t has_dynamic_blend;
    /* (all of VK_EXT_extended_dynamic_state3 that is used) */
    uint8_t has_dynamic_state_3;
    uint8_t has_dynamic_vertex_input;
    uint8_t has_logic_op;
    uint8_t has_mixed_depth_samples;
    /* The sample counts its colour and its depth targets can have */
    VkSampleCountFlags color_sample_counts;
    VkSampleCountFlags depth_sample_counts;
} vk_pipeline_host_t;

/* The most states set for each draw */
#define VK_PIPELINE_DYNAMIC_STATES 32

typedef struct vk_pipeline_state {
    VkPipelineInputAssemblyStateCreateInfo input_assembly;
    VkPipelineTessellationStateCreateInfo tessellation;
    VkPipelineRasterizationStateCreateInfo rasterization;
    VkPipelineRasterizationProvokingVertexStateCreateInfoEXT provoking_vertex;
    VkPipelineRasterizationDepthClipStateCreateInfoEXT depth_clip;
    VkPipelineViewportStateCreateInfo viewport;
    VkPipelineViewportDepthClipControlCreateInfoEXT clip_control;
    VkPipelineMultisampleStateCreateInfo multisample;
    VkPipelineSampleLocationsStateCreateInfoEXT sample_locations;
    VkPipelineDynamicStateCreateInfo dynamic;
    VkDynamicState dynamic_states[VK_PIPELINE_DYNAMIC_STATES];
    VkPipelineRenderingCreateInfo rendering;
    VkFormat color_formats[GCN_RUNTIME_TARGETS];
    VkAttachmentSampleCountInfoAMD mixed_samples;
    VkSampleCountFlagBits color_samples[GCN_RUNTIME_TARGETS];
    VkPipelineColorBlendStateCreateInfo blend;
    VkPipelineColorBlendAttachmentState attachments[GCN_RUNTIME_TARGETS];
    /* (all of it is set for each draw; the pipeline has to have one on a device without
     * VK_EXT_extended_dynamic_state3) */
    VkPipelineDepthStencilStateCreateInfo depth_stencil;
} vk_pipeline_state_t;

/* The samples a pipeline of @key rasterizes with on @host */
VkSampleCountFlagBits vk_pipeline_samples(const amdgpu_graphics_key_t* key,
                                          const vk_pipeline_host_t* host);

/* Fills @state for a pipeline of @key on @host, and links it: the fields of
 * VkGraphicsPipelineCreateInfo point at @state's, which is not to move
 * afterwards. @samples is what it rasterizes with (vk_pipeline_samples, or
 * what was kept of it) and @shades_samples whether the pixel shader runs for
 * each. @depth_format and the @key->num_color_attachments formats at
 * @color_formats are the ones the device has for the targets.
 * @has_vertex_bindings: the pipeline is made with vertex buffers whose strides
 * are set for each draw. */
void vk_pipeline_state_fill(vk_pipeline_state_t* state, const amdgpu_graphics_key_t* key,
                            const vk_pipeline_host_t* host, VkSampleCountFlagBits samples,
                            int shades_samples, VkFormat depth_format,
                            const VkFormat* color_formats, int has_vertex_bindings);

/* What of @state VkGraphicsPipelineCreateInfo::pDepthStencilState is to be on @host */
const VkPipelineDepthStencilStateCreateInfo* vk_pipeline_state_depth_stencil(
    const vk_pipeline_state_t* state, const vk_pipeline_host_t* host);

/* The shader stage bit of what the shader is (@sw_stage, GCN_STAGE_*), 0 for none */
VkShaderStageFlagBits vk_pipeline_stage_bit(uint32_t sw_stage);

/* The most descriptor bindings one stage has */
#define VK_PIPELINE_STAGE_BINDINGS (GCN_BUFFERS_MAX + GCN_IMAGES_MAX + GCN_SAMPLERS_MAX)

/* How many descriptor set layout bindings the stage @info has */
uint32_t vk_pipeline_stage_binding_count(const gcn_info_t* info);

/* The descriptor set layout's bindings for the stage @info, for the shader
 * stages @stage_bits, into @bindings, which has room for
 * vk_pipeline_stage_binding_count of them: its buffers, every one a storage buffer, then
 * its images, a written one a storage image, then its samplers, numbered
 * from *@binding on, which is moved past them. @flat is the stage's flat
 * buffer, which says how many levels an image bound level by level has.
 * Returns how many bindings were written. */
uint32_t vk_pipeline_stage_bindings(const gcn_info_t* info, const uint32_t* flat,
                                    VkShaderStageFlags stage_bits, uint32_t* binding,
                                    VkDescriptorSetLayoutBinding* bindings);

/* As many vertex inputs as a fetch shader has attributes */
#define VK_PIPELINE_VERTEX_INPUTS GCN_FETCH_ATTRIBUTES_MAX

/* The vertex inputs of the fetch shader @fetch, whose vertex shader is @info
 * with the user data @user_data: one attribute and one binding for each of
 * its attributes, numbered as they are, with the V#'s stride and format (the
 * nearest the host has a name for). The instance step rates are @step_rate_0
 * and @step_rate_1. All the arrays have room for VK_PIPELINE_VERTEX_INPUTS.
 * Returns how many attributes, which is how many bindings, there are: none
 * where there is no fetch shader.
 *
 * _fixed is for a pipeline made with them: a binding stepped by instance has
 * its divisor in @divisors, *@divisor_count of them.
 * _dynamic is for VK_EXT_vertex_input_dynamic_state, whose bindings have their
 * divisor in them, and it gives each attribute's V# in @sharps too, which a
 * draw binds its vertex buffers by. */
uint32_t vk_pipeline_vertex_inputs_fixed(const gcn_info_t* info, const uint32_t* user_data,
                                         const gcn_fetch_t* fetch, uint32_t step_rate_0,
                                         uint32_t step_rate_1,
                                         VkVertexInputAttributeDescription* attributes,
                                         VkVertexInputBindingDescription* bindings,
                                         VkVertexInputBindingDivisorDescriptionEXT* divisors,
                                         uint32_t* divisor_count);
uint32_t vk_pipeline_vertex_inputs_dynamic(const gcn_info_t* info, const uint32_t* user_data,
                                           const gcn_fetch_t* fetch, uint32_t step_rate_0,
                                           uint32_t step_rate_1,
                                           VkVertexInputAttributeDescription2EXT* attributes,
                                           VkVertexInputBindingDescription2EXT* bindings,
                                           gcn_vsharp_t* sharps);

#ifdef __cplusplus
}
#endif

#endif /* VK_PIPELINE_STATE_H */
