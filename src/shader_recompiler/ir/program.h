// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <memory>
#include <string>
#include <vector>
#include "shader_recompiler/backend/dxil/dxil_emit.h"
#include "shader_recompiler/backend/dxil/dxil_ir.h"
#include "shader_recompiler/frontend/instruction.h"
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
void DumpProgram(const Program& program, const Info& info, const std::string& type = "",
                 const RuntimeInfo* runtime_info = nullptr);

/// A program laid flat for the C backends (dxil_ir.h): the arrays, and the view of them the
/// backends take. Kept by whoever translates and filled again for each program, so that the
/// arrays' memory is made once.
struct FlatProgram {
    dxil_ir_program_t view{};
    std::vector<dxil_ir_node_t> nodes;
    std::vector<dxil_ir_block_t> blocks;
    std::vector<dxil_ir_inst_t> insts;
    std::vector<dxil_ir_value_t> args;
    std::vector<dxil_ir_image_t> images;
};

/// Fills @flat from @program as it is after the recompiler's passes, with what @info says of
/// its images. Blocks and instructions are numbered in the order the program lists them.
/// A compute shader's group size is @runtime_info's; without one it is left 0, and no
/// backend takes the program.
void FlattenProgram(const Program& program, const Info& info, FlatProgram& flat,
                    const RuntimeInfo* runtime_info = nullptr);

/// What the DXIL translator is given and gives, for one program
struct DxilTranslation {
    FlatProgram flat;
    std::vector<u64> storage;
    std::vector<u64> scratch;
    std::vector<u8> container;
    /// Too big for the stack
    std::unique_ptr<dxil_emit_result_t> result;
    const dxil_module_t* module{};
};

/// @flat, filled in, made a DXIL container (its size is returned) with what is said of it in
/// result. 0 if the translator does not take it.
size_t TranslateToDxil(DxilTranslation& translation);

} // namespace Shader::IR
