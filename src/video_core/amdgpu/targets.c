/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <math.h>

#include <math/float16.h>

#include "shader_recompiler/gcn_sharp.h"
#include "video_core/amdgpu/data_format.h"
#include "video_core/amdgpu/liverpool_values.h"
#include "video_core/amdgpu/targets.h"

#define SELECT(red, green, blue, alpha)                                                            \
    (uint16_t)(LIVERPOOL_SWIZZLE_##red | LIVERPOOL_SWIZZLE_##green << 3 |                          \
               LIVERPOOL_SWIZZLE_##blue << 6 | LIVERPOOL_SWIZZLE_##alpha << 9)

uint32_t amdgpu_colour_number(const uint32_t words[AMDGPU_COLOUR_WORDS]) {
    const uint32_t number = AMDGPU_COLOUR_NUMBER(words);
    return number == LIVERPOOL_NUMBER_SNORM_NZ ? LIVERPOOL_NUMBER_SRGB : number;
}

/* By the target's order (standard, alternate, and the two reversed) and components */
static uint32_t target_selectors(const uint32_t words[AMDGPU_COLOUR_WORDS]) {
    static const uint16_t orders[4][4] = {
        {SELECT(RED, ZERO, ZERO, ZERO), SELECT(RED, GREEN, ZERO, ZERO),
         SELECT(RED, GREEN, BLUE, ZERO), SELECT(RED, GREEN, BLUE, ALPHA)},
        {SELECT(GREEN, ZERO, ZERO, ZERO), SELECT(RED, ALPHA, ZERO, ZERO),
         SELECT(RED, GREEN, ALPHA, ZERO), SELECT(BLUE, GREEN, RED, ALPHA)},
        {SELECT(BLUE, ZERO, ZERO, ZERO), SELECT(GREEN, RED, ZERO, ZERO),
         SELECT(BLUE, GREEN, RED, ZERO), SELECT(ALPHA, BLUE, GREEN, RED)},
        {SELECT(ALPHA, ZERO, ZERO, ZERO), SELECT(ALPHA, RED, ZERO, ZERO),
         SELECT(ALPHA, GREEN, RED, ZERO), SELECT(ALPHA, RED, GREEN, BLUE)}};
    const uint32_t components = amdgpu_data_formats[AMDGPU_COLOUR_FORMAT(words)].components;
    return orders[AMDGPU_COLOUR_ORDER(words)][components ? components - 1u : 0u];
}

uint32_t amdgpu_colour_selectors(const uint32_t words[AMDGPU_COLOUR_WORDS]) {
    return gcn_map_order(AMDGPU_COLOUR_FORMAT(words), target_selectors(words));
}

/* --- The clear --- */

typedef enum clear_kind { CLEAR_NONE = 0, CLEAR_UNSIGNED, CLEAR_SIGNED, CLEAR_FLOAT } clear_kind_t;

/* A float with @mantissa_bits and five bits of exponent, and no sign */
static float clear_small_float(uint32_t value, uint32_t mantissa_bits) {
    /* As a half, whose mantissa has ten bits */
    return retro_half_to_float((uint16_t)(value << (10u - mantissa_bits)));
}

static float clear_linear(float value) {
    return value <= 0.04045f ? value / 12.92f : (float)pow((value + 0.055f) / 1.055f, 2.4);
}

/* A component of @bits, the lowest of @value */
static void clear_component(uint32_t value, uint32_t bits, uint32_t number, clear_kind_t kind,
                            amdgpu_clear_t* colour, uint32_t at) {
    const uint32_t most = bits < 32u ? (1u << bits) - 1u : ~0u;
    const uint32_t half = 1u << (bits - 1u);
    value &= most;
    if (kind == CLEAR_FLOAT) {
        if (bits == 32u) {
            colour->bits[at] = value;
        } else {
            colour->numbers[at] = bits == 16u ? retro_half_to_float((uint16_t)value)
                                              : clear_small_float(value, bits - 5u);
        }
    } else if (number == LIVERPOOL_NUMBER_UINT || number == LIVERPOOL_NUMBER_SINT) {
        colour->bits[at] = kind == CLEAR_SIGNED && (value & half) ? value | ~most : value;
    } else if (kind == CLEAR_SIGNED) {
        /* The lowest there is is minus one as well */
        const float result =
            (value & half ? (float)value - (float)most - 1.0f : (float)value) / (float)(half - 1u);
        colour->numbers[at] = result < -1.0f ? -1.0f : result;
    } else {
        colour->numbers[at] = (float)value / (float)most;
    }
}

void amdgpu_clear_colour(const uint32_t words[AMDGPU_COLOUR_WORDS], amdgpu_clear_t* colour) {
    /* The bits of each component, the lowest first: as the format's name has them, backwards */
    static const uint8_t bits[LIVERPOOL_FORMAT_4_4_4_4 + 1][4] = {
        {0, 0, 0, 0},   {8, 0, 0, 0},    {16, 0, 0, 0},    {8, 8, 0, 0},    {32, 0, 0, 0},
        {16, 16, 0, 0}, {11, 11, 10, 0}, {10, 11, 11, 0},  {2, 10, 10, 10}, {10, 10, 10, 2},
        {8, 8, 8, 8},   {32, 32, 0, 0},  {16, 16, 16, 16}, {0, 0, 0, 0},    {32, 32, 32, 32},
        {0, 0, 0, 0},   {5, 6, 5, 0},    {5, 5, 5, 1},     {1, 5, 5, 5},    {4, 4, 4, 4}};
    const uint32_t format = AMDGPU_COLOUR_FORMAT(words);
    const uint32_t number = amdgpu_colour_number(words);
    const int is_whole = number == LIVERPOOL_NUMBER_UINT || number == LIVERPOOL_NUMBER_SINT;
    /* (not by the target's order: that is between a shader and what is in memory) */
    const uint32_t selectors = gcn_map_order(format, GCN_SELECTORS_IDENTITY);
    amdgpu_clear_t found;
    clear_kind_t kind = CLEAR_NONE;
    uint32_t shift = 0;
    uint32_t i;
    for (i = 0; i < 4; i++) {
        found.bits[i] = 0;
    }
    if (is_whole) {
        found.bits[3] = 1;
    } else {
        found.numbers[3] = 1.0f;
    }
    switch (number) {
    case LIVERPOOL_NUMBER_UNORM:
    case LIVERPOOL_NUMBER_UINT:
    case LIVERPOOL_NUMBER_SRGB:
        kind = CLEAR_UNSIGNED;
        break;
    case LIVERPOOL_NUMBER_SNORM:
    case LIVERPOOL_NUMBER_SINT:
        kind = CLEAR_SIGNED;
        break;
    case LIVERPOOL_NUMBER_FLOAT:
        kind = CLEAR_FLOAT;
        break;
    default:
        break;
    }
    if (format == LIVERPOOL_FORMAT_10_11_11 || format == LIVERPOOL_FORMAT_11_11_10) {
        kind = CLEAR_FLOAT; /* there are no others */
    } else if (format >= LIVERPOOL_FORMAT_5_6_5) {
        kind = CLEAR_UNSIGNED;
    }
    for (i = 0; format <= LIVERPOOL_FORMAT_4_4_4_4 && kind != CLEAR_NONE && i < 4; i++) {
        const uint32_t wide = bits[format][i];
        uint32_t value = AMDGPU_COLOUR_CLEAR(words, shift / 32u & 1u) >> (shift & 31u);
        if (wide == 0) {
            break;
        }
        if (format == LIVERPOOL_FORMAT_32_32_32_32) {
            /* Two words for four components: the one is of the colour, the other the alpha */
            value = AMDGPU_COLOUR_CLEAR(words, i == 3u);
        }
        if (kind == CLEAR_FLOAT && wide < 10u) {
            break; /* no such thing */
        }
        clear_component(value, wide, number, kind, &found, i);
        shift += wide;
    }
    for (i = 0; i < 4; i++) {
        const uint32_t from = selectors >> (3u * i) & 7u;
        if (from >= LIVERPOOL_SWIZZLE_RED) {
            colour->bits[i] = found.bits[from - LIVERPOOL_SWIZZLE_RED];
        } else if (from == LIVERPOOL_SWIZZLE_ONE && !is_whole) {
            colour->numbers[i] = 1.0f;
        } else {
            colour->bits[i] = from == LIVERPOOL_SWIZZLE_ONE;
        }
        if (number == LIVERPOOL_NUMBER_SRGB && i < 3u) {
            colour->numbers[i] = clear_linear(colour->numbers[i]);
        }
    }
}
