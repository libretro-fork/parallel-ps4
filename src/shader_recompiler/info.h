// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <span>
#include "common/concepts.h"
#include "common/types.h"
#include "shader_recompiler/gcn_info.h"
#include "shader_recompiler/params.h"
#include "shader_recompiler/resource.h"
#include "shader_recompiler/runtime_info.h"

namespace Serialization {
struct Archive;
}

namespace Shader {

struct Info;

/// A thread's own view of the user data of an Info (docs/draw_pipe.md): the draw pipe's second
/// thread reads the user data its draw was set up with, not the Info's own, which the GPU
/// thread is already setting up for the draws after it. None on every other thread, which
/// reads the Info's own.
struct UdView {
    const Info* info;
    const u32* user_data;
    u32 user_data_size;
    const u32* flat;
    u32 flat_size;
    VAddr pgm_base;
    /// Per buffer of the stage, where the draw pipe's first thread put it in its room for
    /// constants (Rasterizer's const_ring), or ~0u; null: none
    const u32* const_offsets;
};
inline constexpr u32 MaxUdViews = 8;
inline thread_local UdView ud_views[MaxUdViews];
inline thread_local u32 num_ud_views;

/// gcn_info_t as the C++ has it: it lets go of its flat buffer, and the thread's view goes before
/// its own user data
struct Info : gcn_info_t {
    Info() {
        gcn_info_init(this, 0, 0, 0);
    }
    Info(HwStage stage_, SwStage l_stage_, const ShaderParams& params) {
        Begin(stage_, l_stage_, params);
    }
    Info(const Info& other) : Info() {
        gcn_info_copy(this, &other);
    }
    Info(Info&& other) noexcept : Info() {
        gcn_info_move(this, &other);
    }
    Info& operator=(const Info& other) {
        gcn_info_copy(this, &other);
        return *this;
    }
    Info& operator=(Info&& other) noexcept {
        gcn_info_move(this, &other);
        return *this;
    }
    ~Info() {
        gcn_info_free(this);
    }

    /// Makes it that of a shader not translated yet, with none of what was found of another
    void Begin(HwStage stage_, SwStage l_stage_, const ShaderParams& params) {
        gcn_info_init(this, stage_, l_stage_, params.hash);
        pgm_base = params.Base();
        SetUserData(params.user_data);
    }

    /// The draw's, lent
    void SetUserData(std::span<const u32> data) {
        user_data = data.data();
        user_data_count = static_cast<u32>(data.size());
    }

    // The lists, with the descriptors as the C++ has them (resource.h)
    Common::Span<const BufferResource> Buffers() const noexcept {
        return {static_cast<const BufferResource*>(&buffers[0]), buffer_count};
    }
    Common::Span<const ImageResource> Images() const noexcept {
        return {static_cast<const ImageResource*>(&images[0]), image_count};
    }
    Common::Span<const SamplerResource> Samplers() const noexcept {
        return {static_cast<const SamplerResource*>(&samplers[0]), sampler_count};
    }

    /// This thread's view, or null: it reads the Info's own
    const UdView* View() const noexcept {
        for (u32 i = 0; i < num_ud_views; ++i) {
            if (ud_views[i].info == this) {
                return &ud_views[i];
            }
        }
        return nullptr;
    }
    /// Where the thread's view says the draw pipe put the stage's buffers, or null
    const u32* ConstOffsets() const noexcept {
        const UdView* const view = View();
        return view ? view->const_offsets : nullptr;
    }
    VAddr PgmBase() const noexcept {
        const UdView* const view = View();
        return view ? view->pgm_base : pgm_base;
    }
    const u32* UserData() const noexcept {
        const UdView* const view = View();
        return view ? view->user_data : user_data;
    }
    const u32* FlatBuf() const noexcept {
        const UdView* const view = View();
        return view ? view->flat : flat;
    }
    size_t FlatSize() const noexcept {
        const UdView* const view = View();
        return view ? view->flat_size : flat_count;
    }

    /// The V# at @dword_offset of the table register @pointer has the address of
    gcn_snapshot_read_t ReadSharp(u32 pointer, u32 dword_offset) const noexcept {
        gcn_snapshot_read_t read{pointer, dword_offset, {}};
        gcn_info_read_words(this, UserData(), pointer, dword_offset, read.words);
        return read;
    }

    void ReadTessConstants(gcn_tess_constants_t& constants) const {
        gcn_info_read_tess(this, UserData(), &constants);
    }

    void Serialize(Serialization::Archive& ar) const;
    bool Deserialize(Serialization::Archive& ar);
};
static_assert(NUM_USER_DATA_REGS == GCN_USER_DATA_WORDS &&
              ShaderParams::NumShaderUserData == GCN_USER_DATA_WORDS);

} // namespace Shader
