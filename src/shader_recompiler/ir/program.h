// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "shader_recompiler/backend/dxil/dxil_flatten.h"
#include "shader_recompiler/frontend/gcn_decode.h"
#include "shader_recompiler/info.h"
#include "shader_recompiler/ir/abstract_syntax_list.h"
#include "shader_recompiler/ir/basic_block.h"

namespace Shader::IR {

struct Program {
    explicit Program(Info& info_) : info{info_} {}

    AbstractSyntaxList syntax_list;
    BlockList blocks;
    BlockList post_order_blocks;
    u32 next_reg_index{};
    Info& info;
};

/// @runtime_info: what the finished program's dump also needs of the draw or dispatch it is
/// for (a compute shader's group size); null for the dumps of a program still being made.
void DumpProgram(const Program& program, const Info& info, const char* type = "",
                 const RuntimeInfo* runtime_info = nullptr);

/// Fills in @flat (dxil_ir.h) from @program as it is after the recompiler's passes, with what
/// @info says of its images. What it points at is in the scratch memory of the program's pool.
/// A compute shader's group size is @runtime_info's; without one it is left 0, and no backend
/// takes the program.
void FlattenProgram(const Program& program, const Info& info, dxil_ir_program_t& flat,
                    const RuntimeInfo* runtime_info = nullptr);

} // namespace Shader::IR
