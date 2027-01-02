/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* A pipeline's layouts, which stages a graphics pipeline has, and the calls
 * that make a compute or a graphics pipeline (vk_pipeline_make.h), with a
 * device made up: what Vulkan is handed is looked at, nothing is drawn. */

#include <stdio.h>
#include <string.h>

#include "video_core/renderer_vulkan/vk_pipeline_make.h"

static int failures;

#define CHECK(condition)                                                                           \
    do {                                                                                           \
        if (!(condition)) {                                                                        \
            printf("vk_pipeline_make_test: line %d: %s\n", __LINE__, #condition);                  \
            failures++;                                                                            \
        }                                                                                          \
    } while (0)

/* Handles are pointers or 64-bit numbers by the machine; either is made of a number */
#define HANDLE(type, number) ((type)(size_t)(number))

static VkResult test_set_layout_result;
static VkResult test_pipeline_layout_result;
static VkResult test_pipeline_result;
static int test_calls;

static VkDescriptorSetLayoutCreateInfo test_set_info;
static VkPipelineLayoutCreateInfo test_layout_info;
static VkPushConstantRange test_push_range;
static VkDescriptorSetLayout test_layout_set;
static VkComputePipelineCreateInfo test_compute_info;
static uint32_t test_compute_subgroup;
static VkGraphicsPipelineCreateInfo test_graphics_info;
static VkPipelineCache test_cache;

static VKAPI_ATTR VkResult VKAPI_CALL
test_create_set_layout(VkDevice device, const VkDescriptorSetLayoutCreateInfo* info,
                       const VkAllocationCallbacks* allocator, VkDescriptorSetLayout* layout) {
    (void)device;
    (void)allocator;
    test_calls++;
    test_set_info = *info;
    if (test_set_layout_result == VK_SUCCESS) {
        *layout = HANDLE(VkDescriptorSetLayout, 0x51);
    }
    return test_set_layout_result;
}

static VKAPI_ATTR VkResult VKAPI_CALL
test_create_pipeline_layout(VkDevice device, const VkPipelineLayoutCreateInfo* info,
                            const VkAllocationCallbacks* allocator, VkPipelineLayout* layout) {
    (void)device;
    (void)allocator;
    test_calls++;
    test_layout_info = *info;
    test_push_range = info->pPushConstantRanges[0];
    test_layout_set = info->pSetLayouts[0];
    if (test_pipeline_layout_result == VK_SUCCESS) {
        *layout = HANDLE(VkPipelineLayout, 0x52);
    }
    return test_pipeline_layout_result;
}

static VKAPI_ATTR VkResult VKAPI_CALL test_create_compute(VkDevice device, VkPipelineCache cache,
                                                          uint32_t count,
                                                          const VkComputePipelineCreateInfo* infos,
                                                          const VkAllocationCallbacks* allocator,
                                                          VkPipeline* pipelines) {
    const VkPipelineShaderStageRequiredSubgroupSizeCreateInfo* const subgroup =
        (const VkPipelineShaderStageRequiredSubgroupSizeCreateInfo*)infos[0].stage.pNext;

    (void)device;
    (void)allocator;
    test_calls++;
    CHECK(count == 1);
    test_cache = cache;
    test_compute_info = infos[0];
    test_compute_subgroup = 0;
    if (subgroup) {
        CHECK(subgroup->sType ==
              VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO);
        test_compute_subgroup = subgroup->requiredSubgroupSize;
    }
    CHECK(strcmp(infos[0].stage.pName, "main") == 0);
    if (test_pipeline_result == VK_SUCCESS) {
        pipelines[0] = HANDLE(VkPipeline, 0x53);
    }
    return test_pipeline_result;
}

static VKAPI_ATTR VkResult VKAPI_CALL
test_create_graphics(VkDevice device, VkPipelineCache cache, uint32_t count,
                     const VkGraphicsPipelineCreateInfo* infos,
                     const VkAllocationCallbacks* allocator, VkPipeline* pipelines) {
    (void)device;
    (void)allocator;
    test_calls++;
    CHECK(count == 1);
    test_cache = cache;
    test_graphics_info = infos[0];
    if (test_pipeline_result == VK_SUCCESS) {
        pipelines[0] = HANDLE(VkPipeline, 0x54);
    }
    return test_pipeline_result;
}

static vk_pipeline_make_fns_t test_fns(void) {
    vk_pipeline_make_fns_t fns;

    fns.set_layout = test_create_set_layout;
    fns.pipeline_layout = test_create_pipeline_layout;
    fns.compute = test_create_compute;
    fns.graphics = test_create_graphics;
    return fns;
}

static void test_layouts(void) {
    const vk_pipeline_make_fns_t fns = test_fns();
    VkDescriptorSetLayoutBinding bindings[3];
    VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;
    VkPipelineLayout pipeline_layout = VK_NULL_HANDLE;
    VkResult result = VK_ERROR_UNKNOWN;

    /* Fewer descriptors than the device takes pushed: pushed */
    CHECK(vk_pipeline_pushes_descriptors(0, 32));
    CHECK(vk_pipeline_pushes_descriptors(31, 32));
    CHECK(!vk_pipeline_pushes_descriptors(32, 32));
    CHECK(!vk_pipeline_pushes_descriptors(5, 0));

    memset(bindings, 0, sizeof(bindings));
    test_calls = 0;
    CHECK(vk_pipeline_layouts_make(&fns, HANDLE(VkDevice, 1), bindings, 3, 1,
                                   VK_SHADER_STAGE_COMPUTE_BIT, 96, &set_layout, &pipeline_layout,
                                   &result) == VK_PIPELINE_LAYOUTS_MADE);
    CHECK(result == VK_SUCCESS);
    CHECK(test_calls == 2);
    CHECK(set_layout == HANDLE(VkDescriptorSetLayout, 0x51));
    CHECK(pipeline_layout == HANDLE(VkPipelineLayout, 0x52));
    CHECK(test_set_info.sType == VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO);
    CHECK(test_set_info.pNext == 0);
    CHECK(test_set_info.flags == VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR);
    CHECK(test_set_info.bindingCount == 3 && test_set_info.pBindings == bindings);
    CHECK(test_layout_info.sType == VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO);
    CHECK(test_layout_info.pNext == 0 && test_layout_info.flags == 0);
    CHECK(test_layout_info.setLayoutCount == 1);
    CHECK(test_layout_set == HANDLE(VkDescriptorSetLayout, 0x51));
    CHECK(test_layout_info.pushConstantRangeCount == 1);
    CHECK(test_push_range.stageFlags == VK_SHADER_STAGE_COMPUTE_BIT);
    CHECK(test_push_range.offset == 0 && test_push_range.size == 96);

    /* Not pushed: no flag */
    CHECK(vk_pipeline_layouts_make(&fns, HANDLE(VkDevice, 1), bindings, 3, 0,
                                   VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 128,
                                   &set_layout, &pipeline_layout,
                                   &result) == VK_PIPELINE_LAYOUTS_MADE);
    CHECK(test_set_info.flags == 0);
    CHECK(test_push_range.stageFlags ==
          (VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT));
    CHECK(test_push_range.size == 128);

    /* No set layout: the pipeline layout is not asked for */
    test_calls = 0;
    test_set_layout_result = VK_ERROR_OUT_OF_DEVICE_MEMORY;
    CHECK(vk_pipeline_layouts_make(&fns, HANDLE(VkDevice, 1), bindings, 3, 0,
                                   VK_SHADER_STAGE_COMPUTE_BIT, 96, &set_layout, &pipeline_layout,
                                   &result) == VK_PIPELINE_LAYOUTS_NO_SET_LAYOUT);
    CHECK(result == VK_ERROR_OUT_OF_DEVICE_MEMORY);
    CHECK(test_calls == 1);
    test_set_layout_result = VK_SUCCESS;

    /* No pipeline layout */
    test_pipeline_layout_result = VK_ERROR_OUT_OF_HOST_MEMORY;
    CHECK(vk_pipeline_layouts_make(&fns, HANDLE(VkDevice, 1), bindings, 3, 0,
                                   VK_SHADER_STAGE_COMPUTE_BIT, 96, &set_layout, &pipeline_layout,
                                   &result) == VK_PIPELINE_LAYOUTS_NO_PIPELINE_LAYOUT);
    CHECK(result == VK_ERROR_OUT_OF_HOST_MEMORY);
    test_pipeline_layout_result = VK_SUCCESS;
}

static void test_compute(void) {
    const vk_pipeline_make_fns_t fns = test_fns();
    VkPipeline pipeline = VK_NULL_HANDLE;

    CHECK(vk_pipeline_compute_make(&fns, HANDLE(VkDevice, 1), HANDLE(VkPipelineCache, 7),
                                   HANDLE(VkShaderModule, 8), HANDLE(VkPipelineLayout, 9), 1,
                                   &pipeline) == VK_SUCCESS);
    CHECK(pipeline == HANDLE(VkPipeline, 0x53));
    CHECK(test_cache == HANDLE(VkPipelineCache, 7));
    CHECK(test_compute_info.sType == VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO);
    CHECK(test_compute_info.pNext == 0 && test_compute_info.flags == 0);
    CHECK(test_compute_info.stage.sType == VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO);
    CHECK(test_compute_info.stage.stage == VK_SHADER_STAGE_COMPUTE_BIT);
    CHECK(test_compute_info.stage.module == HANDLE(VkShaderModule, 8));
    CHECK(test_compute_info.stage.pSpecializationInfo == 0);
    CHECK(test_compute_info.layout == HANDLE(VkPipelineLayout, 9));
    CHECK(test_compute_subgroup == 64);

    /* A device that cannot be held to a subgroup size is not asked to */
    CHECK(vk_pipeline_compute_make(&fns, HANDLE(VkDevice, 1), HANDLE(VkPipelineCache, 7),
                                   HANDLE(VkShaderModule, 8), HANDLE(VkPipelineLayout, 9), 0,
                                   &pipeline) == VK_SUCCESS);
    CHECK(test_compute_subgroup == 0);

    /* What Vulkan says is handed back */
    test_pipeline_result = VK_ERROR_INVALID_SHADER_NV;
    CHECK(vk_pipeline_compute_make(&fns, HANDLE(VkDevice, 1), HANDLE(VkPipelineCache, 7),
                                   HANDLE(VkShaderModule, 8), HANDLE(VkPipelineLayout, 9), 0,
                                   &pipeline) == VK_ERROR_INVALID_SHADER_NV);
    test_pipeline_result = VK_SUCCESS;
}

static void test_plan(void) {
    vk_pipeline_stage_plan_t plan;

    /* A vertex and a pixel shader */
    vk_pipeline_stage_plan(&plan, 1, 0, 0, 0, 1, 0, 0);
    CHECK(plan.sources[VK_PIPELINE_GRAPHICS_VERTEX] == VK_PIPELINE_SHADER_FROM_GAME);
    CHECK(plan.sources[VK_PIPELINE_GRAPHICS_GEOMETRY] == VK_PIPELINE_SHADER_FROM_NONE);
    CHECK(plan.sources[VK_PIPELINE_GRAPHICS_HULL] == VK_PIPELINE_SHADER_FROM_NONE);
    CHECK(plan.sources[VK_PIPELINE_GRAPHICS_DOMAIN] == VK_PIPELINE_SHADER_FROM_NONE);
    CHECK(plan.sources[VK_PIPELINE_GRAPHICS_PIXEL] == VK_PIPELINE_SHADER_FROM_GAME);

    /* Rectangles or quads: the core's hull and domain shaders */
    vk_pipeline_stage_plan(&plan, 1, 0, 0, 0, 1, 1, 0);
    CHECK(plan.sources[VK_PIPELINE_GRAPHICS_HULL] == VK_PIPELINE_SHADER_FROM_CORE);
    CHECK(plan.sources[VK_PIPELINE_GRAPHICS_DOMAIN] == VK_PIPELINE_SHADER_FROM_CORE);

    /* ... but the game's own go before them */
    vk_pipeline_stage_plan(&plan, 1, 1, 1, 0, 1, 1, 0);
    CHECK(plan.sources[VK_PIPELINE_GRAPHICS_GEOMETRY] == VK_PIPELINE_SHADER_FROM_GAME);
    CHECK(plan.sources[VK_PIPELINE_GRAPHICS_HULL] == VK_PIPELINE_SHADER_FROM_GAME);
    CHECK(plan.sources[VK_PIPELINE_GRAPHICS_DOMAIN] == VK_PIPELINE_SHADER_FROM_CORE);
    vk_pipeline_stage_plan(&plan, 1, 0, 1, 1, 1, 0, 0);
    CHECK(plan.sources[VK_PIPELINE_GRAPHICS_HULL] == VK_PIPELINE_SHADER_FROM_GAME);
    CHECK(plan.sources[VK_PIPELINE_GRAPHICS_DOMAIN] == VK_PIPELINE_SHADER_FROM_GAME);

    /* No pixel shader: none, but for clip distances, which need one */
    vk_pipeline_stage_plan(&plan, 1, 0, 0, 0, 0, 0, 0);
    CHECK(plan.sources[VK_PIPELINE_GRAPHICS_PIXEL] == VK_PIPELINE_SHADER_FROM_NONE);
    vk_pipeline_stage_plan(&plan, 1, 0, 0, 0, 0, 0, 1);
    CHECK(plan.sources[VK_PIPELINE_GRAPHICS_PIXEL] == VK_PIPELINE_SHADER_FROM_CORE);
    vk_pipeline_stage_plan(&plan, 1, 0, 0, 0, 1, 0, 1);
    CHECK(plan.sources[VK_PIPELINE_GRAPHICS_PIXEL] == VK_PIPELINE_SHADER_FROM_GAME);

    /* No vertex shader */
    vk_pipeline_stage_plan(&plan, 0, 0, 0, 0, 1, 0, 0);
    CHECK(plan.sources[VK_PIPELINE_GRAPHICS_VERTEX] == VK_PIPELINE_SHADER_FROM_NONE);

    CHECK(vk_pipeline_graphics_stage_bit(VK_PIPELINE_GRAPHICS_VERTEX) ==
          VK_SHADER_STAGE_VERTEX_BIT);
    CHECK(vk_pipeline_graphics_stage_bit(VK_PIPELINE_GRAPHICS_GEOMETRY) ==
          VK_SHADER_STAGE_GEOMETRY_BIT);
    CHECK(vk_pipeline_graphics_stage_bit(VK_PIPELINE_GRAPHICS_HULL) ==
          VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT);
    CHECK(vk_pipeline_graphics_stage_bit(VK_PIPELINE_GRAPHICS_DOMAIN) ==
          VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT);
    CHECK(vk_pipeline_graphics_stage_bit(VK_PIPELINE_GRAPHICS_PIXEL) ==
          VK_SHADER_STAGE_FRAGMENT_BIT);
    CHECK(vk_pipeline_graphics_stage_bit(VK_PIPELINE_GRAPHICS_STAGES) == 0);
}

static void test_graphics(void) {
    static vk_pipeline_state_t state;
    static vk_pipeline_host_t host;
    const vk_pipeline_make_fns_t fns = test_fns();
    vk_pipeline_stages_t stages;
    vk_pipeline_vertex_input_t vertex_input;
    VkVertexInputAttributeDescription attributes[2];
    VkVertexInputBindingDescription bindings[2];
    VkVertexInputBindingDivisorDescriptionEXT divisors[1];
    VkPipeline pipeline = VK_NULL_HANDLE;
    uint32_t i;

    /* The stages, each held to the console's subgroups */
    vk_pipeline_stages_begin(&stages, 1);
    CHECK(stages.count == 0);
    vk_pipeline_stages_add(&stages, VK_SHADER_STAGE_VERTEX_BIT, HANDLE(VkShaderModule, 21));
    vk_pipeline_stages_add(&stages, VK_SHADER_STAGE_FRAGMENT_BIT, HANDLE(VkShaderModule, 22));
    CHECK(stages.count == 2);
    CHECK(stages.stages[0].sType == VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO);
    CHECK(stages.stages[0].stage == VK_SHADER_STAGE_VERTEX_BIT);
    CHECK(stages.stages[0].module == HANDLE(VkShaderModule, 21));
    CHECK(strcmp(stages.stages[0].pName, "main") == 0);
    CHECK(stages.stages[0].pNext == &stages.subgroup_size);
    CHECK(stages.stages[1].stage == VK_SHADER_STAGE_FRAGMENT_BIT);
    CHECK(stages.stages[1].module == HANDLE(VkShaderModule, 22));
    CHECK(stages.stages[1].pNext == &stages.subgroup_size);
    CHECK(stages.subgroup_size.requiredSubgroupSize == 64);
    /* (no more than there are stages) */
    for (i = 0; i < 8; i++) {
        vk_pipeline_stages_add(&stages, VK_SHADER_STAGE_GEOMETRY_BIT, HANDLE(VkShaderModule, 23));
    }
    CHECK(stages.count == VK_PIPELINE_GRAPHICS_STAGES);

    /* ... or not, on a device that cannot be */
    vk_pipeline_stages_begin(&stages, 0);
    vk_pipeline_stages_add(&stages, VK_SHADER_STAGE_VERTEX_BIT, HANDLE(VkShaderModule, 21));
    CHECK(stages.count == 1 && stages.stages[0].pNext == 0);

    /* The vertex input: divisors only where there are some */
    memset(attributes, 0, sizeof(attributes));
    memset(bindings, 0, sizeof(bindings));
    memset(divisors, 0, sizeof(divisors));
    vk_pipeline_vertex_input_fill(&vertex_input, attributes, bindings, 2, divisors, 0);
    CHECK(vertex_input.state.sType == VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO);
    CHECK(vertex_input.state.pNext == 0);
    CHECK(vertex_input.state.vertexBindingDescriptionCount == 2);
    CHECK(vertex_input.state.pVertexBindingDescriptions == bindings);
    CHECK(vertex_input.state.vertexAttributeDescriptionCount == 2);
    CHECK(vertex_input.state.pVertexAttributeDescriptions == attributes);
    vk_pipeline_vertex_input_fill(&vertex_input, attributes, bindings, 2, divisors, 1);
    CHECK(vertex_input.state.pNext == &vertex_input.divisor_state);
    CHECK(vertex_input.divisor_state.sType ==
          VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_DIVISOR_STATE_CREATE_INFO);
    CHECK(vertex_input.divisor_state.vertexBindingDivisorCount == 1);
    CHECK(vertex_input.divisor_state.pVertexBindingDivisors == divisors);

    /* The pipeline: every part of the state is pointed at */
    memset(&state, 0, sizeof(state));
    memset(&host, 0, sizeof(host));
    CHECK(vk_pipeline_graphics_make(&fns, HANDLE(VkDevice, 1), HANDLE(VkPipelineCache, 7), &state,
                                    &host, &stages, &vertex_input, HANDLE(VkPipelineLayout, 9),
                                    &pipeline) == VK_SUCCESS);
    CHECK(pipeline == HANDLE(VkPipeline, 0x54));
    CHECK(test_cache == HANDLE(VkPipelineCache, 7));
    CHECK(test_graphics_info.sType == VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO);
    CHECK(test_graphics_info.pNext == &state.rendering);
    CHECK(test_graphics_info.flags == 0);
    CHECK(test_graphics_info.stageCount == 1 && test_graphics_info.pStages == stages.stages);
    CHECK(test_graphics_info.pVertexInputState == &vertex_input.state);
    CHECK(test_graphics_info.pInputAssemblyState == &state.input_assembly);
    CHECK(test_graphics_info.pTessellationState == &state.tessellation);
    CHECK(test_graphics_info.pViewportState == &state.viewport);
    CHECK(test_graphics_info.pRasterizationState == &state.rasterization);
    CHECK(test_graphics_info.pMultisampleState == &state.multisample);
    CHECK(test_graphics_info.pDepthStencilState == vk_pipeline_state_depth_stencil(&state, &host));
    CHECK(test_graphics_info.pColorBlendState == &state.blend);
    CHECK(test_graphics_info.pDynamicState == &state.dynamic);
    CHECK(test_graphics_info.layout == HANDLE(VkPipelineLayout, 9));
    CHECK(test_graphics_info.renderPass == VK_NULL_HANDLE);

    /* A device that sets the vertex input at each draw: none in the pipeline */
    CHECK(vk_pipeline_graphics_make(&fns, HANDLE(VkDevice, 1), HANDLE(VkPipelineCache, 7), &state,
                                    &host, &stages, 0, HANDLE(VkPipelineLayout, 9),
                                    &pipeline) == VK_SUCCESS);
    CHECK(test_graphics_info.pVertexInputState == 0);

    test_pipeline_result = VK_ERROR_OUT_OF_DEVICE_MEMORY;
    CHECK(vk_pipeline_graphics_make(&fns, HANDLE(VkDevice, 1), HANDLE(VkPipelineCache, 7), &state,
                                    &host, &stages, 0, HANDLE(VkPipelineLayout, 9),
                                    &pipeline) == VK_ERROR_OUT_OF_DEVICE_MEMORY);
    test_pipeline_result = VK_SUCCESS;
}

int main(void) {
    test_layouts();
    test_compute();
    test_plan();
    test_graphics();
    if (failures) {
        printf("vk_pipeline_make_test: %d failed\n", failures);
        return 1;
    }
    printf("vk_pipeline_make_test: all passed\n");
    return 0;
}
