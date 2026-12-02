/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef SHADPS4_MSPACE_HEAP_H
#define SHADPS4_MSPACE_HEAP_H

/* A heap inside one piece of memory its user hands over, which is what libSceLibcInternal's
 * sceLibcMspaceCreate makes of the memory a game's library maps for itself (libSceNpToolkit2
 * keeps everything it allocates in two of them). All of it lives in that memory: the heap's
 * own book at its start, then blocks, each with a 16-byte head before what the caller gets.
 * Nothing is taken from the host, at creation or later.
 *
 * Every block is a multiple of 16 bytes and what is handed out is aligned to 16 or to the
 * power of two asked for. Free blocks are kept in lists by size (one list per power of two,
 * with a map of the lists that hold any), so a request looks at the list of its own size and
 * then takes the first block of the next list that has one; a block given back joins the
 * free blocks beside it at once.
 *
 * No locking here: the caller holds off other threads (libc_internal_memory.c does it with
 * the game's own mutex, as the library does). Defined in mspace_heap.c. */

#include <stddef.h>

#include <retro_common_api.h>

#include "common/types.h"

RETRO_BEGIN_DECLS

typedef struct mspace_heap mspace_heap_t;

/* What the heap counts, in bytes: blocks in use with their heads */
typedef struct mspace_heap_stats {
    u64 capacity;
    u64 in_use;
    u64 max_in_use;
} mspace_heap_stats_t;

/* A heap over @capacity bytes at @base, or NULL when they cannot hold one. @name (which may
 * be NULL) is kept for reports, cut to 31 characters. */
mspace_heap_t* mspace_heap_create(void* base, size_t capacity, const char* name);

/* Whether @heap is one mspace_heap_create made and nobody ended since */
int mspace_heap_valid(const mspace_heap_t* heap);

/* Marks the heap ended: mspace_heap_valid says no from here on */
void mspace_heap_end(mspace_heap_t* heap);

/* A pointer's worth of room in the heap's book for its user (the lock that guards it) */
void** mspace_heap_user(mspace_heap_t* heap);

const char* mspace_heap_name(const mspace_heap_t* heap);

/* @size bytes aligned to @align (a power of two; under 16, 16), or NULL */
void* mspace_heap_alloc(mspace_heap_t* heap, size_t size, size_t align);

/* Gives @p back: 1, or 0 when it is not a block of this heap in use (nothing is done then).
 * NULL is 1. */
int mspace_heap_free(mspace_heap_t* heap, void* p);

/* @p grown or shrunk to @size bytes, in place when the block or the free one after it has
 * the room and @p is aligned to @align already, moved otherwise; NULL when there is no room
 * (and @p is as it was) or @p is not a block of this heap. A NULL @p is an allocation. */
void* mspace_heap_realloc(mspace_heap_t* heap, void* p, size_t size, size_t align);

/* The bytes the block at @p can hold, 0 when it is not a block of this heap in use */
size_t mspace_heap_usable(const mspace_heap_t* heap, const void* p);

/* The same for a caller that does not say which heap (sceLibcMspaceMallocUsableSize takes
 * the pointer alone): read from the block's head, which only its in-use mark vouches for */
size_t mspace_heap_usable_any(const void* p);

void mspace_heap_get_stats(const mspace_heap_t* heap, mspace_heap_stats_t* out);

/* For tests: walks every block and every list, 1 when all of it agrees */
int mspace_heap_check(const mspace_heap_t* heap);

RETRO_END_DECLS

#endif
