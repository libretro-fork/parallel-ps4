/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "video_core/amdgpu/blend.h"

#include "video_core/amdgpu/liverpool_values.h"

typedef struct blend_part {
    uint32_t source;
    uint32_t func;
    uint32_t target;
} blend_part_t;

/* With an alpha of one */
static uint32_t blend_without_alpha(uint32_t factor) {
    switch (factor) {
    case LIVERPOOL_BLEND_SRC_ALPHA:
        return LIVERPOOL_BLEND_ONE;
    case LIVERPOOL_BLEND_ONE_MINUS_SRC_ALPHA:
        return LIVERPOOL_BLEND_ZERO;
    case LIVERPOOL_BLEND_SRC_ALPHA_SATURATE:
        return LIVERPOOL_BLEND_ONE_MINUS_DST_ALPHA;
    default:
        return factor;
    }
}

/* Of an alpha: a colour's factor is its alpha's there */
static uint32_t blend_of_alpha(uint32_t factor) {
    switch (factor) {
    case LIVERPOOL_BLEND_SRC_COLOR:
        return LIVERPOOL_BLEND_SRC_ALPHA;
    case LIVERPOOL_BLEND_ONE_MINUS_SRC_COLOR:
        return LIVERPOOL_BLEND_ONE_MINUS_SRC_ALPHA;
    case LIVERPOOL_BLEND_DST_COLOR:
        return LIVERPOOL_BLEND_DST_ALPHA;
    case LIVERPOOL_BLEND_ONE_MINUS_DST_COLOR:
        return LIVERPOOL_BLEND_ONE_MINUS_DST_ALPHA;
    case LIVERPOOL_BLEND_SRC_ALPHA_SATURATE:
        return LIVERPOOL_BLEND_ONE;
    case LIVERPOOL_BLEND_CONSTANT_COLOR:
        return LIVERPOOL_BLEND_CONSTANT_ALPHA;
    case LIVERPOOL_BLEND_ONE_MINUS_CONSTANT_COLOR:
        return LIVERPOOL_BLEND_ONE_MINUS_CONSTANT_ALPHA;
    case LIVERPOOL_BLEND_SRC1_COLOR:
        return LIVERPOOL_BLEND_SRC1_ALPHA;
    case LIVERPOOL_BLEND_INV_SRC1_COLOR:
        return LIVERPOOL_BLEND_INV_SRC1_ALPHA;
    default:
        return factor;
    }
}

/* A least or most, which the console takes of the two each times its factor, and a host of the two
 * as they are */
static void blend_least_or_most(blend_part_t* part, uint32_t number_format, int* is_exact) {
    const int has_source = part->source != LIVERPOOL_BLEND_ZERO;
    const int has_target = part->target != LIVERPOOL_BLEND_ZERO;
    if (part->func != LIVERPOOL_BLEND_FUNC_MIN && part->func != LIVERPOOL_BLEND_FUNC_MAX) {
        return;
    }
    if ((number_format == LIVERPOOL_NUMBER_UNORM || number_format == LIVERPOOL_NUMBER_SRGB) &&
        !(has_source && has_target)) {
        /* Of nought to one and nothing: the most is the one, the least is nothing. The sum takes
         * its factors. */
        if (part->func == LIVERPOOL_BLEND_FUNC_MIN) {
            part->source = LIVERPOOL_BLEND_ZERO;
            part->target = LIVERPOOL_BLEND_ZERO;
        }
        part->func = LIVERPOOL_BLEND_FUNC_ADD;
        return;
    }
    if (part->source != LIVERPOOL_BLEND_ONE || part->target != LIVERPOOL_BLEND_ONE) {
        *is_exact = 0;
    }
    part->source = LIVERPOOL_BLEND_ONE;
    part->target = LIVERPOOL_BLEND_ONE;
}

static int blend_is_none(const blend_part_t* part) {
    return part->source == LIVERPOOL_BLEND_ONE && part->target == LIVERPOOL_BLEND_ZERO &&
           (part->func == LIVERPOOL_BLEND_FUNC_ADD || part->func == LIVERPOOL_BLEND_FUNC_SUBTRACT);
}

uint32_t amdgpu_blend_of(uint32_t control, int has_alpha, int is_squared, uint32_t number_format,
                         int* is_exact) {
    blend_part_t colour;
    blend_part_t alpha;
    *is_exact = 1;
    if (!AMDGPU_BLEND_IS_ON(control)) {
        return 0;
    }
    colour.source = AMDGPU_BLEND_SOURCE(control);
    colour.func = AMDGPU_BLEND_FUNC(control);
    colour.target = AMDGPU_BLEND_TARGET(control);
    if (AMDGPU_BLEND_IS_SEPARATE(control)) {
        alpha.source = AMDGPU_BLEND_ALPHA_SOURCE(control);
        alpha.func = AMDGPU_BLEND_ALPHA_FUNC(control);
        alpha.target = AMDGPU_BLEND_ALPHA_TARGET(control);
    } else {
        alpha = colour;
    }
    if (is_squared) {
        colour.source = LIVERPOOL_BLEND_ONE;
        colour.target = LIVERPOOL_BLEND_ONE;
    }
    alpha.source = blend_of_alpha(alpha.source);
    alpha.target = blend_of_alpha(alpha.target);
    if (!has_alpha) {
        colour.source = blend_without_alpha(colour.source);
        colour.target = blend_without_alpha(colour.target);
        alpha.source = blend_without_alpha(alpha.source);
        alpha.target = blend_without_alpha(alpha.target);
    }
    blend_least_or_most(&colour, number_format, is_exact);
    blend_least_or_most(&alpha, number_format, is_exact);
    if (blend_is_none(&colour) && blend_is_none(&alpha)) {
        return 0;
    }
    return colour.source | colour.func << 5 | colour.target << 8 | alpha.source << 16 |
           alpha.func << 21 | alpha.target << 24 | 1u << 29 | 1u << 30;
}
