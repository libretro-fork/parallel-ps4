/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The viewports and scissors a draw has, from the emulated GPU's registers
 * (amdgpu/viewports.c): what both renderers set before a draw. */

#include <stdio.h>
#include <string.h>

#include "video_core/amdgpu/viewports.h"

static int failures;

static void check(int ok, const char* what) {
    if (!ok) {
        printf("viewports_test: FAILED: %s\n", what);
        failures++;
    }
}

static float bounds[AMDGPU_VIEWPORTS_MAX * AMDGPU_VIEWPORT_FLOATS];
static uint16_t own_scissors[AMDGPU_VIEWPORTS_MAX * AMDGPU_VIEWPORT_SCISSOR_WORDS];

/* A game's usual: a 1920 by 1080 picture, its top at the top */
static void usual(amdgpu_viewport_regs_t* regs) {
    memset(regs, 0, sizeof(*regs));
    memset(bounds, 0, sizeof(bounds));
    memset(own_scissors, 0, sizeof(own_scissors));
    regs->screen_scissor[2] = 16384 - 1;
    regs->screen_scissor[3] = 16384 - 1;
    regs->window_scissor[2] = 1920;
    regs->window_scissor[3] = 1080;
    regs->generic_scissor[2] = 1920;
    regs->generic_scissor[3] = 1080;
    regs->viewport_control = AMDGPU_VIEWPORT_XSCALE | AMDGPU_VIEWPORT_XOFFSET |
                             AMDGPU_VIEWPORT_YSCALE | AMDGPU_VIEWPORT_YOFFSET |
                             AMDGPU_VIEWPORT_ZSCALE | AMDGPU_VIEWPORT_ZOFFSET;
    regs->max_viewport_width = 32768;
    regs->max_viewport_height = 32768;
    regs->scale_num = 1;
    regs->scale_den = 1;
    regs->viewports = bounds;
    regs->viewport_scissors = own_scissors;
    bounds[0] = 960.f;
    bounds[1] = 960.f;
    bounds[2] = -540.f;
    bounds[3] = 540.f;
    bounds[4] = 1.f;
    bounds[5] = 0.f;
}

int main(void) {
    amdgpu_viewport_regs_t regs;
    amdgpu_viewport_t out[AMDGPU_VIEWPORTS_MAX];
    unsigned count;

    usual(&regs);
    count = amdgpu_viewports(&regs, out);
    check(count == 1, "one viewport has an x scale");
    check(out[0].x == 0.f && out[0].y == 1080.f && out[0].width == 1920.f &&
              out[0].height == -1080.f,
          "the usual picture: from its bottom edge, a height below nought");
    check(out[0].min_depth == 0.f && out[0].max_depth == 1.f, "depths nought to one");
    check(out[0].scissor_x == 0 && out[0].scissor_y == 0 && out[0].scissor_width == 1920 &&
              out[0].scissor_height == 1080,
          "the scissor is the window's");

    /* A clip space of -w to w has the z offset in the middle; depths outside
     * nought to one are kept only where the device takes them */
    usual(&regs);
    regs.clip_minus_w_to_w = 1;
    bounds[4] = 0.5f;
    bounds[5] = 0.5f;
    amdgpu_viewports(&regs, out);
    check(out[0].min_depth == 0.f && out[0].max_depth == 1.f, "-w to w: offset less and more");
    bounds[4] = 1.f;
    amdgpu_viewports(&regs, out);
    check(out[0].min_depth == 0.f && out[0].max_depth == 1.f, "depths kept to nought to one");
    regs.depth_range_unrestricted = 1;
    amdgpu_viewports(&regs, out);
    check(out[0].min_depth == -0.5f && out[0].max_depth == 1.5f, "or not, where they can be");

    /* The enables: a scale that is off is one, an offset nought */
    usual(&regs);
    regs.viewport_control = AMDGPU_VIEWPORT_XSCALE | AMDGPU_VIEWPORT_YOFFSET;
    amdgpu_viewports(&regs, out);
    check(out[0].x == -960.f && out[0].width == 1920.f && out[0].y == 539.f &&
              out[0].height == 2.f && out[0].min_depth == 0.f && out[0].max_depth == 1.f,
          "scales and offsets that are off");

    /* Clipping off: the whole hardware window, or as much as the device has */
    usual(&regs);
    regs.clip_disabled = 1;
    amdgpu_viewports(&regs, out);
    check(out[0].x == 0.f && out[0].y == 0.f && out[0].width == 16384.f && out[0].height == 16384.f,
          "clipping off: the hardware window");
    regs.max_viewport_width = 8192;
    amdgpu_viewports(&regs, out);
    check(out[0].width == 8192.f && out[0].height == 16384.f, "no wider than the device's");

    /* The innermost scissor, the window's and the generic one moved by the window
     * offset */
    usual(&regs);
    regs.screen_scissor[0] = 10;
    regs.screen_scissor[1] = 20;
    regs.window_scissor[0] = 100;
    regs.window_scissor[1] = 5;
    regs.generic_scissor[0] = 50;
    regs.generic_scissor[1] = 30;
    regs.generic_scissor[2] = 800;
    regs.generic_scissor[3] = 2000;
    regs.window_offset_x = 7;
    regs.window_offset_y = -3;
    amdgpu_viewports(&regs, out);
    check(out[0].scissor_x == 107 && out[0].scissor_y == 27, "top left: the innermost");
    check(out[0].scissor_width == 807 - 107 && out[0].scissor_height == 1077 - 27,
          "bottom right: the innermost");
    /* An edge left of nought stays where it is; the size is of what is on the
     * picture */
    usual(&regs);
    regs.screen_scissor[0] = -50;
    regs.window_scissor[0] = 0;
    regs.generic_scissor[0] = 0;
    regs.window_offset_x = -20;
    amdgpu_viewports(&regs, out);
    check(out[0].scissor_x == -20 && out[0].scissor_width == 1900, "an edge left of nought");

    /* A viewport's own scissor, when they are on: 15 bits an edge, the top's 16th
     * bit another setting's */
    usual(&regs);
    own_scissors[0] = 300;
    own_scissors[1] = 200 | 0x8000u;
    own_scissors[2] = 1000;
    own_scissors[3] = 4000;
    amdgpu_viewports(&regs, out);
    check(out[0].scissor_x == 0 && out[0].scissor_width == 1920, "viewport scissors off");
    regs.viewport_scissors_on = 1;
    amdgpu_viewports(&regs, out);
    check(out[0].scissor_x == 300 && out[0].scissor_y == 200 && out[0].scissor_width == 700 &&
              out[0].scissor_height == 880,
          "viewport scissors on");

    /* Targets scaled: the viewport by as much, the scissor rounded outward */
    usual(&regs);
    regs.scale_num = 3;
    regs.scale_den = 2;
    regs.generic_scissor[0] = 101;
    regs.generic_scissor[1] = 51;
    regs.generic_scissor[2] = 202;
    regs.generic_scissor[3] = 102;
    amdgpu_viewports(&regs, out);
    check(out[0].x == 0.f && out[0].y == 1620.f && out[0].width == 2880.f &&
              out[0].height == -1620.f,
          "a scaled viewport");
    check(out[0].scissor_x == 151 && out[0].scissor_y == 76 && out[0].scissor_width == 304 - 151 &&
              out[0].scissor_height == 154 - 76,
          "a scaled scissor, rounded outward");

    /* Only viewports with an x scale, in order; none at all */
    usual(&regs);
    memcpy(&bounds[3 * AMDGPU_VIEWPORT_FLOATS], bounds, AMDGPU_VIEWPORT_FLOATS * sizeof(float));
    bounds[3 * AMDGPU_VIEWPORT_FLOATS + 1] = 100.f;
    regs.viewport_scissors_on = 1;
    own_scissors[2] = 0x7fff;
    own_scissors[3] = 0x7fff;
    own_scissors[3 * AMDGPU_VIEWPORT_SCISSOR_WORDS + 0] = 64;
    own_scissors[3 * AMDGPU_VIEWPORT_SCISSOR_WORDS + 2] = 128;
    own_scissors[3 * AMDGPU_VIEWPORT_SCISSOR_WORDS + 3] = 128;
    count = amdgpu_viewports(&regs, out);
    check(count == 2 && out[1].x == -860.f, "the fourth viewport is the second set");
    check(out[0].scissor_width == 1920 && out[1].scissor_x == 64 && out[1].scissor_width == 64 &&
              out[1].scissor_height == 128,
          "each with its own scissor");
    bounds[0] = 0.f;
    bounds[3 * AMDGPU_VIEWPORT_FLOATS] = 0.f;
    check(amdgpu_viewports(&regs, out) == 0, "no viewport has an x scale");

    if (failures) {
        return 1;
    }
    printf("viewports_test: ok\n");
    return 0;
}
