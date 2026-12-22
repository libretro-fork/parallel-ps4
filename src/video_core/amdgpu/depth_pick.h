/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Which of a frame's depth targets is the frame's own: the one whose depth goes to the
 * frontend's temporal upscaler beside the picture, and whose draws get motion vectors
 * (docs/temporal_upscaler.md).
 *
 * A game draws into several depth targets in a frame (shadow maps, reflections, a
 * prepass) and says of none that it is the picture's. The picture's is taken to be the
 * one, of the picture's size, that the most depth-writing draws went into. It is not
 * changed for one odd frame: another target has to be the best two frames running before
 * it is taken, so that a loading screen or a frame with a transition in it does not
 * start the upscaler over.
 *
 * Nothing is allocated. One thread's (the one that records the draws). */

#ifndef SHADPS4_VIDEO_CORE_AMDGPU_DEPTH_PICK_H
#define SHADPS4_VIDEO_CORE_AMDGPU_DEPTH_PICK_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DEPTH_PICK_TARGETS 16u

typedef struct depth_pick_target {
    uint64_t address; /* in the game's memory: what tells one target from another */
    uint32_t width;
    uint32_t height;
    uint32_t draw_count;
    uint32_t reserved;
} depth_pick_target_t;

typedef struct depth_pick {
    depth_pick_target_t targets[DEPTH_PICK_TARGETS];
    uint32_t target_count;
    uint32_t last_target; /* the one the last draw went into: most draws follow one */
    uint64_t chosen;      /* 0: none */
    uint64_t candidate;   /* the best of the frame before, when it was not the chosen */
    uint32_t has_candidate;
    uint32_t reserved;
} depth_pick_t;

void depth_pick_init(depth_pick_t* pick);

/* A draw that writes depth into the target at @address, @width by @height */
void depth_pick_draw(depth_pick_t* pick, uint64_t address, uint32_t width, uint32_t height);

/* The frame is done, its picture @width by @height: returns the frame's depth target, 0
 * when it has none, and starts counting the next frame's draws. *@changed is set when it
 * is another than the frame before's (the upscaler then starts over). */
uint64_t depth_pick_frame(depth_pick_t* pick, uint32_t width, uint32_t height, int* changed);

#ifdef __cplusplus
}
#endif

#endif
