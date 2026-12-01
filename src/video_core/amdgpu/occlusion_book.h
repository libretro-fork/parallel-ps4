/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The game's occlusion queries, kept for the host's: a game writes the depth block's pixel
 * counters (ZPASS_DONE) at the start of a query and again at its end, 8 bytes on (Gnm's
 * OcclusionQueryResults: each counter pair a start and an end), and takes the difference as
 * the pixels its draws in between let through. Here a query is a window, from a counter
 * dump to the one 8 bytes on; each draw while a window is open is counted in a host query
 * slot of its own, and a window's pixels are the sum of its slots.
 *
 * Slots are used in turn from a ring of OCC_BOOK capacity, numbered by a count that wraps;
 * they are given back (occ_book_set_freed) once read, up to where no window still needs
 * them. With no slot free, the windows open while a draw goes uncounted say so (overflow):
 * their pixels are not known. One thread keeps the windows (the one recording); another
 * gives the slots back. A fixed table, no allocation. */

#ifndef SHADPS4_AMDGPU_OCCLUSION_BOOK_H
#define SHADPS4_AMDGPU_OCCLUSION_BOOK_H

#include <stdint.h>

#include <retro_atomic.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Windows open at once at most (a game nests few, if any) */
#define OCC_BOOK_WINDOWS 16u

typedef struct occ_book {
    uint32_t capacity; /* slots, a power of two */
    uint32_t head;     /* the next slot's count */
    retro_atomic_int_t freed; /* the slots before this count given back */
    uint64_t begin_addr[OCC_BOOK_WINDOWS];
    uint32_t first[OCC_BOOK_WINDOWS];
    uint8_t overflow[OCC_BOOK_WINDOWS];
    uint32_t num_open;
} occ_book_t;

/* None open, all @capacity slots (a power of two) free */
void occ_book_init(occ_book_t* b, uint32_t capacity);

/* Whether a window is open: the draws now are counted */
int occ_book_open(const occ_book_t* b);

/* A draw while a window is open: 1 and its slot's index in the ring in *@slot, or 0 (none
 * open, or no slot free: then the open windows overflow) */
int occ_book_draw(occ_book_t* b, uint32_t* slot);

/* A draw while a window is open that is left out (its pipeline not made yet, its resources
 * not bound): the open windows overflow, as their pixels are not known; a window that read
 * no pixels for a draw left out would say what the draw would have covered is hidden */
void occ_book_missed(occ_book_t* b);

/* Diagnostics (the core option): with @on, every query reads as visible (its pixels not
 * known). Any thread. */
void occ_book_set_all_visible(int on);
int occ_book_all_visible(void);

/* The game dumped its counters at @addr. 1: a window begins there. 0: the window begun 8
 * bytes before ends: its slots' counts [*@first, *@end), the count *@bound before which no
 * window needs the slots once these are read, and whether it overflowed (*@overflow). */
int occ_book_dump(occ_book_t* b, uint64_t addr, uint32_t* first, uint32_t* end, uint32_t* bound,
                  int* overflow);

/* The other thread: the slots before @count are read and free again */
uint32_t occ_book_freed(const occ_book_t* b);
void occ_book_set_freed(occ_book_t* b, uint32_t count);

#ifdef __cplusplus
}
#endif

#endif
