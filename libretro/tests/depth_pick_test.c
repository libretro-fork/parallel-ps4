/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Which of a frame's depth targets is the picture's (amdgpu/depth_pick.c), on frames made
 * here. */

#include <stdio.h>

#include "video_core/amdgpu/depth_pick.h"

static int failures;

static void check(int ok, const char* what) {
    if (!ok) {
        printf("depth_pick_test: FAILED: %s\n", what);
        failures++;
    }
}

static void draws(depth_pick_t* pick, uint64_t address, uint32_t width, uint32_t height,
                  unsigned count) {
    unsigned i;
    for (i = 0; i < count; i++) {
        depth_pick_draw(pick, address, width, height, DEPTH_PICK_ORDER_LESS);
    }
}

#define SCENE 0x100000u
#define SHADOW 0x200000u
#define OTHER 0x300000u

int main(void) {
    depth_pick_t pick;
    int changed = 0;
    unsigned i;
    depth_pick_init(&pick);
    /* A draw's order from its depth tests: it tests depth, writes it, for less or for greater */
    check(depth_pick_order(6u | 1u << 4) == DEPTH_PICK_ORDER_LESS &&
              depth_pick_order(6u | 3u << 4) == DEPTH_PICK_ORDER_LESS &&
              depth_pick_order(6u | 4u << 4) == DEPTH_PICK_ORDER_GREATER &&
              depth_pick_order(7u | 6u << 4 | 0xFFFFFF00u) == DEPTH_PICK_ORDER_GREATER,
          "the order of a draw that tests and writes depth");
    check(depth_pick_order(2u | 1u << 4) == DEPTH_PICK_ORDER_NONE &&
              depth_pick_order(4u | 1u << 4) == DEPTH_PICK_ORDER_NONE &&
              depth_pick_order(6u | 7u << 4) == DEPTH_PICK_ORDER_NONE &&
              depth_pick_order(6u | 2u << 4) == DEPTH_PICK_ORDER_NONE &&
              depth_pick_order(6u) == DEPTH_PICK_ORDER_NONE,
          "no order of one that does not, or tests for neither");
    check(depth_pick_frame(&pick, 1920, 1080, &changed) == 0 && !changed,
          "a frame with no draws has none");

    /* A usual frame: more draws into the shadow map than into anything, but it is not the
     * picture's size */
    draws(&pick, SHADOW, 2048, 2048, 900);
    draws(&pick, SCENE, 1920, 1080, 400);
    draws(&pick, OTHER, 1920, 1080, 30);
    draws(&pick, SCENE, 1920, 1080, 100);
    check(depth_pick_frame(&pick, 1920, 1080, &changed) == SCENE && changed,
          "the one of the picture's size with the most draws, at once when there was none");
    draws(&pick, SCENE, 1920, 1080, 500);
    draws(&pick, OTHER, 1920, 1080, 30);
    check(depth_pick_frame(&pick, 1920, 1080, &changed) == SCENE && !changed,
          "the same the next frame");

    /* One odd frame does not change it; two running do */
    draws(&pick, OTHER, 1920, 1080, 30);
    check(depth_pick_frame(&pick, 1920, 1080, &changed) == SCENE && !changed,
          "one frame drawn elsewhere: it stands");
    draws(&pick, SCENE, 1920, 1080, 500);
    check(depth_pick_frame(&pick, 1920, 1080, &changed) == SCENE && !changed,
          "and is the best again");
    draws(&pick, OTHER, 1920, 1080, 600);
    draws(&pick, SCENE, 1920, 1080, 5);
    check(depth_pick_frame(&pick, 1920, 1080, &changed) == SCENE && !changed,
          "another is the best for a frame");
    draws(&pick, OTHER, 1920, 1080, 600);
    check(depth_pick_frame(&pick, 1920, 1080, &changed) == OTHER && changed,
          "and for a second: taken");
    /* The second frame has to be the same other one */
    draws(&pick, SCENE, 1920, 1080, 700);
    check(depth_pick_frame(&pick, 1920, 1080, &changed) == OTHER, "one frame of a third");
    draws(&pick, SHADOW, 1920, 1080, 700);
    check(depth_pick_frame(&pick, 1920, 1080, &changed) == OTHER,
          "and one of a fourth: not two of one");

    /* As many draws into two: the one already chosen */
    draws(&pick, SCENE, 1920, 1080, 50);
    draws(&pick, OTHER, 1920, 1080, 50);
    depth_pick_frame(&pick, 1920, 1080, &changed);
    draws(&pick, SCENE, 1920, 1080, 50);
    draws(&pick, OTHER, 1920, 1080, 50);
    check(depth_pick_frame(&pick, 1920, 1080, &changed) == OTHER && !changed,
          "a tie leaves it where it is");

    /* Nothing of the picture's size: none, after the second such frame */
    draws(&pick, SHADOW, 2048, 2048, 10);
    check(depth_pick_frame(&pick, 1920, 1080, &changed) == OTHER && !changed,
          "a frame with nothing of the picture's size");
    check(depth_pick_frame(&pick, 1920, 1080, &changed) == 0 && changed, "and a second: none");
    /* The picture's size changes: the target of the new size */
    draws(&pick, SCENE, 1280, 720, 10);
    draws(&pick, OTHER, 1920, 1080, 500);
    check(depth_pick_frame(&pick, 1280, 720, &changed) == SCENE && changed,
          "the target of the picture's new size");
    /* The same address at another size is another target */
    draws(&pick, SCENE, 1920, 1080, 500);
    draws(&pick, SCENE, 1280, 720, 3);
    check(depth_pick_frame(&pick, 1280, 720, &changed) == SCENE && !changed,
          "an address is counted by its size too");

    /* More targets in a frame than are kept: the picture's, with many draws, stays */
    draws(&pick, SCENE, 1280, 720, 200);
    for (i = 0; i < 40; i++) {
        draws(&pick, 0x1000000u + i * 0x10000u, 512, 512, 2);
    }
    draws(&pick, SCENE, 1280, 720, 200);
    check(pick.target_count == DEPTH_PICK_TARGETS, "no more targets kept than there is room for");
    check(depth_pick_frame(&pick, 1280, 720, &changed) == SCENE && !changed,
          "forty shadow maps do not push the picture's out");
    depth_pick_draw(&pick, 0, 1280, 720, DEPTH_PICK_ORDER_LESS);
    check(pick.target_count == 0, "no address is no target");

    /* Which way the depth runs: by most of the chosen target's draws that say */
    depth_pick_init(&pick);
    for (i = 0; i < 30; i++) {
        depth_pick_draw(&pick, SCENE, 1280, 720, DEPTH_PICK_ORDER_GREATER);
        depth_pick_draw(&pick, SHADOW, 2048, 2048, DEPTH_PICK_ORDER_LESS);
        depth_pick_draw(&pick, SHADOW, 2048, 2048, DEPTH_PICK_ORDER_LESS);
    }
    draws(&pick, SCENE, 1280, 720, 5);
    check(depth_pick_frame(&pick, 1280, 720, &changed) == SCENE && changed && pick.inverted,
          "most of its draws pass with a greater depth: it runs the other way");
    depth_pick_draw(&pick, SCENE, 1280, 720, DEPTH_PICK_ORDER_NONE);
    check(depth_pick_frame(&pick, 1280, 720, &changed) == SCENE && !changed && pick.inverted,
          "a frame whose draws do not say leaves it");
    draws(&pick, SCENE, 1280, 720, 9);
    check(depth_pick_frame(&pick, 1280, 720, &changed) == SCENE && changed && !pick.inverted,
          "turned round: a change, for the upscaler to start over");
    for (i = 0; i < 9; i++) {
        depth_pick_draw(&pick, SCENE, 1280, 720, DEPTH_PICK_ORDER_GREATER);
    }
    depth_pick_frame(&pick, 1280, 720, &changed);
    depth_pick_frame(&pick, 1280, 720, &changed);
    depth_pick_frame(&pick, 1280, 720, &changed);
    check(pick.chosen == 0 && !pick.inverted, "with no target it runs the usual way");

    if (failures) {
        return 1;
    }
    printf("depth_pick_test: ok\n");
    return 0;
}
