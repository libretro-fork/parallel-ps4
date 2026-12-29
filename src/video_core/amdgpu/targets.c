/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <math.h>
#include <string.h>

#include <math/float16.h>

#include "shader_recompiler/gcn_sharp.h"
#include "video_core/amdgpu/data_format.h"
#include "video_core/amdgpu/liverpool_values.h"
#include "video_core/amdgpu/registers.h"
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

#define TARGETS_SMALL_TEXELS (256u * 256u)

int amdgpu_targets_are_small(const uint32_t* regs) {
    const uint32_t* const depth = regs + AMDGPU_REG_DEPTH_BUFFER;
    const uint32_t mask = regs[AMDGPU_REG_COLOR_TARGET_MASK];
    int has_any = 0;
    uint32_t i;
    /* (CB_COLOR_CONTROL's mode: 0 has no colour written) */
    if ((regs[AMDGPU_REG_COLOR_CONTROL] >> 4 & 7u) != 0) {
        for (i = 0; i < 8; i++) {
            const uint32_t* const colour =
                regs + AMDGPU_REG_COLOR_BUFFERS + i * AMDGPU_COLOUR_WORDS;
            if (colour[0] == 0 || AMDGPU_COLOUR_FORMAT(colour) == 0 || (mask >> i * 4 & 15u) == 0) {
                continue;
            }
            has_any = 1;
            /* (the height is what its tiles of 8 by 8 make with the pitch, rounded down) */
            if ((uint64_t)AMDGPU_COLOUR_PITCH(colour) *
                    (AMDGPU_COLOUR_TILES(colour) * 64u / AMDGPU_COLOUR_PITCH(colour)) >
                TARGETS_SMALL_TEXELS) {
                return 0;
            }
        }
    }
    if ((AMDGPU_DEPTH_ADDRESS(depth, 0) != 0 && AMDGPU_DEPTH_FORMAT(depth) != 0) ||
        (AMDGPU_DEPTH_STENCIL(depth, 0) != 0 && AMDGPU_DEPTH_STENCIL_FORMAT(depth) != 0)) {
        has_any = 1;
        if ((uint64_t)AMDGPU_DEPTH_PITCH(depth) * AMDGPU_DEPTH_HEIGHT(depth) >
            TARGETS_SMALL_TEXELS) {
            return 0;
        }
    }
    return has_any;
}

int amdgpu_targets_write_depth_at(const uint32_t* regs, uint64_t address) {
    const uint32_t* const depth = regs + AMDGPU_REG_DEPTH_BUFFER;
    const uint32_t primitive = regs[AMDGPU_REG_PRIMITIVE_TYPE];
    const uint32_t polygon = regs[AMDGPU_REG_POLYGON_CONTROL];
    /* (PA_SU_SC_MODE_CNTL: the front's mode counts where modes are on at all) */
    const uint32_t mode = (polygon >> 3 & 3u) ? (polygon >> 5 & 7u) : LIVERPOOL_POLYGON_FILL;
    if (regs[AMDGPU_REG_STAGE_ENABLE] != 0) {
        return 0;
    }
    if (primitive != LIVERPOOL_PRIMITIVE_TRIANGLE_LIST &&
        primitive != LIVERPOOL_PRIMITIVE_TRIANGLE_STRIP &&
        primitive != LIVERPOOL_PRIMITIVE_TRIANGLE_FAN) {
        return 0;
    }
    /* (DB_DEPTH_CONTROL: bit 1 tests depth, bit 2 writes it; DB_RENDER_CONTROL: bit 0 clears) */
    if (mode != LIVERPOOL_POLYGON_FILL || (regs[AMDGPU_REG_DEPTH_CONTROL] & 6u) != 6u ||
        (regs[AMDGPU_REG_DEPTH_RENDER_CONTROL] & 1u) != 0) {
        return 0;
    }
    return AMDGPU_DEPTH_ADDRESS(depth, 0) != 0 && AMDGPU_DEPTH_FORMAT(depth) != 0 &&
           AMDGPU_DEPTH_ADDRESS(depth, 0) == address && AMDGPU_DEPTH_SAMPLES(depth) == 1;
}

static int targets_has_depth(const uint32_t* depth, int is_written) {
    return AMDGPU_DEPTH_ADDRESS(depth, is_written) != 0 && AMDGPU_DEPTH_FORMAT(depth) != 0;
}

static int targets_has_stencil(const uint32_t* depth, int is_written) {
    return AMDGPU_DEPTH_STENCIL(depth, is_written) != 0 && AMDGPU_DEPTH_STENCIL_FORMAT(depth) != 0;
}

int amdgpu_special_draw(const uint32_t* regs, amdgpu_special_draw_info_t* info) {
    const uint32_t* const depth = regs + AMDGPU_REG_DEPTH_BUFFER;
    const uint32_t* const colour = regs + AMDGPU_REG_COLOR_BUFFERS;
    /* CB_COLOR_CONTROL's mode */
    const uint32_t mode = regs[AMDGPU_REG_COLOR_CONTROL] >> 4 & 7u;
    /* DB_RENDER_CONTROL: bit 2 copies depth, bit 3 stencil, of the sample in bits 8 to 11 */
    const uint32_t control = regs[AMDGPU_REG_DEPTH_RENDER_CONTROL];
    /* DB_RENDER_OVERRIDE: bits 27 and 28 say depth and stencil are to be written, bits 29 and 30
     * that they are as they should be */
    const uint32_t forced = regs[AMDGPU_REG_DEPTH_RENDER_OVERRIDE];
    memset(info, 0, sizeof(*info));
    if (mode == 2u) {
        return AMDGPU_SPECIAL_DRAW_FAST_CLEAR_OUT;
    }
    if (mode == 5u) {
        return AMDGPU_SPECIAL_DRAW_FMASK_OUT;
    }
    if (mode == 3u) {
        return AMDGPU_SPECIAL_DRAW_RESOLVE;
    }
    if (regs[AMDGPU_REG_PRIMITIVE_TYPE] == (uint32_t)LIVERPOOL_PRIMITIVE_NONE) {
        return AMDGPU_SPECIAL_DRAW_NO_PRIMITIVE;
    }
    if ((control >> 2 & 3u) != 0 && colour[0] != 0 && AMDGPU_COLOUR_FORMAT(colour) != 0 &&
        AMDGPU_DEPTH_SAMPLES(depth) > 1u) {
        const uint32_t mask = regs[AMDGPU_REG_COLOR_TARGET_MASK] & 15u;
        info->is_depth = (uint8_t)((control >> 2 & 1u) && (mask & 1u));
        info->is_stencil = (uint8_t)(!info->is_depth && (control >> 3 & 1u) && (mask & 2u));
        info->has_source =
            (uint8_t)(info->is_depth ? targets_has_depth(depth, 0)
                                     : info->is_stencil && targets_has_stencil(depth, 0));
        info->sample = (uint8_t)(control >> 8 & 15u);
        return AMDGPU_SPECIAL_DRAW_DEPTH_TO_COLOUR;
    }
    if (mode == 0) {
        info->is_depth =
            (uint8_t)((forced >> 27 & 1u) && (forced >> 29 & 1u) && targets_has_depth(depth, 0) &&
                      targets_has_depth(depth, 1) &&
                      AMDGPU_DEPTH_ADDRESS(depth, 0) != AMDGPU_DEPTH_ADDRESS(depth, 1));
        info->is_stencil =
            (uint8_t)((forced >> 28 & 1u) && (forced >> 30 & 1u) && targets_has_stencil(depth, 0) &&
                      targets_has_stencil(depth, 1) &&
                      AMDGPU_DEPTH_STENCIL(depth, 0) != AMDGPU_DEPTH_STENCIL(depth, 1));
        if (info->is_depth || info->is_stencil) {
            return AMDGPU_SPECIAL_DRAW_DEPTH_COPY;
        }
    }
    return AMDGPU_SPECIAL_DRAW_NONE;
}

unsigned amdgpu_targets_written(const uint32_t* regs, uint64_t addresses[AMDGPU_TARGETS_WRITTEN]) {
    const uint32_t* const depth = regs + AMDGPU_REG_DEPTH_BUFFER;
    const uint32_t mask = regs[AMDGPU_REG_COLOR_TARGET_MASK];
    unsigned count = 0;
    uint32_t i;
    memset(addresses, 0, AMDGPU_TARGETS_WRITTEN * sizeof(addresses[0]));
    if ((regs[AMDGPU_REG_COLOR_CONTROL] >> 4 & 7u) != 0) {
        for (i = 0; i < 8; i++) {
            const uint32_t* const colour =
                regs + AMDGPU_REG_COLOR_BUFFERS + i * AMDGPU_COLOUR_WORDS;
            if (colour[0] == 0 || AMDGPU_COLOUR_FORMAT(colour) == 0 || (mask >> i * 4 & 15u) == 0) {
                continue;
            }
            /* (one that is not tiled at all may start within its first 256 bytes) */
            addresses[i] =
                AMDGPU_COLOUR_BASE(colour) |
                (AMDGPU_COLOUR_IS_LINEAR_GENERAL(colour) ? AMDGPU_COLOUR_FIRST_SLICE(colour) & 0xFFu
                                                         : 0u);
            count++;
        }
    }
    if (targets_has_depth(depth, 0)) {
        addresses[8] = AMDGPU_DEPTH_ADDRESS(depth, 0);
        count++;
    } else if (targets_has_stencil(depth, 0)) {
        addresses[8] = AMDGPU_DEPTH_STENCIL(depth, 0);
        count++;
    }
    return count;
}

uint32_t amdgpu_targets_depth_writes(const uint32_t* regs) {
    /* DB_DEPTH_CONTROL: bit 0 tests stencil, bit 1 depth, bit 2 writes depth. DB_RENDER_CONTROL:
     * bit 1 clears stencil */
    const uint32_t tests = regs[AMDGPU_REG_DEPTH_CONTROL];
    uint32_t writes = 0;
    if ((tests & 6u) == 6u) {
        writes |= AMDGPU_TARGETS_WRITES_DEPTH;
    }
    if ((tests & 1u) || (regs[AMDGPU_REG_DEPTH_RENDER_CONTROL] & 2u)) {
        writes |= AMDGPU_TARGETS_WRITES_STENCIL;
    }
    return writes;
}

uint32_t amdgpu_targets_depth_clears(const uint32_t* regs) {
    /* DB_RENDER_CONTROL: bit 0 clears depth, bit 1 stencil */
    const uint32_t control = regs[AMDGPU_REG_DEPTH_RENDER_CONTROL];
    uint32_t clears = 0;
    if ((control & 1u) && (regs[AMDGPU_REG_DEPTH_CONTROL] & 6u) == 6u) {
        clears |= AMDGPU_TARGETS_WRITES_DEPTH;
    }
    if (control & 2u) {
        clears |= AMDGPU_TARGETS_WRITES_STENCIL;
    }
    return clears;
}
