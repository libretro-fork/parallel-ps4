// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <span>
#include "shader_recompiler/frontend/fetch_shader.h"
#include "shader_recompiler/frontend/gcn_decode.h"
#include "shader_recompiler/frontend/translate/gcn_translate.h"
#include "shader_recompiler/info.h"
#include "shader_recompiler/ir/basic_block.h"
#include "shader_recompiler/ir/condition.h"
#include "shader_recompiler/ir/ir_emitter.h"

namespace Shader {
struct Info;
struct Profile;
} // namespace Shader

namespace Shader::Gcn {

class Translator {
public:
    explicit Translator(Info& info, const RuntimeInfo& runtime_info, const Profile& profile);

    void Translate(IR::Block* block, u32 pc, IR::Condition cond,
                   std::span<const GcnInst> inst_list);
    void TranslateInstruction(const GcnInst& inst);

    // Instruction categories
    void EmitPrologue(IR::Block* first_block);
    void EmitFetch(const GcnInst& inst);

private:
    void LogMissingOpcode(const GcnInst& inst);

private:
    IR::IREmitter ir;
    gcn_translator_t core{}; ///< what the C code goes by: the same place as ir's
    gcn_pixel_stage_t pixel{};
    gcn_spilled_t spilled{};
    Info& info;
    const RuntimeInfo& runtime_info;
    const Profile& profile;
    FetchShaderData fetch_data{};
    bool opcode_missing = false;
};

} // namespace Shader::Gcn
