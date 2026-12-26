/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Which images are where in the game's memory.
 *
 * One thread, the one that makes and drops the images, puts them in and takes them out. Any thread
 * looks at the same time (one of the game's that wrote to a page the GPU has a picture of), without
 * a lock and without waiting for the first: a look goes again over a page only when the first
 * thread has gone on in the meantime. It has every image that is there from its beginning to its
 * end.
 *
 * All room is made once. */

#ifndef SHADPS4_VIDEO_CORE_TEXTURE_CACHE_IMAGE_PLACES_H
#define SHADPS4_VIDEO_CORE_TEXTURE_CACHE_IMAGE_PLACES_H

#include <stdint.h>

#include <retro_atomic.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

#define IMAGE_PLACES_ADDRESS_BITS 40u
#define IMAGE_PLACES_PAGE_BITS 18u
#define IMAGE_PLACES_PAGES (1u << (IMAGE_PLACES_ADDRESS_BITS - IMAGE_PLACES_PAGE_BITS))
#define IMAGE_PLACES_NODES (256u << 10) /* one for each page of each image */
#define IMAGE_PLACES_BATCH 32u

typedef struct image_places_node {
    retro_atomic_int_t next_node; /* 0: the last */
    retro_atomic_int_t node_key;  /* the image's address, in 256 bytes */
    retro_atomic_int_t node_size;
    retro_atomic_int_t node_image;
    retro_atomic_int_t node_order; /* more than all before it in the page */
} image_places_node_t;

typedef struct image_places {
    retro_atomic_int_t* pages; /* the first node of each, 0 for none */
    image_places_node_t* nodes;
    uint32_t* free_nodes; /* a ring: the one let go of first is used first */
    uint32_t free_first;
    uint32_t free_count;
    uint32_t nodes_begun; /* those after have never been used */
    uint32_t last_order;
    retro_atomic_int_t reuse_count; /* nodes used again */
} image_places_t;

/* Returns 0 for no memory */
int image_places_init(image_places_t* places);
void image_places_free(image_places_t* places);

/* @address: of 256 bytes, below 1 << IMAGE_PLACES_ADDRESS_BITS as is the end. Returns 0 when it is
 * not, or when there is no room; nothing is put in then. */
int image_places_add(image_places_t* places, uint64_t address, uint32_t size, uint32_t image);
/* With what it was put in with. Returns 0 when it is not there. */
int image_places_remove(image_places_t* places, uint64_t address, uint32_t size, uint32_t image);

/* A look at the images with any of [@address, @address + @size): page after page, and in a page
 * those put in first come first. The thread that changes them can do so between two of them. */
typedef struct image_places_look {
    const image_places_t* looked_at;
    uint64_t look_begin;
    uint64_t look_end;
    uint32_t first_page;
    uint32_t last_page;
    uint32_t next_page;
    uint32_t after_order; /* in the page, those up to here have been */
    uint32_t batch_count;
    uint32_t batch_at;
    uint32_t batch[IMAGE_PLACES_BATCH];
} image_places_look_t;

void image_places_begin(const image_places_t* places, uint64_t address, uint64_t size,
                        image_places_look_t* look);
/* The next one; 0 when there are no more */
int image_places_next(image_places_look_t* look, uint32_t* image);

RETRO_END_DECLS

#endif
