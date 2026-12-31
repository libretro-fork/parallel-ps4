/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The viewports and scissors a draw has, worked out from the emulated GPU's registers: what
 * both renderers set before a draw, said once. Numbers in, numbers out; each renderer puts
 * the result in its own API's terms (Vulkan takes it as it is; Direct3D 12 has no viewport
 * of negative height and no depth outside nought to one).
 *
 * The registers are read where they lie: the viewports as the register file's floats, the
 * viewports' scissors as its 16-bit words. */

#ifndef SHADPS4_VIDEO_CORE_AMDGPU_VIEWPORTS_H
#define SHADPS4_VIDEO_CORE_AMDGPU_VIEWPORTS_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define AMDGPU_VIEWPORTS_MAX 16u

/* A viewport's six floats in the register file: the scale and the offset of x, of y and of z */
#define AMDGPU_VIEWPORT_FLOATS 6u
/* A viewport scissor's four words there, of sixteen bits: left, top (its high bit
 * is another setting's), right, bottom, 15 bits each */
#define AMDGPU_VIEWPORT_SCISSOR_WORDS 4u

/* ViewportControl's enables, as its low bits have them */
#define AMDGPU_VIEWPORT_XSCALE 1u
#define AMDGPU_VIEWPORT_XOFFSET 2u
#define AMDGPU_VIEWPORT_YSCALE 4u
#define AMDGPU_VIEWPORT_YOFFSET 8u
#define AMDGPU_VIEWPORT_ZSCALE 16u
#define AMDGPU_VIEWPORT_ZOFFSET 32u

typedef struct amdgpu_viewport_regs {
    /* The screen, window and generic scissors: left, top, right, bottom */
    int16_t screen_scissor[4];
    int16_t window_scissor[4];
    int16_t generic_scissor[4];
    /* The window offset, already nought where the window scissor disables it */
    int16_t window_offset_x;
    int16_t window_offset_y;
    /* What the vertices are moved by, and what a viewport's own scissor is where that does not
     * disable it */
    int16_t vertex_offset_x;
    int16_t vertex_offset_y;
    int16_t own_offset_x;
    int16_t own_offset_y;
    uint8_t viewport_control;         /* AMDGPU_VIEWPORT_* */
    uint8_t viewport_scissors_on;     /* ModeControl's vport_scissor_enable */
    uint8_t clip_disabled;            /* PA_CL_CLIP_CNTL says so */
    uint8_t clip_minus_w_to_w;        /* the clip space is -w to w */
    uint8_t depth_range_unrestricted; /* the device takes depths outside nought to one */
    uint8_t reserved[3];
    /* The widest and tallest viewport the device has */
    uint32_t max_viewport_width;
    uint32_t max_viewport_height;
    /* Targets are scaled by this much (a resolution scale): 1 and 1 for none */
    uint32_t scale_num;
    uint32_t scale_den;
    const float* viewports;        /* AMDGPU_VIEWPORTS_MAX * AMDGPU_VIEWPORT_FLOATS */
    const void* viewport_scissors; /* AMDGPU_VIEWPORTS_MAX * AMDGPU_VIEWPORT_SCISSOR_WORDS */
} amdgpu_viewport_regs_t;

typedef struct amdgpu_viewport {
    /* The viewport: its corner and size (a height below nought for a picture whose y runs
     * the other way), and the depths of the near and far planes */
    float x;
    float y;
    float width;
    float height;
    float min_depth;
    float max_depth;
    /* Its scissor */
    int32_t scissor_x;
    int32_t scissor_y;
    uint32_t scissor_width;
    uint32_t scissor_height;
} amdgpu_viewport_t;

/* All of @out from the file of registers @regs but what is the device's or the targets', which is
 * left at no limit and no scale. It points into the registers. */
void amdgpu_viewports_of(const uint32_t* regs, amdgpu_viewport_regs_t* out);

/* What takes a position in the first viewport from the clip space to the window, read from the
 * register file at @regs for a shader that does it itself: the x offset, the y offset, the x
 * scale and the y scale. An offset the registers have off is 0, and a scale 1. */
void amdgpu_viewport_to_window(const uint32_t* regs, float to_window[4]);

/* The viewports the registers enable (those with an x scale), in order, into @out (room for
 * AMDGPU_VIEWPORTS_MAX). Returns how many; none is a draw with nothing to draw into. */
unsigned amdgpu_viewports(const amdgpu_viewport_regs_t* regs, amdgpu_viewport_t* out);

/* Viewports of the game's size for targets that are @scale_num / @scale_den of it */
void amdgpu_viewports_scale(amdgpu_viewport_t* viewports, unsigned count, uint32_t scale_num,
                            uint32_t scale_den);

/* A rectangle of a target's, up to @right and @bottom */
typedef struct amdgpu_area {
    int32_t left;
    int32_t top;
    int32_t right;
    int32_t bottom;
} amdgpu_area_t;

#define AMDGPU_CLEAR_NOTHING 0
#define AMDGPU_CLEAR_PART 1
#define AMDGPU_CLEAR_WHOLE 2

/* What a draw that clears depth or stencil (DB_RENDER_CONTROL) clears of a target of @width by
 * @height: what it covers, as other draws do. A game has several shadow maps in one target, say,
 * and clears them one at a time. That is taken for what the @count viewports and their scissors let
 * through, those the draw can draw into: *@area, set for AMDGPU_CLEAR_PART. A target is as good as
 * whole up to where the console rounds its size up. */
int amdgpu_clear_area(const amdgpu_viewport_t* viewports, unsigned count, uint32_t width,
                      uint32_t height, amdgpu_area_t* area);

/* The same of a draw's @count viewports, of which a shader that says no viewport has the first */
int amdgpu_cleared_area(const uint32_t* regs, const amdgpu_viewport_t* viewports, unsigned count,
                        uint32_t width, uint32_t height, amdgpu_area_t* area);

/* The area of a target that is @scale_num / @scale_den of the game's size, rounded outward */
void amdgpu_area_scale(amdgpu_area_t* area, uint32_t scale_num, uint32_t scale_den);

#ifdef __cplusplus
}
#endif

#endif
