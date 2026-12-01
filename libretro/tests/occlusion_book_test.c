/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The game's occlusion queries kept as windows of host query slots
 * (video_core/amdgpu/occlusion_book.h): a dump, then one 8 bytes on, is a window holding the
 * slots of the draws between; nested windows hold theirs and give back none an outer one
 * still needs; with no slot free the open windows overflow. */

#include <stdio.h>

#include "video_core/amdgpu/occlusion_book.h"

static int failures;

#define CHECK(c, what)                                                                             \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            printf("FAIL %s (line %d)\n", what, __LINE__);                                         \
            failures++;                                                                            \
        }                                                                                          \
    } while (0)

static occ_book_t book;

int main(void) {
    uint32_t slot = 0, first = 0, end = 0, bound = 0, i;
    int overflow = 0;

    occ_book_init(&book, 8);
    CHECK(!occ_book_draw(&book, &slot), "no window: a draw is not counted");
    CHECK(occ_book_dump(&book, 0x1000, &first, &end, &bound, &overflow) == 1, "a begin");
    CHECK(occ_book_open(&book), "open");
    CHECK(occ_book_draw(&book, &slot) && slot == 0, "the first slot");
    CHECK(occ_book_draw(&book, &slot) && slot == 1, "the second");
    CHECK(occ_book_dump(&book, 0x1008, &first, &end, &bound, &overflow) == 0, "its end");
    CHECK(first == 0 && end == 2 && bound == 2 && !overflow, "its slots, all given back after");
    CHECK(!occ_book_open(&book), "closed");
    occ_book_set_freed(&book, bound);

    /* Nested: the inner window's slots are not given back while the outer is open */
    occ_book_dump(&book, 0x2000, &first, &end, &bound, &overflow);
    occ_book_draw(&book, &slot);
    occ_book_dump(&book, 0x3000, &first, &end, &bound, &overflow);
    occ_book_draw(&book, &slot);
    CHECK(occ_book_dump(&book, 0x3008, &first, &end, &bound, &overflow) == 0, "the inner end");
    CHECK(first == 3 && end == 4 && bound == 2, "the inner holds the outer's slots");
    CHECK(occ_book_dump(&book, 0x2008, &first, &end, &bound, &overflow) == 0, "the outer end");
    CHECK(first == 2 && end == 4 && bound == 4, "the outer's, all of them");
    occ_book_set_freed(&book, bound);

    /* No slot free: overflow */
    occ_book_dump(&book, 0x4000, &first, &end, &bound, &overflow);
    for (i = 0; i < 8; i++)
        CHECK(occ_book_draw(&book, &slot), "a slot while there is room");
    CHECK(!occ_book_draw(&book, &slot), "the ring full");
    occ_book_dump(&book, 0x4008, &first, &end, &bound, &overflow);
    CHECK(overflow && end - first == 8, "the window overflowed");
    occ_book_set_freed(&book, bound);
    occ_book_dump(&book, 0x5000, &first, &end, &bound, &overflow);
    CHECK(occ_book_draw(&book, &slot), "room again once read");
    occ_book_dump(&book, 0x5008, &first, &end, &bound, &overflow);
    CHECK(!overflow, "a window with every draw counted");
    occ_book_set_freed(&book, bound);

    /* A draw left out: the windows open then are not known, a later one is */
    occ_book_dump(&book, 0x6000, &first, &end, &bound, &overflow);
    occ_book_draw(&book, &slot);
    occ_book_missed(&book);
    occ_book_dump(&book, 0x6008, &first, &end, &bound, &overflow);
    CHECK(overflow, "the window with a draw left out is not known");
    occ_book_set_freed(&book, bound);
    occ_book_missed(&book);
    occ_book_dump(&book, 0x7000, &first, &end, &bound, &overflow);
    occ_book_draw(&book, &slot);
    occ_book_dump(&book, 0x7008, &first, &end, &bound, &overflow);
    CHECK(!overflow, "a draw left out with no window open marks none");

    if (failures) {
        printf("occlusion_book: %d failed\n", failures);
        return 1;
    }
    printf("occlusion_book: all passed\n");
    return 0;
}
