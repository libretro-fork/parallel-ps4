/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* A texture's texels put in rows by the GPU, for the Direct3D 12 renderer: of the game's
 * textures, from a copy of their memory, which takes the CPU a fraction of the time doing it
 * itself does; and where shaders wrote a texture's memory as a buffer, when what it holds is
 * the GPU's alone and the CPU cannot read it.
 *
 * The addressing is not worked out by the shader. A table of where the level's tiles are, a
 * word for each 256 bytes or so, is written by the CPU with what the CPU's own untiler has
 * (detile.h), so there is one piece of code that knows it; the shader looks each texel up. It
 * writes the rows into the scratch buffer as a copy into the image wants them, which is right
 * for every format, compressed ones too.
 *
 * The drawing thread's. The pipelines are made at the start; nothing is allocated after. */

#ifndef SHADPS4_VIDEO_CORE_RENDERER_D3D12_UNTILE_H
#define SHADPS4_VIDEO_CORE_RENDERER_D3D12_UNTILE_H

#include "video_core/renderer_d3d12/d3d12_buffers.h"
#include "video_core/renderer_d3d12/d3d12_descriptors.h"
#include "video_core/renderer_d3d12/d3d12_pipeline.h"
#include "video_core/renderer_d3d12/d3d12_textures.h"

RETRO_BEGIN_DECLS

/* The shaders: texels of 8 bits, of 16, of 32 or more, and a texture in rows already */
#define D3D12_UNTILE_SHADERS 4u

typedef struct d3d12_untile {
    d3d12_pipeline_t pipelines[D3D12_UNTILE_SHADERS];
    uint8_t buffer_numbers[D3D12_UNTILE_SHADERS][3]; /* of its resources, in their order */
} d3d12_untile_t;

/* Returns 0 if a shader or its pipeline could not be made */
int d3d12_untile_create(d3d12_untile_t* untile, d3d12_device_t* device);
void d3d12_untile_destroy(d3d12_untile_t* untile);

/* What it is done with: the batch being recorded, and where it takes room */
typedef struct d3d12_untile_batch {
    d3d12_device_t* device;
    ID3D12GraphicsCommandList* list;
    d3d12_stream_buffer_t* stream;
    d3d12_descriptor_ring_t* descriptors;
    d3d12_buffers_t* buffers;
} d3d12_untile_batch_t;

/* Records level @mip of layer @layer of @image, which @desc describes, being filled from
 * @buffer, whose memory has all of the texture. The list's pipeline and its compute root
 * signature are others after. Returns 0 for a level that is too large or not read, or with
 * *@needs_submit when the batch has to be given to the GPU first. */
int d3d12_untile_level(d3d12_untile_t* untile, const d3d12_untile_batch_t* batch,
                       const d3d12_texture_desc_t* desc, d3d12_image_t* image,
                       d3d12_buffer_t* buffer, uint32_t mip, uint32_t layer, int* needs_submit);

RETRO_END_DECLS

#endif
