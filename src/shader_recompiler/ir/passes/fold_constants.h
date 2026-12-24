/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef SHADPS4_SHADER_RECOMPILER_IR_PASSES_FOLD_CONSTANTS_H
#define SHADPS4_SHADER_RECOMPILER_IR_PASSES_FOLD_CONSTANTS_H

/* Works out what of a shader is known when it is translated, and drops what undoes itself:
 * operations on constants, on 0 and 1 and their like, a pack of what an unpack gave, a
 * component of a vector just put together. */

#include "shader_recompiler/ir/ir_inst.h"

RETRO_BEGIN_DECLS

/* Folds the instructions of the list at @root, in order: a block's. An instruction whose
 * result was found stays in the list with nothing left of it (Void). */
void ir_fold_constants(list_hook_t* root);

/* The result of @op on constants: its type (IR_VALUE_*), or IR_VALUE_NONE where @op is not one
 * that is worked out here, or has no result for these operands, as a division by 0 */
uint32_t ir_fold_op(uint32_t op, const uint64_t* args, uint64_t* result_bits);

RETRO_END_DECLS

#endif /* SHADPS4_SHADER_RECOMPILER_IR_PASSES_FOLD_CONSTANTS_H */
