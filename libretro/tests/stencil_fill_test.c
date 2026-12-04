/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Which buffer fills are a clear of a stencil plane (stencil_fill.h) */

#include <stdio.h>

#include "video_core/amdgpu/stencil_fill.h"

static int failed;

static void check(int got, int want, const char* what) {
    if (got != want) {
        printf("FAIL %s: got %d, want %d\n", what, got, want);
        failed = 1;
    }
}

int main(void) {
    /* Unreal Engine 4's clear of a 1920x1080 scene stencil: a plane of
     * 2048x1152 bytes, 0x90000 words of zero, 0x2400 groups of 64 threads */
    const unsigned long plane = 2048ul * 1152ul;
    check(stencil_fill_byte(0, 0x90000, 0x2400ul * 64, plane, plane), 0, "the engine's clear");
    check(stencil_fill_byte(0x80808080u, 0x90000, 0x2400ul * 64, plane, plane), 0x80,
          "a byte other than zero");
    check(stencil_fill_byte(0xffffffffu, 0x90000, 0x2400ul * 64, plane, plane), 0xff,
          "all ones");
    check(stencil_fill_byte(0, 0xa0000, 0x2800ul * 64, plane + 4096, plane), 0,
          "more than the plane");

    check(stencil_fill_byte(0x00000001u, 0x90000, 0x2400ul * 64, plane, plane), -1,
          "bytes that differ");
    check(stencil_fill_byte(0x3f800000u, 0x90000, 0x2400ul * 64, plane, plane), -1,
          "a float");
    check(stencil_fill_byte(0, 0x8ffff, 0x2400ul * 64, plane, plane), -1,
          "a count short of the plane");
    check(stencil_fill_byte(0, 0x90000, 0x23fful * 64, plane, plane), -1,
          "threads short of the plane");
    check(stencil_fill_byte(0, 0x90000, 0x2400ul * 64, plane - 4, plane), -1,
          "a buffer short of the plane");
    check(stencil_fill_byte(0, 0x1fe0, 0x80ul * 64, 0x7f80, plane), -1, "another buffer");
    check(stencil_fill_byte(0, 0x90000, 0x2400ul * 64, plane, 0), -1, "no plane");
    check(stencil_fill_byte(0, 0x90000, 0x2400ul * 64, plane, 6), -1,
          "a plane that is not whole words");
    /* A count that would wrap in 32 bits */
    check(stencil_fill_byte(0, 0x40000001u, 0x2400ul * 64, plane, plane), 0,
          "a large count");

    if (!failed)
        printf("stencil_fill_test: ok\n");
    return failed;
}
