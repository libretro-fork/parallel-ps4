/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The core's side of the frontend's temporal upscaler (libretro/gpu_upscaler.c), against a
 * frontend made here: asked at the times the interface says, the request read each frame,
 * a frame's inputs handed over, and the upscaler told to start over when the frames do not
 * follow one another. */

#include <stdio.h>
#include <string.h>

#include "gpu_upscaler.h"

static int failures;

static void check(int ok, const char* what) {
    if (!ok) {
        printf("gpu_upscaler_test: FAILED: %s\n", what);
        failures++;
    }
}

/* The frontend */
static int asked_count;
static int has_context;
static int has_upscaler;
static int request_calls;
static int inputs_calls;
static struct retro_hw_upscaler_request frontend_request;
static int frontend_request_stands;
static struct retro_hw_upscaler_inputs last_inputs;
static const struct retro_hw_upscaler_inputs* last_inputs_at;
static int handle_marker;

static bool frontend_get_request(void* handle, struct retro_hw_upscaler_request* request) {
    request_calls++;
    if (handle != &handle_marker || !frontend_request_stands) {
        return false;
    }
    *request = frontend_request;
    return true;
}

static void frontend_set_inputs(void* handle, const struct retro_hw_upscaler_inputs* inputs) {
    if (handle == &handle_marker && inputs) {
        inputs_calls++;
        last_inputs = *inputs;
        last_inputs_at = inputs;
    }
}

static struct retro_hw_render_upscaler_interface frontend_interface;

static bool environment(unsigned cmd, void* data) {
    if (cmd != RETRO_ENVIRONMENT_GET_HW_RENDER_UPSCALER_INTERFACE) {
        return false;
    }
    asked_count++;
    if (!has_context || !has_upscaler) {
        return false;
    }
    *(const struct retro_hw_render_upscaler_interface**)data = &frontend_interface;
    return true;
}

int main(void) {
    gpu_upscaler_request_t request;
    gpu_upscaler_frame_t frame;
    frontend_interface.interface_version = RETRO_HW_RENDER_UPSCALER_INTERFACE_VERSION;
    frontend_interface.handle = &handle_marker;
    frontend_interface.get_request = frontend_get_request;
    frontend_interface.set_inputs = frontend_set_inputs;
    memset(&frame, 0, sizeof(frame));
    frame.motion_vectors.image = 0x1000;
    frame.motion_vectors.width = 1280;
    frame.motion_vectors.height = 720;
    frame.depth.image = 0x2000;
    frame.flags = RETRO_HW_UPSCALER_DEPTH_INVERTED;
    frame.frame_time_ms = 16.5f;

    /* Loading a game: the frontend is asked once, before there is a context */
    has_upscaler = 1;
    gpu_upscaler_load(environment);
    check(asked_count == 1, "asked beside the context's request");
    check(!gpu_upscaler_active(), "no upscaler before the context");
    check(gpu_upscaler_poll(&request) == 0 && request.active == 0 && request_calls == 0,
          "a poll before the context asks nobody and finds nothing");
    check(gpu_upscaler_submit(&frame) == 0 && inputs_calls == 0, "and hands nothing over");

    /* The context: asked again, the interface taken */
    has_context = 1;
    check(gpu_upscaler_context_reset() == 1 && asked_count == 2, "asked after the reset");
    check(gpu_upscaler_poll(&request) == 0 && request.active == 0 && request_calls == 1,
          "the upscaler is off: asked, nothing wanted, nothing changed");
    check(gpu_upscaler_submit(&frame) == 0 && inputs_calls == 0,
          "a frame while it is off is shown as it is");

    /* The user turns it on */
    memset(&frontend_request, 0, sizeof(frontend_request));
    frontend_request.output_width = 3840;
    frontend_request.output_height = 2160;
    frontend_request.render_width = 2560;
    frontend_request.render_height = 1440;
    frontend_request.min_render_width = 1280;
    frontend_request.min_render_height = 720;
    frontend_request.max_render_width = 3840;
    frontend_request.max_render_height = 2160;
    frontend_request.mip_bias = -1.585f;
    frontend_request_stands = 1;
    check(gpu_upscaler_poll(&request) == 1, "a request is a change");
    check(request.active == 1 && request.output_width == 3840 && request.output_height == 2160 &&
              request.render_width == 2560 && request.render_height == 1440 &&
              request.min_render_width == 1280 && request.max_render_height == 2160 &&
              request.mip_bias == -1.585f,
          "what it wants, passed on");
    check(gpu_upscaler_active(), "frames are drawn for it");
    check(gpu_upscaler_poll(&request) == 0 && request.active == 1,
          "the same request again is no change");

    /* Frames */
    check(gpu_upscaler_submit(&frame) == 1 && inputs_calls == 1, "a frame's inputs handed over");
    check(last_inputs.motion_vectors.image == 0x1000 && last_inputs.motion_vectors.width == 1280 &&
              last_inputs.depth.image == 0x2000 && last_inputs.frame_time_ms == 16.5f &&
              last_inputs.mv_scale_x == 1.f && last_inputs.mv_scale_y == 1.f &&
              last_inputs.pre_exposure == 1.f && last_inputs.exposure_scale == 1.f &&
              last_inputs.jitter_x == 0.f && last_inputs.exposure.image == 0,
          "as the frame has them");
    check(last_inputs.flags == (RETRO_HW_UPSCALER_DEPTH_INVERTED | RETRO_HW_UPSCALER_RESET),
          "the first frame starts the upscaler over");
    frame.jitter_x = 0.25f;
    frame.jitter_y = -0.5f;
    check(gpu_upscaler_submit(&frame) == 1 &&
              last_inputs.flags == RETRO_HW_UPSCALER_DEPTH_INVERTED &&
              last_inputs.jitter_x == 0.25f && last_inputs.jitter_y == -0.5f,
          "the next follows it");
    {
        /* What the frontend was handed stays where it is after the call */
        const struct retro_hw_upscaler_inputs* const first = last_inputs_at;
        gpu_upscaler_submit(&frame);
        check(first == last_inputs_at && first->depth.image == 0x2000,
              "the inputs are kept for the frontend to read");
    }

    /* A frame with no depth is shown as it is, and the one after starts over */
    frame.depth.image = 0;
    check(gpu_upscaler_submit(&frame) == 0 && inputs_calls == 3, "a frame with no depth");
    frame.depth.image = 0x2000;
    check(gpu_upscaler_submit(&frame) == 1 && (last_inputs.flags & RETRO_HW_UPSCALER_RESET),
          "the frame after a gap starts over");
    gpu_upscaler_submit(&frame);
    gpu_upscaler_reset();
    check(gpu_upscaler_submit(&frame) == 1 && (last_inputs.flags & RETRO_HW_UPSCALER_RESET),
          "so does the frame after a state is loaded");

    /* Frames counted: the motion is of so many frames as have gone by since the last */
    frame.mv_scale_x = 2.f;
    frame.mv_scale_y = 0.5f;
    frame.number = 100;
    check(gpu_upscaler_submit(&frame) == 1 && last_inputs.mv_scale_x == 2.f &&
              last_inputs.mv_scale_y == 0.5f,
          "the picture's scale");
    frame.number = 101;
    check(gpu_upscaler_submit(&frame) == 1 && last_inputs.mv_scale_x == 2.f &&
              !(last_inputs.flags & RETRO_HW_UPSCALER_RESET),
          "the next frame's motion as it is");
    check(gpu_upscaler_submit(&frame) == 1 && last_inputs.mv_scale_x > 0.f &&
              last_inputs.mv_scale_x < 1e-6f && last_inputs.mv_scale_y > 0.f &&
              last_inputs.mv_scale_y < 1e-6f && !(last_inputs.flags & RETRO_HW_UPSCALER_RESET),
          "a frame shown again has not moved");
    frame.number = 103;
    check(gpu_upscaler_submit(&frame) == 1 && last_inputs.mv_scale_x == 4.f &&
              last_inputs.mv_scale_y == 1.f && !(last_inputs.flags & RETRO_HW_UPSCALER_RESET),
          "one frame missing: twice as far");
    frame.number = 120;
    check(gpu_upscaler_submit(&frame) == 1 && last_inputs.mv_scale_x == 2.f &&
              (last_inputs.flags & RETRO_HW_UPSCALER_RESET),
          "many missing: the upscaler starts over");
    frame.number = 121;
    check(gpu_upscaler_submit(&frame) == 1 && !(last_inputs.flags & RETRO_HW_UPSCALER_RESET),
          "and goes on from there");
    frame.number = 0;
    frame.mv_scale_x = 0.f;
    frame.mv_scale_y = 0.f;
    check(gpu_upscaler_submit(&frame) == 1 && last_inputs.mv_scale_x == 1.f &&
              last_inputs.mv_scale_y == 1.f,
          "not counted: as it is");

    /* Another mode: a change, and the frames start over */
    gpu_upscaler_submit(&frame);
    frontend_request.render_width = 1920;
    frontend_request.render_height = 1080;
    check(gpu_upscaler_poll(&request) == 1 && request.render_width == 1920, "another mode");
    check(gpu_upscaler_submit(&frame) == 1 && (last_inputs.flags & RETRO_HW_UPSCALER_RESET),
          "whose first frame starts over");

    /* A request that makes no sense is none */
    frontend_request.render_width = 640;
    check(gpu_upscaler_poll(&request) == 1 && request.active == 0 && !gpu_upscaler_active(),
          "a wanted size below the least it takes is no request");
    frontend_request.render_width = 1920;
    frontend_request.output_height = 0;
    check(gpu_upscaler_poll(&request) == 0 && request.active == 0, "nor is one with no size");
    frontend_request.output_height = 2160;
    check(gpu_upscaler_poll(&request) == 1 && request.active == 1, "a good one again");

    /* The user turns it off */
    frontend_request_stands = 0;
    check(gpu_upscaler_poll(&request) == 1 && request.active == 0 && request.render_width == 0,
          "turned off: a change, to nothing");
    frontend_request_stands = 1;
    gpu_upscaler_poll(&request);

    /* The context goes: nothing is called through the interface after */
    {
        const int calls = request_calls;
        const int handed = inputs_calls;
        gpu_upscaler_context_destroy();
        check(!gpu_upscaler_active(), "no upscaler without a context");
        check(gpu_upscaler_poll(&request) == 1 && request.active == 0 && request_calls == calls,
              "the poll after says it is gone, and asks nobody");
        check(gpu_upscaler_submit(&frame) == 0 && inputs_calls == handed,
              "and nothing is handed over");
    }

    /* A context whose frontend has no upscaler; and an interface that is too old */
    has_upscaler = 0;
    check(gpu_upscaler_context_reset() == 0 && gpu_upscaler_poll(&request) == 0 &&
              request.active == 0,
          "a frontend with no upscaler for this context");
    has_upscaler = 1;
    frontend_interface.interface_version = 0;
    check(gpu_upscaler_context_reset() == 0, "an interface older than the core knows");
    frontend_interface.interface_version = RETRO_HW_RENDER_UPSCALER_INTERFACE_VERSION;
    check(gpu_upscaler_context_reset() == 1 && gpu_upscaler_poll(&request) == 1 &&
              request.active == 1,
          "and a good one after another reset");

    /* Another game: everything of this one forgotten */
    gpu_upscaler_load(environment);
    check(!gpu_upscaler_active() && gpu_upscaler_poll(&request) == 0 && request.active == 0,
          "a game loaded starts from nothing");

    /* The emulator's side: the size it draws at for a request */
    {
        gpu_upscaler_request_t asked;
        gpu_upscaler_size_t size;
        memset(&asked, 0, sizeof(asked));
        gpu_upscaler_size(&asked, 1920, 1080, &size);
        check(size.upscaled == 0, "no request, no upscaling");
        asked.active = 1;
        asked.output_width = 3840;
        asked.output_height = 2160;
        asked.render_width = 1280;
        asked.render_height = 720;
        asked.min_render_width = 640;
        asked.min_render_height = 360;
        asked.max_render_width = 3840;
        asked.max_render_height = 2160;
        {
            /* The textures' level: by how much smaller the picture is made than shown */
            gpu_upscaler_size_t made;
            float bias;
            memset(&made, 0, sizeof(made));
            made.width = asked.output_width / 2;
            made.height = asked.output_height / 2;
            check(gpu_upscaler_lod_bias(&asked, &made) == 0.f, "none when it is not upscaled");
            made.upscaled = 1;
            bias = gpu_upscaler_lod_bias(&asked, &made);
            check(bias > -1.0001f && bias < -0.9999f, "half the size: one level finer");
            made.width = asked.output_width * 2 / 3;
            bias = gpu_upscaler_lod_bias(&asked, &made);
            check(bias > -0.59f && bias < -0.58f, "two thirds: a good half");
            made.width = asked.output_width;
            check(gpu_upscaler_lod_bias(&asked, &made) == 0.f, "the size shown: none");
            made.width = asked.output_width * 2;
            check(gpu_upscaler_lod_bias(&asked, &made) == 0.f, "nor above it");
            made.width = 1;
            check(gpu_upscaler_lod_bias(&asked, &made) == -4.f, "no more than four");
        }
        gpu_upscaler_size(&asked, 0, 0, &size);
        check(size.upscaled == 0, "a game that has not said its size");
        gpu_upscaler_size(&asked, 1920, 1080, &size);
        check(size.upscaled == 1 && size.width == 1280 && size.height == 720,
              "the size it wants, below the game's own");
        asked.render_width = 2560;
        asked.render_height = 1440;
        gpu_upscaler_size(&asked, 1920, 1080, &size);
        check(size.upscaled == 1 && size.width == 1920 && size.height == 1080,
              "no more than the game's own");
        /* A game of another shape keeps its shape: the height is the game's, scaled */
        asked.render_width = 1280;
        gpu_upscaler_size(&asked, 1920, 800, &size);
        check(size.upscaled == 1 && size.width == 1280 && size.height == 533,
              "a wide game: its own shape, the height rounded down");
        /* What the upscaler takes bounds it */
        asked.render_width = 320;
        gpu_upscaler_size(&asked, 1920, 1080, &size);
        check(size.upscaled == 1 && size.width == 640 && size.height == 360,
              "no narrower than it takes");
        asked.min_render_height = 400;
        gpu_upscaler_size(&asked, 1920, 800, &size);
        check(size.upscaled == 1 && size.width == 960 && size.height == 400,
              "no lower than it takes, for a wide game");
        asked.min_render_height = 360;
        asked.render_width = 1920;
        asked.max_render_width = 1600;
        asked.max_render_height = 1200;
        gpu_upscaler_size(&asked, 1920, 1080, &size);
        check(size.upscaled == 1 && size.width == 1600 && size.height == 900,
              "no wider than it takes");
        asked.max_render_height = 720;
        gpu_upscaler_size(&asked, 1920, 1080, &size);
        check(size.upscaled == 1 && size.width == 1280 && size.height == 720,
              "no higher than it takes");
        /* A game smaller than the least it takes cannot be fed to it */
        asked.max_render_width = 3840;
        asked.max_render_height = 2160;
        asked.min_render_width = 1280;
        asked.min_render_height = 720;
        gpu_upscaler_size(&asked, 960, 540, &size);
        check(size.upscaled == 0, "a game below the least it takes is shown as it is");
        gpu_upscaler_size(&asked, 1280, 544, &size);
        check(size.upscaled == 0, "so is one wide enough and not high enough");
    }

    if (failures) {
        return 1;
    }
    printf("gpu_upscaler_test: ok\n");
    return 0;
}
