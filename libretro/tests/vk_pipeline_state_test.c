/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The state a graphics pipeline is made with, from its key and what the
 * device has (video_core/renderer_vulkan/vk_pipeline_state.h). */

#include <stdio.h>
#include <string.h>

#include "shader_recompiler/frontend/translate/gcn_translate.h"
#include "video_core/amdgpu/liverpool_values.h"
#include "video_core/renderer_vulkan/liverpool_vk.h"
#include "video_core/renderer_vulkan/vk_pipeline_state.h"

static int failures;

#define CHECK(what)                                                                                \
    do {                                                                                           \
        if (!(what)) {                                                                             \
            printf("vk_pipeline_state_test: line %d: %s\n", __LINE__, #what);                      \
            failures++;                                                                            \
        }                                                                                          \
    } while (0)

static int has_dynamic(const vk_pipeline_state_t* state, VkDynamicState wanted) {
    uint32_t i;
    int count = 0;

    CHECK(state->dynamic.pDynamicStates == state->dynamic_states);
    CHECK(state->dynamic.dynamicStateCount <= VK_PIPELINE_DYNAMIC_STATES);
    for (i = 0; i < state->dynamic.dynamicStateCount; i++) {
        count += state->dynamic_states[i] == wanted;
    }
    CHECK(count <= 1);
    return count;
}

static amdgpu_graphics_key_t key;
static vk_pipeline_host_t host;
static vk_pipeline_state_t state;
static VkFormat formats[GCN_RUNTIME_TARGETS];

static void fill(VkSampleCountFlagBits samples, int shades_samples, int has_vertex_bindings) {
    memset(&state, 0xa5, sizeof(state));
    vk_pipeline_state_fill(&state, &key, &host, samples, shades_samples,
                           VK_FORMAT_D32_SFLOAT_S8_UINT, formats, has_vertex_bindings);
}

static void test_plain(void) {
    uint32_t i;

    memset(&key, 0, sizeof(key));
    memset(&host, 0, sizeof(host));
    host.color_sample_counts = VK_SAMPLE_COUNT_1_BIT | VK_SAMPLE_COUNT_4_BIT;
    host.depth_sample_counts = VK_SAMPLE_COUNT_1_BIT | VK_SAMPLE_COUNT_4_BIT;
    key.prim_type = 4; /* a triangle list */
    key.patch_control_points = 0;
    key.logic_op = LIVERPOOL_LOGIC_COPY;
    key.z_format = LIVERPOOL_Z_32_FLOAT;
    key.num_color_attachments = 2;
    key.write_masks[0] = 0xf;
    key.write_masks[1] = 0x3;
    formats[0] = VK_FORMAT_R8G8B8A8_UNORM;
    formats[1] = VK_FORMAT_R16G16B16A16_SFLOAT;
    formats[2] = VK_FORMAT_R32_UINT;

    /* A device with nothing more than it has to have */
    fill(VK_SAMPLE_COUNT_1_BIT, 0, 0);
    CHECK(state.input_assembly.sType ==
          VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO);
    CHECK(state.input_assembly.topology == liverpool_vk_topology(4));
    CHECK(state.input_assembly.pNext == 0);
    CHECK(state.tessellation.patchControlPoints == 0);
    CHECK(state.rasterization.sType == VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO);
    CHECK(state.rasterization.pNext == 0);
    CHECK(state.rasterization.depthClampEnable == VK_FALSE);
    CHECK(state.rasterization.lineWidth == 1.0f);
    CHECK(state.viewport.sType == VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO);
    CHECK(state.viewport.pNext == 0);
    CHECK(state.viewport.viewportCount == 0 && state.viewport.scissorCount == 0);
    CHECK(state.multisample.sType == VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO);
    CHECK(state.multisample.rasterizationSamples == VK_SAMPLE_COUNT_1_BIT);
    CHECK(state.multisample.sampleShadingEnable == VK_FALSE);
    CHECK(state.multisample.alphaToCoverageEnable == VK_FALSE);
    CHECK(state.multisample.pNext == 0 && state.multisample.pSampleMask == 0);
    CHECK(state.dynamic.dynamicStateCount == 19);
    CHECK(has_dynamic(&state, VK_DYNAMIC_STATE_VIEWPORT_WITH_COUNT));
    CHECK(has_dynamic(&state, VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY));
    CHECK(!has_dynamic(&state, VK_DYNAMIC_STATE_DEPTH_BOUNDS));
    CHECK(!has_dynamic(&state, VK_DYNAMIC_STATE_VERTEX_INPUT_BINDING_STRIDE));
    CHECK(state.rendering.sType == VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO);
    CHECK(state.rendering.pNext == 0);
    CHECK(state.rendering.colorAttachmentCount == 2);
    CHECK(state.rendering.pColorAttachmentFormats == state.color_formats);
    CHECK(state.color_formats[0] == VK_FORMAT_R8G8B8A8_UNORM);
    CHECK(state.color_formats[1] == VK_FORMAT_R16G16B16A16_SFLOAT);
    CHECK(state.color_formats[2] == VK_FORMAT_UNDEFINED);
    CHECK(state.rendering.depthAttachmentFormat == VK_FORMAT_D32_SFLOAT_S8_UINT);
    CHECK(state.rendering.stencilAttachmentFormat == VK_FORMAT_UNDEFINED);
    CHECK(state.blend.sType == VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO);
    CHECK(state.blend.logicOpEnable == VK_FALSE);
    CHECK(state.blend.attachmentCount == 2 && state.blend.pAttachments == state.attachments);
    CHECK(state.attachments[0].colorWriteMask == 0xf && state.attachments[1].colorWriteMask == 0x3);
    CHECK(state.attachments[0].blendEnable == VK_FALSE);
    for (i = 0; i < 4; i++) {
        CHECK(state.blend.blendConstants[i] == 1.0f);
    }
    CHECK(state.depth_stencil.sType == VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO);
    CHECK(vk_pipeline_state_depth_stencil(&state, &host) == &state.depth_stencil);

    /* No depth, stencil only, and the samples and shading as they are handed in */
    key.z_format = LIVERPOOL_Z_INVALID;
    key.stencil_format = 1;
    key.alpha_to_coverage = 1;
    fill(VK_SAMPLE_COUNT_4_BIT, 1, 1);
    CHECK(state.rendering.depthAttachmentFormat == VK_FORMAT_UNDEFINED);
    CHECK(state.rendering.stencilAttachmentFormat == VK_FORMAT_D32_SFLOAT_S8_UINT);
    CHECK(state.multisample.rasterizationSamples == VK_SAMPLE_COUNT_4_BIT);
    CHECK(state.multisample.sampleShadingEnable == VK_TRUE);
    CHECK(state.multisample.alphaToCoverageEnable == VK_TRUE);
    /* Vertex buffers in the pipeline: their strides are set for each draw */
    CHECK(has_dynamic(&state, VK_DYNAMIC_STATE_VERTEX_INPUT_BINDING_STRIDE));
    CHECK(state.dynamic.dynamicStateCount == 20);
}

static void test_host(void) {
    memset(&key, 0, sizeof(key));
    memset(&host, 0, sizeof(host));
    host.color_sample_counts =
        VK_SAMPLE_COUNT_1_BIT | VK_SAMPLE_COUNT_2_BIT | VK_SAMPLE_COUNT_4_BIT;
    host.depth_sample_counts =
        VK_SAMPLE_COUNT_1_BIT | VK_SAMPLE_COUNT_4_BIT | VK_SAMPLE_COUNT_8_BIT;
    key.prim_type = 4;
    key.logic_op = 0x66; /* (xor) */
    key.num_color_attachments = 1;
    key.write_masks[0] = 0x5;
    key.depth_clamp_enable = 1;
    key.depth_clip_enable = 1;
    key.provoking_vtx_last = 1;
    key.clip_space = 1;
    key.num_samples = 4;
    key.depth_samples = 8;
    key.color_samples[0] = 2;
    key.sample_locations = 1;

    /* The samples a pipeline rasterizes with: what both kinds of target can have */
    CHECK(vk_pipeline_samples(&key, &host) ==
          liverpool_vk_samples(4, VK_SAMPLE_COUNT_1_BIT | VK_SAMPLE_COUNT_4_BIT));

    /* Clamped depth that is clipped too needs the device to take the clip by itself */
    fill(VK_SAMPLE_COUNT_4_BIT, 0, 0);
    CHECK(state.rasterization.depthClampEnable == VK_FALSE);
    CHECK(state.blend.logicOpEnable == VK_FALSE);
    CHECK(state.multisample.pNext == &state.sample_locations);
    CHECK(state.sample_locations.sampleLocationsEnable == VK_TRUE);
    CHECK(has_dynamic(&state, VK_DYNAMIC_STATE_SAMPLE_LOCATIONS_EXT));
    key.depth_clip_enable = 0;
    fill(VK_SAMPLE_COUNT_4_BIT, 0, 0);
    CHECK(state.rasterization.depthClampEnable == VK_TRUE);
    key.depth_clip_enable = 1;

    /* Everything */
    host.has_provoking_vertex = 1;
    host.has_depth_clip_enable = 1;
    host.has_depth_clip_control = 1;
    host.has_depth_bounds = 1;
    host.has_dynamic_write_mask = 1;
    host.has_dynamic_blend = 1;
    host.has_dynamic_state_3 = 1;
    host.has_dynamic_vertex_input = 1;
    host.has_logic_op = 1;
    host.has_mixed_depth_samples = 1;
    fill(VK_SAMPLE_COUNT_4_BIT, 0, 1);
    CHECK(state.rasterization.depthClampEnable == VK_TRUE);
    CHECK(state.rasterization.pNext == &state.provoking_vertex);
    CHECK(state.provoking_vertex.sType ==
          VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_PROVOKING_VERTEX_STATE_CREATE_INFO_EXT);
    CHECK(state.provoking_vertex.provokingVertexMode == VK_PROVOKING_VERTEX_MODE_LAST_VERTEX_EXT);
    CHECK(state.provoking_vertex.pNext == &state.depth_clip);
    CHECK(state.depth_clip.depthClipEnable == VK_TRUE && state.depth_clip.pNext == 0);
    CHECK(state.viewport.pNext == &state.clip_control);
    CHECK(state.clip_control.negativeOneToOne == VK_FALSE);
    CHECK(has_dynamic(&state, VK_DYNAMIC_STATE_DEPTH_BOUNDS_TEST_ENABLE));
    CHECK(has_dynamic(&state, VK_DYNAMIC_STATE_DEPTH_BOUNDS));
    CHECK(has_dynamic(&state, VK_DYNAMIC_STATE_COLOR_WRITE_MASK_EXT));
    CHECK(has_dynamic(&state, VK_DYNAMIC_STATE_COLOR_BLEND_ENABLE_EXT));
    CHECK(has_dynamic(&state, VK_DYNAMIC_STATE_COLOR_BLEND_EQUATION_EXT));
    CHECK(has_dynamic(&state, VK_DYNAMIC_STATE_VERTEX_INPUT_EXT));
    CHECK(!has_dynamic(&state, VK_DYNAMIC_STATE_VERTEX_INPUT_BINDING_STRIDE));
    CHECK(state.dynamic.dynamicStateCount == 19 + 2 + 1 + 2 + 1 + 1);
    /* The components written are set for each draw: all of them in the pipeline */
    CHECK(state.attachments[0].colorWriteMask == 0xf);
    CHECK(state.blend.logicOpEnable == VK_TRUE);
    CHECK(state.blend.logicOp == liverpool_vk_logic_op(0x66));
    CHECK(state.rendering.pNext == &state.mixed_samples);
    CHECK(state.mixed_samples.sType == VK_STRUCTURE_TYPE_ATTACHMENT_SAMPLE_COUNT_INFO_AMD);
    CHECK(state.mixed_samples.colorAttachmentCount == 1);
    CHECK(state.mixed_samples.pColorAttachmentSamples == state.color_samples);
    CHECK(state.color_samples[0] == VK_SAMPLE_COUNT_2_BIT);
    CHECK(state.color_samples[1] == VK_SAMPLE_COUNT_1_BIT);
    CHECK(state.mixed_samples.depthStencilAttachmentSamples == VK_SAMPLE_COUNT_8_BIT);
    CHECK(vk_pipeline_state_depth_stencil(&state, &host) == 0);

    /* Each alone: the provoking vertex without the clip, and the other way round */
    host.has_depth_clip_enable = 0;
    key.provoking_vtx_last = 0;
    key.clip_space = LIVERPOOL_CLIP_SPACE_MINUS_W_TO_W;
    fill(VK_SAMPLE_COUNT_4_BIT, 0, 0);
    CHECK(state.rasterization.pNext == &state.provoking_vertex);
    CHECK(state.provoking_vertex.pNext == 0);
    CHECK(state.provoking_vertex.provokingVertexMode == VK_PROVOKING_VERTEX_MODE_FIRST_VERTEX_EXT);
    CHECK(state.clip_control.negativeOneToOne == VK_TRUE);
    host.has_depth_clip_enable = 1;
    host.has_provoking_vertex = 0;
    fill(VK_SAMPLE_COUNT_4_BIT, 0, 0);
    CHECK(state.rasterization.pNext == &state.depth_clip);
    CHECK(state.depth_clip.pNext == 0);
}

static void test_patches(void) {
    memset(&key, 0, sizeof(key));
    memset(&host, 0, sizeof(host));
    host.color_sample_counts = host.depth_sample_counts = VK_SAMPLE_COUNT_1_BIT;
    key.logic_op = LIVERPOOL_LOGIC_COPY;
    key.patch_control_points = 9;
    /* The console's rectangles are patches of three, its quads of four, the game's own its own */
    key.prim_type = LIVERPOOL_PRIMITIVE_RECT_LIST;
    fill(VK_SAMPLE_COUNT_1_BIT, 0, 0);
    CHECK(state.tessellation.sType == VK_STRUCTURE_TYPE_PIPELINE_TESSELLATION_STATE_CREATE_INFO);
    CHECK(state.tessellation.patchControlPoints == 3);
    CHECK(state.input_assembly.topology == liverpool_vk_topology(LIVERPOOL_PRIMITIVE_RECT_LIST));
    key.prim_type = LIVERPOOL_PRIMITIVE_QUAD_LIST;
    fill(VK_SAMPLE_COUNT_1_BIT, 0, 0);
    CHECK(state.tessellation.patchControlPoints == 4);
    key.prim_type = 9;
    fill(VK_SAMPLE_COUNT_1_BIT, 0, 0);
    CHECK(state.tessellation.patchControlPoints == 9);
    /* Eight targets, and no room past them */
    key.num_color_attachments = GCN_RUNTIME_TARGETS;
    fill(VK_SAMPLE_COUNT_1_BIT, 0, 0);
    CHECK(state.blend.attachmentCount == GCN_RUNTIME_TARGETS);
    CHECK(state.rendering.colorAttachmentCount == GCN_RUNTIME_TARGETS);
}

static void test_bindings(void) {
    static gcn_info_t info;
    static VkDescriptorSetLayoutBinding bindings[VK_PIPELINE_STAGE_BINDINGS + 1];
    uint32_t binding = 64;
    uint32_t i;

    CHECK(vk_pipeline_stage_bit(GCN_STAGE_PIXEL) == VK_SHADER_STAGE_FRAGMENT_BIT);
    CHECK(vk_pipeline_stage_bit(GCN_STAGE_HULL) == VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT);
    CHECK(vk_pipeline_stage_bit(GCN_STAGE_DOMAIN) == VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT);
    CHECK(vk_pipeline_stage_bit(GCN_STAGE_VERTEX) == VK_SHADER_STAGE_VERTEX_BIT);
    CHECK(vk_pipeline_stage_bit(GCN_STAGE_GEOMETRY) == VK_SHADER_STAGE_GEOMETRY_BIT);
    CHECK(vk_pipeline_stage_bit(GCN_STAGE_COMPUTE) == VK_SHADER_STAGE_COMPUTE_BIT);
    CHECK(vk_pipeline_stage_bit(99) == 0);

    /* A stage with nothing */
    memset(&info, 0, sizeof(info));
    CHECK(vk_pipeline_stage_binding_count(&info) == 0);
    CHECK(vk_pipeline_stage_bindings(&info, 0, VK_SHADER_STAGE_VERTEX_BIT, &binding, bindings) ==
          0);
    CHECK(binding == 64);

    /* Two buffers, three images of which the second is written, one sampler: in that order,
     * numbered on from where the stage begins */
    info.buffer_count = 2;
    info.image_count = 3;
    info.images[1].is_written = 1;
    info.sampler_count = 1;
    memset(bindings, 0xa5, sizeof(bindings));
    CHECK(vk_pipeline_stage_binding_count(&info) == 6);
    CHECK(vk_pipeline_stage_bindings(&info, 0, VK_SHADER_STAGE_FRAGMENT_BIT, &binding, bindings) ==
          6);
    CHECK(binding == 70);
    for (i = 0; i < 6; i++) {
        CHECK(bindings[i].binding == 64 + i);
        CHECK(bindings[i].descriptorCount == 1);
        CHECK(bindings[i].stageFlags == VK_SHADER_STAGE_FRAGMENT_BIT);
        CHECK(bindings[i].pImmutableSamplers == 0);
    }
    CHECK(bindings[0].descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    CHECK(bindings[1].descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    CHECK(bindings[2].descriptorType == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE);
    CHECK(bindings[3].descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE);
    CHECK(bindings[4].descriptorType == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE);
    CHECK(bindings[5].descriptorType == VK_DESCRIPTOR_TYPE_SAMPLER);
    /* (nothing written past them) */
    CHECK(bindings[6].binding == 0xa5a5a5a5u);

    /* As many as a stage can have */
    info.buffer_count = GCN_BUFFERS_MAX;
    info.image_count = GCN_IMAGES_MAX;
    info.sampler_count = GCN_SAMPLERS_MAX;
    binding = 0;
    memset(bindings, 0xa5, sizeof(bindings));
    CHECK(vk_pipeline_stage_binding_count(&info) == VK_PIPELINE_STAGE_BINDINGS);
    CHECK(vk_pipeline_stage_bindings(&info, 0, VK_SHADER_STAGE_COMPUTE_BIT, &binding, bindings) ==
          VK_PIPELINE_STAGE_BINDINGS);
    CHECK(binding == VK_PIPELINE_STAGE_BINDINGS);
    CHECK(bindings[VK_PIPELINE_STAGE_BINDINGS - 1].descriptorType == VK_DESCRIPTOR_TYPE_SAMPLER);
    CHECK(bindings[VK_PIPELINE_STAGE_BINDINGS].binding == 0xa5a5a5a5u);
}

/* The V# is in the user data itself (GCN_NO_POINTER), so that none of the game's memory is
 * read: 24 bytes a vertex, four bytes of 8 bits each, normalized */
static void test_vertex_inputs(void) {
    static gcn_info_t info;
    static gcn_fetch_t fetch;
    static uint32_t user_data[16];
    VkVertexInputAttributeDescription attributes[VK_PIPELINE_VERTEX_INPUTS];
    VkVertexInputBindingDescription bindings[VK_PIPELINE_VERTEX_INPUTS];
    VkVertexInputBindingDivisorDescriptionEXT divisors[VK_PIPELINE_VERTEX_INPUTS];
    VkVertexInputAttributeDescription2EXT attributes2[VK_PIPELINE_VERTEX_INPUTS];
    VkVertexInputBindingDescription2EXT bindings2[VK_PIPELINE_VERTEX_INPUTS];
    gcn_vsharp_t sharps[VK_PIPELINE_VERTEX_INPUTS];
    gcn_vsharp_t sharp;
    uint32_t divisor_count = 99;
    uint32_t i;

    memset(&info, 0, sizeof(info));
    memset(&fetch, 0, sizeof(fetch));
    user_data[0] = 0x10000u;
    user_data[1] = 24u << 16;
    user_data[2] = 100;
    user_data[3] = 10u << 15;

    /* No fetch shader, and one with no attributes: nothing */
    CHECK(vk_pipeline_vertex_inputs_fixed(&info, user_data, &fetch, 1, 1, attributes, bindings,
                                          divisors, &divisor_count) == 0);
    CHECK(divisor_count == 0);
    CHECK(vk_pipeline_vertex_inputs_dynamic(&info, user_data, &fetch, 1, 1, attributes2, bindings2,
                                            sharps) == 0);
    fetch.size = 64;
    CHECK(vk_pipeline_vertex_inputs_dynamic(&info, user_data, &fetch, 1, 1, attributes2, bindings2,
                                            sharps) == 0);

    /* Four attributes of the one V#: by vertex, by instance over each step rate, by instance */
    fetch.num_attributes = 4;
    for (i = 0; i < 4; i++) {
        fetch.attributes[i].sgpr_base = (uint8_t)GCN_NO_POINTER;
        fetch.attributes[i].instance_data = (uint8_t)i;
        fetch.attributes[i].inst_offset = (uint16_t)(i * 4);
    }
    memset(attributes, 0xa5, sizeof(attributes));
    memset(bindings, 0xa5, sizeof(bindings));
    CHECK(vk_pipeline_vertex_inputs_fixed(&info, user_data, &fetch, 3, 5, attributes, bindings,
                                          divisors, &divisor_count) == 4);
    CHECK(vk_pipeline_vertex_inputs_dynamic(&info, user_data, &fetch, 3, 5, attributes2, bindings2,
                                            sharps) == 4);
    for (i = 0; i < 4; i++) {
        gcn_info_attribute_sharp(&info, user_data, &fetch.attributes[i], sharp.words);
        CHECK(memcmp(&sharp, &sharps[i], sizeof(sharp)) == 0);
        CHECK(attributes[i].location == i && attributes[i].binding == i);
        CHECK(attributes[i].offset == 0);
        CHECK(bindings[i].binding == i);
        CHECK(bindings[i].stride == 24);
        CHECK(attributes[i].format == VK_FORMAT_R8G8B8A8_UNORM);
        CHECK(bindings[i].inputRate ==
              (i == 0 ? VK_VERTEX_INPUT_RATE_VERTEX : VK_VERTEX_INPUT_RATE_INSTANCE));
        /* The two forms say the same */
        CHECK(attributes2[i].sType == VK_STRUCTURE_TYPE_VERTEX_INPUT_ATTRIBUTE_DESCRIPTION_2_EXT);
        CHECK(attributes2[i].pNext == 0);
        CHECK(attributes2[i].location == i && attributes2[i].binding == i);
        CHECK(attributes2[i].format == attributes[i].format);
        CHECK(attributes2[i].offset == 0);
        CHECK(bindings2[i].sType == VK_STRUCTURE_TYPE_VERTEX_INPUT_BINDING_DESCRIPTION_2_EXT);
        CHECK(bindings2[i].pNext == 0);
        CHECK(bindings2[i].binding == i);
        CHECK(bindings2[i].stride == bindings[i].stride);
        CHECK(bindings2[i].inputRate == bindings[i].inputRate);
    }
    CHECK(bindings2[0].divisor == 1);
    CHECK(bindings2[1].divisor == 3);
    CHECK(bindings2[2].divisor == 5);
    CHECK(bindings2[3].divisor == 1);
    /* Only the bindings stepped by instance have a divisor of their own */
    CHECK(divisor_count == 3);
    CHECK(divisors[0].binding == 1 && divisors[0].divisor == 3);
    CHECK(divisors[1].binding == 2 && divisors[1].divisor == 5);
    CHECK(divisors[2].binding == 3 && divisors[2].divisor == 1);
    /* (nothing written past them) */
    CHECK(attributes[4].location == 0xa5a5a5a5u);
    CHECK(bindings[4].binding == 0xa5a5a5a5u);

    /* A typed load's own format goes before the V#'s: two floats */
    fetch.attributes[1].data_format = 11;
    fetch.attributes[1].num_format = 7;
    CHECK(vk_pipeline_vertex_inputs_dynamic(&info, user_data, &fetch, 3, 5, attributes2, bindings2,
                                            sharps) == 4);
    CHECK(attributes2[0].format == VK_FORMAT_R8G8B8A8_UNORM);
    CHECK(attributes2[1].format == VK_FORMAT_R32G32_SFLOAT);

    /* As many as a fetch shader has */
    for (i = 4; i < GCN_FETCH_ATTRIBUTES_MAX; i++) {
        fetch.attributes[i].sgpr_base = (uint8_t)GCN_NO_POINTER;
    }
    fetch.num_attributes = GCN_FETCH_ATTRIBUTES_MAX;
    CHECK(vk_pipeline_vertex_inputs_dynamic(&info, user_data, &fetch, 1, 1, attributes2, bindings2,
                                            sharps) == VK_PIPELINE_VERTEX_INPUTS);
    CHECK(bindings2[VK_PIPELINE_VERTEX_INPUTS - 1].binding == VK_PIPELINE_VERTEX_INPUTS - 1);
}

int main(void) {
    test_vertex_inputs();
    test_bindings();
    test_plain();
    test_host();
    test_patches();
    if (failures) {
        printf("vk_pipeline_state_test: %d did not pass\n", failures);
        return 1;
    }
    printf("vk_pipeline_state_test: all passed\n");
    return 0;
}
