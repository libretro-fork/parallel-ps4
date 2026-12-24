// SPDX-FileCopyrightText: Copyright 2021 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "shader_recompiler/ir/abstract_syntax_list.h"
#include "shader_recompiler/ir/basic_block.h"

namespace Shader::IR {

/// Fills @post_order_blocks with the blocks @first_block leads to, each after those it leads to
void PostOrder(Block* first_block, BlockList& post_order_blocks);

} // namespace Shader::IR
