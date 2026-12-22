/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The core's side of the frontend's temporal upscaler
 * (RETRO_ENVIRONMENT_GET_HW_RENDER_UPSCALER_INTERFACE: DLSS, and by the same contract FSR
 * and XeSS): asking the frontend for it at the times the interface says, reading each
 * frame what it wants, and handing over a frame's depth and motion vectors beside its
 * picture.
 *
 * The core's thread alone (retro_load_game, the context's callbacks, retro_run). Nothing
 * here allocates or waits. What the request asks is for the emulator, which draws; the
 * core passes it on (libretro_core.cpp, SharedState::upscaler). */

#ifndef SHADPS4_LIBRETRO_GPU_UPSCALER_H
#define SHADPS4_LIBRETRO_GPU_UPSCALER_H

#include <libretro.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* What the frontend's upscaler wants of the frames to come; all nought when none is
 * taking them */
typedef struct gpu_upscaler_request {
    uint32_t active;
    /* The size it produces, and the size it wants to be fed */
    uint32_t output_width;
    uint32_t output_height;
    uint32_t render_width;
    uint32_t render_height;
    /* The sizes it takes at all */
    uint32_t min_render_width;
    uint32_t min_render_height;
    uint32_t max_render_width;
    uint32_t max_render_height;
    /* The bias to sample textures with at the render size */
    float mip_bias;
} gpu_upscaler_request_t;

/* What a frame brings beside its picture */
typedef struct gpu_upscaler_frame {
    struct retro_hw_upscaler_image motion_vectors;
    struct retro_hw_upscaler_image depth;
    unsigned flags; /* RETRO_HW_UPSCALER_* */
    float jitter_x;
    float jitter_y;
    float frame_time_ms; /* 0: not known */
    /* What the motion vectors are multiplied by to be pixels of the picture; 0 for 1 */
    float mv_scale_x;
    float mv_scale_y;
    /* Which of the core's frames it is, counted by one; 0: not known. The motion vectors are
     * from the frame before it: they are taken as nought when the same frame is handed over
     * again, and as so many times as long when frames between were not. More than a few,
     * and the upscaler starts over. */
    uint32_t number;
} gpu_upscaler_frame_t;

/* In retro_load_game, beside SET_HW_RENDER and only when that was taken: the frontend is
 * told the core can feed an upscaler, and makes the context for one. Forgets everything
 * of a game before. */
void gpu_upscaler_load(retro_environment_t environment);

/* The hardware context was reset: asks for the interface, which stands until the context
 * is destroyed. Returns whether the frontend has one for this context. */
int gpu_upscaler_context_reset(void);
void gpu_upscaler_context_destroy(void);

/* Once a frame, before it is run: what the upscaler wants now, into @request. Returns 1
 * when that is other than the last poll said (it changes when the user turns the upscaler
 * on or off, resizes the window or picks another mode). A request that makes no sense (no
 * size, a wanted size outside what it says it takes) is none. */
int gpu_upscaler_poll(gpu_upscaler_request_t* request);

/* Whether a request stands: frames are drawn for the upscaler */
int gpu_upscaler_active(void);

/* The frames from here on do not follow the ones before (a size change, a state loaded, a
 * frame shown without inputs): the next handed over tells the upscaler to start over */
void gpu_upscaler_reset(void);

/* A frame's inputs, called before its picture is handed over (set_image, set_texture) and
 * the frontend's video callback is called; the frame and its images stay as they are
 * until that returns. Does nothing, and the frame is shown without upscaling, when no
 * request stands or the frame has no motion vectors or no depth; returns whether the
 * inputs were handed over. */
int gpu_upscaler_submit(const gpu_upscaler_frame_t* frame);

/* --- The emulator's side: what it draws for a request --- */

/* The picture the emulator makes for the upscaler */
typedef struct gpu_upscaler_size {
    /* 1: frames are made for the upscaler, at the size below. 0: the request cannot be
     * met with this game (or there is none), and frames are made as without one. */
    uint32_t upscaled;
    uint32_t width;
    uint32_t height;
} gpu_upscaler_size_t;

/* The size to draw a game of @game_width x @game_height at for @request: the width the
 * upscaler wants to be fed, but no more than the game's own (a game is not drawn above
 * its own size) and within what the upscaler takes, at the game's shape; the height is
 * the game's scaled by as much, rounded down, which is how the game's targets are scaled.
 * Not upscaled when there is no request, the game has not said its size, or no size of the
 * game's shape is one the upscaler takes. */
void gpu_upscaler_size(const gpu_upscaler_request_t* request, uint32_t game_width,
                       uint32_t game_height, gpu_upscaler_size_t* out);

/* What to add to the level the hardware picks of a texture when the picture is made at
 * @size for @request: as much as makes up for its being smaller than it is shown, so a
 * texture keeps the detail it would have at that size. Nought when it is not upscaled, never
 * above. The interface's own figure is one less again, which is for a picture whose pixels
 * are moved about from frame to frame (jitter): what one frame leaves out the next has.
 * This core's are not, and that much sharper it would only shimmer. */
float gpu_upscaler_lod_bias(const gpu_upscaler_request_t* request, const gpu_upscaler_size_t* size);

RETRO_END_DECLS

#endif
