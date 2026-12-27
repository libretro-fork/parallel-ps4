/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "video_core/amdgpu/depth_stencil.h"

#include <math.h>

#include "video_core/amdgpu/liverpool_values.h"

/* Puts @value there, whatever there was */
static int stencil_puts(uint32_t op, uint32_t test_value, uint32_t op_value, uint32_t* value) {
    switch (op) {
    case LIVERPOOL_STENCIL_ZERO:
        *value = 0;
        return 1;
    case LIVERPOOL_STENCIL_ONES:
        *value = 0xffu;
        return 1;
    case LIVERPOOL_STENCIL_REPLACE_TEST:
        *value = test_value;
        return 1;
    case LIVERPOOL_STENCIL_REPLACE_OP:
        *value = op_value;
        return 1;
    default:
        return 0;
    }
}

/* One that works bit by bit is one of the host's on some of the bits. Returns which, and in *@bits
 * those it changes. */
static uint32_t stencil_of_bits(uint32_t op, uint32_t op_value, uint32_t* bits) {
    switch (op) {
    case LIVERPOOL_STENCIL_AND:
        *bits = ~op_value & 0xffu;
        return LIVERPOOL_STENCIL_ZERO;
    case LIVERPOOL_STENCIL_OR:
        *bits = op_value;
        return LIVERPOOL_STENCIL_ONES;
    case LIVERPOOL_STENCIL_XOR:
        *bits = op_value;
        return LIVERPOOL_STENCIL_INVERT;
    case LIVERPOOL_STENCIL_XNOR:
        *bits = ~op_value & 0xffu;
        return LIVERPOOL_STENCIL_INVERT;
    case LIVERPOOL_STENCIL_NAND:
        /* ones where the value has none, and the others turned over: one of the two at most */
        *bits = 0xffu;
        return op_value == 0xffu
                   ? LIVERPOOL_STENCIL_INVERT
                   : (op_value == 0 ? LIVERPOOL_STENCIL_ONES : LIVERPOOL_STENCIL_NAND);
    case LIVERPOOL_STENCIL_NOR:
        *bits = 0xffu;
        return op_value == 0 ? LIVERPOOL_STENCIL_INVERT
                             : (op_value == 0xffu ? LIVERPOOL_STENCIL_ZERO : LIVERPOOL_STENCIL_NOR);
    default:
        *bits = 0xffu;
        return op;
    }
}

static void stencil_face(uint32_t ops, uint32_t compare, uint32_t ref_mask, int is_kept,
                         int is_depth_tested, amdgpu_stencil_face_t* face) {
    const uint32_t test_value = ref_mask & 0xffu;
    const uint32_t op_value = ref_mask >> 24;
    /* (in the order of what counts most when not all can be had) */
    uint32_t wanted[3];
    uint32_t write_mask = is_kept ? 0 : ref_mask >> 16 & 0xffu;
    uint32_t reference = test_value;
    uint32_t compared;
    uint32_t put = 0;
    int has_put = 0;
    unsigned i;
    face->is_exact = 1;
    face->compare = (uint8_t)compare;
    face->compare_mask = (uint8_t)(ref_mask >> 8);
    compared = compare == LIVERPOOL_COMPARE_ALWAYS || compare == LIVERPOOL_COMPARE_NEVER
                   ? 0
                   : face->compare_mask;
    wanted[0] = compare == LIVERPOOL_COMPARE_NEVER ? (uint32_t)LIVERPOOL_STENCIL_KEEP
                                                   : ops >> 4 & 15u; /* it passes */
    wanted[1] = compare == LIVERPOOL_COMPARE_NEVER || !is_depth_tested
                    ? (uint32_t)LIVERPOOL_STENCIL_KEEP
                    : ops >> 8 & 15u; /* the depth does not */
    wanted[2] = compare == LIVERPOOL_COMPARE_ALWAYS ? (uint32_t)LIVERPOOL_STENCIL_KEEP
                                                    : ops & 15u; /* it does not */

    /* Those that work bit by bit, by what is written: which is the same for all three */
    for (i = 0; i < 3u; i++) {
        uint32_t bits;
        const uint32_t op = stencil_of_bits(wanted[i], op_value, &bits);
        const int is_alone =
            (i == 0 || wanted[0] == wanted[i] || wanted[0] == LIVERPOOL_STENCIL_KEEP) &&
            (i == 1 || wanted[1] == wanted[i] || wanted[1] == LIVERPOOL_STENCIL_KEEP) &&
            (i == 2 || wanted[2] == wanted[i] || wanted[2] == LIVERPOOL_STENCIL_KEEP);
        if (op == wanted[i] && op < LIVERPOOL_STENCIL_AND) {
            continue;
        }
        if (op >= LIVERPOOL_STENCIL_AND ||
            (!is_alone && (bits & write_mask) != write_mask && (bits & write_mask) != 0)) {
            face->is_exact = write_mask == 0;
            wanted[i] = LIVERPOOL_STENCIL_KEEP;
            continue;
        }
        if ((bits & write_mask) == 0) {
            wanted[i] = LIVERPOOL_STENCIL_KEEP;
            continue;
        }
        {
            const uint32_t was = wanted[i];
            unsigned k;
            for (k = i; k < 3u; k++) {
                if (wanted[k] == was) {
                    wanted[k] = op;
                }
            }
            write_mask &= bits;
        }
    }

    for (i = 0; i < 3u; i++) {
        uint32_t value;
        if (write_mask == 0) {
            wanted[i] = LIVERPOOL_STENCIL_KEEP;
        } else if (wanted[i] >= LIVERPOOL_STENCIL_ADD_CLAMP &&
                   wanted[i] != LIVERPOOL_STENCIL_INVERT) {
            /* They count by the value: a host by one */
            if (op_value == 0) {
                wanted[i] = LIVERPOOL_STENCIL_KEEP;
            } else if (op_value != 1u) {
                face->is_exact = 0;
            }
        } else if (stencil_puts(wanted[i], test_value, op_value, &value)) {
            value &= write_mask;
            if (value == 0) {
                wanted[i] = LIVERPOOL_STENCIL_ZERO; /* which takes no value */
                continue;
            }
            wanted[i] = LIVERPOOL_STENCIL_REPLACE_OP;
            if (!has_put) {
                has_put = 1;
                put = value;
            } else if (put != value) {
                face->is_exact = 0;
            }
        }
    }
    if (has_put) {
        reference = put | (test_value & ~write_mask);
        if ((reference ^ test_value) & compared) {
            face->is_exact = 0;
        }
    }
    face->pass = (uint8_t)wanted[0];
    face->depth_fail = (uint8_t)wanted[1];
    face->fail = (uint8_t)wanted[2];
    face->write_mask = (uint8_t)write_mask;
    face->reference = (uint8_t)reference;
}

void amdgpu_stencil_faces(uint32_t depth_control, uint32_t stencil_control, uint32_t front,
                          uint32_t back, int is_kept, int has_depth,
                          amdgpu_stencil_face_t faces[2]) {
    const int is_depth_tested = has_depth && (depth_control >> 1 & 1u) &&
                                (depth_control >> 4 & 7u) != LIVERPOOL_COMPARE_ALWAYS;
    stencil_face(stencil_control & 0xfffu, depth_control >> 8 & 7u, front, is_kept, is_depth_tested,
                 &faces[0]);
    if (depth_control >> 7 & 1u) {
        stencil_face(stencil_control >> 12 & 0xfffu, depth_control >> 20 & 7u, back, is_kept,
                     is_depth_tested, &faces[1]);
    } else {
        faces[1] = faces[0]; /* one test for both */
    }
}

/* How many of the host's steps one of the console's is: that is 2 to the number in the register, or
 * with a float's flag as the depth buffer's floats have them */
static float depth_bias_steps(uint32_t format_control, uint32_t host_bits) {
    const int is_float = (format_control >> 8 & 1u) != 0;
    int power = (int)(format_control & 0xffu);
    if (power > 127) {
        power -= 256;
    }
    if (format_control == 0 || is_float != (host_bits == AMDGPU_DEPTH_IS_FLOAT)) {
        if (format_control == 0 || is_float) {
            return 1.0f; /* never said, or a float's in a buffer that has none */
        }
        /* A float's step is this from a half to one, where most of what is drawn is */
        host_bits = 24u;
    } else if (is_float) {
        host_bits = 23u;
    }
    power += (int)host_bits;
    if (power < -32 || power > 32) {
        return 1.0f;
    }
    return (float)ldexp(1.0, power);
}

int amdgpu_depth_bias(uint32_t polygon_control, uint32_t format_control, const float offsets[5],
                      uint32_t host_bits, amdgpu_depth_bias_t* bias) {
    const int culls_front = (polygon_control & 1u) != 0;
    const int culls_back = (polygon_control & 2u) != 0;
    const int has_front = (polygon_control >> 11 & 1u) != 0;
    const int has_back = (polygon_control >> 12 & 1u) != 0;
    const int has_lines = (polygon_control >> 13 & 1u) != 0; /* and points */
    const int of_back = has_back && (culls_front || !has_front);
    if (!has_lines && !(has_front && !culls_front) && !(has_back && !culls_back)) {
        return 0;
    }
    bias->clamp = offsets[0];
    bias->slope = (of_back ? offsets[3] : offsets[1]) / 16.0f;
    bias->constant =
        (of_back ? offsets[4] : offsets[2]) * depth_bias_steps(format_control, host_bits);
    return 1;
}
