// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <array>
#include <bit>
#include <span>
#include "common/types.h"
#include "shader_recompiler/frontend/gcn_fetch.h"
#include "shader_recompiler/info.h"

namespace Serialization {
struct Archive;
}

namespace Shader::Gcn {

/// gcn_fetch_attribute_t with what takes the shader's user data to say
struct VertexAttribute : gcn_fetch_attribute_t {
    enum InstanceIdType : u8 {
        None = 0,
        OverStepRate0 = 1,
        OverStepRate1 = 2,
        Plain = 3,
    };

    InstanceIdType GetStepRate() const {
        return static_cast<InstanceIdType>(instance_data);
    }

    AmdGpu::Buffer GetSharp(const Shader::Info& info) const noexcept {
        std::array<u32, 4> words;
        gcn_info_attribute_sharp(&info, info.UserData(), this, words.data());
        return std::bit_cast<AmdGpu::Buffer>(words);
    }
};
static_assert(sizeof(VertexAttribute) == sizeof(gcn_fetch_attribute_t));

struct FetchShaderData : gcn_fetch_t {
    FetchShaderData() noexcept {
        size = 0;
        num_attributes = 0;
        num_ones = 0;
        vertex_offset_sgpr = -1;
        instance_offset_sgpr = -1;
    }

    std::span<const VertexAttribute> Attributes() const noexcept {
        return {static_cast<const VertexAttribute*>(&attributes[0]), num_attributes};
    }

    bool operator==(const FetchShaderData& other) const {
        return gcn_fetch_is_equal(this, &other) != 0;
    }

    bool Empty() const {
        return size == 0;
    }

    void Serialize(Serialization::Archive& ar) const;
    bool Deserialize(Serialization::Archive& buffer);
};

/// Where the draw's fetch shader is
inline const u32* GetFetchShaderCode(const Info& info) {
    return reinterpret_cast<const u32*>(
        gcn_user_address(info.UserData(), info.fetch_shader_sgpr_base));
}

/// gcn_info_find_fetch
inline const FetchShaderData* FindFetchShader(const Info& info, FetchShaderData& storage) {
    return static_cast<const FetchShaderData*>(
        gcn_info_find_fetch(&info, info.UserData(), &storage));
}

} // namespace Shader::Gcn
