// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "common/types.h"
#include "shader_recompiler/frontend/fetch_shader.h"
#include "shader_recompiler/info.h"
#include "shader_recompiler/stage_key.h"

namespace Shader {

/// @key for a draw with the shader of @info, whose fetch shader does @fetch (or null)
inline void MakeStageKey(gcn_stage_key_t& key, const Info& info, const Gcn::FetchShaderData* fetch,
                         const RuntimeInfo& runtime_info, const gcn_bindings_t& start) {
    gcn_key_begin(&key, start.unified, start.buffer);
    if (fetch) {
        for (const Gcn::VertexAttribute& attribute : fetch->Attributes()) {
            using InstanceIdType = Gcn::VertexAttribute::InstanceIdType;
            const InstanceIdType step_rate = attribute.GetStepRate();
            const auto sharp = std::bit_cast<std::array<u32, 4>>(attribute.GetSharp(info));
            gcn_key_add_attribute(
                &key, sharp.data(),
                step_rate == InstanceIdType::None            ? 0
                : step_rate == InstanceIdType::OverStepRate0 ? runtime_info.sw.vs.step_rate_0
                : step_rate == InstanceIdType::OverStepRate1 ? runtime_info.sw.vs.step_rate_1
                                                             : 1);
        }
    }
    const gcn_resources_t resources = gcn_info_resources(&info);
    gcn_key_add_resources(&key, &resources, info.FlatBuf(), info.PgmBase());
}

/// What the registers say of a stage (@runtime_info), with what only its tessellation constants
/// do, or its neighbours: @runtime_info itself for a stage without any, else
/// @storage
inline const RuntimeInfo& WithItsOwn(const Info& info, const RuntimeInfo& runtime_info,
                                     RuntimeInfo& storage) {
    const bool forgets_scale =
        runtime_info.props.knows_scale != 0 && !gcn_info_counts_pixels(&info);
    if (runtime_info.hw_stage == HwStage::Geometry) {
        storage = runtime_info;
        storage.props.knows_scale = runtime_info.props.knows_scale && !forgets_scale;
        gcn_runtime_meet(&storage, info.loads, info.stores, info.uses_patches);
        return storage;
    }
    if (runtime_info.hw_stage == HwStage::Fragment) {
        storage = runtime_info;
        storage.props.knows_scale = runtime_info.props.knows_scale && !forgets_scale;
        gcn_runtime_reach(&storage, info.mrt_mask);
        return storage;
    }
    if (info.sw_stage != SwStage::TessellationControl &&
        info.sw_stage != SwStage::TessellationEval) {
        if (!forgets_scale && info.sw_stage != SwStage::Vertex) {
            return runtime_info;
        }
        storage = runtime_info;
        // The same code at any scale
        storage.props.knows_scale = runtime_info.props.knows_scale && !forgets_scale;
        if (info.sw_stage == SwStage::Vertex) {
            gcn_runtime_reach_vertex(&storage);
        }
        return storage;
    }
    gcn_tess_constants_t constants;
    info.ReadTessConstants(constants);
    storage = runtime_info;
    storage.props.knows_scale = runtime_info.props.knows_scale && !forgets_scale;
    gcn_runtime_add_tess(&storage, &constants);
    gcn_runtime_meet(&storage, info.loads, info.stores, info.uses_patches);
    return storage;
}

/**
 * What a permutation of a shader was made for: what the registers said, what the fetch shader did
 * and what its descriptors were. Separate from the runtime information, as which descriptors there
 * are is only known once the shader was translated.
 */
struct StageSpecialization {
    RuntimeInfo runtime_info{};
    Gcn::FetchShaderData fetch_shader_data{};
    gcn_stage_key_t key; ///< without words: none yet

    StageSpecialization() {
        key.word_count = 0;
    }
    StageSpecialization(const RuntimeInfo& runtime_info_, const Gcn::FetchShaderData* fetch,
                        const gcn_stage_key_t& key_)
        : runtime_info{runtime_info_} {
        if (runtime_info.hw_stage == HwStage::Geometry) {
            // Lent by the draw or the compile. Its hash stays
            runtime_info.hw.gs.copy_code = nullptr;
            runtime_info.hw.gs.copy_word_count = 0;
        }
        if (fetch) {
            fetch_shader_data = *fetch;
        }
        memcpy(&key, &key_, gcn_key_size(&key_));
    }
    StageSpecialization(const StageSpecialization& other) noexcept
        : runtime_info{other.runtime_info}, fetch_shader_data{other.fetch_shader_data} {
        memcpy(&key, &other.key, gcn_key_size(&other.key));
    }
    StageSpecialization& operator=(const StageSpecialization& other) noexcept {
        if (this != &other) {
            runtime_info = other.runtime_info;
            fetch_shader_data = other.fetch_shader_data;
            memcpy(&key, &other.key, gcn_key_size(&other.key));
        }
        return *this;
    }

    /// Whether a shader made for this does for such a draw
    bool DoesFor(const RuntimeInfo& now, const Gcn::FetchShaderData* fetch,
                 const gcn_stage_key_t& now_key) const {
        return key.word_count != 0 && gcn_key_does_for(&key, &now_key) && runtime_info == now &&
               (fetch ? fetch_shader_data == *fetch : fetch_shader_data.Empty());
    }

    void Serialize(Serialization::Archive& ar) const;
    bool Deserialize(Serialization::Archive& ar);
};

/// The specialization of a shader just translated, with what it was translated from. Not in line:
/// the key it is made in is for this function's stack, not its callers'.
[[gnu::noinline]] inline StageSpecialization SpecializationOf(const Info& info,
                                                              const RuntimeInfo& runtime_info,
                                                              const gcn_bindings_t& start) {
    Gcn::FetchShaderData fetch_storage;
    const Gcn::FetchShaderData* const fetch =
        info.sw_stage == SwStage::Vertex ? Gcn::FindFetchShader(info, fetch_storage) : nullptr;
    gcn_stage_key_t key;
    MakeStageKey(key, info, fetch, runtime_info, start);
    RuntimeInfo storage{};
    return {WithItsOwn(info, runtime_info, storage), fetch, key};
}

} // namespace Shader
