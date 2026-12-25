// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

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
        auto buffer = info.ReadUdReg<AmdGpu::Buffer>(sgpr_base, dword_offset);
        buffer.base_address += inst_offset;
        if (data_format) {
            buffer.data_format = data_format;
            buffer.num_format = num_format;
        }
        return buffer;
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

const u32* GetFetchShaderCode(const Info& info, u32 sgpr_base);

/// What the shader's fetch shader does, or null if it has none. With a snapshot (GuestSnapshot)
/// that is the snapshot's own, lent as long as that is there; else it is parsed into @storage.
const FetchShaderData* FindFetchShader(const Info& info, FetchShaderData& storage);

} // namespace Shader::Gcn
