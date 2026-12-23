/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef SHADPS4_COMMON_GUEST_READ_H
#define SHADPS4_COMMON_GUEST_READ_H

/* A game's read of a file the system reads (read(), ReadFile), into the game's memory.
 *
 * Where the memory is also the GPU's, its pages are write-protected while the GPU has a copy
 * of them, and the system does not go through the emulator's fault handler: a read into such
 * a page fails, or stops short. The pages are let go of before the read, but the GPU's thread
 * can take a copy, and protect them again, while it goes on.
 *
 * So the whole pages of a large read are read straight into place, and told as written once
 * more afterwards: a copy the GPU took in between is then taken again. (On Windows a read
 * whose pages are locked for the transfer is not stopped by the protection: without that the
 * GPU would keep the copy it took halfway.) The parts of a page at either end, which the
 * read shares with whatever else is in them, small reads, and whatever a protected page
 * stopped, go through the caller's buffer: the copy out of it is the emulator's own write,
 * which the fault handler serves.
 *
 * Nothing is allocated. */

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The tracker's page */
#define GUEST_READ_PAGE 4096u
/* A read of less than this goes through the buffer: the copy costs less than another read */
#define GUEST_READ_DIRECT_MIN 65536u

typedef struct guest_read_file {
    void* ctx;
    /* @n bytes of the file at @offset into @dst: how many, or negative */
    int64_t (*read)(void* ctx, void* dst, uint64_t n, uint64_t offset);
    /* Before @read goes on at @offset, where the last one did not end: 0 if it cannot.
     * NULL if @read does not mind. */
    int (*seek)(void* ctx, uint64_t offset);
    /* @size bytes at @addr have been written past the tracker */
    void (*written)(void* ctx, void* addr, uint64_t size);
    /* What the file has, as far as is known: it may be growing */
    uint64_t size;
} guest_read_file_t;

/* Reads up to @nbytes at @offset into @buf, @tracked if any of that may be the GPU's too.
 * Returns the bytes read, fewer only at the end of the file or on an error, or what @read
 * gave if it failed at once. */
int64_t guest_read(const guest_read_file_t* file, void* buf, uint64_t nbytes, uint64_t offset,
                   int tracked, void* bounce, uint64_t bounce_size);

#ifdef __cplusplus
}
#endif

#endif
