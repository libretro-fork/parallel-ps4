/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <stdlib.h>
#include <string.h>

#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include <vulkan/vulkan_symbol_wrapper.h>

#include "video_core/renderer_vulkan/vk_motion.h"

static VkShaderModule motion_module(VkDevice device, size_t (*make)(uint32_t*, size_t),
                                    uint32_t* words) {
    const size_t count = make(words, HOST_SPIRV_MAX_WORDS);
    VkShaderModuleCreateInfo info;
    VkShaderModule module = VK_NULL_HANDLE;
    memset(&info, 0, sizeof(info));
    info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    info.codeSize = count * sizeof(uint32_t);
    info.pCode = words;
    if (count == 0 || vkCreateShaderModule(device, &info, NULL, &module) != VK_SUCCESS) {
        return VK_NULL_HANDLE;
    }
    return module;
}

int vk_motion_create(vk_motion_t* motion, VkDevice device, int has_clip_control,
                     int has_clip_enable, uint32_t max_draws) {
    VkPushConstantRange range;
    VkPipelineLayoutCreateInfo layout;
    uint32_t* words;
    memset(motion, 0, sizeof(*motion));
    motion->device = device;
    motion->has_clip_control = has_clip_control;
    motion->has_clip_enable = has_clip_enable;
    motion->max_draws = max_draws;
    motion->draws = (vk_motion_draw_t*)malloc(max_draws * sizeof(vk_motion_draw_t));
    words = (uint32_t*)malloc(HOST_SPIRV_MAX_WORDS * sizeof(uint32_t));
    if (words) {
        motion->vert = motion_module(device, host_spirv_motion_vert, words);
        motion->frag = motion_module(device, host_spirv_motion_frag, words);
    }
    free(words);
    memset(&range, 0, sizeof(range));
    range.stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
    range.size = sizeof(host_motion_push_t);
    memset(&layout, 0, sizeof(layout));
    layout.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    layout.pushConstantRangeCount = 1;
    layout.pPushConstantRanges = &range;
    if (!motion->draws || !motion->vert || !motion->frag ||
        vkCreatePipelineLayout(device, &layout, NULL, &motion->layout) != VK_SUCCESS) {
        vk_motion_destroy(motion);
        return 0;
    }
    return 1;
}

void vk_motion_destroy(vk_motion_t* motion) {
    uint32_t i;
    if (!motion->device) {
        return;
    }
    for (i = 0; i < motion->num_pipelines; i++) {
        vkDestroyPipeline(motion->device, motion->pipelines[i].pipeline, NULL);
    }
    vkDestroyPipelineLayout(motion->device, motion->layout, NULL);
    vkDestroyShaderModule(motion->device, motion->vert, NULL);
    vkDestroyShaderModule(motion->device, motion->frag, NULL);
    free(motion->draws);
    memset(motion, 0, sizeof(*motion));
}

vk_motion_draw_t* vk_motion_add(vk_motion_t* motion) {
    vk_motion_draw_t* draw;
    if (motion->num_draws == motion->max_draws) {
        return NULL;
    }
    draw = &motion->draws[motion->num_draws++];
    memset(draw, 0, sizeof(*draw));
    return draw;
}

void vk_motion_clear(vk_motion_t* motion) {
    motion->num_draws = 0;
}

/* The pipeline for @draw over a depth buffer of @format */
static VkPipeline motion_make_pipeline(const vk_motion_t* motion, const vk_motion_draw_t* draw,
                                       VkFormat format) {
    static const VkDynamicState dynamic_states[] = {VK_DYNAMIC_STATE_VIEWPORT_WITH_COUNT,
                                                    VK_DYNAMIC_STATE_SCISSOR_WITH_COUNT,
                                                    VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY,
                                                    VK_DYNAMIC_STATE_CULL_MODE,
                                                    VK_DYNAMIC_STATE_FRONT_FACE,
                                                    VK_DYNAMIC_STATE_DEPTH_BIAS_ENABLE,
                                                    VK_DYNAMIC_STATE_PRIMITIVE_RESTART_ENABLE,
                                                    VK_DYNAMIC_STATE_DEPTH_BIAS};
    const VkFormat color_format = VK_MOTION_FORMAT;
    VkPipelineShaderStageCreateInfo stages[2];
    VkPipelineVertexInputStateCreateInfo vertex_input;
    VkPipelineInputAssemblyStateCreateInfo assembly;
    VkPipelineViewportDepthClipControlCreateInfoEXT clip_control;
    VkPipelineViewportStateCreateInfo viewport;
    VkPipelineRasterizationDepthClipStateCreateInfoEXT clip_enable;
    VkPipelineRasterizationStateCreateInfo raster;
    VkPipelineMultisampleStateCreateInfo multisample;
    VkPipelineDepthStencilStateCreateInfo depth;
    VkPipelineColorBlendAttachmentState blend_attachment;
    VkPipelineColorBlendStateCreateInfo blend;
    VkPipelineDynamicStateCreateInfo dynamic;
    VkPipelineRenderingCreateInfo rendering;
    VkGraphicsPipelineCreateInfo info;
    VkPipeline pipeline = VK_NULL_HANDLE;
    memset(stages, 0, sizeof(stages));
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = motion->vert;
    stages[0].pName = "main";
    stages[1] = stages[0];
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = motion->frag;
    memset(&vertex_input, 0, sizeof(vertex_input));
    vertex_input.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    memset(&assembly, 0, sizeof(assembly));
    assembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST; /* its class: the rest is set */
    memset(&clip_control, 0, sizeof(clip_control));
    clip_control.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_DEPTH_CLIP_CONTROL_CREATE_INFO_EXT;
    clip_control.negativeOneToOne = draw->clip_minus_w_to_w ? VK_TRUE : VK_FALSE;
    memset(&viewport, 0, sizeof(viewport));
    viewport.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    viewport.pNext = motion->has_clip_control ? &clip_control : NULL;
    memset(&clip_enable, 0, sizeof(clip_enable));
    clip_enable.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_DEPTH_CLIP_STATE_CREATE_INFO_EXT;
    clip_enable.depthClipEnable = draw->depth_clip ? VK_TRUE : VK_FALSE;
    memset(&raster, 0, sizeof(raster));
    raster.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    raster.pNext = motion->has_clip_enable ? &clip_enable : NULL;
    raster.depthClampEnable = draw->depth_clamp ? VK_TRUE : VK_FALSE;
    raster.polygonMode = VK_POLYGON_MODE_FILL;
    raster.lineWidth = 1.0f;
    memset(&multisample, 0, sizeof(multisample));
    multisample.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    memset(&depth, 0, sizeof(depth));
    depth.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    depth.depthTestEnable = VK_TRUE;
    depth.depthCompareOp = VK_COMPARE_OP_EQUAL;
    memset(&blend_attachment, 0, sizeof(blend_attachment));
    blend_attachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT;
    memset(&blend, 0, sizeof(blend));
    blend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    blend.attachmentCount = 1;
    blend.pAttachments = &blend_attachment;
    memset(&dynamic, 0, sizeof(dynamic));
    dynamic.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dynamic.dynamicStateCount = sizeof(dynamic_states) / sizeof(dynamic_states[0]);
    dynamic.pDynamicStates = dynamic_states;
    memset(&rendering, 0, sizeof(rendering));
    rendering.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
    rendering.colorAttachmentCount = 1;
    rendering.pColorAttachmentFormats = &color_format;
    rendering.depthAttachmentFormat = format;
    memset(&info, 0, sizeof(info));
    info.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    info.pNext = &rendering;
    info.stageCount = 2;
    info.pStages = stages;
    info.pVertexInputState = &vertex_input;
    info.pInputAssemblyState = &assembly;
    info.pViewportState = &viewport;
    info.pRasterizationState = &raster;
    info.pMultisampleState = &multisample;
    info.pDepthStencilState = &depth;
    info.pColorBlendState = &blend;
    info.pDynamicState = &dynamic;
    info.layout = motion->layout;
    if (vkCreateGraphicsPipelines(motion->device, VK_NULL_HANDLE, 1, &info, NULL, &pipeline) !=
        VK_SUCCESS) {
        return VK_NULL_HANDLE;
    }
    return pipeline;
}

static VkPipeline motion_pipeline(vk_motion_t* motion, const vk_motion_draw_t* draw,
                                  VkFormat format) {
    const uint32_t key = ((uint32_t)format << 3) | (draw->clip_minus_w_to_w ? 1u : 0u) |
                         (draw->depth_clamp ? 2u : 0u) | (draw->depth_clip ? 4u : 0u);
    vk_motion_pipeline_t* entry;
    uint32_t i;
    for (i = 0; i < motion->num_pipelines; i++) {
        if (motion->pipelines[i].key == key) {
            return motion->pipelines[i].pipeline;
        }
    }
    if (motion->num_pipelines == VK_MOTION_MAX_PIPELINES) {
        return VK_NULL_HANDLE;
    }
    /* One the device will not make is kept as none, and not asked for again */
    entry = &motion->pipelines[motion->num_pipelines++];
    entry->key = key;
    entry->pipeline = motion_make_pipeline(motion, draw, format);
    return entry->pipeline;
}

static void motion_barriers(VkCommandBuffer cmd, VkImage image, int done) {
    VkMemoryBarrier2 memory;
    VkImageMemoryBarrier2 target;
    VkDependencyInfo dependency;
    /* The game's shaders' stores before the pass reads them, and before they are written
     * over by the next frame's, the pass's reading */
    memset(&memory, 0, sizeof(memory));
    memory.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
    memory.srcStageMask = VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT;
    memory.dstStageMask = VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT;
    memory.srcAccessMask = done ? VK_ACCESS_2_NONE : VK_ACCESS_2_SHADER_WRITE_BIT;
    memory.dstAccessMask = done ? VK_ACCESS_2_NONE : VK_ACCESS_2_SHADER_READ_BIT;
    memset(&target, 0, sizeof(target));
    target.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
    target.srcStageMask = done ? VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT
                               : VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    target.srcAccessMask = done ? VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT : VK_ACCESS_2_NONE;
    target.dstStageMask = done ? VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT
                               : VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
    target.dstAccessMask =
        done ? VK_ACCESS_2_TRANSFER_READ_BIT : VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
    target.oldLayout = done ? VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED;
    target.newLayout =
        done ? VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    target.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    target.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    target.image = image;
    target.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    target.subresourceRange.levelCount = 1;
    target.subresourceRange.layerCount = 1;
    memset(&dependency, 0, sizeof(dependency));
    dependency.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
    dependency.memoryBarrierCount = 1;
    dependency.pMemoryBarriers = &memory;
    dependency.imageMemoryBarrierCount = 1;
    dependency.pImageMemoryBarriers = &target;
    vkCmdPipelineBarrier2(cmd, &dependency);
}

/* @draw's fixed function state, as far as it is not @last's (NULL: all of it) */
static void motion_state(VkCommandBuffer cmd, const vk_motion_draw_t* draw,
                         const vk_motion_draw_t* last) {
    if (!last || memcmp(&last->viewport, &draw->viewport, sizeof(draw->viewport)) != 0) {
        vkCmdSetViewportWithCount(cmd, 1, &draw->viewport);
    }
    if (!last || memcmp(&last->scissor, &draw->scissor, sizeof(draw->scissor)) != 0) {
        vkCmdSetScissorWithCount(cmd, 1, &draw->scissor);
    }
    if (!last || last->topology != draw->topology) {
        vkCmdSetPrimitiveTopology(cmd, (VkPrimitiveTopology)draw->topology);
    }
    if (!last || last->cull_mode != draw->cull_mode) {
        vkCmdSetCullMode(cmd, draw->cull_mode);
    }
    if (!last || last->front_face != draw->front_face) {
        vkCmdSetFrontFace(cmd, (VkFrontFace)draw->front_face);
    }
    if (!last || last->restart != draw->restart) {
        vkCmdSetPrimitiveRestartEnable(cmd, draw->restart ? VK_TRUE : VK_FALSE);
    }
    if (!last || last->bias != draw->bias) {
        vkCmdSetDepthBiasEnable(cmd, draw->bias ? VK_TRUE : VK_FALSE);
    }
    if (!last || last->bias_constant != draw->bias_constant ||
        last->bias_clamp != draw->bias_clamp || last->bias_slope != draw->bias_slope) {
        vkCmdSetDepthBias(cmd, draw->bias_constant, draw->bias_clamp, draw->bias_slope);
    }
    if (draw->index_buffer &&
        (!last || last->index_buffer != draw->index_buffer ||
         last->index_offset != draw->index_offset || last->index_type != draw->index_type)) {
        vkCmdBindIndexBuffer(cmd, draw->index_buffer, draw->index_offset, draw->index_type);
    }
}

int vk_motion_record(vk_motion_t* motion, VkCommandBuffer cmd, const vk_motion_target_t* target) {
    const vk_motion_draw_t* last = NULL;
    VkPipeline bound = VK_NULL_HANDLE;
    VkRenderingAttachmentInfo color;
    VkRenderingAttachmentInfo depth;
    VkRenderingInfo rendering;
    uint32_t i;
    int complete = 1;
    motion_barriers(cmd, target->motion_image, 0);
    memset(&color, 0, sizeof(color));
    color.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
    color.imageView = target->motion_view;
    color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    color.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    memset(&depth, 0, sizeof(depth));
    depth.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
    depth.imageView = target->depth_view;
    depth.imageLayout = target->depth_layout;
    depth.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    depth.storeOp = VK_ATTACHMENT_STORE_OP_NONE; /* only read */
    memset(&rendering, 0, sizeof(rendering));
    rendering.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
    rendering.renderArea.extent.width = target->width;
    rendering.renderArea.extent.height = target->height;
    rendering.layerCount = 1;
    rendering.colorAttachmentCount = 1;
    rendering.pColorAttachments = &color;
    rendering.pDepthAttachment = &depth;
    vkCmdBeginRendering(cmd, &rendering);
    for (i = 0; i < motion->num_draws; i++) {
        const vk_motion_draw_t* const draw = &motion->draws[i];
        const VkPipeline pipeline = motion_pipeline(motion, draw, target->depth_format);
        host_motion_push_t push;
        if (!pipeline) {
            complete = 0;
            continue;
        }
        if (pipeline != bound) {
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
            bound = pipeline;
        }
        motion_state(cmd, draw, last);
        push = draw->push;
        push.half_width = draw->viewport.width * 0.5f;
        push.half_height = draw->viewport.height * 0.5f;
        vkCmdPushConstants(cmd, motion->layout, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(push), &push);
        if (draw->index_buffer) {
            vkCmdDrawIndexed(cmd, draw->count, draw->instances, 0,
                             (int32_t)(0u - draw->lowest_index), 0);
            last = draw;
        } else {
            /* Its index buffer is still the one bound by the last draw that had one */
            vkCmdDraw(cmd, draw->count, draw->instances, 0, 0);
            last = NULL;
        }
    }
    vkCmdEndRendering(cmd);
    motion_barriers(cmd, target->motion_image, 1);
    return complete;
}
