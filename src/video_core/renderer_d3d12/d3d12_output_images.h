/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The images the presenter draws each finished frame into, taken in turn: what the Vulkan
 * renderer's OutputImages are. The frontend draws from them (they are shared with its
 * device, by a handle each sent once), or each is read back for it.
 *
 * Between a frame's batch and the next an image is in the common state, which is the state
 * another device may read a shared one in. */

#ifndef SHADPS4_VIDEO_CORE_RENDERER_D3D12_OUTPUT_IMAGES_H
#define SHADPS4_VIDEO_CORE_RENDERER_D3D12_OUTPUT_IMAGES_H

#include "video_core/renderer_d3d12/d3d12_device.h"

RETRO_BEGIN_DECLS

/* As many as the frontend shares at most, and how many there are when none is shared: the
 * Vulkan renderer's numbers */
#define D3D12_OUTPUT_IMAGES_MAX 6u
#define D3D12_OUTPUT_IMAGES_OFFSCREEN 3u

/* Beside each picture, for the frontend's temporal upscaler (docs/temporal_upscaler.md): how far
 * away each pixel is, and the way back to where it was the frame before */
#define D3D12_OUTPUT_DEPTH 0u
#define D3D12_OUTPUT_MOTION 1u
#define D3D12_OUTPUT_INPUTS 2u
#define D3D12_OUTPUT_DEPTH_FORMAT DXGI_FORMAT_R32_FLOAT
#define D3D12_OUTPUT_MOTION_FORMAT DXGI_FORMAT_R16G16_FLOAT
#define D3D12_OUTPUT_IMAGES_ALL (D3D12_OUTPUT_IMAGES_MAX * (1u + D3D12_OUTPUT_INPUTS))

typedef struct d3d12_output_images {
    ID3D12Resource* images[D3D12_OUTPUT_IMAGES_MAX];
    /* A handle to each for another device to open it by; NULL for those not shared */
    HANDLE shared_handles[D3D12_OUTPUT_IMAGES_MAX];
    int has_inputs; /* the two below are there */
    ID3D12Resource* inputs[D3D12_OUTPUT_INPUTS][D3D12_OUTPUT_IMAGES_MAX];
    HANDLE input_handles[D3D12_OUTPUT_INPUTS][D3D12_OUTPUT_IMAGES_MAX];
    ID3D12DescriptorHeap* target_heap;
    uint32_t target_stride;
    DXGI_FORMAT format;
    uint32_t width;
    uint32_t height;
    uint32_t count;
    uint32_t index; /* the one the frame is drawn into */
    /* The images there were before the last change of size, kept until the GPU is done
     * with what last drew into them */
    ID3D12Resource* retired[D3D12_OUTPUT_IMAGES_ALL];
    HANDLE retired_handles[D3D12_OUTPUT_IMAGES_ALL];
    uint32_t retired_count;
    uint64_t retired_mark;
} d3d12_output_images_t;

/* Makes the heap of their targets. Returns 0 if the device gives none. */
int d3d12_output_images_init(d3d12_output_images_t* images, d3d12_device_t* device);

/* Makes @count images @width by @height of @format; @shared: each with a handle another
 * device opens it by, and in the common state whenever this device is not drawing into it,
 * which is the state another device may copy or sample it from with no transition of its
 * own (they allow simultaneous access). Images made before are let go once the GPU is done
 * with all submitted so far. Returns 0, with none made, when the device cannot; with
 * @shared that is the sign to make them the plain way and read frames back. */
int d3d12_output_images_create(d3d12_output_images_t* images, d3d12_device_t* device,
                               uint32_t width, uint32_t height, uint32_t count,
                               DXGI_FORMAT format, int shared);

/* Gives the images just made a depth image and an image of motion vectors each, of their size and
 * @shared as they are. Returns 0, with none made, when the device cannot. */
int d3d12_output_images_inputs(d3d12_output_images_t* images, d3d12_device_t* device, int shared);

/* Takes the next image to draw the frame into, and lets go of images replaced that the GPU
 * is done with. */
void d3d12_output_images_acquire(d3d12_output_images_t* images, d3d12_device_t* device);

/* The same, the image to take said (the frontend draws from them and says which is free). */
void d3d12_output_images_take(d3d12_output_images_t* images, d3d12_device_t* device,
                              uint32_t index);

/* The image taken as a target */
D3D12_CPU_DESCRIPTOR_HANDLE d3d12_output_images_target(const d3d12_output_images_t* images);

/* Records a frame of one colour into the image taken: what is shown when the game has
 * nothing to show. Leaves the image in the common state. */
void d3d12_output_images_blank(const d3d12_output_images_t* images,
                               ID3D12GraphicsCommandList* list, const float* rgba);

/* The same in two steps, for what is drawn between them: the image is cleared to @rgba and is
 * the list's target, and then it is in the common state again. */
void d3d12_output_images_open(const d3d12_output_images_t* images, ID3D12GraphicsCommandList* list,
                              const float* rgba);
void d3d12_output_images_close(const d3d12_output_images_t* images,
                               ID3D12GraphicsCommandList* list);

/* Records the copy of a picture into the image taken, after a blank: @picture is @width by
 * @height, of the images' format and in the state to be copied from. What does not fit is
 * cut off; where it is smaller the rest stays blank. Leaves the image in the common state. */
void d3d12_output_images_copy(const d3d12_output_images_t* images,
                              ID3D12GraphicsCommandList* list, ID3D12Resource* picture,
                              uint32_t width, uint32_t height);

/* Records what goes beside the picture in the image taken, when the images have that: @depth and
 * @motion, of those formats, at least as large and in the state to be copied from. NULL: the
 * depth is all @far_depth, the motion all nought. Leaves them in the common state. */
void d3d12_output_images_put_inputs(const d3d12_output_images_t* images,
                                    ID3D12GraphicsCommandList* list, ID3D12Resource* depth,
                                    ID3D12Resource* motion, float far_depth);

/* Waits for the GPU and lets everything go. */
void d3d12_output_images_destroy(d3d12_output_images_t* images, d3d12_device_t* device);

/* Reading a frame back, for where the images cannot be shared and for the tests: a buffer
 * the GPU copies an image into, kept and used again while the size stays. */
typedef struct d3d12_readback {
    ID3D12Resource* buffer;
    uint32_t width;
    uint32_t height;
    uint32_t row_pitch;
} d3d12_readback_t;

/* Records the copy of images[@index] into the buffer (made or remade to fit: the GPU has to
 * be done with the copy before, which a caller that mapped it has waited for). Returns 0 if
 * the device gives no buffer. */
int d3d12_readback_record(d3d12_readback_t* readback, d3d12_device_t* device,
                          const d3d12_output_images_t* images, uint32_t index,
                          ID3D12GraphicsCommandList* list);

/* Once the GPU has reached the batch's mark: the pixels, row_pitch bytes a row, until
 * d3d12_readback_unmap. NULL if they cannot be had. */
const uint8_t* d3d12_readback_map(d3d12_readback_t* readback);
void d3d12_readback_unmap(d3d12_readback_t* readback);
void d3d12_readback_destroy(d3d12_readback_t* readback);

RETRO_END_DECLS

#endif
