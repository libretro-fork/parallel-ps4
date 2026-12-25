// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "common/types.h"

namespace Shader::IR {
enum class Attribute : u64;
enum class ScalarReg : u32;
enum class Patch : u64;
class Inst;
class Value;
} // namespace Shader::IR

namespace Shader::Backend::SPIRV {

using Id = u32;
/* An emitter argument that is an immediate of the IR, not a value: a type of its own, as Id
 * is u32. */
enum Imm32 : u32 {};

class EmitContext;

// Microinstruction emitters
void EmitPrologue(EmitContext& ctx);
void EmitEpilogue(EmitContext& ctx);
Id EmitGetAttribute(EmitContext& ctx, IR::Attribute attr, Imm32 comp, Imm32 index);
Id EmitGetAttributeU1(EmitContext& ctx, IR::Attribute attr, Imm32 comp);
Id EmitGetAttributeU32(EmitContext& ctx, IR::Attribute attr, Imm32 comp);
void EmitSetAttribute(EmitContext& ctx, IR::Attribute attr, Id value, Imm32 comp);
Id EmitGetTessGenericAttribute(EmitContext& ctx, Id vertex_index, Id attr_index, Id comp_index);
void EmitSetTcsGenericAttribute(EmitContext& ctx, Id value, Id attr_index, Id comp_index);
Id EmitReadTcsGenericOuputAttribute(EmitContext& ctx, Id vertex_index, Id attr_index,
                                    Id comp_index);
Id EmitGetPatch(EmitContext& ctx, IR::Patch patch);
void EmitSetPatch(EmitContext& ctx, IR::Patch patch, Id value);

} // namespace Shader::Backend::SPIRV
