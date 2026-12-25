/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The picture handed to a Direct3D 12 frontend on the GPU, in the frontend's process
 * (Windows): the images the emulator draws its frames into, with either renderer, are
 * opened in the frontend's device by their handles and shown from there, with no copy
 * through system memory. What gpu_frames.cpp does for a Vulkan frontend; it calls this.
 *
 * The images are the emulator's and allow simultaneous access: they rest in the common
 * state, which the frontend's device copies or samples from with no transition, so nothing
 * is recorded or submitted here, per frame or at all. */

#ifndef SHADPS4_LIBRETRO_GPU_FRAMES_D3D12_H
#define SHADPS4_LIBRETRO_GPU_FRAMES_D3D12_H

#include <stdint.h>

#include <libretro.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* The frames the frontend may have in flight that still read an image handed to it, with
 * version 1 of its interface: it copies the image inside the frame it is given in, and that copy is the GPU's until the
 * frame is shown */
#define GPU_FRAMES_D3D12_IN_FLIGHT 2u

/* Asks the frontend for a Direct3D 12 context, in retro_load_game. @context_changed is
 * called when the frontend has made its device (again) or let it go. Returns 0 when the
 * frontend gives none. */
int gpu_frames_d3d12_request(retro_environment_t environment, void (*context_changed)(void));

/* The adapter the frontend's device is on, 8 bytes. Returns 0 while there is no device. */
int gpu_frames_d3d12_adapter(uint8_t* adapter_luid);

/* A set of the emulator's images, as it says them (shared_state.h's GpuImagesMessage) */
typedef struct gpu_frames_d3d12_set {
    uint32_t set_number; /* which set it is: each frame says which it is in */
    uint32_t image_count;
    uint32_t image_format; /* DXGI_FORMAT */
    uint32_t image_width;
    uint32_t image_height;
    /* With a depth image and an image of motion vectors for each picture, for the frontend's
     * temporal upscaler: their formats; both 0 for none */
    uint32_t depth_format;
    uint32_t motion_format;
} gpu_frames_d3d12_set_t;

/* Opens the emulator's images in the frontend's device: @handles are this process's,
 * and stay the caller's: the pictures', then the depth images' and the motion images'.
 * @adapter_luid is the adapter they were made on. Returns 1 when they are open (or a set in use
 * was already); 0 with *@why saying why not, or NULL when there is only no device yet. */
int gpu_frames_d3d12_import(const uint64_t* handles, const gpu_frames_d3d12_set_t* set,
                            const uint8_t* adapter_luid, const char** why);

/* The emulator has made its images again. The set in use is kept until the frontend has shown
 * one of the next and is done with it, and the next can be imported. */
void gpu_frames_d3d12_retire(void);
/* Whether there is room for that: the set before the one in use is gone. Asked again and again
 * without an answer it gives in, as a frontend that shows no frames never gets there. */
int gpu_frames_d3d12_has_room(void);
/* Whether a frame in this set can be shown */
int gpu_frames_d3d12_has_set(uint32_t set_number);

/* How many of the images last shown the frontend may still be reading: its sync indices, or
 * GPU_FRAMES_D3D12_IN_FLIGHT where it has none */
uint32_t gpu_frames_d3d12_in_flight(void);

/* A frame, as the emulator says it (SharedState::frame_size) */
typedef struct gpu_frames_d3d12_frame {
    uint32_t set_number;
    uint32_t image;
    uint32_t inputs; /* bit 0: it has depth and motion; 1: its motion is not known; 2: its depth
                      * is 1 near by */
    float motion_scale[2];
    uint32_t frame_number;
} gpu_frames_d3d12_frame_t;

/* Whether they are open: frames are shown from them */
int gpu_frames_d3d12_shared(void);

/* Shows @frame, handing what it has beside its picture to the frontend's upscaler when that takes
 * frames; NULL, or one there is no image of: the last one again. */
void gpu_frames_d3d12_show(retro_video_refresh_t video, const gpu_frames_d3d12_frame_t* frame,
                           unsigned width, unsigned height);

/* Content closed: the images are let go. */
void gpu_frames_d3d12_close(void);

RETRO_END_DECLS

#endif
