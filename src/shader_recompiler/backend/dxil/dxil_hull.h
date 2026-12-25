/* SPDX-FileCopyrightText: Copyright 2026 parallel-ps4 contributors
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* A hull shader in two.
 *
 * The console runs a hull shader once for each control point it gives on, and any of those runs
 * may also write what is for the whole patch (how much each edge is divided, and numbers for the
 * domain shader) from the points the others have given. Direct3D has two functions for it: one
 * for each point, and one for the patch, which alone can read every point given.
 *
 * So the program is translated twice, each time with what that function is for. This says which
 * instructions that takes, and which of the console's runs write anything for the patch: nearly
 * always the first alone. */

#ifndef DXIL_HULL_H
#define DXIL_HULL_H

#include <retro_common_api.h>
#include <retro_inline.h>

#include "shader_recompiler/backend/dxil/dxil_ir.h"

RETRO_BEGIN_DECLS

/* Which of the two functions takes an instruction or a node's condition */
#define DXIL_HULL_POINT 1u
#define DXIL_HULL_PATCH 2u

/* The most points, and so runs, a patch has */
#define DXIL_HULL_POINTS_MAX 32u

/* Bytes of working memory dxil_hull_split takes, of any alignment a uint32_t has */
size_t dxil_hull_scratch_size(const dxil_ir_program_t* program);

/* @insts (a byte for each instruction) and @nodes (one for each node) get the DXIL_HULL_* that
 * take them. An IF neither has a use for is one whose condition is false; a loop, one that is
 * left at once. Returns 0 for a program whose structure cannot be followed. */
int dxil_hull_split(const dxil_ir_program_t* program, uint8_t* insts, uint8_t* nodes,
                    void* scratch);

/* A bit for each of the console's runs (of @threads) that may write something for the patch,
 * after dxil_hull_split, with the same @scratch. */
uint32_t dxil_hull_writers(const dxil_ir_program_t* program, const uint8_t* insts, uint32_t threads,
                           void* scratch);

RETRO_END_DECLS

#endif
