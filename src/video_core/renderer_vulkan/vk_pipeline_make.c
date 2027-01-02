/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <string.h>

#include "video_core/renderer_vulkan/vk_pipeline_make.h"

/* The console's subgroups */
#define PIPELINE_SUBGROUP_SIZE 64u

int vk_pipeline_pushes_descriptors(uint32_t descriptor_count, uint32_t max_push_descriptors) {
    return descriptor_count < max_push_descriptors;
}

enum vk_pipeline_layouts_made vk_pipeline_layouts_make(
    const vk_pipeline_make_fns_t* fns, VkDevice device,
    const VkDescriptorSetLayoutBinding* bindings, uint32_t binding_count, int pushes_descriptors,
    VkShaderStageFlags stage_flags, uint32_t push_size, VkDescriptorSetLayout* set_layout,
    VkPipelineLayout* pipeline_layout, VkResult* result) {
    VkDescriptorSetLayoutCreateInfo set_info;
    VkPushConstantRange push_constants;
    VkPipelineLayoutCreateInfo layout_info;

    memset(&set_info, 0, sizeof(set_info));
    set_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    set_info.flags =
        pushes_descriptors ? VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR : 0;
    set_info.bindingCount = binding_count;
    set_info.pBindings = bindings;
    *result = fns->set_layout(device, &set_info, 0, set_layout);
    if (*result != VK_SUCCESS) {
        return VK_PIPELINE_LAYOUTS_NO_SET_LAYOUT;
    }

    push_constants.stageFlags = stage_flags;
    push_constants.offset = 0;
    push_constants.size = push_size;
    memset(&layout_info, 0, sizeof(layout_info));
    layout_info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    layout_info.setLayoutCount = 1;
    layout_info.pSetLayouts = set_layout;
    layout_info.pushConstantRangeCount = 1;
    layout_info.pPushConstantRanges = &push_constants;
    *result = fns->pipeline_layout(device, &layout_info, 0, pipeline_layout);
    return *result == VK_SUCCESS ? VK_PIPELINE_LAYOUTS_MADE
                                 : VK_PIPELINE_LAYOUTS_NO_PIPELINE_LAYOUT;
}

static void pipeline_subgroup_size(VkPipelineShaderStageRequiredSubgroupSizeCreateInfo* info) {
    memset(info, 0, sizeof(*info));
    info->sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO;
    info->requiredSubgroupSize = PIPELINE_SUBGROUP_SIZE;
}

static void pipeline_stage(VkPipelineShaderStageCreateInfo* stage, VkShaderStageFlagBits stage_bit,
                           VkShaderModule module, const void* next) {
    memset(stage, 0, sizeof(*stage));
    stage->sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stage->pNext = next;
    stage->stage = stage_bit;
    stage->module = module;
    stage->pName = "main";
}

VkResult vk_pipeline_compute_make(const vk_pipeline_make_fns_t* fns, VkDevice device,
                                  VkPipelineCache cache, VkShaderModule module,
                                  VkPipelineLayout layout, int has_subgroup_size_64,
                                  VkPipeline* pipeline) {
    VkPipelineShaderStageRequiredSubgroupSizeCreateInfo subgroup_size;
    VkComputePipelineCreateInfo info;

    pipeline_subgroup_size(&subgroup_size);
    memset(&info, 0, sizeof(info));
    info.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    pipeline_stage(&info.stage, VK_SHADER_STAGE_COMPUTE_BIT, module,
                   has_subgroup_size_64 ? &subgroup_size : 0);
    info.layout = layout;
    return fns->compute(device, cache, 1, &info, 0, pipeline);
}

void vk_pipeline_stage_plan(vk_pipeline_stage_plan_t* plan, int has_vertex, int has_geometry,
                            int has_hull, int has_domain, int has_pixel, int is_patch_list,
                            int has_clip_distances) {
    const uint8_t patch_source =
        (uint8_t)(is_patch_list ? VK_PIPELINE_SHADER_FROM_CORE : VK_PIPELINE_SHADER_FROM_NONE);

    plan->sources[VK_PIPELINE_GRAPHICS_VERTEX] =
        (uint8_t)(has_vertex ? VK_PIPELINE_SHADER_FROM_GAME : VK_PIPELINE_SHADER_FROM_NONE);
    plan->sources[VK_PIPELINE_GRAPHICS_GEOMETRY] =
        (uint8_t)(has_geometry ? VK_PIPELINE_SHADER_FROM_GAME : VK_PIPELINE_SHADER_FROM_NONE);
    plan->sources[VK_PIPELINE_GRAPHICS_HULL] =
        has_hull ? (uint8_t)VK_PIPELINE_SHADER_FROM_GAME : patch_source;
    plan->sources[VK_PIPELINE_GRAPHICS_DOMAIN] =
        has_domain ? (uint8_t)VK_PIPELINE_SHADER_FROM_GAME : patch_source;
    plan->sources[VK_PIPELINE_GRAPHICS_PIXEL] =
        (uint8_t)(has_pixel ? VK_PIPELINE_SHADER_FROM_GAME
                            : (has_clip_distances ? VK_PIPELINE_SHADER_FROM_CORE
                                                  : VK_PIPELINE_SHADER_FROM_NONE));
}

VkShaderStageFlagBits vk_pipeline_graphics_stage_bit(uint32_t stage) {
    switch (stage) {
    case VK_PIPELINE_GRAPHICS_VERTEX:
        return VK_SHADER_STAGE_VERTEX_BIT;
    case VK_PIPELINE_GRAPHICS_GEOMETRY:
        return VK_SHADER_STAGE_GEOMETRY_BIT;
    case VK_PIPELINE_GRAPHICS_HULL:
        return VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT;
    case VK_PIPELINE_GRAPHICS_DOMAIN:
        return VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT;
    case VK_PIPELINE_GRAPHICS_PIXEL:
        return VK_SHADER_STAGE_FRAGMENT_BIT;
    default:
        return (VkShaderStageFlagBits)0;
    }
}

void vk_pipeline_stages_begin(vk_pipeline_stages_t* stages, int has_subgroup_size_64) {
    stages->count = 0;
    pipeline_subgroup_size(&stages->subgroup_size);
    if (!has_subgroup_size_64) {
        /* (read by vk_pipeline_stages_add as "not asked for") */
        stages->subgroup_size.requiredSubgroupSize = 0;
    }
}

void vk_pipeline_stages_add(vk_pipeline_stages_t* stages, VkShaderStageFlagBits stage_bit,
                            VkShaderModule module) {
    if (stages->count >= VK_PIPELINE_GRAPHICS_STAGES) {
        return;
    }
    pipeline_stage(&stages->stages[stages->count++], stage_bit, module,
                   stages->subgroup_size.requiredSubgroupSize ? &stages->subgroup_size : 0);
}

void vk_pipeline_vertex_input_fill(vk_pipeline_vertex_input_t* input,
                                   const VkVertexInputAttributeDescription* attributes,
                                   const VkVertexInputBindingDescription* bindings, uint32_t count,
                                   const VkVertexInputBindingDivisorDescriptionEXT* divisors,
                                   uint32_t divisor_count) {
    memset(input, 0, sizeof(*input));
    input->divisor_state.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_DIVISOR_STATE_CREATE_INFO;
    input->divisor_state.vertexBindingDivisorCount = divisor_count;
    input->divisor_state.pVertexBindingDivisors = divisors;
    input->state.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    input->state.pNext = divisor_count ? &input->divisor_state : 0;
    input->state.vertexBindingDescriptionCount = count;
    input->state.pVertexBindingDescriptions = bindings;
    input->state.vertexAttributeDescriptionCount = count;
    input->state.pVertexAttributeDescriptions = attributes;
}

VkResult vk_pipeline_graphics_make(const vk_pipeline_make_fns_t* fns, VkDevice device,
                                   VkPipelineCache cache, const vk_pipeline_state_t* state,
                                   const vk_pipeline_host_t* host,
                                   const vk_pipeline_stages_t* stages,
                                   const vk_pipeline_vertex_input_t* vertex_input,
                                   VkPipelineLayout layout, VkPipeline* pipeline) {
    VkGraphicsPipelineCreateInfo info;

    memset(&info, 0, sizeof(info));
    info.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    info.pNext = &state->rendering;
    info.stageCount = stages->count;
    info.pStages = stages->stages;
    info.pVertexInputState = vertex_input ? &vertex_input->state : 0;
    info.pInputAssemblyState = &state->input_assembly;
    info.pTessellationState = &state->tessellation;
    info.pViewportState = &state->viewport;
    info.pRasterizationState = &state->rasterization;
    info.pMultisampleState = &state->multisample;
    info.pDepthStencilState = vk_pipeline_state_depth_stencil(state, host);
    info.pColorBlendState = &state->blend;
    info.pDynamicState = &state->dynamic;
    info.layout = layout;
    return fns->graphics(device, cache, 1, &info, 0, pipeline);
}
