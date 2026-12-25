// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <cstring>
#include "common/assert.h"
#include "shader_recompiler/frontend/fetch_shader.h"

namespace Shader::Gcn {

const u32* GetFetchShaderCode(const Info& info, u32 sgpr_base) {
    const u32* code;
    std::memcpy(&code, &info.UserData()[sgpr_base], sizeof(code));
    return code;
}

const FetchShaderData* FindFetchShader(const Info& info, FetchShaderData& storage) {
    if (!info.has_fetch_shader) {
        return nullptr;
    }
    if (info.snapshot) {
        // As the drawing thread parsed it at the draw; a discovery has none
        return info.snapshot->fetch;
    }
    const char* const wrong = gcn_fetch_parse(
        &storage, GetFetchShaderCode(info, info.fetch_shader_sgpr_base), GCN_FETCH_WORDS_MAX);
    ASSERT_MSG(!wrong, "%s (shader 0x%llx)", wrong, static_cast<unsigned long long>(info.pgm_hash));
    return &storage;
}

} // namespace Shader::Gcn
