/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Depth and stencil taken apart, for the Direct3D 12 renderer: a layer of a target that has both
 * copied into a texture of one of them, as games sample them. The two are planes of one image,
 * and Direct3D 12 has a plane copied into a buffer as what it is, and from there into a texture;
 * both on the GPU. Depth of 16 bits with a stencil is of 24 there, and a shader makes it 16
 * again in between. The same the other way: depth has what was drawn or written there as a
 * colour. And between two colours that have as many bits in another order.
 *
 * The drawing thread's. The pipeline is made at the start; the room is the scratch buffer's. */

#ifndef SHADPS4_VIDEO_CORE_RENDERER_D3D12_PLANES_H
#define SHADPS4_VIDEO_CORE_RENDERER_D3D12_PLANES_H

#include "video_core/renderer_d3d12/d3d12_kernel.h"

RETRO_BEGIN_DECLS

typedef struct d3d12_planes {
    d3d12_kernel_t halves;  /* 24 bits to 16 */
    d3d12_kernel_t doubles; /* 16 to 24 */
} d3d12_planes_t;

/* Returns 0 if the shader or its pipeline could not be made */
int d3d12_planes_create(d3d12_planes_t* planes, d3d12_device_t* device);
void d3d12_planes_destroy(d3d12_planes_t* planes);

/* Whether a target of the depth format @depth_format has a plane (@is_stencil: that one) that can
 * be copied so into a texture of @texture_format (DXGI_FORMAT_*) */
int d3d12_planes_fits(uint32_t depth_format, uint32_t texture_format, int is_stencil);

/* Records it, for those and for any two formats of as many bits (liverpool_d3d12_texel_bits), of
 * which either can be depth: layer @from_layer of @from, whole, into level @mip of layer @layer of
 * @to, which is of that size. The list's pipeline and its compute root signature can be others
 * after. Returns 0 when there is no room, or with *@needs_submit when the batch has to be given to
 * the GPU first. */
int d3d12_planes_copy(d3d12_planes_t* planes, const d3d12_kernel_batch_t* batch,
                      d3d12_image_t* from, uint32_t from_layer, int is_stencil, d3d12_image_t* to,
                      uint32_t mip, uint32_t layer, int* needs_submit);

RETRO_END_DECLS

#endif
