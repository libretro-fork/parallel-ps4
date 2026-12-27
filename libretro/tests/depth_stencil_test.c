/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The stencil test and the depth bias as a host is given them (depth_stencil.h). The stencil's: the
 * console's test and the host's, each worked out as it does it, over many random registers and
 * every value there can be. */

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "video_core/amdgpu/depth_stencil.h"
#include "video_core/amdgpu/liverpool_values.h"

static int failures;
static uint32_t seed = 7;

static void check(int ok, const char* what) {
    if (!ok) {
        if (failures < 20) {
            printf("depth_stencil_test: FAILED: %s\n", what);
        }
        failures++;
    }
}

static uint32_t pick(uint32_t below) {
    seed = seed * 1664525u + 1013904223u;
    return (seed >> 8) % below;
}

static int compares(uint32_t func, uint32_t a, uint32_t b) {
    return ((func & 1u) && a < b) || ((func & 2u) && a == b) || ((func & 4u) && a > b);
}

static uint32_t count(uint32_t value, uint32_t by, int is_down, int wraps) {
    if (is_down) {
        return value >= by ? value - by : (wraps ? (value - by) & 0xffu : 0);
    }
    return value + by <= 0xffu ? value + by : (wraps ? (value + by) & 0xffu : 0xffu);
}

/* What the console makes of @was */
static uint32_t of_console(uint32_t op, uint32_t was, uint32_t test, uint32_t put) {
    switch (op) {
    case LIVERPOOL_STENCIL_ZERO:
        return 0;
    case LIVERPOOL_STENCIL_ONES:
        return 0xffu;
    case LIVERPOOL_STENCIL_REPLACE_TEST:
        return test;
    case LIVERPOOL_STENCIL_REPLACE_OP:
        return put;
    case LIVERPOOL_STENCIL_ADD_CLAMP:
        return count(was, put, 0, 0);
    case LIVERPOOL_STENCIL_SUB_CLAMP:
        return count(was, put, 1, 0);
    case LIVERPOOL_STENCIL_ADD_WRAP:
        return count(was, put, 0, 1);
    case LIVERPOOL_STENCIL_SUB_WRAP:
        return count(was, put, 1, 1);
    case LIVERPOOL_STENCIL_INVERT:
        return ~was & 0xffu;
    case LIVERPOOL_STENCIL_AND:
        return was & put;
    case LIVERPOOL_STENCIL_OR:
        return was | put;
    case LIVERPOOL_STENCIL_XOR:
        return was ^ put;
    case LIVERPOOL_STENCIL_NAND:
        return ~(was & put) & 0xffu;
    case LIVERPOOL_STENCIL_NOR:
        return ~(was | put) & 0xffu;
    case LIVERPOOL_STENCIL_XNOR:
        return ~(was ^ put) & 0xffu;
    default:
        return was;
    }
}

/* And a host, which has one value, and counts by one */
static uint32_t of_host(uint32_t op, uint32_t was, uint32_t reference) {
    check(op == LIVERPOOL_STENCIL_KEEP || op == LIVERPOOL_STENCIL_ZERO ||
              op == LIVERPOOL_STENCIL_REPLACE_OP ||
              (op >= LIVERPOOL_STENCIL_ADD_CLAMP && op <= LIVERPOOL_STENCIL_SUB_WRAP),
          "one a host has");
    return of_console(op, was, reference, op == LIVERPOOL_STENCIL_REPLACE_OP ? reference : 1u);
}

static void test_random(void) {
    static const uint32_t masks[6] = {0xff, 0xff, 0x0f, 0xf0, 0x80, 0x01};
    uint32_t round;
    uint32_t exact = 0;
    uint32_t apart = 0;
    for (round = 0; round < 200000u; round++) {
        const uint32_t depth_control =
            1u | pick(2) << 1 | pick(8) << 4 | pick(2) << 7 | pick(8) << 8 | pick(8) << 20;
        uint32_t control = 0;
        uint32_t values[2];
        const int is_kept = pick(16) == 0;
        const int has_depth = pick(4) != 0;
        const int kinds = pick(2) ? 16 : 5;
        amdgpu_stencil_face_t faces[2];
        uint32_t f;
        for (f = 0; f < 6u; f++) {
            control |= (pick(2) ? pick((uint32_t)kinds) : 0) << (4u * f);
        }
        for (f = 0; f < 2u; f++) {
            values[f] = pick(256) | masks[pick(6)] << 8 | (pick(8) ? masks[pick(6)] : 0) << 16 |
                        (pick(2) ? pick(256) : pick(3)) << 24;
        }
        amdgpu_stencil_faces(depth_control, control, values[0], values[1], is_kept, has_depth,
                             faces);
        for (f = 0; f < 2u; f++) {
            const uint32_t from = (depth_control >> 7 & 1u) ? f : 0;
            const uint32_t ops = control >> (12u * from);
            const uint32_t func = depth_control >> (from ? 20 : 8) & 7u;
            const uint32_t test = values[from] & 0xffu;
            const uint32_t mask = values[from] >> 8 & 0xffu;
            const uint32_t write = is_kept ? 0 : values[from] >> 16 & 0xffu;
            const uint32_t put = values[from] >> 24;
            const amdgpu_stencil_face_t* const face = &faces[f];
            uint32_t was;
            int depth_passes;
            if (!face->is_exact) {
                continue;
            }
            exact++;
            apart += face->reference != test && face->reference != put;
            for (was = pick(3); was < 256u; was += 1u + pick(5)) {
                for (depth_passes = 0; depth_passes < 2; depth_passes++) {
                    const int passes = compares(func, test & mask, was & mask);
                    const int can_fail =
                        has_depth && (depth_control >> 1 & 1u) && (depth_control >> 4 & 7u) != 7u;
                    const uint32_t op = !passes                       ? ops & 15u
                                        : (depth_passes || !can_fail) ? ops >> 4 & 15u
                                                                      : ops >> 8 & 15u;
                    const uint32_t host_op = !passes                       ? face->fail
                                             : (depth_passes || !can_fail) ? face->pass
                                                                           : face->depth_fail;
                    const uint32_t wanted =
                        (was & ~write) | (of_console(op, was, test, put) & write);
                    const uint32_t got =
                        (was & ~(uint32_t)face->write_mask) |
                        (of_host(host_op, was, face->reference) & face->write_mask);
                    check(compares(face->compare, face->reference & face->compare_mask,
                                   was & face->compare_mask) == passes,
                          "it passes where the console's does");
                    check(got == wanted, "and leaves what that does");
                }
            }
        }
    }
    check(exact > 100000u && apart > 1000u, "most can be had, and some with a value of their own");
}

#define VALUES(test, compare, write, put)                                                          \
    ((uint32_t)(test) | (uint32_t)(compare) << 8 | (uint32_t)(write) << 16 | (uint32_t)(put) << 24)

static void test_by_hand(void) {
    amdgpu_stencil_face_t faces[2];
    const uint32_t equal = 1u | LIVERPOOL_COMPARE_EQUAL << 8;
    const uint32_t replace = LIVERPOOL_STENCIL_REPLACE_OP << 4;
    /* One bit is looked at and another set */
    amdgpu_stencil_faces(equal, replace, VALUES(0x80, 0x80, 0x01, 0x01), 0, 0, 1, faces);
    check(faces[0].is_exact && faces[0].reference == 0x81 &&
              memcmp(&faces[0], &faces[1], sizeof(faces[0])) == 0,
          "a value to compare with and another to write");
    amdgpu_stencil_faces(equal, replace, VALUES(0x80, 0xff, 0xff, 0x01), 0, 0, 1, faces);
    check(!faces[0].is_exact && faces[0].reference == 0x01, "not in the same bits");
    amdgpu_stencil_faces(equal, replace, VALUES(0x80, 0xff, 0xff, 0), 0, 0, 1, faces);
    check(faces[0].is_exact && faces[0].reference == 0x80 &&
              faces[0].pass == LIVERPOOL_STENCIL_ZERO,
          "but nought is no value to be had");
    amdgpu_stencil_faces(1u | LIVERPOOL_COMPARE_ALWAYS << 8, LIVERPOOL_STENCIL_ONES << 4,
                         VALUES(0x12, 0xff, 0xff, 0x01), 0, 0, 1, faces);
    check(faces[0].is_exact && faces[0].reference == 0xff, "ones");
    amdgpu_stencil_faces(1u | LIVERPOOL_COMPARE_ALWAYS << 8, LIVERPOOL_STENCIL_OR << 4,
                         VALUES(0, 0xff, 0xff, 0x24), 0, 0, 1, faces);
    check(faces[0].is_exact && faces[0].write_mask == 0x24 && faces[0].reference == 0x24,
          "some bits set");
    amdgpu_stencil_faces(equal, replace, VALUES(0x80, 0xff, 0xff, 0x01), 0, 1, 1, faces);
    check(faces[0].is_exact && faces[0].reference == 0x80 && faces[0].write_mask == 0 &&
              faces[0].pass == LIVERPOOL_STENCIL_KEEP,
          "nothing when it is only looked at");
}

static int near(float a, float b) {
    return fabs((double)a - b) <= 1e-6 * fabs((double)b);
}

static void test_bias(void) {
    static const float offsets[5] = {0.5f, 32.0f, 3.0f, 48.0f, 5.0f};
    const uint32_t front = 1u << 11;
    const uint32_t back = 1u << 12;
    const uint32_t of_16 = 0xf0u; /* -16 */
    const uint32_t of_24 = 0xe8u;
    const uint32_t of_float = 0xe9u | 1u << 8; /* -23 */
    amdgpu_depth_bias_t bias;
    check(!amdgpu_depth_bias(0, of_16, offsets, 16, &bias), "none");
    check(amdgpu_depth_bias(front, of_16, offsets, 16, &bias) && near(bias.constant, 3.0f) &&
              near(bias.clamp, 0.5f) && near(bias.slope, 2.0f),
          "the front's");
    check(amdgpu_depth_bias(front | back, 0, offsets, 24, &bias) && near(bias.constant, 3.0f),
          "the front's of both, in steps that were not said");
    check(amdgpu_depth_bias(front | back | 1u, of_24, offsets, 24, &bias) &&
              near(bias.constant, 5.0f) && near(bias.slope, 3.0f),
          "the back's when the front is not drawn");
    check(!amdgpu_depth_bias(front | 1u, of_24, offsets, 24, &bias) &&
              !amdgpu_depth_bias(back | 2u, of_24, offsets, 24, &bias),
          "none of a face that is not drawn");
    check(amdgpu_depth_bias(front, of_16, offsets, 24, &bias) && near(bias.constant, 768.0f),
          "steps of 16 bits in a buffer of 24");
    check(amdgpu_depth_bias(front, of_16, offsets, AMDGPU_DEPTH_IS_FLOAT, &bias) &&
              near(bias.constant, 768.0f),
          "and in one of floats");
    check(amdgpu_depth_bias(front, of_float, offsets, AMDGPU_DEPTH_IS_FLOAT, &bias) &&
              near(bias.constant, 3.0f),
          "a float's in one of floats");
    check(amdgpu_depth_bias(front, of_float, offsets, 16, &bias) && near(bias.constant, 3.0f),
          "and in one that has none");
}

int main(void) {
    test_random();
    test_by_hand();
    test_bias();
    if (failures) {
        printf("depth_stencil_test: %d failed\n", failures);
        return 1;
    }
    printf("depth_stencil_test: passed\n");
    return 0;
}
