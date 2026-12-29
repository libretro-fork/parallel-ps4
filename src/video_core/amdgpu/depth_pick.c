/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "video_core/amdgpu/depth_pick.h"

#include <string.h>

void depth_pick_init(depth_pick_t* pick) {
    memset(pick, 0, sizeof(*pick));
}

static void depth_pick_count(depth_pick_target_t* target, uint32_t order) {
    target->draw_count++;
    target->less_count += order == DEPTH_PICK_ORDER_LESS;
    target->greater_count += order == DEPTH_PICK_ORDER_GREATER;
}

void depth_pick_draw(depth_pick_t* pick, uint64_t address, uint32_t width, uint32_t height,
                     uint32_t order) {
    depth_pick_target_t* target;
    uint32_t i;
    if (address == 0) {
        return;
    }
    if (pick->last_target < pick->target_count) {
        target = &pick->targets[pick->last_target];
        if (target->address == address && target->width == width && target->height == height) {
            depth_pick_count(target, order);
            return;
        }
    }
    for (i = 0; i < pick->target_count; i++) {
        target = &pick->targets[i];
        if (target->address == address && target->width == width && target->height == height) {
            depth_pick_count(target, order);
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
    target->draw_count = 0;
    target->less_count = 0;
    target->greater_count = 0;
    target->reserved = 0;
    depth_pick_count(target, order);
    pick->last_target = i;
}

uint64_t depth_pick_frame(depth_pick_t* pick, uint32_t width, uint32_t height, int* changed) {
    const uint64_t before = pick->chosen;
    const uint32_t inverted_before = pick->inverted;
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
    if (pick->chosen != before) {
        pick->inverted = 0;
    }
    for (i = 0; i < pick->target_count && pick->chosen != 0; i++) {
        const depth_pick_target_t* const target = &pick->targets[i];
        if (target->address == pick->chosen && target->width == width && target->height == height &&
            target->less_count != target->greater_count) {
            pick->inverted = target->greater_count > target->less_count;
        }
    }
    pick->target_count = 0;
    pick->last_target = 0;
    if (changed) {
        *changed = pick->chosen != before || pick->inverted != inverted_before;
    }
    return pick->chosen;
}

uint32_t depth_pick_order(uint32_t depth_control) {
    /* Bit 1 tests depth, bit 2 writes it; bits 4 to 6 are the comparison */
    if ((depth_control & 6u) != 6u) {
        return DEPTH_PICK_ORDER_NONE;
    }
    switch (depth_control >> 4 & 7u) {
    case 1: /* less */
    case 3: /* less or equal */
        return DEPTH_PICK_ORDER_LESS;
    case 4: /* greater */
    case 6: /* greater or equal */
        return DEPTH_PICK_ORDER_GREATER;
    default:
        return DEPTH_PICK_ORDER_NONE;
    }
}
