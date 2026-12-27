/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* A draw or dispatch as d3d12_draws.h takes it, and the images it has in the game's memory, from
 * the emulated GPU's registers and descriptors and what the shaders were found to read. */

#ifndef SHADPS4_VIDEO_CORE_RENDERER_D3D12_D3D12_DESCRIBE_H
#define SHADPS4_VIDEO_CORE_RENDERER_D3D12_D3D12_DESCRIBE_H

#include <retro_common_api.h>
#include <stdint.h>

#include "shader_recompiler/frontend/gcn_fetch.h"
#include "shader_recompiler/gcn_info.h"
#include "video_core/amdgpu/graphics_key.h"
#include "video_core/renderer_d3d12/d3d12_draws.h"

RETRO_BEGIN_DECLS

/* The buffers a stage can have (dxil_emit.h) */
#define D3D12_DESCRIBE_BUFFERS 64u
#define D3D12_DESCRIBE_STAGES 5u

/* The game's memory */
typedef struct d3d12_describe_memory {
    /* How much of @size there is from @address on */
    uint64_t (*clamp)(uint64_t address, uint64_t size);
    /* The same, of what can be read as one run or several */
    uint64_t (*there)(uint64_t address, uint64_t size);
    /* What is not there is nought */
    void (*read)(void* to, uint64_t address, uint64_t size);
} d3d12_describe_memory_t;

/* What a draw is described from beside its shaders */
typedef struct d3d12_describe_from {
    const uint32_t* regs;          /* the file of registers */
    const uint32_t* color_extents; /* of each target, as the game last said it: the height in the
                                    * upper half; 0 for not */
    uint32_t depth_extent;
    float more_bias; /* for a level the hardware picks: the size that is shown */
    int is_pro;
    const d3d12_describe_memory_t* memory;
} d3d12_describe_from_t;

/* What a draw's description points to. One for all: it is read before the next is made. */
typedef struct d3d12_describe_room {
    d3d12_draw_buffer_t buffers[D3D12_DESCRIBE_STAGES][D3D12_DESCRIBE_BUFFERS];
    d3d12_draw_image_t images[D3D12_DESCRIBE_STAGES][DXIL_EMIT_IMAGES_MAX];
    d3d12_draw_sampler_t samplers[D3D12_DESCRIBE_STAGES][DXIL_EMIT_SAMPLERS_MAX];
    d3d12_vertex_attribute_t attributes[D3D12_PIPELINE_VERTEX_INPUTS];
    float window[4]; /* x's scale and offset, and y's (DXIL_IR_POSITION_WINDOW) */
} d3d12_describe_room_t;

/* The console's own passes over its targets, asked for as draws that draw nothing of the game's:
 * the draw is described as one of D3D12_DRAW_PASS_*. Returns D3D12_DRAWN, or why there is nothing
 * to do for it. */
int d3d12_describe_pass(const d3d12_describe_from_t* from, d3d12_draw_t* draw);

/* What a stage reads: its flat buffer @flat, which is filled, has @flat_words. By the program's own
 * numbers for each, into the room's place @place. Returns 0 if it has too many. */
int d3d12_describe_stage(const d3d12_describe_from_t* from, d3d12_describe_room_t* room,
                         uint32_t place, const gcn_info_t* info, const uint32_t* flat,
                         uint32_t flat_words, d3d12_draw_stage_t* stage);

/* Behind all those a stage has of its own, each in turn, where the program looks for it: the window
 * its positions are pixels of (gcn_flatten_program), how much smaller the frame is drawn, and
 * where it stores its positions. Returns 0 if there is no room. */
int d3d12_describe_window(const d3d12_describe_from_t* from, d3d12_describe_room_t* room,
                          uint32_t place, d3d12_draw_stage_t* stage);
void d3d12_describe_scale(d3d12_describe_room_t* room, uint32_t place, d3d12_draw_stage_t* stage);
int d3d12_describe_positions(d3d12_describe_room_t* room, uint32_t place,
                             d3d12_draw_stage_t* stage);

/* The targets, and what of the pipeline is theirs. @key: the draw's */
void d3d12_describe_targets(const d3d12_describe_from_t* from, const amdgpu_graphics_key_t* key,
                            d3d12_draw_t* draw);

/* How its primitives are drawn, after the targets: the rest of the pipeline's key, the viewports
 * and what is cleared of the depth before it */
void d3d12_describe_rest(const d3d12_describe_from_t* from, int has_domain, int has_no_clip,
                         d3d12_draw_t* draw);

/* What is drawn, and from which vertices: what the vertex shader @info fetches by @fetch, which
 * may be NULL, with @user_data. Returns 0 if it has too many attributes. */
int d3d12_describe_vertices(const d3d12_describe_from_t* from, d3d12_describe_room_t* room,
                            const gcn_info_t* info, const uint32_t* user_data,
                            const gcn_fetch_t* fetch, int is_indirect, d3d12_draw_t* draw);
void d3d12_describe_indices(const d3d12_describe_from_t* from, uint32_t index_offset,
                            int is_indirect, d3d12_draw_t* draw);

/* A dispatch, but for its shader. @program: its registers, from the first of a compute program's */
void d3d12_describe_groups(const uint32_t* program, const gcn_info_t* info, const uint32_t* flat,
                           d3d12_dispatch_t* dispatch);

/* --- How the game's memory has an image: @desc is all nought. Return 0 for one that is not
 * read. --- */

/* That of the T# @words */
int d3d12_describe_texture(const uint32_t words[8], int is_pro, d3d12_texture_desc_t* desc);
/* The draw's depth (D3D12_DRAW_SLOT_DEPTH), or its colour target @slot from 1, from the first
 * layer that is drawn into */
int d3d12_describe_target_memory(const d3d12_describe_from_t* from, uint32_t slot,
                                 d3d12_texture_desc_t* desc);
/* A picture on the display, of 32 bits a texel */
void d3d12_describe_shown(uint64_t address, uint32_t width, uint32_t height, int is_ten_bit,
                          int is_tiled, int is_pro, d3d12_texture_desc_t* desc);

RETRO_END_DECLS

#endif
