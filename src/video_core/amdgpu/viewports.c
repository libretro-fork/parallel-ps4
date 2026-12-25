/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <string.h>

#include "video_core/amdgpu/viewports.h"

static int16_t viewports_max16(int16_t a, int16_t b) {
    return a > b ? a : b;
}

static int16_t viewports_min16(int16_t a, int16_t b) {
    return a < b ? a : b;
}

/* A scissor edge below nought is at nought */
static uint16_t viewports_clamp(int16_t value) {
    return (uint16_t)(value > 0 ? value : 0);
}

void amdgpu_viewports_scale(amdgpu_viewport_t* viewports, unsigned count, uint32_t scale_num,
                            uint32_t scale_den) {
    const float scale = (float)scale_num / (float)scale_den;
    const int64_t num = scale_num;
    const int64_t den = scale_den;
    unsigned i;
    if (scale_num == scale_den) {
        return;
    }
    for (i = 0; i < count; i++) {
        amdgpu_viewport_t* const viewport = &viewports[i];
        /* The pixels the game's rectangle covers, rounded outward */
        const int64_t x0 = (int64_t)viewport->scissor_x * num / den;
        const int64_t y0 = (int64_t)viewport->scissor_y * num / den;
        const int64_t x1 = ((int64_t)viewport->scissor_x + viewport->scissor_width) * num / den + 1;
        const int64_t y1 =
            ((int64_t)viewport->scissor_y + viewport->scissor_height) * num / den + 1;
        viewport->x *= scale;
        viewport->y *= scale;
        viewport->width *= scale;
        viewport->height *= scale;
        viewport->scissor_x = (int32_t)x0;
        viewport->scissor_y = (int32_t)y0;
        viewport->scissor_width = (uint32_t)(x1 - x0 > 0 ? x1 - x0 : 0);
        viewport->scissor_height = (uint32_t)(y1 - y0 > 0 ? y1 - y0 : 0);
    }
}

unsigned amdgpu_viewports(const amdgpu_viewport_regs_t* regs, amdgpu_viewport_t* out) {
    /* The innermost of the screen's scissor, the window's and the generic one, the last two
     * moved by the window offset (the sums kept to 16 bits, as the registers are) */
    const int16_t left = viewports_max16(
        regs->screen_scissor[0],
        viewports_max16((int16_t)(regs->window_scissor[0] + regs->window_offset_x),
                        (int16_t)(regs->generic_scissor[0] + regs->window_offset_x)));
    const int16_t top = viewports_max16(
        regs->screen_scissor[1],
        viewports_max16((int16_t)(regs->window_scissor[1] + regs->window_offset_y),
                        (int16_t)(regs->generic_scissor[1] + regs->window_offset_y)));
    const int16_t right = viewports_min16(
        regs->screen_scissor[2],
        viewports_min16((int16_t)(regs->window_scissor[2] + regs->window_offset_x),
                        (int16_t)(regs->generic_scissor[2] + regs->window_offset_x)));
    const int16_t bottom = viewports_min16(
        regs->screen_scissor[3],
        viewports_min16((int16_t)(regs->window_scissor[3] + regs->window_offset_y),
                        (int16_t)(regs->generic_scissor[3] + regs->window_offset_y)));
    unsigned count = 0;
    unsigned i;
    for (i = 0; i < AMDGPU_VIEWPORTS_MAX; i++) {
        const float* const vp = regs->viewports + i * AMDGPU_VIEWPORT_FLOATS;
        amdgpu_viewport_t* viewport;
        float zoffset;
        float zscale;
        int16_t vp_left = left;
        int16_t vp_top = top;
        int16_t vp_right = right;
        int16_t vp_bottom = bottom;
        if (vp[0] == 0) {
            continue;
        }
        viewport = &out[count++];
        zoffset = (regs->viewport_control & AMDGPU_VIEWPORT_ZOFFSET) ? vp[5] : 0.f;
        zscale = (regs->viewport_control & AMDGPU_VIEWPORT_ZSCALE) ? vp[4] : 1.f;
        /* With a clip space of -w to w the z offset is the middle of the range; with nought
         * to w, its near end (as radv's viewport arithmetic, turned round) */
        if (regs->clip_minus_w_to_w) {
            viewport->min_depth = zoffset - zscale;
            viewport->max_depth = zoffset + zscale;
        } else {
            viewport->min_depth = zoffset;
            viewport->max_depth = zoffset + zscale;
        }
        if (!regs->depth_range_unrestricted) {
            if (viewport->min_depth < 0.f) {
                viewport->min_depth = 0.f;
            }
            if (viewport->max_depth > 1.f) {
                viewport->max_depth = 1.f;
            }
        }
        if (regs->clip_disabled) {
            /* The shader is patched to turn its screen-space position into clip space over
             * the whole hardware window, 0 to 16383 each way: the viewport is that window */
            viewport->x = 0.f;
            viewport->y = 0.f;
            viewport->width =
                (float)(regs->max_viewport_width < 16384u ? regs->max_viewport_width : 16384u);
            viewport->height =
                (float)(regs->max_viewport_height < 16384u ? regs->max_viewport_height : 16384u);
        } else {
            const float xoffset = (regs->viewport_control & AMDGPU_VIEWPORT_XOFFSET) ? vp[1] : 0.f;
            const float xscale = (regs->viewport_control & AMDGPU_VIEWPORT_XSCALE) ? vp[0] : 1.f;
            const float yoffset = (regs->viewport_control & AMDGPU_VIEWPORT_YOFFSET) ? vp[3] : 0.f;
            const float yscale = (regs->viewport_control & AMDGPU_VIEWPORT_YSCALE) ? vp[2] : 1.f;
            viewport->x = xoffset - xscale;
            viewport->y = yoffset - yscale;
            viewport->width = xscale * 2.0f;
            viewport->height = yscale * 2.0f;
        }
        if (regs->viewport_scissors_on) {
            uint16_t scissor[AMDGPU_VIEWPORT_SCISSOR_WORDS];
            uint16_t own_right;
            uint16_t own_bottom;
            uint16_t clamped_right;
            uint16_t clamped_bottom;
            memcpy(scissor, (const unsigned char*)regs->viewport_scissors + i * sizeof(scissor),
                   sizeof(scissor));
            own_right = scissor[2] & 0x7fffu;
            own_bottom = scissor[3] & 0x7fffu;
            clamped_right = viewports_clamp(vp_right);
            clamped_bottom = viewports_clamp(vp_bottom);
            vp_left = viewports_max16(vp_left, (int16_t)(scissor[0] & 0x7fffu));
            vp_top = viewports_max16(vp_top, (int16_t)(scissor[1] & 0x7fffu));
            vp_right = (int16_t)(clamped_right < own_right ? clamped_right : own_right);
            vp_bottom = (int16_t)(clamped_bottom < own_bottom ? clamped_bottom : own_bottom);
        }
        viewport->scissor_x = vp_left;
        viewport->scissor_y = vp_top;
        viewport->scissor_width = (uint32_t)(viewports_clamp(vp_right) - viewports_clamp(vp_left));
        viewport->scissor_height = (uint32_t)(viewports_clamp(vp_bottom) - viewports_clamp(vp_top));
    }
    amdgpu_viewports_scale(out, count, regs->scale_num, regs->scale_den);
    return count;
}
