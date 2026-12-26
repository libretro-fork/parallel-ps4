/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <stdlib.h>
#include <string.h>

#include "video_core/texture_cache/image_places.h"

/* A node that is taken out keeps where it leads to, so that a look that is at it goes on. It is
 * another image's when it is used again: reuse_count is raised before that, and a look that finds
 * it raised after a page takes the page again. Everything of a node is written with release and
 * read with acquire: who sees any of its new use sees the count too. */

static uint32_t places_load(const retro_atomic_int_t* value) {
    return (uint32_t)retro_atomic_load_acquire_int((retro_atomic_int_t*)value);
}

static void places_store(retro_atomic_int_t* value, uint32_t to) {
    retro_atomic_store_release_int(value, (int)to);
}

int image_places_init(image_places_t* places) {
    memset(places, 0, sizeof(*places));
    /* Noughts of the system's, that take no memory until they are used */
    places->pages = (retro_atomic_int_t*)calloc(IMAGE_PLACES_PAGES, sizeof(places->pages[0]));
    places->nodes = (image_places_node_t*)calloc(IMAGE_PLACES_NODES, sizeof(places->nodes[0]));
    places->free_nodes = (uint32_t*)calloc(IMAGE_PLACES_NODES, sizeof(places->free_nodes[0]));
    places->nodes_begun = 1; /* (0 is none) */
    if (!places->pages || !places->nodes || !places->free_nodes) {
        image_places_free(places);
        return 0;
    }
    return 1;
}

void image_places_free(image_places_t* places) {
    free(places->pages);
    free(places->nodes);
    free(places->free_nodes);
    memset(places, 0, sizeof(*places));
}

static int places_range(uint64_t address, uint32_t size, uint32_t* first, uint32_t* last) {
    const uint64_t end = (uint64_t)1 << IMAGE_PLACES_ADDRESS_BITS;
    if (size == 0 || (address & 0xFFu) != 0 || address >= end || end - address < size) {
        return 0;
    }
    *first = (uint32_t)(address >> IMAGE_PLACES_PAGE_BITS);
    *last = (uint32_t)((address + size - 1u) >> IMAGE_PLACES_PAGE_BITS);
    return 1;
}

int image_places_add(image_places_t* places, uint64_t address, uint32_t size, uint32_t image) {
    uint32_t first;
    uint32_t last;
    uint32_t page;
    if (!places_range(address, size, &first, &last) ||
        last - first >= places->free_count + (IMAGE_PLACES_NODES - places->nodes_begun)) {
        return 0;
    }
    places->last_order++;
    for (page = first; page <= last; page++) {
        retro_atomic_int_t* at = &places->pages[page];
        uint32_t number;
        uint32_t next;
        image_places_node_t* node;
        if (places->nodes_begun < IMAGE_PLACES_NODES) {
            number = places->nodes_begun++;
        } else {
            number = places->free_nodes[places->free_first];
            places->free_first = (places->free_first + 1u) % IMAGE_PLACES_NODES;
            places->free_count--;
            retro_atomic_fetch_add_int(&places->reuse_count, 1);
        }
        node = &places->nodes[number];
        places_store(&node->next_node, 0);
        places_store(&node->node_key, (uint32_t)(address >> 8));
        places_store(&node->node_size, size);
        places_store(&node->node_image, image);
        places_store(&node->node_order, places->last_order);
        while ((next = places_load(at)) != 0) {
            at = &places->nodes[next].next_node;
        }
        places_store(at, number);
    }
    return 1;
}

int image_places_remove(image_places_t* places, uint64_t address, uint32_t size, uint32_t image) {
    uint32_t first;
    uint32_t last;
    uint32_t page;
    int is_there = 1;
    if (!places_range(address, size, &first, &last)) {
        return 0;
    }
    for (page = first; page <= last; page++) {
        retro_atomic_int_t* at = &places->pages[page];
        uint32_t number = places_load(at);
        while (number != 0 && places_load(&places->nodes[number].node_image) != image) {
            at = &places->nodes[number].next_node;
            number = places_load(at);
        }
        if (number == 0) {
            is_there = 0;
            continue;
        }
        places_store(at, places_load(&places->nodes[number].next_node));
        places->free_nodes[(places->free_first + places->free_count) % IMAGE_PLACES_NODES] = number;
        places->free_count++;
    }
    return is_there;
}

void image_places_begin(const image_places_t* places, uint64_t address, uint64_t size,
                        image_places_look_t* look) {
    const uint64_t end = (uint64_t)1 << IMAGE_PLACES_ADDRESS_BITS;
    look->looked_at = places;
    look->batch_count = 0;
    look->batch_at = 0;
    look->after_order = 0;
    if (size == 0 || address >= end) {
        look->next_page = 1;
        look->last_page = 0;
        return;
    }
    look->look_begin = address;
    look->look_end = end - address < size ? end : address + size;
    look->first_page = (uint32_t)(address >> IMAGE_PLACES_PAGE_BITS);
    look->last_page = (uint32_t)((look->look_end - 1u) >> IMAGE_PLACES_PAGE_BITS);
    look->next_page = look->first_page;
}

/* As many of a page as there is room for. Returns whether there can be more in it. */
static int places_page(image_places_look_t* look, uint32_t page) {
    const image_places_t* const places = look->looked_at;
    uint32_t after;
    uint32_t number;
    uint32_t reuses;
    do {
        reuses = places_load(&places->reuse_count);
        after = look->after_order;
        look->batch_count = 0;
        number = places_load(&places->pages[page]);
        while (number != 0 && look->batch_count < IMAGE_PLACES_BATCH) {
            const image_places_node_t* const node = &places->nodes[number];
            const uint64_t begin = (uint64_t)places_load(&node->node_key) << 8;
            const uint32_t size = places_load(&node->node_size);
            const uint32_t image = places_load(&node->node_image);
            const uint32_t order = places_load(&node->node_order);
            const uint32_t begins_in = (uint32_t)(begin >> IMAGE_PLACES_PAGE_BITS);
            number = places_load(&node->next_node);
            /* One that is in several of the pages is taken in the first of them */
            if (order > look->after_order && begin < look->look_end &&
                look->look_begin < begin + size &&
                page == (begins_in > look->first_page ? begins_in : look->first_page)) {
                look->batch[look->batch_count++] = image;
                after = order;
            }
        }
    } while (reuses != places_load(&places->reuse_count));
    look->after_order = after;
    return number != 0;
}

int image_places_next(image_places_look_t* look, uint32_t* image) {
    while (look->batch_at == look->batch_count) {
        if (look->next_page > look->last_page) {
            return 0;
        }
        look->batch_at = 0;
        if (!places_page(look, look->next_page)) {
            look->next_page++;
            look->after_order = 0;
        }
    }
    *image = look->batch[look->batch_at++];
    return 1;
}
