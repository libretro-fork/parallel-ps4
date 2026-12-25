/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* A flat program (dxil_ir.h) as one run of bytes: what the Dump Shaders option writes beside
 * the text of a program, so that a game's shaders can be put through the translator without
 * the game and with nothing lost (the text rounds floats and does not say what an image is).
 *
 * The bytes are the program's own arrays one after another behind a header, each at a
 * multiple of 8, in the byte order of the machine that wrote them (little-endian on every
 * machine the core runs on). Reading copies nothing: the program's arrays are the bytes. */

#ifndef SHADPS4_SHADER_RECOMPILER_BACKEND_DXIL_IR_FILE_H
#define SHADPS4_SHADER_RECOMPILER_BACKEND_DXIL_IR_FILE_H

#include <stddef.h>
#include <stdint.h>

#include <retro_common_api.h>

#include "shader_recompiler/backend/dxil/dxil_ir.h"

RETRO_BEGIN_DECLS

/* 2: a compute shader's group size. 3: the user data buffer, a geometry shader's primitives. 4:
 * the parameters stages have not in common. 5: hull and domain shaders */
#define DXIL_IR_FILE_VERSION 5u

/* How many bytes @program is as a file. */
size_t dxil_ir_file_size(const dxil_ir_program_t* program);

/* Writes @program at @out (dxil_ir_file_size bytes of room, at a multiple of 8). Gives the
 * bytes written, 0 if @capacity is short. */
size_t dxil_ir_file_write(const dxil_ir_program_t* program, void* out, size_t capacity);

/* Makes @program of the @size bytes at @bytes (at a multiple of 8, and kept by the caller
 * for as long as the program is used). Checked: the header, that every array is inside the
 * bytes, and that every place an entry names (a block's instructions, an instruction's
 * operands, an operand's instruction, a node's blocks, a phi's blocks) is inside its array,
 * so the program can be walked without looking again. Gives 1, or 0 for bytes that are not
 * a program. */
int dxil_ir_file_read(const void* bytes, size_t size, dxil_ir_program_t* program);

/* The same check of a program that was not read from a file: 1 if every place an entry
 * names is inside its array. */
int dxil_ir_file_check(const dxil_ir_program_t* program);

RETRO_END_DECLS

#endif
