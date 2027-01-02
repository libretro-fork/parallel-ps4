// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "shader_recompiler/info.h"
#include "video_core/renderer_vulkan/vk_compute_pipeline.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_pipeline_state.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"

namespace Vulkan {

ComputePipeline::ComputePipeline(const Instance& instance, Scheduler& scheduler,
                                 DescriptorHeap& desc_heap, const Shader::Profile& profile,
                                 VkPipelineCache pipeline_cache, ComputePipelineKey compute_key_,
                                 const Shader::Info& info_, const Shader::RuntimeInfo& runtime_info,
                                 VkShaderModule module, SerializationSupport& sdata,
                                 bool preloading /*=false*/)
    : Pipeline{instance, scheduler, desc_heap, profile, pipeline_cache, true},
      compute_key{compute_key_} {
    stages[int(Shader::SwStage::Compute)] = &info_;
    knows_scale = StageKnowsScale(&info_, runtime_info);
    const Shader::Info* const info = &info_;
    char debug_str[DebugStringSize];
    GetDebugString(debug_str, sizeof(debug_str));

    // During deserialization the sharps are out of reach, and only the "is storage" flag (not
    // even effective yet) would come from them, so every buffer is a storage buffer
    // (vk_pipeline_state.h)
    u32 binding{};
    VkDescriptorSetLayoutBinding bindings[VK_PIPELINE_STAGE_BINDINGS];
    const u32 num_bindings = vk_pipeline_stage_bindings(
        info, info->FlatBuf(), VK_SHADER_STAGE_COMPUTE_BIT, &binding, bindings);

    uses_push_descriptors = binding < instance.MaxPushDescriptors();
    CreateDescSetLayout(bindings, num_bindings, "compute");
    CreatePipelineLayout(VK_SHADER_STAGE_COMPUTE_BIT, "compute");
    const VkDevice vk_device{device};
    SetObjectName(vk_device, pipeline_layout, "Compute PipelineLayout %s", debug_str);

    VkPipelineShaderStageRequiredSubgroupSizeCreateInfo subgroup_size_ci{};
    subgroup_size_ci.sType =
        VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO;
    subgroup_size_ci.requiredSubgroupSize = 64;
    VkComputePipelineCreateInfo compute_pipeline_ci{};
    compute_pipeline_ci.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    compute_pipeline_ci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    compute_pipeline_ci.stage.pNext =
        instance.IsSubgroupSize64Supported() ? &subgroup_size_ci : nullptr;
    compute_pipeline_ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    compute_pipeline_ci.stage.module = module;
    compute_pipeline_ci.stage.pName = "main";
    compute_pipeline_ci.layout = pipeline_layout;
    const VkResult pipeline_result = vkCreateComputePipelines(
        device, pipeline_cache, 1, &compute_pipeline_ci, nullptr, &pipeline);
    ASSERT_MSG(pipeline_result == VK_SUCCESS, "Failed to create compute pipeline: %s",
               ResultName(pipeline_result));
    SetObjectName(vk_device, pipeline, "Compute Pipeline %s", debug_str);
}

ComputePipeline::~ComputePipeline() = default;

} // namespace Vulkan
