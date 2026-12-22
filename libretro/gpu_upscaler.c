/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "gpu_upscaler.h"

#include <math.h>
#include <string.h>

static struct {
    retro_environment_t environment;
    const struct retro_hw_render_upscaler_interface* frontend;
    gpu_upscaler_request_t request;
    /* What the frontend is handed: it reads them until its video callback returns */
    struct retro_hw_upscaler_inputs inputs;
    int reset_pending;
    uint32_t last_number; /* the last frame's handed over */
} gpu_upscaler;

void gpu_upscaler_load(retro_environment_t environment) {
    const struct retro_hw_render_upscaler_interface* frontend = NULL;
    memset(&gpu_upscaler, 0, sizeof(gpu_upscaler));
    gpu_upscaler.environment = environment;
    gpu_upscaler.reset_pending = 1;
    if (environment) {
        /* False here whatever the frontend has: the call is how it learns to make the
         * context for an upscaler. The interface is asked for when the context is. */
        (void)environment(RETRO_ENVIRONMENT_GET_HW_RENDER_UPSCALER_INTERFACE, (void*)&frontend);
    }
}

int gpu_upscaler_context_reset(void) {
    const struct retro_hw_render_upscaler_interface* frontend = NULL;
    gpu_upscaler.frontend = NULL;
    memset(&gpu_upscaler.request, 0, sizeof(gpu_upscaler.request));
    gpu_upscaler.reset_pending = 1;
    if (gpu_upscaler.environment &&
        gpu_upscaler.environment(RETRO_ENVIRONMENT_GET_HW_RENDER_UPSCALER_INTERFACE,
                                 (void*)&frontend) &&
        frontend && frontend->interface_version >= RETRO_HW_RENDER_UPSCALER_INTERFACE_VERSION &&
        frontend->get_request && frontend->set_inputs) {
        gpu_upscaler.frontend = frontend;
    }
    return gpu_upscaler.frontend != NULL;
}

void gpu_upscaler_context_destroy(void) {
    gpu_upscaler.frontend = NULL;
    /* The request is left for the next poll to find gone, and say so */
    gpu_upscaler.reset_pending = 1;
}

int gpu_upscaler_poll(gpu_upscaler_request_t* request) {
    gpu_upscaler_request_t now;
    struct retro_hw_upscaler_request asked;
    int changed;
    memset(&now, 0, sizeof(now));
    memset(&asked, 0, sizeof(asked));
    if (gpu_upscaler.frontend &&
        gpu_upscaler.frontend->get_request(gpu_upscaler.frontend->handle, &asked) &&
        asked.output_width != 0 && asked.output_height != 0 && asked.render_width != 0 &&
        asked.render_height != 0 && asked.min_render_width <= asked.render_width &&
        asked.min_render_height <= asked.render_height &&
        asked.render_width <= asked.max_render_width &&
        asked.render_height <= asked.max_render_height) {
        now.active = 1;
        now.output_width = asked.output_width;
        now.output_height = asked.output_height;
        now.render_width = asked.render_width;
        now.render_height = asked.render_height;
        now.min_render_width = asked.min_render_width;
        now.min_render_height = asked.min_render_height;
        now.max_render_width = asked.max_render_width;
        now.max_render_height = asked.max_render_height;
        now.mip_bias = asked.mip_bias;
    }
    /* Compared whole: both were zeroed before they were filled */
    changed = memcmp(&now, &gpu_upscaler.request, sizeof(now)) != 0;
    if (changed) {
        gpu_upscaler.request = now;
        /* Frames of another size, or the first for an upscaler */
        gpu_upscaler.reset_pending = 1;
    }
    *request = now;
    return changed;
}

int gpu_upscaler_active(void) {
    return gpu_upscaler.frontend != NULL && gpu_upscaler.request.active != 0;
}

void gpu_upscaler_reset(void) {
    gpu_upscaler.reset_pending = 1;
}

/* How many frames in a row can be missing before the last one's motion no longer says what
 * happened in them */
#define GPU_UPSCALER_MOST_MISSING 3u
/* As good as nought, which the interface reads as one */
#define GPU_UPSCALER_STILL 1.0e-9f

int gpu_upscaler_submit(const gpu_upscaler_frame_t* frame) {
    struct retro_hw_upscaler_inputs* const inputs = &gpu_upscaler.inputs;
    float steps = 1.f;
    if (!gpu_upscaler_active() || !frame || frame->motion_vectors.image == 0 ||
        frame->depth.image == 0) {
        /* Shown as it is; what the upscaler has of the frames before no longer leads up
         * to the next it is given */
        gpu_upscaler.reset_pending = 1;
        return 0;
    }
    if (frame->number != 0 && gpu_upscaler.last_number != 0 && !gpu_upscaler.reset_pending) {
        const uint32_t since = frame->number - gpu_upscaler.last_number;
        if (since == 0) {
            steps = GPU_UPSCALER_STILL;
        } else if (since <= GPU_UPSCALER_MOST_MISSING + 1u) {
            steps = (float)since;
        } else {
            gpu_upscaler.reset_pending = 1;
        }
    }
    gpu_upscaler.last_number = frame->number;
    memset(inputs, 0, sizeof(*inputs));
    inputs->flags = frame->flags | (gpu_upscaler.reset_pending ? RETRO_HW_UPSCALER_RESET : 0u);
    inputs->motion_vectors = frame->motion_vectors;
    inputs->depth = frame->depth;
    inputs->jitter_x = frame->jitter_x;
    inputs->jitter_y = frame->jitter_y;
    inputs->mv_scale_x = (frame->mv_scale_x != 0.f ? frame->mv_scale_x : 1.f) * steps;
    inputs->mv_scale_y = (frame->mv_scale_y != 0.f ? frame->mv_scale_y : 1.f) * steps;
    inputs->pre_exposure = 1.f;
    inputs->exposure_scale = 1.f;
    inputs->frame_time_ms = frame->frame_time_ms;
    gpu_upscaler.frontend->set_inputs(gpu_upscaler.frontend->handle, inputs);
    gpu_upscaler.reset_pending = 0;
    return 1;
}

/* @width's height at the game's shape, as a target of the game's is scaled */
static uint32_t gpu_upscaler_height(uint32_t width, uint32_t game_width, uint32_t game_height) {
    return (uint32_t)(((uint64_t)game_height * width) / game_width);
}

void gpu_upscaler_size(const gpu_upscaler_request_t* request, uint32_t game_width,
                       uint32_t game_height, gpu_upscaler_size_t* out) {
    uint32_t width;
    uint32_t height;
    uint32_t most;
    memset(out, 0, sizeof(*out));
    if (!request || !request->active || game_width == 0 || game_height == 0) {
        return;
    }
    /* The widest picture of the game's shape there can be: the game's own, or the widest
     * the upscaler takes, or the one as high as the highest it takes */
    most = game_width;
    if (most > request->max_render_width) {
        most = request->max_render_width;
    }
    if (gpu_upscaler_height(most, game_width, game_height) > request->max_render_height) {
        most = (uint32_t)(((uint64_t)request->max_render_height * game_width) / game_height);
    }
    width = request->render_width < most ? request->render_width : most;
    /* No narrower, and no lower, than it takes */
    if (width < request->min_render_width) {
        width = request->min_render_width;
    }
    while (width <= most &&
           gpu_upscaler_height(width, game_width, game_height) < request->min_render_height) {
        const uint32_t needed =
            (uint32_t)(((uint64_t)request->min_render_height * game_width + game_height - 1u) /
                       game_height);
        width = needed > width ? needed : width + 1u;
    }
    if (width == 0 || width > most) {
        return;
    }
    height = gpu_upscaler_height(width, game_width, game_height);
    if (height == 0 || height > request->max_render_height) {
        return;
    }
    out->upscaled = 1;
    out->width = width;
    out->height = height;
}

float gpu_upscaler_lod_bias(const gpu_upscaler_request_t* request,
                            const gpu_upscaler_size_t* size) {
    float bias;
    if (!size->upscaled || size->width == 0 || request->output_width == 0 ||
        size->width >= request->output_width) {
        return 0.f;
    }
    /* log2 of how much smaller */
    bias = (float)(log((double)size->width / (double)request->output_width) / log(2.0));
    return bias < -4.f ? -4.f : bias;
}
