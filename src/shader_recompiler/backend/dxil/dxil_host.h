/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The renderer's own shaders, the ones no game brings: built as DXIL once at start-up, each
 * into storage the caller gives. Plain C89, nothing allocated. */

#ifndef SHADPS4_SHADER_RECOMPILER_BACKEND_DXIL_HOST_H
#define SHADPS4_SHADER_RECOMPILER_BACKEND_DXIL_HOST_H

#include <stddef.h>
#include <stdint.h>

#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* The bytes of scratch memory building one of these shaders takes */
size_t dxil_host_scratch_size(void);

/* A vertex shader that covers the target with one triangle from the vertex's number alone, no
 * vertex buffer: vertices 0 to 2 at (-1,-1), (3,-1) and (-1,3). Outputs SV_Position and
 * TEXCOORD0, the place in a texture laid over the target: (0,1), (2,1) and (0,-1).
 * Returns the container's size, 0 if it does not fit. */
size_t dxil_host_fullscreen_vertex(void* out, size_t capacity, void* scratch,
                                   size_t scratch_size);

/* A pixel shader that writes one colour to target 0. @colour: four floats, as their bits. */
size_t dxil_host_colour_pixel(void* out, size_t capacity, void* scratch, size_t scratch_size,
                              const uint32_t* colour);

RETRO_END_DECLS

#endif
