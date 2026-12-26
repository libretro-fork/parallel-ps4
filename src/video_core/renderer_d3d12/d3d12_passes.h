/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The shaders of what the Direct3D 12 renderer draws by itself: the game's picture shown, and
 * those of the console's own passes over its targets that take a draw (d3d12_draws.h). Made
 * once, of the translator's program form, so that a pass is a draw like the game's. */

#ifndef SHADPS4_VIDEO_CORE_RENDERER_D3D12_PASSES_H
#define SHADPS4_VIDEO_CORE_RENDERER_D3D12_PASSES_H

#include "video_core/renderer_d3d12/d3d12_shader.h"

RETRO_BEGIN_DECLS

/* Covers the target with one triangle, of vertices 0 to 2 and no buffer. It hands nothing on
 * but the position. */
#define D3D12_PASS_VERTEX 0u
/* The texture laid over the target: image 0, sampler 0, at the coordinates
 * dxil_host_fullscreen_vertex hands on */
#define D3D12_PASS_SHOW 1u
/* One sample of the multisampled image 0, at the pixel: which is buffer 0's first word.
 * d3d12_passes_colour and d3d12_passes_plane find the one for what is read and written. */
#define D3D12_PASS_COLOUR 2u
#define D3D12_PASS_PLANE 5u
/* The motion pass (d3d12_motion.h): a draw's triangles from where its vertices were stored, and
 * the way back from each pixel to where it was. Buffers: 0 the draw's four words, 1 its run and
 * 2 the run of the frame before's. */
#define D3D12_PASS_MOTION_VERTEX 11u
#define D3D12_PASS_MOTION 12u
/* The depth of image 0, of one sample, at the pixel */
#define D3D12_PASS_DEPTH 13u
/* Depth of several samples of what was drawn as a wider colour: a sample's depth is the bits of
 * its number in the texel. Buffer 1 has the colour's rows, as they are in memory; 0 how many
 * words a row takes, the first row there, how many samples there are, and 1 where each is 16
 * bits and not 32. */
#define D3D12_PASS_SPREAD 14u
#define D3D12_PASS_SHADERS 15u

typedef struct d3d12_passes {
    d3d12_shader_t* shaders[D3D12_PASS_SHADERS];
} d3d12_passes_t;

/* Returns 0, with nothing made, if there is no memory */
int d3d12_passes_create(d3d12_passes_t* passes);
void d3d12_passes_destroy(d3d12_passes_t* passes);

/* A colour as it is, all four of its components. @component: what they are of both images
 * (DXIL_SIGNATURE_*). */
uint32_t d3d12_passes_colour(unsigned component);
/* A depth target's depth, or with @is_stencil its stencil, in every component of a target of
 * @component. As the Vulkan renderer: the depth's bits in a target of whole numbers, the
 * stencil as a fraction of 255 in one that is not. */
uint32_t d3d12_passes_plane(int is_stencil, unsigned component);

/* What shader @number is known by in a pipeline's key, in this run and those after it; and the
 * one known by @stage_hash, NULL if that is none of these */
uint64_t d3d12_passes_hash(uint32_t number);
const d3d12_shader_t* d3d12_passes_kept(const d3d12_passes_t* passes, uint64_t stage_hash);

RETRO_END_DECLS

#endif
