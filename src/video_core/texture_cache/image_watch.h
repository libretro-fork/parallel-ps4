/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Whether the CPU has written the memory an image is in since the image was last uploaded.
 *
 * The pages of it are watched for writes. The first and the last can have other things in them, and
 * a write to those is no reason to upload the image: such a page is let go of, so that the game can
 * go on, with a hash of what the image has in it. When the pages are watched again the hash tells
 * whether the image was written as well.
 *
 * Any thread tells of writes, the one that draws does the rest. A write is seen, however the two
 * meet: a thread that writes gives up the watch before it says so, and the one that draws watches
 * the pages again after it has heard that, and before it reads them. */

#ifndef SHADPS4_VIDEO_CORE_TEXTURE_CACHE_IMAGE_WATCH_H
#define SHADPS4_VIDEO_CORE_TEXTURE_CACHE_IMAGE_WATCH_H

#include <retro_atomic.h>
#include <retro_common_api.h>
#include <stdint.h>

#include "common/combine.h"

RETRO_BEGIN_DECLS

#define IMAGE_WATCH_PAGE 4096u

typedef struct image_watch_host {
    /* Begins (1) or ends (-1) a watch of the pages with any of it */
    void (*watch)(void* ctx, uint64_t address, uint64_t size, int by);
    /* Of the game's memory there, without a fault */
    uint64_t (*hash)(void* ctx, uint64_t address, uint64_t size);
    /* Whether the game has unmapped any of it: it is not watched any more then */
    int (*is_gone)(void* ctx, uint64_t address, uint64_t size);
    void* ctx;
} image_watch_host_t;

/* What the image has in a page that was let go of */
typedef struct image_watch_part {
    uint64_t part_hash;
    int is_known;
} image_watch_part_t;

typedef struct image_watch {
    combiner_t changes; /* one at a time */
    uint64_t image_begin;
    uint64_t image_end;
    /* What is watched, nothing when watched_end is 0 */
    retro_atomic_size_t watched_begin;
    retro_atomic_size_t watched_end;
    retro_atomic_int_t is_written;
    image_watch_part_t head; /* or all of it, when it is in one page */
    image_watch_part_t tail;
    int landing_count;
} image_watch_t;

/* It counts as written: it was never uploaded */
void image_watch_init(image_watch_t* watch, uint64_t address, uint64_t size);
void image_watch_free(image_watch_t* watch);

int image_watch_is_on(const image_watch_t* watch);

/* Watches all of it. Before it is asked whether it was written. */
void image_watch_begin(image_watch_t* watch, const image_watch_host_t* host);
/* Watches none of it */
void image_watch_end(image_watch_t* watch, const image_watch_host_t* host);

/* The CPU is about to write there, in a page with any of the image. Any thread. */
void image_watch_cpu_writes(image_watch_t* watch, const image_watch_host_t* host, uint64_t address,
                            uint64_t size);

int image_watch_is_written(const image_watch_t* watch);
/* The same, and it no longer counts as written. What is uploaded is read after this, and it is
 * watched then: @host is NULL when nothing is going to be. */
int image_watch_take_written(image_watch_t* watch, const image_watch_host_t* host);

/* The GPU's picture of it is on its way into the memory (@by 1), or there (-1): that is no write of
 * the CPU's, however the memory changes in between */
void image_watch_land(image_watch_t* watch, const image_watch_host_t* host, int by);

RETRO_END_DECLS

#endif
