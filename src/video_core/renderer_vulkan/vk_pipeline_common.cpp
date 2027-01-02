// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <stdio.h>

#include "shader_recompiler/backend/spirv/spv_positions.h"
#include "shader_recompiler/resource.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_pipeline_cache.h"
#include "video_core/renderer_vulkan/vk_pipeline_common.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"

namespace Vulkan {

Pipeline::Pipeline(const Instance& instance_, Scheduler& scheduler_, DescriptorHeap& desc_heap_,
                   const Shader::Profile& profile_, VkPipelineCache pipeline_cache,
                   bool is_compute_ /*= false*/)
    : instance{instance_}, scheduler{scheduler_}, desc_heap{desc_heap_}, profile{profile_},
      device{instance_.GetDevice()}, is_compute{is_compute_} {}

Pipeline::~Pipeline() {
    vkDestroyPipeline(device, pipeline, nullptr);
    vkDestroyPipelineLayout(device, pipeline_layout, nullptr);
    vkDestroyDescriptorSetLayout(device, desc_layout, nullptr);
}

void Pipeline::CreateLayouts(const VkDescriptorSetLayoutBinding* bindings, u32 num_bindings,
                             u32 num_descriptors, VkShaderStageFlags stage_flags, const char* kind,
                             u32 more_push) {
    const vk_pipeline_make_fns_t fns = MakeFns();
    const u32 push_size =
        knows_scale ? static_cast<u32>(SPIRV_SCALE_PUSH_OFFSET + sizeof(spirv_scale_push_t))
                    : static_cast<u32>(sizeof(Shader::PushData)) + more_push;
    VkResult result = VK_SUCCESS;
    uses_push_descriptors =
        vk_pipeline_pushes_descriptors(num_descriptors, instance.MaxPushDescriptors()) != 0;
    const vk_pipeline_layouts_made made =
        vk_pipeline_layouts_make(&fns, device, bindings, num_bindings, uses_push_descriptors,
                                 stage_flags, push_size, &desc_layout, &pipeline_layout, &result);
    ASSERT_MSG(made != VK_PIPELINE_LAYOUTS_NO_SET_LAYOUT,
               "Failed to create %s descriptor set layout: %s", kind, ResultName(result));
    ASSERT_MSG(made == VK_PIPELINE_LAYOUTS_MADE, "Failed to create %s pipeline layout: %s", kind,
               ResultName(result));
}

static_assert(SPIRV_SCALE_PUSH_OFFSET >= sizeof(Shader::PushData) + sizeof(spv_positions_push_t) &&
              SPIRV_SCALE_PUSH_OFFSET + sizeof(spirv_scale_push_t) <= 128);

void Pipeline::PushScale(const spirv_scale_push_t& push) const {
    vkCmdPushConstants(scheduler.CommandBuffer(), pipeline_layout,
                       IsCompute() ? VkShaderStageFlags{VK_SHADER_STAGE_COMPUTE_BIT}
                                   : AllGraphicsStageBits,
                       SPIRV_SCALE_PUSH_OFFSET, sizeof(push), &push);
}

void Pipeline::BindResources(VkWriteDescriptorSet* writes, u32 num_writes,
                             const Shader::PushData& push_data) const {
    const VkCommandBuffer cmdbuf = scheduler.CommandBuffer();
    const VkPipelineBindPoint bind_point =
        IsCompute() ? VK_PIPELINE_BIND_POINT_COMPUTE : VK_PIPELINE_BIND_POINT_GRAPHICS;

    const VkShaderStageFlags stage_flags =
        IsCompute() ? VkShaderStageFlags{VK_SHADER_STAGE_COMPUTE_BIT} : AllGraphicsStageBits;
    vkCmdPushConstants(cmdbuf, pipeline_layout, stage_flags, 0u, sizeof(push_data), &push_data);

    // Bind descriptor set.
    if (num_writes == 0) {
        return;
    }

    if (uses_push_descriptors) {
        vkCmdPushDescriptorSetKHR(cmdbuf, bind_point, pipeline_layout, 0, num_writes, writes);
        return;
    }

    const VkDescriptorSet desc_set =
        static_cast<VkDescriptorSet>(desc_heap.Commit(VkDescriptorSetLayout{desc_layout}));
    for (u32 i = 0; i < num_writes; ++i) {
        writes[i].dstSet = desc_set;
    }
    vkUpdateDescriptorSets(device, num_writes, writes, 0, nullptr);
    vkCmdBindDescriptorSets(cmdbuf, bind_point, pipeline_layout, 0, 1, &desc_set, 0, nullptr);
}

void Pipeline::GetDebugString(char* out, size_t size) const {
    size_t length = 0;
    out[0] = '\0';
    for (u32 i = 0; i < Shader::MaxStageTypes; ++i) {
        const Shader::Info* const stage = stages[i];
        if (!stage || length >= size) {
            continue;
        }
        char name[PipelineCache::ShaderNameSize];
        PipelineCache::GetShaderName(name, sizeof(name), stage->hw_stage, stage->pgm_hash);
        const int written = snprintf(out + length, size - length, "%s%s", length ? "," : "", name);
        if (written > 0) {
            length += static_cast<size_t>(written);
        }
    }
}

} // namespace Vulkan
