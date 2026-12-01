/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The frames drawn into, kept by the image's address (common/target_addrs.h): an address
 * drawn into the frame before is recurring, one never drawn into or skipped a frame is
 * not, and a full set gives up the address drawn into longest ago. */

#include <stdio.h>

#include "common/target_addrs.h"

static int failures;

#define CHECK(c, what)                                                                             \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            printf("FAIL %s (line %d)\n", what, __LINE__);                                         \
            failures++;                                                                            \
        }                                                                                          \
    } while (0)

static target_addrs_t t;

int main(void) {
    const uint64_t a = 0x200000000ull, b = 0x200400000ull;
    unsigned i, kept = 0;

    target_addrs_init(&t);
    CHECK(!target_addrs_recurring_draw(&t, a, 1), "never drawn into");
    CHECK(!target_addrs_recurring_draw(&t, a, 1), "drawn into this frame only");
    CHECK(target_addrs_recurring_draw(&t, a, 2), "drawn into the frame before");
    CHECK(target_addrs_recurring_draw(&t, a, 2), "still, drawn again this frame");
    CHECK(!target_addrs_recurring_draw(&t, a, 4), "a frame left out");
    target_addrs_draw(&t, b, 4);
    CHECK(target_addrs_recurring_draw(&t, b, 5), "marked by a draw, recurring the next frame");
    CHECK(target_addrs_recurring_draw(&t, a, 5), "a kept beside b");

    /* Many more addresses than room: those drawn into last are kept */
    target_addrs_init(&t);
    for (i = 0; i < 64 * TARGET_ADDRS_SETS; i++)
        target_addrs_draw(&t, 0x100000000ull + (uint64_t)i * 0x10000u, 10 + i / 256);
    for (i = 64 * TARGET_ADDRS_SETS - 256; i < 64 * TARGET_ADDRS_SETS; i++)
        if (target_addrs_recurring_draw(&t, 0x100000000ull + (uint64_t)i * 0x10000u,
                                        10 + i / 256 + 1))
            kept++;
    printf("target_addrs: %u of the last 256 kept\n", kept);
    CHECK(kept >= 200, "most of the addresses drawn into last are kept");

    if (failures) {
        printf("target_addrs: %d failed\n", failures);
        return 1;
    }
    printf("target_addrs: all passed\n");
    return 0;
}
