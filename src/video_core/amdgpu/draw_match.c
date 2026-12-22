/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "video_core/amdgpu/draw_match.h"

#include <stdlib.h>
#include <string.h>

#define DRAW_MATCH_NONE 0xffffffffu

static uint64_t draw_match_mix(uint64_t hash, uint64_t value) {
    hash ^= value + 0x9e3779b97f4a7c15ull + (hash << 6) + (hash >> 2);
    hash *= 0xff51afd7ed558ccdull;
    return hash ^ (hash >> 33);
}

uint64_t draw_match_signature(uint64_t vertex_shader, uint64_t pixel_shader, uint64_t vertex_buffer,
                              uint32_t vertex_count, uint32_t instance_count) {
    uint64_t hash = draw_match_mix(0x243f6a8885a308d3ull, vertex_shader);
    hash = draw_match_mix(hash, pixel_shader);
    hash = draw_match_mix(hash, vertex_buffer);
    return draw_match_mix(hash, ((uint64_t)instance_count << 32) | vertex_count);
}

int draw_match_create(draw_match_t* match, uint32_t max_draws, uint32_t max_positions) {
    uint32_t slots = 64;
    size_t draws_size;
    size_t slots_size;
    uint8_t* memory;
    memset(match, 0, sizeof(*match));
    if (max_draws == 0 || max_draws > 0x1000000u || max_positions == 0 ||
        max_positions > 0x7fffffffu) {
        return 0;
    }
    /* At most half full, so that a signature's place is found in a step or two */
    while (slots < max_draws * 2u) {
        slots *= 2u;
    }
    draws_size = (size_t)max_draws * sizeof(draw_match_entry_t);
    slots_size = (size_t)slots * sizeof(draw_match_slot_t);
    memory = (uint8_t*)calloc(1, 2u * (draws_size + slots_size));
    if (!memory) {
        return 0;
    }
    match->memory = memory;
    match->draws[0] = (draw_match_entry_t*)memory;
    match->draws[1] = (draw_match_entry_t*)(memory + draws_size);
    match->slots[0] = (draw_match_slot_t*)(memory + 2u * draws_size);
    match->slots[1] = (draw_match_slot_t*)(memory + 2u * draws_size + slots_size);
    match->max_draws = max_draws;
    match->max_positions = max_positions;
    match->slot_mask = slots - 1u;
    /* Zeroed places are of frame nought, which no frame is */
    match->stamp = 1;
    match->stamps[0] = 1;
    return 1;
}

void draw_match_destroy(draw_match_t* match) {
    free(match->memory);
    memset(match, 0, sizeof(*match));
}

void draw_match_frame(draw_match_t* match) {
    const uint32_t before = match->now;
    match->has_before = 1;
    match->now = before ^ 1u;
    match->stamp++;
    if (match->stamp == 0) {
        /* Round after four thousand million frames: every place is emptied, once */
        memset(match->slots[0], 0, ((size_t)match->slot_mask + 1u) * sizeof(draw_match_slot_t));
        memset(match->slots[1], 0, ((size_t)match->slot_mask + 1u) * sizeof(draw_match_slot_t));
        match->draw_count[before] = 0;
        match->has_before = 0;
        match->stamp = 1;
    }
    match->stamps[match->now] = match->stamp;
    match->draw_count[match->now] = 0;
    match->used = 0;
    match->matched = 0;
}

void draw_match_reset(draw_match_t* match) {
    /* This frame's draws so far stay, for the next frame; the frame before's are gone */
    match->has_before = 0;
}

/* @signature's place among a frame's (@stamp), or where it would go */
static draw_match_slot_t* draw_match_slot(draw_match_slot_t* slots, uint32_t mask, uint32_t stamp,
                                          uint64_t signature) {
    uint32_t i = (uint32_t)(signature >> 32) & mask;
    while (slots[i].stamp == stamp && slots[i].signature != signature) {
        i = (i + 1u) & mask;
    }
    return &slots[i];
}

int draw_match_draw(draw_match_t* match, uint64_t signature, uint32_t count, draw_match_run_t* now,
                    draw_match_run_t* before) {
    const uint32_t frame = match->now;
    const uint32_t other = frame ^ 1u;
    draw_match_entry_t* entry;
    draw_match_slot_t* slot;
    uint32_t index;
    now->first = 0;
    now->count = 0;
    before->first = 0;
    before->count = 0;
    if (count == 0 || match->draw_count[frame] == match->max_draws ||
        count > match->max_positions - match->used) {
        return 0;
    }
    index = match->draw_count[frame]++;
    entry = &match->draws[frame][index];
    entry->signature = signature;
    entry->first = match->used;
    entry->count = count;
    entry->next = DRAW_MATCH_NONE;
    match->used += count;
    slot = draw_match_slot(match->slots[frame], match->slot_mask, match->stamp, signature);
    if (slot->stamp != match->stamp) {
        slot->stamp = match->stamp;
        slot->signature = signature;
        slot->head = index;
        slot->cursor_stamp = 0;
    } else {
        match->draws[frame][slot->tail].next = index;
    }
    slot->tail = index;
    now->first = frame * match->max_positions + entry->first;
    now->count = count;

    if (match->has_before) {
        const uint32_t stamp_before = match->stamps[other];
        draw_match_slot_t* const was =
            draw_match_slot(match->slots[other], match->slot_mask, stamp_before, signature);
        if (was->stamp == stamp_before) {
            /* Its draws of the frame before, in the order they were made: this is the
             * next of them */
            if (was->cursor_stamp != match->stamp) {
                was->cursor_stamp = match->stamp;
                was->cursor = was->head;
            }
            if (was->cursor != DRAW_MATCH_NONE) {
                const draw_match_entry_t* const then = &match->draws[other][was->cursor];
                was->cursor = then->next;
                if (then->count == count) {
                    before->first = other * match->max_positions + then->first;
                    before->count = count;
                    match->matched++;
                }
            }
        }
    }
    return 1;
}
