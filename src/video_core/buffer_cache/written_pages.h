/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Which pages of the game's memory the CPU has written since they were last uploaded, and which
 * hold what the GPU wrote. A page is watched while a write of the CPU's to it has to be seen, and,
 * where the game is to read what the GPU wrote the moment it looks, while it holds that.
 *
 * A page that was never asked about counts as written by the CPU, and is not watched.
 *
 * The GPU's thread marks and uploads. Any thread asks, and tells of a write of the CPU's. The
 * changes to a stretch of 16 MB are one at a time (common/combine.h), its watch with them. */

#ifndef SHADPS4_VIDEO_CORE_BUFFER_CACHE_WRITTEN_PAGES_H
#define SHADPS4_VIDEO_CORE_BUFFER_CACHE_WRITTEN_PAGES_H

#include <boolean.h>
#include <retro_common_api.h>
#include <stdint.h>

#include "video_core/buffer_cache/address_set.h"
#include "video_core/buffer_cache/write_snapshots.h"

RETRO_BEGIN_DECLS

#define WRITTEN_PAGES_PAGE_BITS 12u
#define WRITTEN_PAGES_PAGE (1u << WRITTEN_PAGES_PAGE_BITS)
#define WRITTEN_PAGES_REGION_BITS 24u
#define WRITTEN_PAGES_REGION_PAGES (1u << (WRITTEN_PAGES_REGION_BITS - WRITTEN_PAGES_PAGE_BITS))
#define WRITTEN_PAGES_WORDS (WRITTEN_PAGES_REGION_PAGES / 64u)
#define WRITTEN_PAGES_ADDRESS_BITS 40u

typedef struct written_pages written_pages_t;

/* Begins (1), or ends (-1), the watch of the pages from @first up to @end, counted from @base, that
 * have their bit in @writes for the CPU's writes, and in @reads for its reads: 64 pages a word, the
 * first is that of page 0. @writes_by or @reads_by is 0, and the bits say nothing, where that watch
 * does not change. */
typedef void (*written_pages_watch_fn)(void* ctx, uint64_t base, uint32_t first, uint32_t end,
                                       const uint64_t* writes, int writes_by, const uint64_t* reads,
                                       int reads_by);

typedef struct written_pages_host {
    written_pages_watch_fn watch;
    void* ctx;
    int watches_reads; /* of pages that hold what the GPU wrote */
} written_pages_host_t;

/* NULL for no memory */
written_pages_t* written_pages_create(const written_pages_host_t* host);
void written_pages_destroy(written_pages_t* pages);

/* Whether any page of [@address, @address + @size) holds what the GPU wrote */
bool written_pages_by_gpu(const written_pages_t* pages, uint64_t address, uint64_t size);

/* The CPU has written them */
void written_pages_cpu_wrote(written_pages_t* pages, uint64_t address, uint64_t size);
/* The GPU will have. Returns false for no memory. */
bool written_pages_gpu_wrote(written_pages_t* pages, uint64_t address, uint64_t size);
/* What the GPU wrote is in the game's memory now, or is no matter. @is_cpu_newer: the CPU's is what
 * is to be uploaded. */
void written_pages_gpu_landed(written_pages_t* pages, uint64_t address, uint64_t size,
                              int is_cpu_newer);
/* The same for a read back that was recorded a while ago: a page with any of @newer, what the GPU
 * wrote since, stays as it is, or the game would read what was there before */
void written_pages_gpu_landed_but(written_pages_t* pages, uint64_t address, uint64_t size,
                                  const address_set_t* newer);

/* The CPU is about to write there. Returns whether what the GPU wrote has to be read back first:
 * nothing is changed then where it has. */
bool written_pages_cpu_writes(written_pages_t* pages, uint64_t address, uint64_t size);
/* The same where nothing is read back: the pages that hold what the GPU wrote, and that the CPU has
 * not written since, are kept in @snapshots as they are now */
void written_pages_cpu_writes_over(written_pages_t* pages, uint64_t address, uint64_t size,
                                   write_snapshots_t* snapshots);
/* After a write there: the pages that are watched for writes, and hold nothing of the GPU's, count
 * as written too, so that the next writes to them are not each a fault */
void written_pages_cpu_goes_on(written_pages_t* pages, uint64_t address, uint64_t size);

typedef void (*written_pages_run_fn)(void* ctx, uint64_t address, uint64_t size);

/* Calls @run for each stretch of pages the CPU has written, which are uploaded and no longer count
 * as written. @is_gpu_next: all of the pages will be written by the GPU. Before @run is called the
 * pages may not be watched yet: read them after this returns. Returns false for no memory. */
bool written_pages_upload(written_pages_t* pages, uint64_t address, uint64_t size, int is_gpu_next,
                          written_pages_run_fn run, void* ctx);
/* Calls @run for each stretch of pages that hold what the GPU wrote. Changes nothing. */
void written_pages_each_by_gpu(written_pages_t* pages, uint64_t address, uint64_t size,
                               written_pages_run_fn run, void* ctx);

RETRO_END_DECLS

#endif
