/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Which chunks of a title count as installed, with and without its chunk file */

#include <stdio.h>

#include "core/libraries/playgo/playgo_absent.h"

static int failures;

static void check(int got, int want, const char* what) {
    if (got != want) {
        printf("playgo_absent_test: %s: got %d, want %d\n", what, got, want);
        failures++;
    }
}

int main(void) {
    /* No file: every chunk is there */
    check(playgo_chunk_present(0, 0, 0), 1, "no file, chunk 0");
    check(playgo_chunk_present(0, 0, 1), 1, "no file, chunk 1");
    check(playgo_chunk_present(0, 0, 0xffff), 1, "no file, last chunk");
    /* A file: the chunks it counts */
    check(playgo_chunk_present(4096, 2, 0), 1, "file of 2, chunk 0");
    check(playgo_chunk_present(4096, 2, 1), 1, "file of 2, chunk 1");
    check(playgo_chunk_present(4096, 2, 2), 0, "file of 2, chunk 2");
    check(playgo_chunk_present(4096, 0, 0), 0, "file of none, chunk 0");
    if (failures) {
        return 1;
    }
    printf("playgo_absent_test: ok\n");
    return 0;
}
