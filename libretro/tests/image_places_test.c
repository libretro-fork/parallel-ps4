/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Which images are where (image_places.c): against a plain list of them, with images put in and
 * taken out at random, also in the middle of a look; and while another thread puts them in and
 * takes them out, looks that have to find those that stay every time and in order. And the memo of
 * what was asked for (image_asked.c). */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <retro_atomic.h>
#include <rthreads/rthreads.h>

#include "video_core/texture_cache/image_asked.h"

/* The module itself, with something done before any of its loads: what another thread can do there
 */
static int loaded(retro_atomic_int_t* value);
static int load_as_it_is(retro_atomic_int_t* value) {
    return retro_atomic_load_acquire_int(value);
}
#undef retro_atomic_load_acquire_int
#define retro_atomic_load_acquire_int(value) loaded(value)
#include "../../src/video_core/texture_cache/image_places.c"
#undef retro_atomic_load_acquire_int
#define retro_atomic_load_acquire_int(value) load_as_it_is(value)

#define IMAGES 300u
#define PAGE (1u << IMAGE_PLACES_PAGE_BITS)

typedef struct one_image {
    uint64_t address;
    uint32_t size;
    uint32_t order; /* 0: not in */
} one_image_t;

static image_places_t places;
static one_image_t images[IMAGES];
static uint32_t last_order;
static unsigned seed = 3;
static int failures = 0;

static uint32_t pick(uint32_t n) {
    seed = seed * 1103515245u + 12345u;
    return (seed >> 12) % n;
}

static void check(int is_right, const char* what) {
    if (!is_right && ++failures < 20) {
        printf("FAIL %s\n", what);
    }
}

static void put_in(uint32_t i) {
    one_image_t* const it = &images[i];
    it->address = ((uint64_t)0xFF << 32) + (uint64_t)pick(20u * PAGE / 256u) * 256u;
    it->size = pick(3) ? 1u + pick(PAGE / 4u) : 1u + pick(5u * PAGE);
    it->order = ++last_order;
    check(image_places_add(&places, it->address, it->size, i), "put in");
}

static void take_out(uint32_t i) {
    check(image_places_remove(&places, images[i].address, images[i].size, i), "taken out");
    images[i].order = 0;
}

/* The first page of the look the image is in, and then its order */
static uint64_t rank(const one_image_t* it, uint64_t begin) {
    const uint64_t page = (it->address > begin ? it->address : begin) >> IMAGE_PLACES_PAGE_BITS;
    return page << 24 | it->order;
}

static int is_in(const one_image_t* it, uint64_t begin, uint64_t size) {
    return it->order && it->address < begin + size && begin < it->address + it->size;
}

static void look_at_some(int changes) {
    const uint64_t begin = ((uint64_t)0xFF << 32) + pick(20u * PAGE);
    const uint64_t size = pick(4) ? 1u + pick(PAGE) : 1u + pick(12u * PAGE);
    static uint8_t seen[IMAGES];
    static uint8_t stays[IMAGES];
    image_places_look_t look;
    uint64_t last = 0;
    uint32_t i, wrong = 0;
    memset(seen, 0, sizeof(seen));
    for (i = 0; i < IMAGES; i++) {
        stays[i] = (uint8_t)is_in(&images[i], begin, size);
    }
    image_places_begin(&places, begin, size, &look);
    while (image_places_next(&look, &i)) {
        if (i >= IMAGES || seen[i]) {
            ++wrong;
            continue;
        }
        seen[i] = 1;
        if (images[i].order && !changes) {
            const uint64_t at = rank(&images[i], begin);
            wrong += at <= last;
            last = at;
        }
        if (changes && pick(3) == 0) {
            /* As an overlap is resolved: this one goes, another comes */
            const uint32_t other = pick(IMAGES);
            if (images[i].order) {
                take_out(i);
            }
            if (!images[other].order) {
                put_in(other);
                stays[other] = 0;
                seen[other] = 0;
            }
        }
    }
    for (i = 0; i < IMAGES; i++) {
        wrong += stays[i] && !seen[i];
        wrong += !changes && !stays[i] && seen[i];
    }
    check(wrong == 0, changes ? "a look with changes in it" : "a look");
}

static void against_a_list(void) {
    uint32_t round, i;
    for (round = 0; round < 60000; round++) {
        i = pick(IMAGES);
        if (images[i].order) {
            take_out(i);
        } else {
            put_in(i);
        }
        if (round % 4 == 0) {
            look_at_some(round % 8 == 0);
        }
    }
    for (i = 0; i < IMAGES; i++) {
        if (images[i].order) {
            take_out(i);
        }
    }
    check(places.free_count == places.nodes_begun - 1u, "every node let go of");
    check(!image_places_add(&places, 256, 0, 1) && !image_places_add(&places, 100, 256, 1) &&
              !image_places_add(&places, ((uint64_t)1 << IMAGE_PLACES_ADDRESS_BITS) - 256, 257, 1),
          "what has no place");
    check(
        image_places_add(&places, ((uint64_t)1 << IMAGE_PLACES_ADDRESS_BITS) - 256, 256, 1) &&
            image_places_remove(&places, ((uint64_t)1 << IMAGE_PLACES_ADDRESS_BITS) - 256, 256, 1),
        "the last place there is");
    check(!image_places_remove(&places, 256, 256, 1), "one that is not there");
}

/* --- Two threads --- */

/* (many times slower under the tool that finds races) */
#if defined(__has_feature)
#if __has_feature(thread_sanitizer)
#define THREAD_ROUNDS 60000u
#endif
#endif
#if !defined(THREAD_ROUNDS)
#define THREAD_ROUNDS 300000u
#endif
static void (*between_loads)(void);
static int loaded(retro_atomic_int_t* value) {
    if (between_loads) {
        between_loads();
    }
    return load_as_it_is(value);
}

#define STAY 100u /* images, among those that come and go, more than a batch in one page */
static retro_atomic_int_t is_over;
static retro_atomic_int_t looks;
static retro_atomic_int_t wrong_looks;

static void looker(void* arg) {
    (void)arg;
    while (!retro_atomic_load_acquire_int(&is_over)) {
        image_places_look_t look;
        uint32_t image, next = 0, count = 0;
        image_places_begin(&places, PAGE, PAGE, &look);
        while (image_places_next(&look, &image)) {
            if (image < STAY) {
                /* Every one, in order */
                count += image == next;
                next = image + 1u;
            } else if (image < 1000u || image >= 1016u) {
                /* Of the other pages */
                count = 0;
                break;
            }
        }
        if (count != STAY) {
            retro_atomic_fetch_add_int(&wrong_looks, 1);
        }
        retro_atomic_fetch_add_int(&looks, 1);
    }
}

/* One change: an image goes, and what it was in the lists is another's at once */
static uint8_t was_changed[13];
static void change(void) {
    static uint32_t round;
    if (pick(600) == 0) {
        const uint32_t which = round % 13u;
        void (*const then)(void) = between_loads;
        between_loads = NULL;
        was_changed[which] = 1;
        image_places_remove(&places, PAGE + which * 8u * 256u, 512, 1000u + which);
        image_places_add(&places, PAGE * (3u + round % 5u), 256, 2000);
        image_places_add(&places, PAGE + which * 8u * 256u, 512, 1000u + which);
        image_places_remove(&places, PAGE * (3u + round % 5u), 256, 2000);
        ++round;
        /* Now and then only, or a look would never be done */
        between_loads = pick(3) ? then : NULL;
    }
}

static void changes_in_a_look(void) {
    uint32_t round, wrong = 0;
    for (round = 0; round < 20000; round++) {
        image_places_look_t look;
        uint32_t image, next = 0, count = 0;
        uint8_t was_seen[13];
        memset(was_seen, 0, sizeof(was_seen));
        memset(was_changed, 0, sizeof(was_changed));
        image_places_begin(&places, PAGE, PAGE, &look);
        between_loads = change;
        while (image_places_next(&look, &image)) {
            if (image < STAY) {
                count += image == next;
                next = image + 1u;
            } else {
                if (image < 1000u || image >= 1013u) {
                    ++wrong;
                } else {
                    was_seen[image - 1000u] = 1;
                }
            }
        }
        between_loads = NULL;
        wrong += count != STAY;
        for (image = 0; image < 13u; image++) {
            wrong += !was_seen[image] && !was_changed[image];
        }
    }
    check(wrong == 0, "every image that stays, whatever changes during a look");
}

static void with_another_thread(void) {
    sthread_t* threads[2];
    uint32_t i, round;
    /* No node is a new one from here on, so that each is another's soon after */
    places.nodes_begun = IMAGE_PLACES_NODES;
    places.free_first = 0;
    places.free_count = STAY + 14u; /* (13 of the others) */
    for (i = 0; i < places.free_count; i++) {
        places.free_nodes[i] = 1u + i;
    }
    retro_atomic_int_init(&is_over, 0);
    retro_atomic_int_init(&looks, 0);
    retro_atomic_int_init(&wrong_looks, 0);
    for (i = 0; i < STAY; i++) {
        image_places_add(&places, PAGE + i * 256u, 256, i);
        if (i % 8 == 0) {
            image_places_add(&places, PAGE + i * 256u, 512, 1000u + i / 8u);
        }
    }
    changes_in_a_look();
    for (i = 0; i < 2; i++) {
        threads[i] = sthread_create(looker, NULL);
    }
    for (round = 0; round < THREAD_ROUNDS || retro_atomic_load_acquire_int(&looks) < 2000;
         round++) {
        const uint32_t which = round % 13u;
        image_places_remove(&places, PAGE + which * 8u * 256u, 512, 1000u + which);
        image_places_add(&places, PAGE * (3u + round % 5u), 256, 2000);
        image_places_add(&places, PAGE + which * 8u * 256u, 512, 1000u + which);
        image_places_remove(&places, PAGE * (3u + round % 5u), 256, 2000);
    }
    retro_atomic_store_release_int(&is_over, 1);
    for (i = 0; i < 2; i++) {
        sthread_join(threads[i]);
    }
    printf("image_places: %d looks, %d nodes used again\n", retro_atomic_load_acquire_int(&looks),
           retro_atomic_load_acquire_int(&places.reuse_count));
    check(retro_atomic_load_acquire_int(&wrong_looks) == 0, "looks while images come and go");
    i = places.free_count;
    check(!image_places_add(&places, 0, (i + 1u) * PAGE, 7) && places.free_count == i,
          "no room, and nothing taken");
}

/* --- The memo --- */

static image_shape_t shape_of(uint32_t number) {
    image_shape_t shape;
    memset(&shape, 0, sizeof(shape));
    shape.guest_address = (uint64_t)(number % 40u) << 16;
    shape.guest_size = 256;
    shape.size.width = 1u + number / 40u % 5u;
    shape.size.height = shape.size.depth = 1;
    shape.resources.levels = shape.resources.layers = 1;
    shape.num_samples = 1;
    shape.tile_mode = number / 200u % 3u;
    return shape;
}

static void asked_again(void) {
    static image_asked_t asked;
    static uint32_t kept_in[600 * 4];
    uint32_t round, hits = 0, wrong = 0;
    uint64_t generation = 1;
    image_asked_init(&asked);
    for (round = 0; round < 300000; round++) {
        const uint32_t number = pick(600), use = pick(2), same = pick(2);
        const uint32_t key = (number * 2u + use) * 2u + same;
        const image_shape_t shape = shape_of(number);
        const image_asked_answer_t* found;
        image_asked_question_t question;
        if (pick(500) == 0) {
            ++generation;
        }
        image_asked_question(&question, &shape, (image_shape_use_t)use, (int)same);
        found = image_asked_find(&asked, &question, generation);
        if (found) {
            ++hits;
            wrong += found->image != key || found->found_at.layer != number ||
                     kept_in[key] != (uint32_t)generation;
        } else {
            image_asked_answer_t answer;
            memset(&answer, 0, sizeof(answer));
            answer.image = key;
            answer.found_at.layer = (uint16_t)number;
            image_asked_keep(&asked, &question, generation, &answer);
            kept_in[key] = (uint32_t)generation;
            wrong += image_asked_find(&asked, &question, generation) == NULL;
        }
    }
    check(wrong == 0 && hits > 10000, "the answer to the same question, and to no other");
}

int main(void) {
    if (!image_places_init(&places)) {
        printf("FAIL no memory\n");
        return 1;
    }
    against_a_list();
    with_another_thread();
    asked_again();
    image_places_free(&places);
    if (!failures) {
        printf("image_places: all passed\n");
    }
    return failures != 0;
}
