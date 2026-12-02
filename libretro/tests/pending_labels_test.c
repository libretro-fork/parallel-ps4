/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* pending_labels: the newest write not done decides, done ones are memory's, 64-bit values
 * split in words, old ones forgotten, counts that wrap */

#include <stdio.h>
#include <stdlib.h>

#include "video_core/amdgpu/pending_labels.h"

static int failures;

#define CHECK(c)                                                                                   \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            printf("FAIL line %d: %s\n", __LINE__, #c);                                            \
            failures++;                                                                            \
        }                                                                                          \
    } while (0)

int main(void) {
    static pending_labels_t l;
    uint32_t v = 0;
    uint32_t i;

    pending_labels_init(&l);
    CHECK(!pending_labels_value(&l, 0x1000, 0, &v));

    /* Packet 5 writes 1 at 0x1000; the second thread has done 4 */
    pending_labels_note(&l, 0x1000, 1, 4, 5);
    CHECK(pending_labels_value(&l, 0x1000, 4, &v) && v == 1);
    /* Another word is not known */
    CHECK(!pending_labels_value(&l, 0x1004, 4, &v));
    /* Done: memory has it */
    CHECK(!pending_labels_value(&l, 0x1000, 5, &v));

    /* The newest decides */
    pending_labels_note(&l, 0x2000, 7, 4, 10);
    pending_labels_note(&l, 0x2000, 8, 4, 11);
    CHECK(pending_labels_value(&l, 0x2000, 9, &v) && v == 8);
    /* The newest done, the older not: memory's (it holds the newer) */
    CHECK(!pending_labels_value(&l, 0x2000, 11, &v));

    /* A newer write whose value is not known hides the older one */
    pending_labels_note(&l, 0x2800, 1, 4, 12);
    pending_labels_unknown(&l, 0x2800, 13);
    CHECK(!pending_labels_value(&l, 0x2800, 11, &v));

    /* 64-bit: two words */
    pending_labels_note(&l, 0x3000, 0x1122334455667788ull, 8, 20);
    CHECK(pending_labels_value(&l, 0x3000, 19, &v) && v == 0x55667788u);
    CHECK(pending_labels_value(&l, 0x3004, 19, &v) && v == 0x11223344u);

    /* Unaligned and odd sizes are not kept */
    pending_labels_note(&l, 0x4002, 1, 4, 21);
    pending_labels_note(&l, 0x4000, 1, 2, 21);
    CHECK(!pending_labels_value(&l, 0x4000, 0, &v));

    /* Counts that wrap */
    pending_labels_init(&l);
    pending_labels_note(&l, 0x5000, 3, 4, 2u);
    CHECK(pending_labels_value(&l, 0x5000, 0xfffffff0u, &v) && v == 3);
    CHECK(!pending_labels_value(&l, 0x5000, 2u, &v));

    /* Old ones forgotten */
    pending_labels_init(&l);
    pending_labels_note(&l, 0x6000, 9, 4, 100);
    for (i = 0; i < PENDING_LABELS; i++)
        pending_labels_note(&l, 0x7000 + i * 4u, i, 4, 101 + i);
    CHECK(!pending_labels_value(&l, 0x6000, 0, &v));
    CHECK(pending_labels_value(&l, 0x7000, 0, &v) && v == 0);
    CHECK(pending_labels_value(&l, 0x7000 + (PENDING_LABELS - 1u) * 4u, 0, &v) &&
          v == PENDING_LABELS - 1u);

    if (failures) {
        printf("pending_labels_test: %d failures\n", failures);
        return EXIT_FAILURE;
    }
    printf("pending_labels_test: ok\n");
    return EXIT_SUCCESS;
}
