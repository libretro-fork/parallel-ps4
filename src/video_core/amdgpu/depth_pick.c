/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "video_core/amdgpu/depth_pick.h"

#include <string.h>

void depth_pick_init(depth_pick_t* pick) {
    memset(pick, 0, sizeof(*pick));
}

void depth_pick_draw(depth_pick_t* pick, uint64_t address, uint32_t width, uint32_t height) {
    depth_pick_target_t* target;
    uint32_t i;
    if (address == 0) {
        return;
    }
    if (pick->last_target < pick->target_count) {
        target = &pick->targets[pick->last_target];
        if (target->address == address && target->width == width && target->height == height) {
            target->draw_count++;
            return;
        }
    }
    for (i = 0; i < pick->target_count; i++) {
        target = &pick->targets[i];
        if (target->address == address && target->width == width && target->height == height) {
            target->draw_count++;
            pick->last_target = i;
            return;
        }
    }
    if (pick->target_count < DEPTH_PICK_TARGETS) {
        i = pick->target_count++;
    } else {
        /* More targets in a frame than are kept: the one with the fewest draws so far
         * makes room, which the picture's is not */
        uint32_t fewest = 0;
        for (i = 1; i < DEPTH_PICK_TARGETS; i++) {
            if (pick->targets[i].draw_count < pick->targets[fewest].draw_count) {
                fewest = i;
            }
        }
        i = fewest;
    }
    target = &pick->targets[i];
    target->address = address;
    target->width = width;
    target->height = height;
    target->draw_count = 1;
    target->reserved = 0;
    pick->last_target = i;
}

uint64_t depth_pick_frame(depth_pick_t* pick, uint32_t width, uint32_t height, int* changed) {
    const uint64_t before = pick->chosen;
    uint64_t best = 0;
    uint32_t best_draws = 0;
    uint32_t i;
    for (i = 0; i < pick->target_count; i++) {
        const depth_pick_target_t* const target = &pick->targets[i];
        if (target->width != width || target->height != height) {
            continue;
        }
        /* Of two with as many draws, the one already chosen */
        if (target->draw_count > best_draws ||
            (target->draw_count == best_draws && target->address == pick->chosen)) {
            best = target->address;
            best_draws = target->draw_count;
        }
    }
    if (best == pick->chosen) {
        pick->has_candidate = 0;
    } else if (pick->chosen == 0 || (pick->has_candidate && best == pick->candidate)) {
        /* The first there is, or the best for the second frame running (none of the
         * picture's size, for the second frame running, is none) */
        pick->chosen = best;
        pick->has_candidate = 0;
    } else {
        /* Another for one frame so far: the chosen stands */
        pick->candidate = best;
        pick->has_candidate = 1;
    }
    pick->target_count = 0;
    pick->last_target = 0;
    if (changed) {
        *changed = pick->chosen != before;
    }
    return pick->chosen;
}
