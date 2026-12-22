/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The geometry shader the Direct3D 12 renderer puts between a vertex shader and a pixel
 * shader where Direct3D has not what the console has:
 *
 *   a rectangle list    three vertices a rectangle, its fourth worked out from them (the
 *                       corner's opposite, wherever the corner is among the three), as the
 *                       Vulkan renderer's tessellation stage works it out
 *                       (emit_spirv_quad_rect.cpp)
 *   parameters missing  a pixel shader reads one the vertex shader does not write: Direct3D
 *                       makes no pipeline of the two. Nought is given.
 *
 * Made as a program of the IR (dxil_ir.h) and translated as any other. It takes memory for
 * the time it is made: not for the drawing thread. */

#ifndef SHADPS4_SHADER_RECOMPILER_BACKEND_DXIL_RECT_H
#define SHADPS4_SHADER_RECOMPILER_BACKEND_DXIL_RECT_H

#include <stddef.h>
#include <stdint.h>

#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* The most bytes the shader's container takes */
#define DXIL_RECT_ROOM ((size_t)256 * 1024)

/* Writes the container at @out. @rectangle: a triangle given is a rectangle's three
 * vertices; else it is handed on as it is. @written, @read: a bit a parameter the vertex
 * shader writes and the pixel shader reads. Returns the container's size, 0 if it could not
 * be made. */
size_t dxil_rect_geometry(void* out, size_t room, int rectangle, uint32_t written, uint32_t read);

RETRO_END_DECLS

#endif
