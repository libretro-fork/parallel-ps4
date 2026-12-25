/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef SHADPS4_SHADER_RECOMPILER_IR_IR_NAMES_H
#define SHADPS4_SHADER_RECOMPILER_IR_IR_NAMES_H

/* What things of the recompiler's are called, for dumps and messages */

#include <stddef.h>
#include <stdint.h>

#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* Room enough for any of these names */
#define IR_NAME_ROOM 256

const char* ir_op_name(uint32_t op);

/* The names of a type (of several, all of them), of an attribute (IR_ATTRIBUTE_*) and of a
 * tessellation patch's number (IR_PATCH_*). They are put into the @room bytes at @name where they
 * are not there already; gives the name. */
const char* ir_type_name(uint32_t type, char* name, size_t room);
const char* ir_attribute_name(uint32_t attribute, char* name, size_t room);
const char* ir_patch_name(uint32_t patch, char* name, size_t room);

RETRO_END_DECLS

#endif /* SHADPS4_SHADER_RECOMPILER_IR_IR_NAMES_H */
