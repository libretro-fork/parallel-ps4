// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <encodings/xxh3.h>
#include "common/small_vector.h"

#include "shader_recompiler/frontend/fetch_shader.h"
#include "video_core/amdgpu/graphics_key.h"
#include "video_core/amdgpu/liverpool_values.h"
#include "video_core/amdgpu/registers.h"
#include "video_core/renderer_vulkan/vk_pipeline_common.h"
#include "video_core/renderer_vulkan/vk_pipeline_state.h"

namespace VideoCore {
class BufferCache;
class TextureCache;
} // namespace VideoCore

namespace Vulkan {

static constexpr u32 MaxShaderStages = static_cast<u32>(Shader::SwStage::NumLogicalStages);
static constexpr u32 MaxVertexBufferCount = 32;

class Instance;
class Scheduler;
class DescriptorHeap;

template <typename T>
using VertexInputs = Common::StaticVector<T, MaxVertexBufferCount>;

/// amdgpu_graphics_key_t with how it is made, compared and kept
struct GraphicsPipelineKey : amdgpu_graphics_key_t {
    GraphicsPipelineKey() {
        memset(this, 0, sizeof(*this));
    }

    bool operator==(const GraphicsPipelineKey& key) const noexcept {
        return memcmp(this, &key, sizeof(key)) == 0;
    }

    /// The key's bytes hashed, as the pipeline cache files it
    u64 Hash() const noexcept {
        return xxh3_64(this, sizeof(*this), 0);
    }

    void Serialize(Serialization::Archive& ar) const;
    bool Deserialize(Serialization::Archive& ar);
};

static_assert(sizeof(GraphicsPipelineKey) == sizeof(amdgpu_graphics_key_t) &&
              MaxShaderStages == AMDGPU_KEY_STAGES &&
              MaxVertexBufferCount == AMDGPU_KEY_VERTEX_BUFFERS &&
              MaxVertexBufferCount == VK_PIPELINE_VERTEX_INPUTS);

class GraphicsPipeline : public Pipeline {
public:
    struct SerializationSupport {
        VertexInputs<VkVertexInputAttributeDescription> vertex_attributes{};
        VertexInputs<VkVertexInputBindingDescription> vertex_bindings{};
        VertexInputs<VkVertexInputBindingDivisorDescriptionEXT> divisors{};
        VkPipelineMultisampleStateCreateInfo multisampling{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        // The SPIR-V the shader recompiler emits for the stages it adds, as it hands them over
        Common::HeapArray<u32> tcs{};
        Common::HeapArray<u32> tes{};

        void Serialize(Serialization::Archive& ar) const;
        bool Deserialize(Serialization::Archive& ar);
    };

    /// @stages, @runtime_infos and @modules hold MaxShaderStages each
    GraphicsPipeline(const Instance& instance, Scheduler& scheduler, DescriptorHeap& desc_heap,
                     const Shader::Profile& profile, const GraphicsPipelineKey& key,
                     VkPipelineCache pipeline_cache, const Shader::Info* const* stages,
                     const Shader::RuntimeInfo* runtime_infos,
                     const Shader::Gcn::FetchShaderData* fetch_shader,
                     const VkShaderModule* modules, SerializationSupport& sdata, bool preloading);
    ~GraphicsPipeline();

    const Shader::Gcn::FetchShaderData& GetFetchShader() const noexcept {
        return fetch_shader;
    }

    const GraphicsPipelineKey& GetGraphicsKey() const {
        return key;
    }

    /// Its vertex shader keeps where its vertices landed (spv_positions.h), and is to be told
    /// where at each draw
    bool StoresPositions() const noexcept {
        return stores_positions;
    }

    /// The vertex inputs a draw sets (vk_pipeline_vertex_inputs_dynamic), each with the V# its
    /// vertex buffer is bound by: how many there are. The arrays have room for
    /// MaxVertexBufferCount
    u32 GetVertexInputs(VkVertexInputAttributeDescription2EXT* attributes,
                        VkVertexInputBindingDescription2EXT* bindings, gcn_vsharp_t* guest_buffers,
                        u32 step_rate_0, u32 step_rate_1) const {
        const Shader::Info& vs_info = GetStage(Shader::SwStage::Vertex);
        return vk_pipeline_vertex_inputs_dynamic(&vs_info, vs_info.UserData(), &fetch_shader,
                                                 step_rate_0, step_rate_1, attributes, bindings,
                                                 guest_buffers);
    }

private:
    /// The descriptor set layout of all the stages' bindings, and the pipeline layout
    void BuildLayouts(bool preloading);

private:
    GraphicsPipelineKey key;
    Shader::Gcn::FetchShaderData fetch_shader{};
    bool stores_positions{};
};

} // namespace Vulkan
