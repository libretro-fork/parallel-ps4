/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "video_core/amdgpu/vertex_ranges.h"

void vertex_ranges_make(vertex_ranges_t* out, const uint64_t* addresses, const uint32_t* sizes,
                        uint32_t count) {
    uint8_t order[VERTEX_RANGES_MAX];
    uint32_t used = 0;
    uint32_t i;
    out->range_count = 0;
    /* By where they begin; a vertex shader has a few */
    for (i = 0; i < count; i++) {
        uint32_t at = used;
        out->range_of[i] = VERTEX_RANGES_NONE;
        if (addresses[i] == 0 || sizes[i] == 0) {
            continue;
        }
        while (at > 0 && addresses[i] < addresses[order[at - 1u]]) {
            order[at] = order[at - 1u];
            at--;
        }
        order[at] = (uint8_t)i;
        used++;
    }
    for (i = 0; i < used; i++) {
        const uint32_t attribute = order[i];
        const uint64_t begin = addresses[attribute];
        const uint64_t end = begin + sizes[attribute];
        if (out->range_count == 0 || out->ranges[out->range_count - 1u].end < begin) {
            out->ranges[out->range_count].begin = begin;
            out->ranges[out->range_count].end = end;
            out->range_count++;
        } else if (out->ranges[out->range_count - 1u].end < end) {
            out->ranges[out->range_count - 1u].end = end;
        }
        out->range_of[attribute] = (uint8_t)(out->range_count - 1u);
    }
}
