/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* A target's blend as a host is given it (blend.h) against the console's, worked out in numbers:
 * every factor and operation, for a colour and for its alpha. */

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "video_core/amdgpu/blend.h"
#include "video_core/amdgpu/liverpool_values.h"
#include "video_core/renderer_vulkan/liverpool_vk.h"

static int failures;

static void check(int ok, const char* what) {
    if (!ok) {
        if (failures < 20) {
            printf("blend_test: FAILED: %s\n", what);
        }
        failures++;
    }
}

typedef struct texels {
    double source[2]; /* a component of the colour, and the alpha */
    double second[2];
    double target[2];
    double constant[2];
} texels_t;

/* What a factor is for the colour (@at 0) or the alpha */
static double factor_of(uint32_t factor, const texels_t* t, int at) {
    switch (factor) {
    case LIVERPOOL_BLEND_ZERO:
        return 0;
    case LIVERPOOL_BLEND_SRC_COLOR:
        return t->source[at];
    case LIVERPOOL_BLEND_ONE_MINUS_SRC_COLOR:
        return 1 - t->source[at];
    case LIVERPOOL_BLEND_SRC_ALPHA:
        return t->source[1];
    case LIVERPOOL_BLEND_ONE_MINUS_SRC_ALPHA:
        return 1 - t->source[1];
    case LIVERPOOL_BLEND_DST_ALPHA:
        return t->target[1];
    case LIVERPOOL_BLEND_ONE_MINUS_DST_ALPHA:
        return 1 - t->target[1];
    case LIVERPOOL_BLEND_DST_COLOR:
        return t->target[at];
    case LIVERPOOL_BLEND_ONE_MINUS_DST_COLOR:
        return 1 - t->target[at];
    case LIVERPOOL_BLEND_SRC_ALPHA_SATURATE:
        return at ? 1 : (t->source[1] < 1 - t->target[1] ? t->source[1] : 1 - t->target[1]);
    case LIVERPOOL_BLEND_CONSTANT_COLOR:
        return t->constant[at];
    case LIVERPOOL_BLEND_ONE_MINUS_CONSTANT_COLOR:
        return 1 - t->constant[at];
    case LIVERPOOL_BLEND_SRC1_COLOR:
        return t->second[at];
    case LIVERPOOL_BLEND_INV_SRC1_COLOR:
        return 1 - t->second[at];
    case LIVERPOOL_BLEND_SRC1_ALPHA:
        return t->second[1];
    case LIVERPOOL_BLEND_INV_SRC1_ALPHA:
        return 1 - t->second[1];
    case LIVERPOOL_BLEND_CONSTANT_ALPHA:
        return t->constant[1];
    case LIVERPOOL_BLEND_ONE_MINUS_CONSTANT_ALPHA:
        return 1 - t->constant[1];
    default:
        return 1;
    }
}

/* @scales: a least or most is of what was scaled, as the console has it */
static double blend(uint32_t source, uint32_t func, uint32_t target, const texels_t* t, int at,
                    int scales) {
    const int is_least_or_most =
        func == LIVERPOOL_BLEND_FUNC_MIN || func == LIVERPOOL_BLEND_FUNC_MAX;
    double a = t->source[at];
    double b = t->target[at];
    if (scales || !is_least_or_most) {
        a *= factor_of(source, t, at);
        b *= factor_of(target, t, at);
    }
    switch (func) {
    case LIVERPOOL_BLEND_FUNC_SUBTRACT:
        return a - b;
    case LIVERPOOL_BLEND_FUNC_REVERSE_SUBTRACT:
        return b - a;
    case LIVERPOOL_BLEND_FUNC_MIN:
        return a < b ? a : b;
    case LIVERPOOL_BLEND_FUNC_MAX:
        return a > b ? a : b;
    default:
        return a + b;
    }
}

static void console(uint32_t word, const texels_t* t, double out[2]) {
    const int is_separate = AMDGPU_BLEND_IS_SEPARATE(word);
    out[0] = blend(AMDGPU_BLEND_SOURCE(word), AMDGPU_BLEND_FUNC(word), AMDGPU_BLEND_TARGET(word), t,
                   0, 1);
    out[1] = is_separate ? blend(AMDGPU_BLEND_ALPHA_SOURCE(word), AMDGPU_BLEND_ALPHA_FUNC(word),
                                 AMDGPU_BLEND_ALPHA_TARGET(word), t, 1, 1)
                         : blend(AMDGPU_BLEND_SOURCE(word), AMDGPU_BLEND_FUNC(word),
                                 AMDGPU_BLEND_TARGET(word), t, 1, 1);
}

static void host(uint32_t word, const texels_t* t, double out[2]) {
    if (!AMDGPU_BLEND_IS_ON(word)) {
        out[0] = t->source[0];
        out[1] = t->source[1];
        return;
    }
    check(AMDGPU_BLEND_IS_SEPARATE(word) == 1u, "the alpha's part is said");
    out[0] = blend(AMDGPU_BLEND_SOURCE(word), AMDGPU_BLEND_FUNC(word), AMDGPU_BLEND_TARGET(word), t,
                   0, 0);
    out[1] = blend(AMDGPU_BLEND_ALPHA_SOURCE(word), AMDGPU_BLEND_ALPHA_FUNC(word),
                   AMDGPU_BLEND_ALPHA_TARGET(word), t, 1, 0);
}

static void test_all(void) {
    /* (a target of floats can hold less than nought and more than one) */
    static const texels_t unit = {{0.3, 0.6}, {0.8, 0.1}, {0.45, 0.25}, {0.2, 0.9}};
    static const texels_t wide = {{-1.5, 0.6}, {0.8, 0.1}, {2.5, 0.25}, {0.2, 0.9}};
    uint32_t i;
    uint32_t kept = 0;
    uint32_t none = 0;
    for (i = 0; i < 21u * 5u * 21u * 8u * 6u; i++) {
        const uint32_t source = i % 21u;
        const uint32_t func = i / 21u % 5u;
        const uint32_t target = i / 105u % 21u;
        const int has_alpha = i / 2205u % 2u != 0;
        const int is_wide = i / 4410u % 2u != 0;
        const int is_separate = i / 8820u % 2u != 0;
        const uint32_t other = i / 17640u % 6u; /* the alpha's, when it is by itself */
        uint32_t word = source | func << 5 | target << 8 | 1u << 30;
        texels_t t = is_wide ? wide : unit;
        double wanted[2];
        double got[2];
        uint32_t made;
        uint32_t again;
        int is_exact;
        if (is_separate) {
            word |= other << 16 | (i % 5u) << 21 | (source * 5u + other) % 21u << 24 | 1u << 29;
        }
        made =
            amdgpu_blend_of(word, has_alpha, 0,
                            is_wide ? LIVERPOOL_NUMBER_FLOAT : LIVERPOOL_NUMBER_UNORM, &is_exact);
        none += made == 0;
        if (!is_exact) {
            continue;
        }
        kept++;
        if (!has_alpha) {
            /* The console takes it for one, whatever the shader has there; and a host has that */
            t.source[1] = 1;
            console(word, &t, wanted);
            t.source[1] = 0.6;
            host(made, &t, got);
            check(fabs(got[0] - wanted[0]) < 1e-12, "a colour with no alpha beside it");
            continue;
        }
        console(word, &t, wanted);
        host(made, &t, got);
        check(fabs(got[0] - wanted[0]) < 1e-12 && fabs(got[1] - wanted[1]) < 1e-12,
              "a blend comes to what the console's does");
        again = amdgpu_blend_of(
            made, 1, 0, is_wide ? LIVERPOOL_NUMBER_FLOAT : LIVERPOOL_NUMBER_UNORM, &is_exact);
        check(again == made && is_exact, "and is itself when it is asked for again");
    }
    check(kept > 50000u && none > 10u, "most of them");
}

static void test_by_hand(void) {
    const uint32_t on = 1u << 30;
    const uint32_t usual =
        LIVERPOOL_BLEND_SRC_ALPHA | LIVERPOOL_BLEND_ONE_MINUS_SRC_ALPHA << 8 | on;
    VkPipelineColorBlendAttachmentState state;
    int is_exact;
    uint32_t blend_word;
    check(amdgpu_blend_of(usual & ~on, 1, 0, LIVERPOOL_NUMBER_UNORM, &is_exact) == 0, "off");
    check(amdgpu_blend_of(LIVERPOOL_BLEND_ONE | on, 1, 0, LIVERPOOL_NUMBER_UNORM, &is_exact) == 0,
          "the source alone is no blend");
    check(amdgpu_blend_of(usual, 1, 0, LIVERPOOL_NUMBER_UNORM, &is_exact) ==
              amdgpu_blend_of(usual | 1u << 29 | LIVERPOOL_BLEND_SRC_COLOR << 16 |
                                  (uint32_t)LIVERPOOL_BLEND_ONE_MINUS_SRC_COLOR << 24,
                              1, 0, LIVERPOOL_NUMBER_UNORM, &is_exact),
          "the same said in two ways");
    check(amdgpu_blend_of(usual, 0, 0, LIVERPOOL_NUMBER_UNORM, &is_exact) == 0,
          "and none of what covers all");
    /* The least of squares, squared by the shader */
    blend_word = amdgpu_blend_of(LIVERPOOL_BLEND_SRC_COLOR | LIVERPOOL_BLEND_FUNC_MIN << 5 |
                                     LIVERPOOL_BLEND_DST_COLOR << 8 | 1u << 29 |
                                     LIVERPOOL_BLEND_ONE << 16 | on,
                                 1, 1, LIVERPOOL_NUMBER_FLOAT, &is_exact);
    check(is_exact && AMDGPU_BLEND_SOURCE(blend_word) == LIVERPOOL_BLEND_ONE &&
              AMDGPU_BLEND_TARGET(blend_word) == LIVERPOOL_BLEND_ONE &&
              AMDGPU_BLEND_FUNC(blend_word) == LIVERPOOL_BLEND_FUNC_MIN,
          "the least of squares");
    blend_word = amdgpu_blend_of(usual, 1, 0, LIVERPOOL_NUMBER_UNORM, &is_exact);
    liverpool_vk_blend(blend_word, 5u, &state);
    check(state.blendEnable && state.srcColorBlendFactor == VK_BLEND_FACTOR_SRC_ALPHA &&
              state.dstColorBlendFactor == VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA &&
              state.colorBlendOp == VK_BLEND_OP_ADD &&
              state.srcAlphaBlendFactor == VK_BLEND_FACTOR_SRC_ALPHA &&
              state.dstAlphaBlendFactor == VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA &&
              state.alphaBlendOp == VK_BLEND_OP_ADD && state.colorWriteMask == 5u,
          "as Vulkan has it");
    liverpool_vk_blend(0, 15u, &state);
    check(!state.blendEnable && state.colorWriteMask == 15u, "and none");
}

int main(void) {
    test_all();
    test_by_hand();
    if (failures) {
        printf("blend_test: %d failed\n", failures);
        return 1;
    }
    printf("blend_test: passed\n");
    return 0;
}
