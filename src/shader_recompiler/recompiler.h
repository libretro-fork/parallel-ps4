// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <vector>
#include "common/assert.h"
#include "shader_recompiler/backend/spirv/spv_module.h"
#include "shader_recompiler/frontend/gcn_cfg.h"
#include "shader_recompiler/frontend/gcn_syntax.h"
#include "shader_recompiler/ir/basic_block.h"
#include "shader_recompiler/ir/passes/srt_program.h"
#include "shader_recompiler/ir/program.h"
#include "shader_recompiler/profile.h"

namespace Shader {

struct RuntimeInfo;

struct Pools {
    IR::InstPool inst_pool;
    // (the blocks and the program's lists are in it too, until the next translation)
    // A translation's decoded instructions and its control flow graph's blocks: kept from one
    // translation to the next with their storage, where each was allocated anew
    gcn_inst_list_t gcn_insts{};
    gcn_cfg_t gcn_cfg{};
    gcn_structure_t gcn_structure{};
    // What the shader reads through its user data, for the walker
    srt_program_t srt{};
    // The SPIR-V module a translation is written into, reset for each: its buffers keep their
    // storage, so a shader like those before it allocates nothing to be written
    spv_module_t spv;

    explicit Pools() {
        spv_module_init(&spv, spv_module_heap_grow, nullptr);
    }
    ~Pools() {
        spv_module_free(&spv);
        srt_program_free(&srt);
        gcn_structure_free(&gcn_structure);
        gcn_cfg_free(&gcn_cfg);
        gcn_inst_list_free(&gcn_insts);
    }
    Pools(const Pools&) = delete;
    Pools& operator=(const Pools&) = delete;

    void ReleaseContents() {
        inst_pool.ReleaseContents();
    }
};

/// Has what a walker (srt_walkers.h) reads through a bad pointer of the game's be 0: before the
/// first shader is translated or taken from the cache
void HandleWalkerFaults();

[[nodiscard]] IR::Program TranslateProgram(const std::span<const u32>& code, Pools& pools,
                                           Info& info, RuntimeInfo& runtime_info,
                                           const Profile& profile);

} // namespace Shader
