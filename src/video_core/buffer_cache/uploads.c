/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <stdlib.h>
#include <string.h>

#include "video_core/buffer_cache/uploads.h"

#define UPLOADS_ROOM 256u

bool uploads_init(uploads_t* uploads, written_pages_t* pages, const address_set_t* gpu_written,
                  write_snapshots_t* snapshots, uploads_page_fn page, void* page_ctx) {
    memset(uploads, 0, sizeof(*uploads));
    uploads->pages = pages;
    uploads->gpu_written = gpu_written;
    uploads->snapshots = snapshots;
    uploads->page = page;
    uploads->page_ctx = page_ctx;
    uploads->stretches = (uploads_stretch_t*)malloc(UPLOADS_ROOM * sizeof(uploads_stretch_t));
    uploads->stretch_room = UPLOADS_ROOM;
    return copy_list_init(&uploads->copies, UPLOADS_ROOM) && uploads->stretches != NULL;
}

void uploads_free(uploads_t* uploads) {
    copy_list_free(&uploads->copies);
    free(uploads->stretches);
    uploads->stretches = NULL;
}

static void uploads_add(uploads_t* uploads, uint64_t address, uint64_t size) {
    copy_list_add(&uploads->copies, uploads->total_size, address, size);
    uploads->total_size += size;
}

static void uploads_take(void* ctx, uint64_t address, uint64_t size) {
    uploads_add((uploads_t*)ctx, address, size);
}

/* With the pages held: they are being watched again. A snapshot older than now is of a write
 * before that, a newer one is for their next upload. */
static void uploads_note(void* ctx, uint64_t address, uint64_t size) {
    uploads_t* const uploads = (uploads_t*)ctx;
    uploads_stretch_t* stretch;
    if (uploads->stretch_count == uploads->stretch_room) {
        const uint32_t room = uploads->stretch_room * 2u;
        uploads_stretch_t* const grown =
            (uploads_stretch_t*)realloc(uploads->stretches, room * sizeof(uploads_stretch_t));
        if (!grown) {
            uploads->copies.is_short = 1;
            return;
        }
        uploads->stretches = grown;
        uploads->stretch_room = room;
    }
    stretch = &uploads->stretches[uploads->stretch_count++];
    stretch->address = address;
    stretch->size = size;
    stretch->cutoff = write_snapshots_cutoff(uploads->snapshots);
}

static void uploads_run(void* ctx, uint32_t begin, uint32_t size) {
    uploads_t* const uploads = (uploads_t*)ctx;
    uploads_add(uploads, uploads->run_page + begin, size);
}

/* No page is at an address that is not a multiple of a page */
#define UPLOADS_NO_PAGE 1u

static void uploads_leave_page(uploads_t* uploads) {
    if (uploads->run_page != UPLOADS_NO_PAGE && uploads->page_before) {
        write_snapshots_release(uploads->snapshots, uploads->page_slot);
    }
    uploads->run_page = UPLOADS_NO_PAGE;
}

static void uploads_enter_page(uploads_t* uploads, uint64_t page, uint64_t cutoff) {
    if (uploads->run_page == page) {
        return;
    }
    uploads_leave_page(uploads);
    uploads->run_page = page;
    uploads->page_before =
        write_snapshots_claim(uploads->snapshots, page, cutoff, &uploads->page_slot);
    if (uploads->page_before) {
        uploads->page_now = uploads->page(uploads->page_ctx, page, uploads->page_room);
    }
}

/* Of the bytes from @begin to @end, which the GPU wrote, those the CPU has written since */
static void uploads_among_gpus(uploads_t* uploads, uint64_t begin, uint64_t end, uint64_t cutoff) {
    uint64_t page = begin & ~(uint64_t)(WRITE_SNAPSHOT_PAGE - 1u);
    for (; page < end; page += WRITE_SNAPSHOT_PAGE) {
        const uint64_t first = begin > page ? begin : page;
        const uint64_t last = end < page + WRITE_SNAPSHOT_PAGE ? end : page + WRITE_SNAPSHOT_PAGE;
        uploads_enter_page(uploads, page, cutoff);
        if (!uploads->page_before) {
            /* Nothing to tell them apart by: all are taken for the CPU's */
            uploads_add(uploads, first, last - first);
            continue;
        }
        /* Where the page cuts what the GPU wrote, it goes on in the one before or after */
        write_snapshots_written(uploads->page_now, uploads->page_before, (uint32_t)(first - page),
                                (uint32_t)(last - page),
                                begin<page, end> page + WRITE_SNAPSHOT_PAGE, uploads_run, uploads);
    }
}

bool uploads_collect(uploads_t* uploads, uint64_t address, uint64_t size, int is_gpu_next) {
    uint32_t i;
    copy_list_clear(&uploads->copies);
    uploads->total_size = 0;
    if (!uploads->snapshots) {
        return written_pages_upload(uploads->pages, address, size, is_gpu_next, uploads_take,
                                    uploads) &&
               !uploads->copies.is_short;
    }
    uploads->stretch_count = 0;
    uploads->run_page = UPLOADS_NO_PAGE;
    if (!written_pages_upload(uploads->pages, address, size, is_gpu_next, uploads_note, uploads)) {
        return false;
    }
    for (i = 0; i < uploads->stretch_count; i++) {
        const uploads_stretch_t* const stretch = &uploads->stretches[i];
        const uint64_t end = stretch->address + stretch->size;
        uint64_t done = stretch->address;
        uint64_t at = done;
        size_t number = address_set_from(uploads->gpu_written, at);
        address_stretch_t gpus;
        while (address_set_next(uploads->gpu_written, &at, end, &number, false, &gpus)) {
            uploads_add(uploads, done, gpus.begin - done);
            uploads_among_gpus(uploads, gpus.begin, gpus.end, stretch->cutoff);
            done = gpus.end;
        }
        uploads_leave_page(uploads);
        uploads_add(uploads, done, end - done);
    }
    return !uploads->copies.is_short;
}
