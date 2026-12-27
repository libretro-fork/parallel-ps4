/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Textures of several levels or layers that are drawn into, for the Direct3D 12 renderer: which
 * targets are parts of which.
 *
 * A game draws into one level of one layer at a time (a shadow map's cascades, a cube's faces,
 * a picture made smaller step by step) and then samples the whole. Each of those is a target
 * of its own, known by its address (d3d12_draws.h). Here it is worked out from a texture's
 * layout which of its parts each target is, once for as long as the targets stay the same; and
 * remembered what of each was last copied into the texture's image (d3d12_textures.h), so that
 * only what was drawn since is copied.
 *
 * The drawing thread's. Allocated at the start. */

#ifndef SHADPS4_VIDEO_CORE_RENDERER_D3D12_LAYERS_H
#define SHADPS4_VIDEO_CORE_RENDERER_D3D12_LAYERS_H

#include "video_core/renderer_d3d12/d3d12_textures.h"

RETRO_BEGIN_DECLS

#define D3D12_LAYERS_TEXTURES 128u /* followed at once */
#define D3D12_LAYERS_PARTS 512u    /* levels times layers: one with more is not followed */
#define D3D12_LAYERS_NO_TARGET 0xffffu

typedef struct d3d12_layers {
    uint32_t texture_serial; /* 0: free */
    uint32_t texture_fills;  /* as the texture had it: it holds no copies when that is another */
    uint32_t targets_version;
    uint32_t used_frame;
    uint32_t drawn_parts; /* of them that are a target */
    int is_stencil;       /* it is the targets' stencil, not what they are drawn */
    int has_twins;        /* a part is more than one, and the last drawn into can change */
    uint16_t targets[D3D12_LAYERS_PARTS]; /* by level + layer * levels */
    uint8_t target_layers[D3D12_LAYERS_PARTS]; /* and which layer of the target it is */
    uint32_t copied[D3D12_LAYERS_PARTS];  /* the draw whose picture was copied; 0: none */
} d3d12_layers_t;

typedef struct d3d12_layers_table {
    d3d12_layers_t* layers;
} d3d12_layers_table_t;

/* Returns 0 if out of memory */
int d3d12_layers_create(d3d12_layers_table_t* table);
void d3d12_layers_destroy(d3d12_layers_table_t* table);

/* The texture's levels times its layers; 0 for one that is not followed: a volume, compressed,
 * of too many, or with only one */
/* The bytes from a slice of a volume to the next where they lie one after the other; 0 where
 * they do not, or it is no volume */
uint32_t d3d12_layers_slice_bytes(const d3d12_texture_desc_t* desc);

uint32_t d3d12_layers_parts(const d3d12_texture_desc_t* desc);

/* The part of the texture a target at @address of @width by @height is, or D3D12_LAYERS_PARTS.
 * The low byte of a depth target's address is the number of its layer. */
uint32_t d3d12_layers_part(const d3d12_texture_desc_t* desc, uint64_t address, uint32_t width,
                           uint32_t height);

/* What is known of the texture. New, or with other targets than @targets_version's,
 * drawn_parts is ~0, and the caller works the targets out. */
d3d12_layers_t* d3d12_layers_of(d3d12_layers_table_t* table, d3d12_texture_t* texture,
                                uint32_t targets_version, uint32_t frame);

RETRO_END_DECLS

#endif
