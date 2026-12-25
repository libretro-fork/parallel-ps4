/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef SHADPS4_SHADER_RECOMPILER_BACKEND_SPIRV_EMIT_SPIRV_H
#define SHADPS4_SHADER_RECOMPILER_BACKEND_SPIRV_EMIT_SPIRV_H

#include "shader_recompiler/recompiler.h"

RETRO_BEGIN_DECLS

/* A program translated to the end in SPIR-V, written into @spv (reset for it): its words,
 * @word_count of them, which lie in the module until its next reset. @bindings are those before
 * the stage's, and then those after it. */
const uint32_t* gcn_emit_spirv(spv_module_t* spv, const shader_profile_t* host,
                               const gcn_runtime_info_t* runtime, const gcn_program_t* program,
                               gcn_bindings_t* bindings, size_t* word_count);

RETRO_END_DECLS

#endif /* SHADPS4_SHADER_RECOMPILER_BACKEND_SPIRV_EMIT_SPIRV_H */
