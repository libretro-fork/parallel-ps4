// SPDX-FileCopyrightText: Copyright 2025 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <array>
#include <bit>
#include <cstring>
#include "common/types.h"
#include "shader_recompiler/gcn_sharp.h"
#include "shader_recompiler/ir/type.h"
#include "video_core/amdgpu/resource.h"

#include "common/small_vector.h"

namespace Shader {

static constexpr u32 NUM_USER_DATA_REGS = 16;
static constexpr u32 NUM_IMAGES = GCN_IMAGES_MAX;
static constexpr u32 NUM_BUFFERS = GCN_BUFFERS_MAX;
static constexpr u32 NUM_SAMPLERS = GCN_SAMPLERS_MAX;
static constexpr u32 NUM_FMASKS = GCN_FMASKS_MAX;

// The resources of gcn_sharp.h, with their descriptors as the C++ has them

struct BufferResource : gcn_buffer_resource_t {
    BufferResource() = default;
    BufferResource(const gcn_buffer_resource_t& buffer) : gcn_buffer_resource_t(buffer) {}

    bool IsSpecial() const noexcept {
        return buffer_kind != GCN_BUFFER_GUEST;
    }

    AmdGpu::Buffer GetSharp(const auto& info) const noexcept {
        std::array<u32, 4> words;
        gcn_buffer_sharp(this, info.FlatBuf(), fixup == IR_FIXUP_PROGRAM_BASE ? info.PgmBase() : 0,
                         words.data());
        return std::bit_cast<AmdGpu::Buffer>(words);
    }
};
using BufferResourceList = Common::StaticVector<BufferResource, NUM_BUFFERS>;

struct ImageResource : gcn_image_resource_t {
    /// The host has the bits of the texels of @image, this one's T#, as whole numbers, in the view
    /// it binds (ImageViewInfo) as in the shader
    bool IsRaw(const AmdGpu::Image& image) const noexcept {
        const auto words = std::bit_cast<std::array<u32, 8>>(image);
        return gcn_image_is_raw(this, words.data()) != 0;
    }

    AmdGpu::Image GetSharp(const auto& info) const noexcept {
        std::array<u32, 8> words;
        gcn_image_sharp(this, info.FlatBuf(), words.data());
        return std::bit_cast<AmdGpu::Image>(words);
    }

    u32 NumBindings(const auto& info) const {
        if (level_binding != GCN_LEVELS_ARRAY) {
            return 1;
        }
        std::array<u32, 8> words;
        gcn_image_sharp(this, info.FlatBuf(), words.data());
        return gcn_image_bindings(this, words.data());
    }
};
using ImageResourceList = Common::StaticVector<ImageResource, NUM_IMAGES>;

struct SamplerResource : gcn_sampler_resource_t {
    AmdGpu::Sampler GetSharp(const auto& info) const noexcept {
        std::array<u32, 4> words;
        gcn_sampler_sharp(this, info.FlatBuf(), words.data());
        AmdGpu::Sampler sampler;
        std::memcpy(static_cast<void*>(&sampler), words.data(), sizeof(sampler));
        return sampler;
    }
};
using SamplerResourceList = Common::StaticVector<SamplerResource, NUM_SAMPLERS>;

struct FMaskResource : gcn_fmask_resource_t {};
using FMaskResourceList = Common::StaticVector<FMaskResource, NUM_FMASKS>;

// The C code has the lists of these as lists of what they are made of
static_assert(sizeof(BufferResource) == sizeof(gcn_buffer_resource_t) &&
              sizeof(ImageResource) == sizeof(gcn_image_resource_t) &&
              sizeof(SamplerResource) == sizeof(gcn_sampler_resource_t) &&
              sizeof(FMaskResource) == sizeof(gcn_fmask_resource_t));
static_assert(sizeof(AmdGpu::Buffer) == 16 && sizeof(AmdGpu::Image) == 32 &&
              sizeof(AmdGpu::Sampler) == 16);

struct PushData {
    static constexpr u32 XOffsetIndex = 0;
    static constexpr u32 YOffsetIndex = 1;
    static constexpr u32 XScaleIndex = 2;
    static constexpr u32 YScaleIndex = 3;
    static constexpr u32 BufOffsetIndex = 4;

    float xoffset;
    float yoffset;
    float xscale;
    float yscale;
    std::array<u8, NUM_BUFFERS> buf_offsets;

    void AddOffset(u32 binding, u32 offset) {
        ASSERT(offset < 256 && binding < buf_offsets.size());
        buf_offsets[binding] = offset;
    }
};
static_assert(sizeof(PushData) == 72, "The positions' push constants follow (spv_positions.h)");
static_assert(sizeof(PushData) <= 128,
              "PushData size is greater than minimum size guaranteed by Vulkan spec");

} // namespace Shader
