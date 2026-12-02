/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* gnm_pacing: nothing waits before the first frame ends; then a frame's first
 * GNM_PACING_AHEAD submissions go through, later ones, the flip and the frame's end wait for
 * the GPU's work as the frame before ended */

#include <stdio.h>
#include <stdlib.h>

#include "core/libraries/gnmdriver/gnm_pacing.h"

static int failures;

#define CHECK(c)                                                                                   \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            printf("FAIL line %d: %s\n", __LINE__, #c);                                            \
            failures++;                                                                            \
        }                                                                                          \
    } while (0)

int main(void) {
    gnm_pacing_t p;
    unsigned i;

    gnm_pacing_init(&p);
    /* The first frame: no frame before it to wait for */
    for (i = 0; i < 10; i++)
        CHECK(!gnm_pacing_submit(&p, 0));
    CHECK(!gnm_pacing_submit(&p, 1));
    CHECK(!gnm_pacing_done_waits(&p));
    gnm_pacing_frame_end(&p, 42);
    CHECK(gnm_pacing_stamp(&p) == 42);

    /* The next: the first ones through, the rest wait */
    for (i = 0; i < GNM_PACING_AHEAD; i++)
        CHECK(!gnm_pacing_submit(&p, 0));
    CHECK(gnm_pacing_submit(&p, 0));
    CHECK(gnm_pacing_submit(&p, 0));
    CHECK(gnm_pacing_done_waits(&p));
    gnm_pacing_frame_end(&p, 50);
    CHECK(gnm_pacing_stamp(&p) == 50);

    /* The flip waits even as the frame's first */
    CHECK(gnm_pacing_submit(&p, 1));
    gnm_pacing_frame_end(&p, 51);
    CHECK(!gnm_pacing_submit(&p, 0));

    if (failures) {
        printf("gnm_pacing_test: %d failures\n", failures);
        return EXIT_FAILURE;
    }
    printf("gnm_pacing_test: ok\n");
    return EXIT_SUCCESS;
}
