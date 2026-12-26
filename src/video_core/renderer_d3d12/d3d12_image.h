/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* An image of the Direct3D 12 renderer: what the texture cache keeps for each of the game's
 * textures and targets. Its resource, the state it is in, its views, and how its texels get
 * in and out.
 *
 * Texels go in with no copy but the one that puts them in the upload buffer: an upload is
 * begun (room in the upload buffer, laid out as the device wants a level's rows), the
 * caller writes or decodes the level straight into that room, and the upload is ended (the
 * GPU's copy from there into the image is recorded). Nothing here allocates but making an
 * image, which is the texture cache's to do ahead of the draw that needs it. */

#ifndef SHADPS4_VIDEO_CORE_RENDERER_D3D12_IMAGE_H
#define SHADPS4_VIDEO_CORE_RENDERER_D3D12_IMAGE_H

#include "video_core/renderer_d3d12/d3d12_device.h"
#include "video_core/renderer_d3d12/d3d12_stream_buffer.h"

RETRO_BEGIN_DECLS

/* What an image is used for beside being sampled */
#define D3D12_IMAGE_TARGET 1u  /* drawn into */
#define D3D12_IMAGE_DEPTH 2u   /* a depth (and stencil) target: @format is a depth format */
#define D3D12_IMAGE_WRITTEN 4u /* written by shaders */
/* Viewed under more than one number format: its resource is made in the format's family */
#define D3D12_IMAGE_MUTABLE 8u

typedef struct d3d12_image_desc {
    uint16_t format;    /* DXGI_FORMAT: what it is viewed as when a view says no other */
    uint8_t dimensions; /* 1, 2 or 3 */
    uint8_t sample_count;
    uint8_t mip_count;
    uint8_t usage; /* D3D12_IMAGE_* */
    uint16_t depth_or_layers;
    uint32_t width;
    uint32_t height;
} d3d12_image_desc_t;

typedef struct d3d12_image {
    ID3D12Resource* resource;
    uint64_t resource_number; /* d3d12_device_t::resource_count */
    d3d12_image_desc_t desc;
    D3D12_RESOURCE_DESC resource_desc;
    /* The state all of it is in, as far as the batches recorded so far leave it */
    D3D12_RESOURCE_STATES state;
    uint32_t read_number; /* the draw or dispatch that last sampled it: its user's to keep */
} d3d12_image_t;

/* Returns 0 if the device makes no such image. */
int d3d12_image_create(d3d12_image_t* image, d3d12_device_t* device,
                       const d3d12_image_desc_t* desc);

/* Lets it go: once the GPU is done with it, which is the caller's to know. */
void d3d12_image_destroy(d3d12_image_t* image);

/* Records the image's change to @state, if it is in another. */
void d3d12_image_transition(d3d12_image_t* image, ID3D12GraphicsCommandList* list,
                            D3D12_RESOURCE_STATES state);

/* The number Direct3D 12 knows a level of a layer by */
uint32_t d3d12_image_subresource(const d3d12_image_t* image, uint32_t mip, uint32_t layer);

/* An upload of one level of one layer, between its two halves */
typedef struct d3d12_image_upload {
    uint8_t* texels;      /* where to write the level */
    uint32_t row_pitch;   /* bytes from one row to the next there */
    uint32_t row_bytes;   /* bytes of a row that are texels */
    uint32_t row_count;   /* rows a slice has (of blocks, for a compressed format) */
    uint32_t slice_count; /* slices the level has: a volume's depth at that level, else 1 */
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT placed;
    uint32_t subresource;
} d3d12_image_upload_t;

/* Takes room in @stream for level @mip of layer @layer: the caller writes the texels there,
 * slice after slice, each slice row_count rows of row_pitch bytes. Returns 0 with
 * *@needs_submit as d3d12_stream_buffer_take has it. */
int d3d12_image_upload_begin(const d3d12_image_t* image, d3d12_device_t* device,
                             d3d12_stream_buffer_t* stream, uint32_t mip, uint32_t layer,
                             d3d12_image_upload_t* upload, int* needs_submit);

/* The same with no room taken: how the level is to be laid out, from offset 0. Returns the bytes
 * that takes, 0 if there is no such level. */
uint64_t d3d12_image_upload_layout(const d3d12_image_t* image, d3d12_device_t* device, uint32_t mip,
                                   uint32_t layer, d3d12_image_upload_t* upload);
/* Records the copy of a level laid out so in @buffer at @offset (a multiple of 512) */
void d3d12_image_upload_from(d3d12_image_t* image, ID3D12GraphicsCommandList* list,
                             ID3D12Resource* buffer, uint64_t offset,
                             const d3d12_image_upload_t* upload);

/* Records the GPU's copy of what was written into the image. */
void d3d12_image_upload_end(d3d12_image_t* image, ID3D12GraphicsCommandList* list,
                            const d3d12_stream_buffer_t* stream,
                            const d3d12_image_upload_t* upload);

/* Records the copy of a level of a layer out into @buffer at @offset (a multiple of 512),
 * for the game to read back what was drawn: how it is laid out there is given in *@placed.
 * Returns the bytes it takes. */
uint64_t d3d12_image_copy_out(d3d12_image_t* image, d3d12_device_t* device,
                              ID3D12GraphicsCommandList* list, uint32_t mip, uint32_t layer,
                              ID3D12Resource* buffer, uint64_t offset,
                              D3D12_PLACED_SUBRESOURCE_FOOTPRINT* placed);

/* A view's shape */
#define D3D12_IMAGE_VIEW_1D 1u
#define D3D12_IMAGE_VIEW_1D_ARRAY 2u
#define D3D12_IMAGE_VIEW_2D 3u
#define D3D12_IMAGE_VIEW_2D_ARRAY 4u
#define D3D12_IMAGE_VIEW_CUBE 5u
#define D3D12_IMAGE_VIEW_CUBE_ARRAY 6u
#define D3D12_IMAGE_VIEW_3D 7u

typedef struct d3d12_image_view_desc {
    uint16_t format;   /* DXGI_FORMAT; DXGI_FORMAT_UNKNOWN: the image's own */
    uint8_t view_kind; /* D3D12_IMAGE_VIEW_* */
    uint8_t first_mip;
    uint8_t mip_count; /* a view shaders sample; a target or written view is of first_mip */
    uint8_t stencil;   /* a sampled view of a depth target: its stencil, in green */
    uint8_t reserved[2];
    uint16_t first_layer;
    uint16_t layer_count;
    /* For a view shaders sample: liverpool_d3d12_component_mapping; 0 for as it is */
    uint32_t component_mapping;
} d3d12_image_view_desc_t;

/* Writes a view of the image at @descriptor: one shaders sample, one drawn into, one depth
 * is tested against (@read_only: and sampled at the same time), one shaders write. A
 * multisampled image's views are of its samples. */
void d3d12_image_view_sampled(const d3d12_image_t* image, d3d12_device_t* device,
                              const d3d12_image_view_desc_t* view,
                              D3D12_CPU_DESCRIPTOR_HANDLE descriptor);
void d3d12_image_view_target(const d3d12_image_t* image, d3d12_device_t* device,
                             const d3d12_image_view_desc_t* view,
                             D3D12_CPU_DESCRIPTOR_HANDLE descriptor);
void d3d12_image_view_depth(const d3d12_image_t* image, d3d12_device_t* device,
                            const d3d12_image_view_desc_t* view, int read_only,
                            D3D12_CPU_DESCRIPTOR_HANDLE descriptor);
void d3d12_image_view_written(const d3d12_image_t* image, d3d12_device_t* device,
                              const d3d12_image_view_desc_t* view,
                              D3D12_CPU_DESCRIPTOR_HANDLE descriptor);

RETRO_END_DECLS

#endif
