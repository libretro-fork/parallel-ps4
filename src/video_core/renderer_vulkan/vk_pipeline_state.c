/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <string.h>

#include "shader_recompiler/frontend/translate/gcn_translate.h"
#include "video_core/amdgpu/liverpool_values.h"
#include "video_core/renderer_vulkan/liverpool_vk.h"
#include "video_core/renderer_vulkan/vk_pipeline_state.h"

VkSampleCountFlagBits vk_pipeline_samples(const amdgpu_graphics_key_t* key,
                                          const vk_pipeline_host_t* host) {
    return liverpool_vk_samples(key->num_samples,
                                host->color_sample_counts & host->depth_sample_counts);
}

/* The states that are set for each draw on every device */
static const VkDynamicState pipeline_dynamic_states[] = {
    VK_DYNAMIC_STATE_VIEWPORT_WITH_COUNT,  VK_DYNAMIC_STATE_SCISSOR_WITH_COUNT,
    VK_DYNAMIC_STATE_BLEND_CONSTANTS,      VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE,
    VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE,   VK_DYNAMIC_STATE_DEPTH_COMPARE_OP,
    VK_DYNAMIC_STATE_DEPTH_BIAS_ENABLE,    VK_DYNAMIC_STATE_DEPTH_BIAS,
    VK_DYNAMIC_STATE_STENCIL_TEST_ENABLE,  VK_DYNAMIC_STATE_STENCIL_REFERENCE,
    VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK, VK_DYNAMIC_STATE_STENCIL_WRITE_MASK,
    VK_DYNAMIC_STATE_STENCIL_OP,           VK_DYNAMIC_STATE_CULL_MODE,
    VK_DYNAMIC_STATE_FRONT_FACE,           VK_DYNAMIC_STATE_RASTERIZER_DISCARD_ENABLE,
    VK_DYNAMIC_STATE_LINE_WIDTH,           VK_DYNAMIC_STATE_PRIMITIVE_RESTART_ENABLE,
    VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY,
};

#define PIPELINE_DYNAMIC_ALWAYS                                                                    \
    ((uint32_t)(sizeof(pipeline_dynamic_states) / sizeof(pipeline_dynamic_states[0])))

void vk_pipeline_state_fill(vk_pipeline_state_t* state, const amdgpu_graphics_key_t* key,
                            const vk_pipeline_host_t* host, VkSampleCountFlagBits samples,
                            int shades_samples, VkFormat depth_format,
                            const VkFormat* color_formats, int has_vertex_bindings) {
    const VkColorComponentFlags all_components =
        VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT |
        VK_COLOR_COMPONENT_A_BIT;
    const int is_rect_list = key->prim_type == (uint32_t)LIVERPOOL_PRIMITIVE_RECT_LIST;
    const int is_quad_list = key->prim_type == (uint32_t)LIVERPOOL_PRIMITIVE_QUAD_LIST;
    const uint32_t target_count = key->num_color_attachments < GCN_RUNTIME_TARGETS
                                      ? key->num_color_attachments
                                      : GCN_RUNTIME_TARGETS;
    const void** tail;
    uint32_t dynamic_count = PIPELINE_DYNAMIC_ALWAYS;
    uint32_t i;

    memset(state, 0, sizeof(*state));

    state->input_assembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    state->input_assembly.topology = liverpool_vk_topology(key->prim_type);

    /* The console's rectangles and quads are patches of three and four here */
    state->tessellation.sType = VK_STRUCTURE_TYPE_PIPELINE_TESSELLATION_STATE_CREATE_INFO;
    state->tessellation.patchControlPoints =
        is_rect_list ? 3u : (is_quad_list ? 4u : key->patch_control_points);

    /* The provoking vertex and depth clip where the device has them */
    state->rasterization.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    state->rasterization.depthClampEnable =
        key->depth_clamp_enable && (!key->depth_clip_enable || host->has_depth_clip_enable);
    state->rasterization.rasterizerDiscardEnable = VK_FALSE;
    state->rasterization.polygonMode = liverpool_vk_polygon_mode(key->polygon_mode);
    state->rasterization.lineWidth = 1.0f;
    tail = &state->rasterization.pNext;
    if (host->has_provoking_vertex) {
        state->provoking_vertex.sType =
            VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_PROVOKING_VERTEX_STATE_CREATE_INFO_EXT;
        state->provoking_vertex.provokingVertexMode =
            key->provoking_vtx_last ? VK_PROVOKING_VERTEX_MODE_LAST_VERTEX_EXT
                                    : VK_PROVOKING_VERTEX_MODE_FIRST_VERTEX_EXT;
        *tail = &state->provoking_vertex;
        tail = &state->provoking_vertex.pNext;
    }
    if (host->has_depth_clip_enable) {
        state->depth_clip.sType =
            VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_DEPTH_CLIP_STATE_CREATE_INFO_EXT;
        state->depth_clip.depthClipEnable = key->depth_clip_enable;
        *tail = &state->depth_clip;
    }

    state->viewport.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    if (host->has_depth_clip_control) {
        state->clip_control.sType =
            VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_DEPTH_CLIP_CONTROL_CREATE_INFO_EXT;
        state->clip_control.negativeOneToOne =
            key->clip_space == (uint32_t)LIVERPOOL_CLIP_SPACE_MINUS_W_TO_W;
        state->viewport.pNext = &state->clip_control;
    }

    memcpy(state->dynamic_states, pipeline_dynamic_states, sizeof(pipeline_dynamic_states));
    if (host->has_depth_bounds) {
        state->dynamic_states[dynamic_count++] = VK_DYNAMIC_STATE_DEPTH_BOUNDS_TEST_ENABLE;
        state->dynamic_states[dynamic_count++] = VK_DYNAMIC_STATE_DEPTH_BOUNDS;
    }
    if (host->has_dynamic_write_mask) {
        state->dynamic_states[dynamic_count++] = VK_DYNAMIC_STATE_COLOR_WRITE_MASK_EXT;
    }
    if (host->has_dynamic_blend) {
        state->dynamic_states[dynamic_count++] = VK_DYNAMIC_STATE_COLOR_BLEND_ENABLE_EXT;
        state->dynamic_states[dynamic_count++] = VK_DYNAMIC_STATE_COLOR_BLEND_EQUATION_EXT;
    }

    state->multisample.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    state->multisample.rasterizationSamples = samples;
    state->multisample.sampleShadingEnable = shades_samples ? VK_TRUE : VK_FALSE;
    state->multisample.alphaToCoverageEnable = key->alpha_to_coverage;
    if (key->sample_locations) {
        /* The positions themselves are set before a draw */
        state->sample_locations.sType =
            VK_STRUCTURE_TYPE_PIPELINE_SAMPLE_LOCATIONS_STATE_CREATE_INFO_EXT;
        state->sample_locations.sampleLocationsEnable = VK_TRUE;
        state->multisample.pNext = &state->sample_locations;
        state->dynamic_states[dynamic_count++] = VK_DYNAMIC_STATE_SAMPLE_LOCATIONS_EXT;
    }
    if (host->has_dynamic_vertex_input) {
        state->dynamic_states[dynamic_count++] = VK_DYNAMIC_STATE_VERTEX_INPUT_EXT;
    } else if (has_vertex_bindings) {
        state->dynamic_states[dynamic_count++] = VK_DYNAMIC_STATE_VERTEX_INPUT_BINDING_STRIDE;
    }
    state->dynamic.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    state->dynamic.dynamicStateCount = dynamic_count;
    state->dynamic.pDynamicStates = state->dynamic_states;

    /* The targets: their formats, and each one's samples where the device takes a depth target
     * with another number than the colours */
    for (i = 0; i < target_count; i++) {
        state->color_formats[i] = color_formats[i];
    }
    for (i = 0; i < GCN_RUNTIME_TARGETS; i++) {
        state->color_samples[i] =
            key->color_samples[i]
                ? liverpool_vk_samples(key->color_samples[i], host->color_sample_counts)
                : VK_SAMPLE_COUNT_1_BIT;
    }
    state->rendering.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
    state->rendering.colorAttachmentCount = key->num_color_attachments;
    state->rendering.pColorAttachmentFormats = state->color_formats;
    state->rendering.depthAttachmentFormat =
        key->z_format != (uint32_t)LIVERPOOL_Z_INVALID ? depth_format : VK_FORMAT_UNDEFINED;
    state->rendering.stencilAttachmentFormat =
        key->stencil_format != (uint32_t)LIVERPOOL_STENCIL_FORMAT_INVALID ? depth_format
                                                                          : VK_FORMAT_UNDEFINED;
    if (host->has_mixed_depth_samples) {
        state->mixed_samples.sType = VK_STRUCTURE_TYPE_ATTACHMENT_SAMPLE_COUNT_INFO_AMD;
        state->mixed_samples.colorAttachmentCount = key->num_color_attachments;
        state->mixed_samples.pColorAttachmentSamples = state->color_samples;
        state->mixed_samples.depthStencilAttachmentSamples =
            liverpool_vk_samples(key->depth_samples, host->depth_sample_counts);
        state->rendering.pNext = &state->mixed_samples;
    }

    for (i = 0; i < target_count; i++) {
        /* (the components written are set for each draw where the device can) */
        liverpool_vk_blend(key->blends[i],
                           host->has_dynamic_write_mask ? all_components : key->write_masks[i],
                           &state->attachments[i]);
    }
    state->blend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    state->blend.logicOpEnable =
        host->has_logic_op && key->logic_op != (uint32_t)LIVERPOOL_LOGIC_COPY;
    state->blend.logicOp = liverpool_vk_logic_op(key->logic_op);
    state->blend.attachmentCount = key->num_color_attachments;
    state->blend.pAttachments = state->attachments;
    state->blend.blendConstants[0] = 1.0f;
    state->blend.blendConstants[1] = 1.0f;
    state->blend.blendConstants[2] = 1.0f;
    state->blend.blendConstants[3] = 1.0f;

    state->depth_stencil.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
}

const VkPipelineDepthStencilStateCreateInfo* vk_pipeline_state_depth_stencil(
    const vk_pipeline_state_t* state, const vk_pipeline_host_t* host) {
    return host->has_dynamic_state_3 ? 0 : &state->depth_stencil;
}

VkShaderStageFlagBits vk_pipeline_stage_bit(uint32_t sw_stage) {
    switch (sw_stage) {
    case GCN_STAGE_PIXEL:
        return VK_SHADER_STAGE_FRAGMENT_BIT;
    case GCN_STAGE_HULL:
        return VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT;
    case GCN_STAGE_DOMAIN:
        return VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT;
    case GCN_STAGE_VERTEX:
        return VK_SHADER_STAGE_VERTEX_BIT;
    case GCN_STAGE_GEOMETRY:
        return VK_SHADER_STAGE_GEOMETRY_BIT;
    case GCN_STAGE_COMPUTE:
        return VK_SHADER_STAGE_COMPUTE_BIT;
    default:
        return (VkShaderStageFlagBits)0;
    }
}

static void pipeline_binding(VkDescriptorSetLayoutBinding* out, uint32_t binding,
                             VkDescriptorType type, uint32_t count, VkShaderStageFlags stage_bits) {
    out->binding = binding;
    out->descriptorType = type;
    out->descriptorCount = count;
    out->stageFlags = stage_bits;
    out->pImmutableSamplers = 0;
}

#define PIPELINE_AT_MOST(count, most) ((count) < (most) ? (count) : (most))

uint32_t vk_pipeline_stage_binding_count(const gcn_info_t* info) {
    return PIPELINE_AT_MOST(info->buffer_count, GCN_BUFFERS_MAX) +
           PIPELINE_AT_MOST(info->image_count, GCN_IMAGES_MAX) +
           PIPELINE_AT_MOST(info->sampler_count, GCN_SAMPLERS_MAX);
}

uint32_t vk_pipeline_stage_bindings(const gcn_info_t* info, const uint32_t* flat,
                                    VkShaderStageFlags stage_bits, uint32_t* binding,
                                    VkDescriptorSetLayoutBinding* bindings) {
    uint32_t written = 0;
    uint32_t i;

    for (i = 0; i < info->buffer_count && i < GCN_BUFFERS_MAX; i++) {
        pipeline_binding(&bindings[written++], (*binding)++, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1,
                         stage_bits);
    }
    for (i = 0; i < info->image_count && i < GCN_IMAGES_MAX; i++) {
        const uint32_t count = gcn_info_image_bindings(info, i, flat);

        pipeline_binding(&bindings[written++], *binding,
                         info->images[i].is_written ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE
                                                    : VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
                         count, stage_bits);
        *binding += count;
    }
    for (i = 0; i < info->sampler_count && i < GCN_SAMPLERS_MAX; i++) {
        pipeline_binding(&bindings[written++], (*binding)++, VK_DESCRIPTOR_TYPE_SAMPLER, 1,
                         stage_bits);
    }
    return written;
}

/* What a fetch shader's attribute is indexed with (gcn_fetch_attribute_t's instance_data) */
#define PIPELINE_STEP_VERTEX 0u
#define PIPELINE_STEP_RATE_0 1u
#define PIPELINE_STEP_RATE_1 2u

static VkFormat pipeline_vertex_format(const uint32_t* words) {
    const uint32_t data_format = GCN_BUFFER_DATA_FORMAT(words);

    return liverpool_vk_surface_format_or_near(
        gcn_map_data_format(data_format),
        gcn_map_number_format(GCN_BUFFER_NUMBER_FORMAT(words), data_format));
}

static uint32_t pipeline_vertex_divisor(uint32_t step, uint32_t step_rate_0, uint32_t step_rate_1) {
    return step == PIPELINE_STEP_RATE_0 ? step_rate_0
                                        : (step == PIPELINE_STEP_RATE_1 ? step_rate_1 : 1);
}

static uint32_t pipeline_vertex_input_count(const gcn_fetch_t* fetch) {
    if (fetch->size == 0) {
        return 0;
    }
    return PIPELINE_AT_MOST(fetch->num_attributes, VK_PIPELINE_VERTEX_INPUTS);
}

uint32_t vk_pipeline_vertex_inputs_fixed(const gcn_info_t* info, const uint32_t* user_data,
                                         const gcn_fetch_t* fetch, uint32_t step_rate_0,
                                         uint32_t step_rate_1,
                                         VkVertexInputAttributeDescription* attributes,
                                         VkVertexInputBindingDescription* bindings,
                                         VkVertexInputBindingDivisorDescriptionEXT* divisors,
                                         uint32_t* divisor_count) {
    const uint32_t count = pipeline_vertex_input_count(fetch);
    uint32_t divided = 0;
    uint32_t i;

    for (i = 0; i < count; i++) {
        const gcn_fetch_attribute_t* const attribute = &fetch->attributes[i];
        const uint32_t step = attribute->instance_data;
        uint32_t words[4];

        gcn_info_attribute_sharp(info, user_data, attribute, words);
        attributes[i].location = i;
        attributes[i].binding = i;
        attributes[i].format = pipeline_vertex_format(words);
        attributes[i].offset = 0;
        bindings[i].binding = i;
        bindings[i].stride = GCN_BUFFER_STRIDE(words);
        bindings[i].inputRate = step == PIPELINE_STEP_VERTEX ? VK_VERTEX_INPUT_RATE_VERTEX
                                                             : VK_VERTEX_INPUT_RATE_INSTANCE;
        if (step != PIPELINE_STEP_VERTEX) {
            divisors[divided].binding = i;
            divisors[divided].divisor = pipeline_vertex_divisor(step, step_rate_0, step_rate_1);
            divided++;
        }
    }
    *divisor_count = divided;
    return count;
}

uint32_t vk_pipeline_vertex_inputs_dynamic(const gcn_info_t* info, const uint32_t* user_data,
                                           const gcn_fetch_t* fetch, uint32_t step_rate_0,
                                           uint32_t step_rate_1,
                                           VkVertexInputAttributeDescription2EXT* attributes,
                                           VkVertexInputBindingDescription2EXT* bindings,
                                           gcn_vsharp_t* sharps) {
    const uint32_t count = pipeline_vertex_input_count(fetch);
    uint32_t i;

    for (i = 0; i < count; i++) {
        const gcn_fetch_attribute_t* const attribute = &fetch->attributes[i];
        const uint32_t step = attribute->instance_data;
        uint32_t* const words = sharps[i].words;

        gcn_info_attribute_sharp(info, user_data, attribute, words);
        attributes[i].sType = VK_STRUCTURE_TYPE_VERTEX_INPUT_ATTRIBUTE_DESCRIPTION_2_EXT;
        attributes[i].pNext = 0;
        attributes[i].location = i;
        attributes[i].binding = i;
        attributes[i].format = pipeline_vertex_format(words);
        attributes[i].offset = 0;
        bindings[i].sType = VK_STRUCTURE_TYPE_VERTEX_INPUT_BINDING_DESCRIPTION_2_EXT;
        bindings[i].pNext = 0;
        bindings[i].binding = i;
        bindings[i].stride = GCN_BUFFER_STRIDE(words);
        bindings[i].inputRate = step == PIPELINE_STEP_VERTEX ? VK_VERTEX_INPUT_RATE_VERTEX
                                                             : VK_VERTEX_INPUT_RATE_INSTANCE;
        bindings[i].divisor = pipeline_vertex_divisor(step, step_rate_0, step_rate_1);
    }
    return count;
}
