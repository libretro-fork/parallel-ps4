/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Which draw of the frame before a draw of this frame is, for motion vectors (the
 * frontend's temporal upscaler, docs/temporal_upscaler.md).
 *
 * A game sends no camera and nothing that says one frame's draw is the next frame's: a draw
 * is matched with the draw of the frame before that had the same signature (its shaders,
 * its vertex buffer, its counts) and the same ordinal among the draws of that signature,
 * counted from the start of the frame. Each draw is given a run of places in a buffer of
 * positions, where a variant of its vertex shader stores where each vertex landed; a
 * matched draw is also told the run the draw before stored its in, which the same shader
 * reads back. The buffer is two frames' worth: this frame's half and the last frame's.
 *
 * Made once at its full size; nothing is allocated as draws are made. One thread's (the
 * one that picks a draw's pipeline). */

#ifndef SHADPS4_VIDEO_CORE_AMDGPU_DRAW_MATCH_H
#define SHADPS4_VIDEO_CORE_AMDGPU_DRAW_MATCH_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct draw_match_entry {
    uint64_t signature;
    uint32_t first; /* in its frame's half */
    uint32_t count;
    uint32_t next; /* the next draw of the same signature in its frame */
    uint32_t reserved;
} draw_match_entry_t;

typedef struct draw_match_slot {
    uint64_t signature;
    uint32_t stamp;        /* the frame it is of: an older one is empty */
    uint32_t head;         /* its first draw */
    uint32_t tail;         /* its last */
    uint32_t cursor;       /* the next of its draws to be matched */
    uint32_t cursor_stamp; /* the frame the cursor is of */
    uint32_t reserved;
} draw_match_slot_t;

typedef struct draw_match {
    draw_match_entry_t* draws[2];
    draw_match_slot_t* slots[2];
    uint32_t draw_count[2];
    uint32_t stamps[2];
    uint32_t max_draws;
    uint32_t max_positions; /* a frame's half of the buffer */
    uint32_t slot_mask;
    uint32_t now;        /* which of the two is this frame's */
    uint32_t stamp;      /* this frame's */
    uint32_t used;       /* positions given out this frame */
    uint32_t matched;    /* draws matched this frame */
    uint32_t has_before; /* the other holds the frame before */
    void* memory;
} draw_match_t;

/* A run of positions in the buffer, counted from its start */
typedef struct draw_match_run {
    uint32_t first;
    uint32_t count;
} draw_match_run_t;

/* Room for @max_draws draws and @max_positions positions a frame; the buffer of positions
 * the renderer makes holds twice @max_positions. Returns 0 if there is no memory. */
int draw_match_create(draw_match_t* match, uint32_t max_draws, uint32_t max_positions);
void draw_match_destroy(draw_match_t* match);

/* A draw's signature: what tells it from the frame's other draws and stays as it is from
 * frame to frame */
uint64_t draw_match_signature(uint64_t vertex_shader, uint64_t pixel_shader, uint64_t vertex_buffer,
                              uint32_t vertex_count, uint32_t instance_count);

/* A frame begins: the draws given since the last call are the frame before's */
void draw_match_frame(draw_match_t* match);

/* The frames from here on do not follow the ones before: nothing is matched until a whole
 * frame has been given */
void draw_match_reset(draw_match_t* match);

/* A draw that stores @count positions. *@now is where; *@before where the draw it is
 * matched with stored its own, the same number, or a run of none when it is matched with
 * nothing (no such draw the frame before, or one of another size). Returns 0, with both
 * runs of none, when the frame has no room left for it: the draw stores nothing and stands
 * still. */
int draw_match_draw(draw_match_t* match, uint64_t signature, uint32_t count, draw_match_run_t* now,
                    draw_match_run_t* before);

#ifdef __cplusplus
}
#endif

#endif
