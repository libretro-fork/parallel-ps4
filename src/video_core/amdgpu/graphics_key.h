/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* What a graphics pipeline is told apart by, from the registers and what the pixel shader writes.
 * It is hashed and kept on disk as the bytes it is. */

#ifndef SHADPS4_VIDEO_CORE_AMDGPU_GRAPHICS_KEY_H
#define SHADPS4_VIDEO_CORE_AMDGPU_GRAPHICS_KEY_H

#include <retro_common_api.h>
#include <stdint.h>

#include "shader_recompiler/gcn_info.h"

RETRO_BEGIN_DECLS

#define AMDGPU_KEY_STAGES 6
#define AMDGPU_KEY_VERTEX_BUFFERS 32

typedef struct amdgpu_graphics_key {
    uint64_t stage_hashes[AMDGPU_KEY_STAGES];
    /* VkFormat, for a device that has them in the pipeline */
    uint32_t vertex_buffer_formats[AMDGPU_KEY_VERTEX_BUFFERS];
    uint32_t patch_control_points;
    uint32_t num_color_attachments;
    gcn_target_info_t color_buffers[GCN_RUNTIME_TARGETS];
    /* amdgpu_blend_of; 0 for none, and where they are set for each draw */
    uint32_t blends[GCN_RUNTIME_TARGETS];
    /* A bit for each component. Nought where they are set for each draw: a pipeline is not made
     * again for another */
    uint32_t write_masks[GCN_RUNTIME_TARGETS];
    uint32_t logic_op; /* LIVERPOOL_LOGIC_* */
    uint8_t num_samples;
    uint8_t depth_samples;
    uint8_t color_samples[GCN_RUNTIME_TARGETS];
    uint32_t mrt_mask;
    uint32_t z_format : 2;       /* LIVERPOOL_Z_* */
    uint32_t stencil_format : 1; /* LIVERPOOL_STENCIL_FORMAT_* */
    uint32_t depth_clamp_enable : 1;
    uint32_t sample_locations : 1; /* the game's own sample positions, set before each draw */
    uint32_t alpha_to_coverage : 1;
    uint32_t depth_state_unused : 26;
    uint32_t prim_type : 5;    /* LIVERPOOL_PRIMITIVE_*, one for each class of them */
    uint32_t polygon_mode : 2; /* LIVERPOOL_POLYGON_* */
    uint32_t clip_space : 1;   /* nought for depths from -w on */
    uint32_t provoking_vtx_last : 1;
    uint32_t depth_clip_enable : 1;
    uint32_t raster_state_unused : 22;
} amdgpu_graphics_key_t;

/* What the device can do with a pipeline made for less */
typedef struct amdgpu_key_host {
    uint8_t has_blends_dynamic;
    uint8_t has_write_masks_dynamic;
    uint8_t has_mixed_any_samples;   /* each target may have its own number of samples */
    uint8_t has_mixed_depth_samples; /* depth may have another number than all colours */
    /* By the base 2 logarithm of the sample count (2, 4, 8): the side of the pixel block a pass
     * can be given its own sample positions over, 0 for none */
    uint8_t sample_grids[4];
} amdgpu_key_host_t;

/* All that is known before the shaders are: @key's targets are as those are to know them. */
void amdgpu_graphics_key_begin(const uint32_t* regs, amdgpu_graphics_key_t* key);

/* And the rest. The stages' hashes and the vertex buffers' formats are the caller's. @pixel: the
 * pixel shader, or NULL. Returns the targets whose blend a host does not do as it is, a bit each.
 */
uint32_t amdgpu_graphics_key_end(const uint32_t* regs, const amdgpu_key_host_t* host,
                                 const gcn_info_t* pixel, amdgpu_graphics_key_t* key);

/* The blend of target @index, as amdgpu_blend_of. @target: the key's */
uint32_t amdgpu_target_blend(const uint32_t* regs, uint32_t index, const gcn_target_info_t* target,
                             int* is_exact);

/* Which components of target @index a draw writes, as the format there is of it here has them */
uint32_t amdgpu_target_writes(const uint32_t* regs, uint32_t index,
                              const gcn_target_info_t* target);

/* The number of targets up to the last one written */
uint32_t amdgpu_target_count(uint32_t written);

RETRO_END_DECLS

#endif
