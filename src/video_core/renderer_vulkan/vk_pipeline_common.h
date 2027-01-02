// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "shader_recompiler/backend/spirv/spirv_scale.h"
#include "shader_recompiler/gcn_info.h"
#include "shader_recompiler/profile.h"
#include "shader_recompiler/runtime_info.h"
#include "video_core/renderer_vulkan/vk_common.h"
#include "video_core/renderer_vulkan/vk_pipeline_make.h"

#include "common/small_vector.h"

namespace Shader {
struct Info;
struct PushData;
} // namespace Shader

namespace Vulkan {

static constexpr VkShaderStageFlags AllGraphicsStageBits =
    VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT |
    VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT | VK_SHADER_STAGE_GEOMETRY_BIT |
    VK_SHADER_STAGE_FRAGMENT_BIT;

class Instance;
class Scheduler;
class DescriptorHeap;

class Pipeline {
public:
    Pipeline(const Instance& instance, Scheduler& scheduler, DescriptorHeap& desc_heap,
             const Shader::Profile& profile, VkPipelineCache pipeline_cache,
             bool is_compute = false);
    virtual ~Pipeline();

    Pipeline(const Pipeline&) = delete;
    Pipeline& operator=(const Pipeline&) = delete;

    VkPipeline Handle() const noexcept {
        return pipeline;
    }

    VkPipelineLayout GetLayout() const noexcept {
        return pipeline_layout;
    }

    /// The stages the pipeline binds from, at *@out (some null for a graphics pipeline): the
    /// last for a compute pipeline, the others for a graphics one. Returns how many.
    u32 GetStages(const Shader::Info* const** out) const {
        static_assert(static_cast<u32>(Shader::SwStage::Compute) == Shader::MaxStageTypes - 1);
        if (is_compute) {
            *out = stages + Shader::MaxStageTypes - 1;
            return 1;
        }
        *out = stages;
        return Shader::MaxStageTypes - 1;
    }

    const Shader::Info& GetStage(Shader::SwStage stage) const noexcept {
        return *stages[u32(stage)];
    }

    /// The guest's shader at @stage, null where the pipeline has none
    const Shader::Info* StageInfo(Shader::SwStage stage) const noexcept {
        return stages[u32(stage)];
    }

    /// The hash of the guest's shader at @stage, 0 where the pipeline has none
    u64 StageHash(Shader::SwStage stage) const noexcept {
        const Shader::Info* info = stages[u32(stage)];
        return info ? info->pgm_hash : 0;
    }

    bool IsCompute() const {
        return is_compute;
    }

    /// The guest's shaders the pipeline binds from: a pipeline made on the compiler thread was
    /// made from copies of them, and is given the cache's own once it is filed
    /// @infos holds Shader::MaxStageTypes stages
    void SetStages(const Shader::Info* const* infos) {
        for (u32 i = 0; i < Shader::MaxStageTypes; ++i) {
            stages[i] = infos[i];
        }
    }

    /// Binds the push data and @num_writes descriptor writes at @set_writes (their dstSet is
    /// filled in where a descriptor set is used)
    void BindResources(VkWriteDescriptorSet* writes, u32 num_writes,
                       const Shader::PushData& push_data) const;

    /// Its shaders were made to know that the game's frame is drawn smaller, and are to be told
    /// how much at each draw (PushScale, before or after BindResources)
    bool KnowsScale() const noexcept {
        return knows_scale;
    }
    void PushScale(const spirv_scale_push_t& push) const;

protected:
    /// The names of the pipeline's shaders, comma separated, into @out
    void GetDebugString(char* out, size_t size) const;

    /// Room enough for GetDebugString
    static constexpr size_t DebugStringSize = 192;

    /// Creates desc_layout from @bindings, which are @num_descriptors descriptors (as push
    /// descriptors where the device takes as many), and pipeline_layout over it, with the push
    /// data, and @more_push bytes behind them, visible to @stage_flags (vk_pipeline_make.h)
    void CreateLayouts(const VkDescriptorSetLayoutBinding* bindings, u32 num_bindings,
                       u32 num_descriptors, VkShaderStageFlags stage_flags, const char* kind,
                       u32 more_push = 0);

    /// Vulkan's functions, as vk_pipeline_make.h takes them
    static vk_pipeline_make_fns_t MakeFns() noexcept {
        vk_pipeline_make_fns_t fns;
        fns.set_layout = vkCreateDescriptorSetLayout;
        fns.pipeline_layout = vkCreatePipelineLayout;
        fns.compute = vkCreateComputePipelines;
        fns.graphics = vkCreateGraphicsPipelines;
        return fns;
    }

    /// Whether a shader's code was made to know the scale
    static bool StageKnowsScale(const Shader::Info* info, const Shader::RuntimeInfo& runtime) {
        return info && runtime.props.knows_scale && gcn_info_counts_pixels(info);
    }

    const Instance& instance;
    Scheduler& scheduler;
    DescriptorHeap& desc_heap;
    const Shader::Profile& profile;
    VkDevice device;
    VkPipeline pipeline{VK_NULL_HANDLE};
    VkPipelineLayout pipeline_layout{VK_NULL_HANDLE};
    VkDescriptorSetLayout desc_layout{VK_NULL_HANDLE};
    const Shader::Info* stages[Shader::MaxStageTypes]{};
    bool uses_push_descriptors{};
    bool is_compute;
    bool knows_scale{};
};

} // namespace Vulkan
