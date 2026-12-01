/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Where the draw pipe's first thread (docs/draw_pipe.md) puts the small read-only buffers a
 * draw binds, copied from the game's memory as it picks the draw, so that the second thread
 * binds them as they are instead of finding them in the buffer cache: the room of a buffer
 * the GPU reads, used in turn.
 *
 * Bytes are counted from the start (positions); a position is at its count modulo the
 * room. The first thread takes room (const_ring_alloc), and says up to where a draw used it
 * (const_ring_head); the second thread notes that the work of a GPU tick read up to there
 * (const_ring_used), and gives the room back once the GPU is done with that tick
 * (const_ring_retire). No wait: with no room free, const_ring_alloc says so and the buffer
 * is bound as before. Lock-free; all the memory is taken when it is made. */

#ifndef SHADPS4_BUFFER_CACHE_CONST_RING_H
#define SHADPS4_BUFFER_CACHE_CONST_RING_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct const_ring const_ring_t;

/* The ticks the second thread keeps track of at once; more are folded into the last */
#define CONST_RING_TICKS 1024u

/* Room of @capacity bytes (a power of two). NULL on failure. */
const_ring_t* const_ring_new(size_t capacity);
void const_ring_free(const_ring_t* r);

/* First thread. Room for @size bytes aligned to @align (a power of two no larger than the
 * room), at *@offset in the room: 1, or 0 when none is free. */
int const_ring_alloc(const_ring_t* r, size_t size, size_t align, size_t* offset);
/* The position up to which room was taken */
size_t const_ring_head(const const_ring_t* r);

/* Second thread. The work of GPU tick @tick reads the room up to position @end. */
void const_ring_used(const_ring_t* r, uint64_t tick, size_t end);
/* Gives back the room of the ticks @is_free(@ctx, tick) says the GPU is done with, oldest
 * first */
void const_ring_retire(const_ring_t* r, int (*is_free)(void* ctx, uint64_t tick), void* ctx);

#ifdef __cplusplus
}
#endif

#endif
