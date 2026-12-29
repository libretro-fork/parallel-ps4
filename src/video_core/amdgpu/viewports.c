/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <string.h>

#include "video_core/amdgpu/liverpool_values.h"
#include "video_core/amdgpu/registers.h"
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
            if (viewport->min_depth > 1.f) {
                viewport->min_depth = 1.f;
            }
            if (viewport->max_depth < 0.f) {
                viewport->max_depth = 0.f;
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
        viewport->x += (float)regs->vertex_offset_x;
        viewport->y += (float)regs->vertex_offset_y;
        if (regs->viewport_scissors_on) {
            uint16_t scissor[AMDGPU_VIEWPORT_SCISSOR_WORDS];
            const unsigned char* const words =
                (const unsigned char*)regs->viewport_scissors + i * sizeof(scissor);
            int own[4];
            unsigned k;
            uint16_t own_right;
            uint16_t own_bottom;
            uint16_t clamped_right;
            uint16_t clamped_bottom;
            memcpy(scissor, words, sizeof(scissor));
            for (k = 0; k < 4u; k++) {
                own[k] = scissor[k] & 0x7fff;
                if (!(scissor[1] & 0x8000u)) {
                    own[k] += (k & 1u) ? regs->own_offset_y : regs->own_offset_x;
                }
                own[k] = own[k] < 0 ? 0 : (own[k] > 0x7fff ? 0x7fff : own[k]);
            }
            own_right = (uint16_t)own[2];
            own_bottom = (uint16_t)own[3];
            clamped_right = viewports_clamp(vp_right);
            clamped_bottom = viewports_clamp(vp_bottom);
            vp_left = viewports_max16(vp_left, (int16_t)own[0]);
            vp_top = viewports_max16(vp_top, (int16_t)own[1]);
            vp_right = (int16_t)(clamped_right < own_right ? clamped_right : own_right);
            vp_bottom = (int16_t)(clamped_bottom < own_bottom ? clamped_bottom : own_bottom);
        }
        /* (one that ends before it begins lets nothing through) */
        viewport->scissor_x = viewports_clamp(vp_left);
        viewport->scissor_y = viewports_clamp(vp_top);
        viewport->scissor_width =
            vp_right > viewport->scissor_x ? (uint32_t)(vp_right - viewport->scissor_x) : 0u;
        viewport->scissor_height =
            vp_bottom > viewport->scissor_y ? (uint32_t)(vp_bottom - viewport->scissor_y) : 0u;
    }
    amdgpu_viewports_scale(out, count, regs->scale_num, regs->scale_den);
    return count;
}

/* The pixels from one edge of a viewport to the other, with any part of one */
static void clear_edges(float from, float size, int32_t most, int32_t* first, int32_t* end) {
    const float low = size < 0.f ? from + size : from;
    const float high = size < 0.f ? from : from + size;
    /* (written so that what is not a number is all of it) */
    *first = low > 0.f ? (low < (float)most ? (int32_t)low : most) : 0;
    *end = high < (float)most ? (high > 0.f ? (int32_t)high : 0) : most;
    if (*end < most && (float)*end < high) {
        ++*end;
    }
}

int amdgpu_clear_area(const amdgpu_viewport_t* viewports, unsigned count, uint32_t width,
                      uint32_t height, amdgpu_area_t* area) {
    const int32_t most_x = (int32_t)width;
    const int32_t most_y = (int32_t)height;
    int has_any = 0;
    unsigned i;
    memset(area, 0, sizeof(*area));
    if (count == 0) {
        /* Nothing says where */
        area->right = most_x;
        area->bottom = most_y;
        return AMDGPU_CLEAR_WHOLE;
    }
    for (i = 0; i < count; i++) {
        const amdgpu_viewport_t* const viewport = &viewports[i];
        const int64_t scissor_right = (int64_t)viewport->scissor_x + viewport->scissor_width;
        const int64_t scissor_bottom = (int64_t)viewport->scissor_y + viewport->scissor_height;
        amdgpu_area_t one;
        clear_edges(viewport->x, viewport->width, most_x, &one.left, &one.right);
        clear_edges(viewport->y, viewport->height, most_y, &one.top, &one.bottom);
        one.left = one.left > viewport->scissor_x ? one.left : viewport->scissor_x;
        one.top = one.top > viewport->scissor_y ? one.top : viewport->scissor_y;
        one.right = one.right < scissor_right ? one.right : (int32_t)scissor_right;
        one.bottom = one.bottom < scissor_bottom ? one.bottom : (int32_t)scissor_bottom;
        if (one.left >= one.right || one.top >= one.bottom) {
            continue;
        }
        if (!has_any) {
            *area = one;
        } else {
            area->left = one.left < area->left ? one.left : area->left;
            area->top = one.top < area->top ? one.top : area->top;
            area->right = one.right > area->right ? one.right : area->right;
            area->bottom = one.bottom > area->bottom ? one.bottom : area->bottom;
        }
        has_any = 1;
    }
    if (!has_any) {
        return AMDGPU_CLEAR_NOTHING;
    }
    /* Tiles are of 8 by 8, and up to 64 of them are kept together */
    return area->left == 0 && area->top == 0 && area->right + 64 > most_x &&
                   area->bottom + 64 > most_y
               ? AMDGPU_CLEAR_WHOLE
               : AMDGPU_CLEAR_PART;
}

void amdgpu_area_scale(amdgpu_area_t* area, uint32_t scale_num, uint32_t scale_den) {
    const int64_t num = scale_num;
    const int64_t den = scale_den;
    area->left = (int32_t)(area->left * num / den);
    area->top = (int32_t)(area->top * num / den);
    area->right = (int32_t)((area->right * num + den - 1) / den);
    area->bottom = (int32_t)((area->bottom * num + den - 1) / den);
}

/* An edge has 15 bits there, and its sixteenth is another setting's */
static void viewports_scissor(const uint32_t words[2], int16_t scissor[4]) {
    unsigned i;
    for (i = 0; i < 4; i++) {
        scissor[i] = (int16_t)(words[i / 2] >> (i % 2 * 16) & 0x7FFFu);
    }
}

void amdgpu_viewports_of(const uint32_t* regs, amdgpu_viewport_regs_t* out) {
    const uint32_t offset = regs[AMDGPU_REG_WINDOW_OFFSET];
    const uint32_t clipper = regs[AMDGPU_REG_CLIPPER_CONTROL];
    memset(out, 0, sizeof(*out));
    memcpy(out->screen_scissor, &regs[AMDGPU_REG_SCREEN_SCISSOR], sizeof(out->screen_scissor));
    viewports_scissor(&regs[AMDGPU_REG_WINDOW_SCISSOR], out->window_scissor);
    viewports_scissor(&regs[AMDGPU_REG_GENERIC_SCISSOR], out->generic_scissor);
    out->own_offset_x = (int16_t)(uint16_t)offset;
    out->own_offset_y = (int16_t)(uint16_t)(offset >> 16);
    if (!(regs[AMDGPU_REG_WINDOW_SCISSOR] >> 31)) {
        out->window_offset_x = out->own_offset_x;
        out->window_offset_y = out->own_offset_y;
    }
    if (regs[AMDGPU_REG_POLYGON_CONTROL] >> 16 & 1u) {
        out->vertex_offset_x = out->own_offset_x;
        out->vertex_offset_y = out->own_offset_y;
    }
    out->viewport_control = (uint8_t)(regs[AMDGPU_REG_VIEWPORT_CONTROL] & 63u);
    out->viewport_scissors_on = (uint8_t)(regs[AMDGPU_REG_MODE_CONTROL] >> 1 & 1u);
    out->clip_disabled = (clipper >> 16 & 1u) != 0 ||
                         regs[AMDGPU_REG_PRIMITIVE_TYPE] == (uint32_t)LIVERPOOL_PRIMITIVE_RECT_LIST;
    out->clip_minus_w_to_w = !(clipper >> 19 & 1u);
    out->scale_num = 1;
    out->scale_den = 1;
    out->viewports = (const float*)(const void*)&regs[AMDGPU_REG_VIEWPORTS];
    out->viewport_scissors = &regs[AMDGPU_REG_VIEWPORT_SCISSORS];
}

int amdgpu_cleared_area(const uint32_t* regs, const amdgpu_viewport_t* viewports, unsigned count,
                        uint32_t width, uint32_t height, amdgpu_area_t* area) {
    /* The registers of those not in use hold what they last held */
    const int says_viewport = (regs[AMDGPU_REG_VS_OUTPUT_CONTROL] >> 19 & 1u) != 0;
    return amdgpu_clear_area(viewports, says_viewport || count == 0 ? count : 1u, width, height,
                             area);
}

void amdgpu_viewport_to_window(const uint32_t* regs, float to_window[4]) {
    const uint32_t control = regs[AMDGPU_REG_VIEWPORT_CONTROL];
    /* The first viewport: its x scale, x offset, y scale, y offset */
    float first[4];
    memcpy(first, &regs[AMDGPU_REG_VIEWPORTS], sizeof(first));
    to_window[0] = (control & AMDGPU_VIEWPORT_XOFFSET) ? first[1] : 0.f;
    to_window[1] = (control & AMDGPU_VIEWPORT_YOFFSET) ? first[3] : 0.f;
    to_window[2] = (control & AMDGPU_VIEWPORT_XSCALE) ? first[0] : 1.f;
    to_window[3] = (control & AMDGPU_VIEWPORT_YSCALE) ? first[2] : 1.f;
}
