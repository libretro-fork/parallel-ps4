/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* What of a stretch of the game's memory has to be uploaded before the GPU uses it.
 *
 * Where nothing is read back, the bytes the GPU wrote are only in its own memory, and the game's
 * has stale ones beneath them. A page the CPU wrote to elsewhere is uploaded around them. Of the
 * GPU's bytes only those go too that the CPU wrote since the page was kept (write_snapshots.h), so
 * that the rest stays as the GPU left it. */

#ifndef SHADPS4_VIDEO_CORE_BUFFER_CACHE_UPLOADS_H
#define SHADPS4_VIDEO_CORE_BUFFER_CACHE_UPLOADS_H

#include <boolean.h>
#include <retro_common_api.h>
#include <stdint.h>

#include "video_core/buffer_cache/address_set.h"
#include "video_core/buffer_cache/copy_list.h"
#include "video_core/buffer_cache/write_snapshots.h"
#include "video_core/buffer_cache/written_pages.h"

RETRO_BEGIN_DECLS

/* The page at @page as it is now: where it lies, or read into @room when it is not in one piece */
typedef const uint8_t* (*uploads_page_fn)(void* ctx, uint64_t page, uint8_t* room);

typedef struct uploads_stretch {
    uint64_t address;
    uint64_t size;
    uint64_t cutoff; /* of the snapshots that are for this upload */
} uploads_stretch_t;

typedef struct uploads {
    /* What the last uploads_collect found: from where in a buffer of @total_size it is all put, one
     * after another, to where in the game's memory it is */
    copy_list_t copies;
    uint64_t total_size;

    written_pages_t* pages;
    const address_set_t* gpu_written;
    write_snapshots_t* snapshots; /* NULL when what the GPU writes is read back */
    uploads_page_fn page;
    void* page_ctx;
    uploads_stretch_t* stretches;
    uint32_t stretch_count;
    uint32_t stretch_room;
    /* The page being looked at, once for all the GPU wrote in it: a snapshot is had once */
    uint64_t run_page;
    const uint8_t* page_before; /* NULL when it was not kept */
    const uint8_t* page_now;
    uint32_t page_slot;
    uint8_t page_room[WRITE_SNAPSHOT_PAGE];
} uploads_t;

/* Returns false for no memory */
bool uploads_init(uploads_t* uploads, written_pages_t* pages, const address_set_t* gpu_written,
                  write_snapshots_t* snapshots, uploads_page_fn page, void* page_ctx);
void uploads_free(uploads_t* uploads);

/* All of it counts as uploaded after this. @is_gpu_next: the GPU will write all of it. Returns
 * false for no memory. */
bool uploads_collect(uploads_t* uploads, uint64_t address, uint64_t size, int is_gpu_next);

RETRO_END_DECLS

#endif
