/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The geometry shader the Direct3D 12 renderer puts between a vertex shader and a pixel
 * shader where Direct3D has not what the console has:
 *
 *   a rectangle list    three vertices a rectangle, its fourth worked out from them (the
 *                       corner's opposite, wherever the corner is among the three), as the
 *                       Vulkan renderer's tessellation stage works it out
 *                       (spirv_stand_ins.c)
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

/* What is given: handed on as it is, but for a rectangle's three vertices */
enum dxil_rect_kind {
    DXIL_RECT_POINT = 1, /* the number of its vertices */
    DXIL_RECT_LINE = 2,
    DXIL_RECT_TRIANGLE = 3,
    DXIL_RECT_RECTANGLE = 4
};

typedef struct dxil_rect {
    enum dxil_rect_kind kind;
    uint32_t written; /* a bit a parameter the vertex shader writes */
    uint32_t read;    /* and the pixel shader reads */
    /* What else the vertex shader writes, for the rasterizer: how many clip and cull distances
     * (eight together at most), and whether the layer's and the viewport's index */
    uint8_t clip_count;
    uint8_t cull_count;
    uint8_t has_layer;
    uint8_t has_viewport;
} dxil_rect_t;

/* Writes the container at @out. Returns its size, 0 if it could not be made. */
size_t dxil_rect_geometry(void* out, size_t room, const dxil_rect_t* rect);

RETRO_END_DECLS

#endif
