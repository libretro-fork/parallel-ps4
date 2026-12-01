/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The ring between the draw pipe's two threads (docs/draw_pipe.md): stage A, the GPU
 * thread, writes packets; stage B reads them, in the order written.
 *
 * A packet is a kind and a payload of 32-bit words, written in place: draw_ring_begin
 * hands stage A the room for the payload inside the ring itself, draw_ring_end publishes
 * it, and stage B reads it where it lies (draw_ring_next) and frees it (draw_ring_done).
 * Nothing is copied on the way. Each packet starts on 8 bytes, so a payload can hold
 * pointers and 64-bit words.
 *
 * Lock-free (retro_spsc and retro_eventcount, which parks a thread without a lock). The
 * one wait for stage A is the ring full: it parks until stage B frees room. Stage B parks
 * while the ring is empty. Neither wait has a bound in time; draw_ring_cancel releases
 * both for teardown. All the memory is taken at init. */

#ifndef SHADPS4_AMDGPU_DRAW_RING_H
#define SHADPS4_AMDGPU_DRAW_RING_H

#include <stddef.h>
#include <stdint.h>

#include <retro_common_api.h>

RETRO_BEGIN_DECLS

typedef struct draw_ring draw_ring_t;

/* The largest payload a packet may have, in words */
#define DRAW_RING_MAX_WORDS 16384u

/* A ring of at least @bytes (at least 16 * DRAW_RING_MAX_WORDS words). NULL on failure,
 * or where a thread cannot be parked without a lock. */
draw_ring_t* draw_ring_new(size_t bytes);
/* As draw_ring_new, its memory mapped once, as where it cannot be mapped twice (for the
 * test: packets that would run over the ring's end) */
draw_ring_t* draw_ring_new_plain(size_t bytes);
/* No thread may be inside another call on @r */
void draw_ring_free(draw_ring_t* r);

/* Stage A. Room for a payload of @words (at most DRAW_RING_MAX_WORDS), waiting for
 * stage B to free it if the ring is full; NULL once the ring is cancelled. Fill it, then
 * draw_ring_end with the packet's kind (any but 0). One packet at a time. */
uint32_t* draw_ring_begin(draw_ring_t* r, uint32_t words);
void draw_ring_end(draw_ring_t* r, uint32_t kind);

/* Stage B. The next packet's payload, its kind in *@kind and its length in *@words,
 * waiting for one if the ring is empty; NULL once the ring is cancelled and empty. Valid
 * until draw_ring_done, which frees its room. */
const uint32_t* draw_ring_next(draw_ring_t* r, uint32_t* kind, uint32_t* words);
void draw_ring_done(draw_ring_t* r);

/* Releases both threads; from here on draw_ring_begin returns NULL, and draw_ring_next
 * returns what is left, then NULL. Not reversible. */
void draw_ring_cancel(draw_ring_t* r);

/* Whether draw_ring_cancel was called (any thread) */
int draw_ring_cancelled(const draw_ring_t* r);

/* How many times stage A has found the ring full (stage A's own count) */
uint64_t draw_ring_full_waits(const draw_ring_t* r);

RETRO_END_DECLS

#endif
