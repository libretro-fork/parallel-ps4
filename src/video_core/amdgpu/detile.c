/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "video_core/amdgpu/detile.h"

#include <string.h>

#define DETILE_SIDE 8u       /* a tile's */
#define DETILE_INTERLEAVE 8u /* bits: 256 bytes of a pipe before the next */
#define DETILE_PIECES 256u   /* piece addresses kept at once */
#define DETILE_MAX_RUN 16u   /* tiles */

enum { DETILE_DISPLAY = 0, DETILE_THIN = 1, DETILE_DEPTH = 2 };
enum { DETILE_PIPE_P2 = 0, DETILE_PIPE_P8_32X32_8X16 = 10, DETILE_PIPE_P8_32X32_16X16 = 12 };
/* Array modes, by what they do to the address */
#define DETILE_MODE_BIT(mode) (1u << (mode))
#define DETILE_MODES_2D (DETILE_MODE_BIT(4) | DETILE_MODE_BIT(7) | DETILE_MODE_BIT(8))
#define DETILE_MODES_3D (DETILE_MODE_BIT(12) | DETILE_MODE_BIT(13) | DETILE_MODE_BIT(14))
#define DETILE_MODES_SPLIT                                                                         \
    (DETILE_MODE_BIT(4) | DETILE_MODE_BIT(12) | DETILE_MODE_BIT(6) | DETILE_MODE_BIT(11))
#define DETILE_MODES_PRT                                                                           \
    (DETILE_MODE_BIT(5) | DETILE_MODE_BIT(6) | DETILE_MODE_BIT(9) | DETILE_MODE_BIT(10) |          \
     DETILE_MODE_BIT(11) | DETILE_MODE_BIT(15))

static int detile_has_mode(const detile_t* t, uint32_t modes) {
    return (modes >> t->array_mode & 1u) != 0;
}

int detile_init(detile_t* t, uint32_t bits, int is_macro, const uint32_t params[12],
                uint32_t bank_swizzle) {
    uint32_t tile_bytes;
    uint32_t split;
    uint32_t aspect;
    memset(t, 0, sizeof(*t));
    if (params[0] != 1 || (bits != 8 && bits != 16 && bits != 32 && bits != 64 && bits != 128)) {
        return 0;
    }
    t->bits = bits;
    t->texel_bytes = bits / 8;
    t->micro_tile_mode = params[1];
    t->thickness = params[2];
    if (t->thickness != 1 && t->thickness != 4 && t->thickness != 8) {
        return 0;
    }
    if (!is_macro) {
        return 1;
    }
    t->is_macro = 1;
    t->array_mode = params[4];
    t->pipe_config = params[5];
    t->bank_width = params[6];
    t->bank_height = params[7];
    t->num_banks = params[8];
    t->bank_bits = params[9];
    split = params[10];
    aspect = params[11];
    t->num_pipes = t->pipe_config == DETILE_PIPE_P2 ? 2 : 8;
    t->pipe_bits = t->pipe_config == DETILE_PIPE_P2 ? 1 : 3;
    t->bank_swizzle = bank_swizzle;
    if (t->array_mode > 15 || !t->bank_width || !t->bank_height || !t->num_banks || !aspect ||
        split < 64) {
        return 0;
    }
    tile_bytes = DETILE_SIDE * DETILE_SIDE * t->thickness * t->texel_bytes;
    t->slices_per_tile = 1;
    t->split_bytes = tile_bytes;
    if (tile_bytes > split && t->thickness == 1) {
        t->slices_per_tile = tile_bytes / split;
        t->split_bytes = split;
    }
    t->macro_pitch = DETILE_SIDE * t->bank_width * t->num_pipes * aspect;
    t->macro_height = DETILE_SIDE * t->bank_height * t->num_banks / aspect;
    t->macro_bytes = t->split_bytes * (t->macro_pitch / DETILE_SIDE) *
                     (t->macro_height / DETILE_SIDE) / (t->num_pipes * t->num_banks);
    return t->macro_height >= DETILE_SIDE && t->macro_bytes != 0;
}

/* Where each texel of a tile is in it, in bytes: slice @z of the tile's. The bits of the
 * texel's number are x's, y's and z's, in an order of the kind of image. */
static void detile_order(const detile_t* t, uint32_t thickness, uint32_t z, uint16_t order[64]) {
    /* Each a digit pair: 0x for x, 1y for y, 2z for z, and which bit of it; lowest first */
    static const uint8_t display[5][6] = {
        {0x00, 0x01, 0x02, 0x11, 0x10, 0x12}, /* 8 bits */
        {0x00, 0x01, 0x02, 0x10, 0x11, 0x12}, /* 16 */
        {0x00, 0x01, 0x10, 0x02, 0x11, 0x12}, /* 32 */
        {0x00, 0x10, 0x01, 0x02, 0x11, 0x12}, /* 64 */
        {0x00, 0x10, 0x01, 0x11, 0x02, 0x12}, /* 128 */
    };
    static const uint8_t thin[6] = {0x00, 0x10, 0x01, 0x11, 0x02, 0x12};
    static const uint8_t thick[3][9] = {
        {0x00, 0x10, 0x01, 0x11, 0x20, 0x21, 0x02, 0x12, 0x22}, /* 8 and 16 bits */
        {0x00, 0x10, 0x01, 0x20, 0x11, 0x21, 0x02, 0x12, 0x22}, /* 32 */
        {0x00, 0x10, 0x20, 0x01, 0x11, 0x21, 0x02, 0x12, 0x22}, /* 64 and 128 */
    };
    const uint8_t* bits;
    uint32_t count = 6;
    uint32_t i;
    uint32_t b;
    if (t->micro_tile_mode == DETILE_DISPLAY) {
        bits = display[t->bits == 8    ? 0
                       : t->bits == 16 ? 1
                       : t->bits == 32 ? 2
                       : t->bits == 64 ? 3
                                       : 4];
    } else if (t->micro_tile_mode == DETILE_THIN || t->micro_tile_mode == DETILE_DEPTH) {
        bits = thin;
    } else {
        bits = t->bits <= 16 ? thick[0] : t->bits == 32 ? thick[1] : thick[2];
        count = thickness == 8 ? 9 : 8;
    }
    for (i = 0; i < 64; ++i) {
        uint32_t at[3];
        uint32_t number = 0;
        at[0] = i & 7;
        at[1] = i >> 3;
        at[2] = z;
        for (b = 0; b < count; ++b) {
            number |= (at[bits[b] >> 4] >> (bits[b] & 15) & 1u) << b;
        }
        order[i] = (uint16_t)(number * t->texel_bytes);
    }
}

#define DETILE_BIT(v, n) ((v) >> (n) & 1u)

static uint32_t detile_pipe(const detile_t* t, uint32_t tile_x, uint32_t tile_y, uint32_t slice) {
    const uint32_t x3 = DETILE_BIT(tile_x, 0), x4 = DETILE_BIT(tile_x, 1),
                   x5 = DETILE_BIT(tile_x, 2);
    const uint32_t y3 = DETILE_BIT(tile_y, 0), y4 = DETILE_BIT(tile_y, 1),
                   y5 = DETILE_BIT(tile_y, 2);
    uint32_t pipe = 0;
    switch (t->pipe_config) {
    case DETILE_PIPE_P2:
        pipe = x3 ^ y3;
        break;
    case DETILE_PIPE_P8_32X32_8X16:
        pipe = (x4 ^ y3 ^ x5) | (x3 ^ y4) << 1 | (x5 ^ y5) << 2;
        break;
    case DETILE_PIPE_P8_32X32_16X16:
        pipe = (x3 ^ y3 ^ x4) | (x4 ^ y4) << 1 | (x5 ^ y5) << 2;
        break;
    default:
        break;
    }
    if (detile_has_mode(t, DETILE_MODES_3D)) {
        const uint32_t step = t->num_pipes / 2 > 2 ? t->num_pipes / 2 - 1 : 1;
        pipe ^= slice / t->thickness * step & (t->num_pipes - 1);
    }
    return pipe;
}

static uint32_t detile_bank(const detile_t* t, uint32_t tile_x, uint32_t tile_y, uint32_t slice,
                            uint32_t split_slice) {
    const uint32_t tx = tile_x / (t->bank_width * t->num_pipes);
    const uint32_t ty = tile_y / t->bank_height;
    const uint32_t x3 = DETILE_BIT(tx, 0), x4 = DETILE_BIT(tx, 1), x5 = DETILE_BIT(tx, 2),
                   x6 = DETILE_BIT(tx, 3);
    const uint32_t y3 = DETILE_BIT(ty, 0), y4 = DETILE_BIT(ty, 1), y5 = DETILE_BIT(ty, 2),
                   y6 = DETILE_BIT(ty, 3);
    uint32_t bank = 0;
    uint32_t rotation = 0;
    switch (t->num_banks) {
    case 16:
        bank = (x3 ^ y6) | (x4 ^ y5 ^ y6) << 1 | (x5 ^ y4) << 2 | (x6 ^ y3) << 3;
        break;
    case 8:
        bank = (x3 ^ y5) | (x4 ^ y4 ^ y5) << 1 | (x5 ^ y3) << 2;
        break;
    case 4:
        bank = (x3 ^ y4) | (x4 ^ y3) << 1;
        break;
    case 2:
        bank = x3 ^ y3;
        break;
    default:
        break;
    }
    if (detile_has_mode(t, DETILE_MODES_2D)) {
        rotation = slice / t->thickness * (t->num_banks / 2 - 1);
    } else if (detile_has_mode(t, DETILE_MODES_3D)) {
        const uint32_t step = t->num_pipes / 2 > 2 ? t->num_pipes / 2 - 1 : 1;
        rotation = slice / t->thickness * step / t->num_pipes;
    }
    bank ^= t->bank_swizzle + rotation;
    if (detile_has_mode(t, DETILE_MODES_SPLIT)) {
        bank ^= split_slice * (t->num_banks / 2 + 1);
    }
    return bank & (t->num_banks - 1);
}

/* Where the @count pieces of @piece bytes of the tile at @tile_x, @tile_y are */
static void detile_macro_pieces(const detile_t* t, const detile_level_t* level, uint32_t slice,
                                uint32_t tile_x, uint32_t tile_y, uint32_t piece, uint32_t count,
                                uint64_t* pieces) {
    const uint32_t macro_tiles = level->pitch / t->macro_pitch;
    const uint32_t x = tile_x * DETILE_SIDE;
    const uint32_t y = tile_y * DETILE_SIDE;
    const uint64_t slice_bytes =
        (uint64_t)macro_tiles * (level->height / t->macro_height) * t->macro_bytes;
    const uint64_t base =
        ((uint64_t)(y / t->macro_height) * macro_tiles + x / t->macro_pitch) * t->macro_bytes +
        (uint64_t)(tile_y % t->bank_height * t->bank_width +
                   tile_x / t->num_pipes % t->bank_width) *
            t->split_bytes;
    const int is_prt = detile_has_mode(t, DETILE_MODES_PRT);
    const uint32_t bank_x = is_prt ? x % t->macro_pitch / DETILE_SIDE : tile_x;
    const uint32_t bank_y = is_prt ? y % t->macro_height / DETILE_SIDE : tile_y;
    const uint32_t pipe = detile_pipe(t, bank_x, bank_y, slice);
    const uint32_t low = (1u << DETILE_INTERLEAVE) - 1;
    uint32_t in_split = ~0u;
    uint32_t select = 0;
    uint32_t i;
    for (i = 0; i < count; ++i) {
        const uint32_t split_slice = i * piece / t->split_bytes;
        const uint64_t total =
            slice_bytes * (split_slice + (uint64_t)(slice / t->thickness) * t->slices_per_tile) +
            base + i * piece % t->split_bytes;
        if (split_slice != in_split) {
            in_split = split_slice;
            select = pipe | detile_bank(t, bank_x, bank_y, slice, split_slice) << t->pipe_bits;
        }
        pieces[i] = level->offset + ((total & low) | (uint64_t)select << DETILE_INTERLEAVE |
                                     (total >> DETILE_INTERLEAVE)
                                         << (DETILE_INTERLEAVE + t->pipe_bits + t->bank_bits));
    }
}

void detile_turn(void* turned, const void* texels, uint32_t count) {
    uint8_t* const to = (uint8_t*)turned;
    const uint8_t* const from = (const uint8_t*)texels;
    uint32_t i;
    for (i = 0; i < count; ++i) {
        uint16_t texel;
        memcpy(&texel, from + i * 2, 2);
        texel = (uint16_t)(texel >> 1 | texel << 15);
        memcpy(to + i * 2, &texel, 2);
    }
}

/* A row's part of a tile, each texel from its piece. @type a texel, of bytes no more aligned
 * than the game's data is. */
#define DETILE_ROW(type, bytes)                                                                    \
    for (x = 0; x < count; ++x) {                                                                  \
        const uint32_t from = order[x];                                                            \
        type texel;                                                                                \
        memcpy(&texel, tiled + pieces[from >> shift] + (from & mask), bytes);                      \
        memcpy(out + x * bytes, &texel, bytes);                                                    \
    }

typedef struct detile_128 {
    uint64_t v[2];
} detile_128_t;

static void detile_row(uint8_t* out, const uint8_t* tiled, const uint64_t* pieces,
                       const uint16_t* order, uint32_t shift, uint32_t count, uint32_t bytes) {
    const uint32_t mask = (1u << shift) - 1;
    uint32_t x;
    switch (bytes) {
    case 1:
        DETILE_ROW(uint8_t, 1)
        break;
    case 2:
        DETILE_ROW(uint16_t, 2)
        break;
    case 4:
        DETILE_ROW(uint32_t, 4)
        break;
    case 8:
        DETILE_ROW(uint64_t, 8)
        break;
    default:
        DETILE_ROW(detile_128_t, 16)
        break;
    }
}

/* The same of texels of 16 bits that are turned */
static void detile_row_turned(uint8_t* out, const uint8_t* tiled, uint64_t size,
                              const uint64_t* pieces, const uint16_t* order, uint32_t shift,
                              uint32_t count) {
    const uint32_t mask = (1u << shift) - 1;
    uint32_t x;
    for (x = 0; x < count; ++x) {
        const uint64_t from = pieces[order[x] >> shift] + (order[x] & mask);
        if (from + 2 <= size) {
            detile_turn(out + x * 2, tiled + from, 1);
        } else {
            memset(out + x * 2, 0, 2);
        }
    }
}

/* The same, of a tile that does not lie in the data whole */
static void detile_row_short(uint8_t* out, const uint8_t* tiled, uint64_t size,
                             const uint64_t* pieces, const uint16_t* order, uint32_t shift,
                             uint32_t count, uint32_t bytes) {
    const uint32_t mask = (1u << shift) - 1;
    uint32_t x;
    for (x = 0; x < count; ++x) {
        const uint64_t from = pieces[order[x] >> shift] + (order[x] & mask);
        if (from + bytes <= size) {
            memcpy(out + x * bytes, tiled + from, bytes);
        } else {
            memset(out + x * bytes, 0, bytes);
        }
    }
}

/* How the level's tiles lie: whether over the banks, how thick they are, and the pieces each
 * is in */
typedef struct detile_shape {
    int is_macro;
    uint32_t thickness;
    uint32_t tile_bytes;
    uint32_t shift;
    uint32_t count;
} detile_shape_t;

static void detile_shape_of(const detile_t* t, const detile_level_t* level, detile_shape_t* shape) {
    shape->is_macro = t->is_macro && !level->is_micro;
    /* The small levels of a macro tiled image are never thicker than 4 */
    shape->thickness = !shape->is_macro && t->is_macro && t->thickness > 4 ? 4 : t->thickness;
    shape->tile_bytes = DETILE_SIDE * DETILE_SIDE * shape->thickness * t->texel_bytes;
    shape->shift = 13; /* a tile that is not spread is one piece: 8 KiB at most */
    shape->count = 1;
    if (shape->is_macro) {
        const uint32_t piece = t->split_bytes < 256 ? t->split_bytes : 256;
        for (shape->shift = 6; (2u << shape->shift) <= piece; ++shape->shift) {
        }
        shape->count = (shape->tile_bytes + (1u << shape->shift) - 1) >> shape->shift;
    }
}

/* Where the pieces of the tile at @tile_x, @tile_y are */
static void detile_pieces(const detile_t* t, const detile_level_t* level,
                          const detile_shape_t* shape, uint32_t slice, uint32_t tile_x,
                          uint32_t tile_y, uint64_t* pieces) {
    if (shape->is_macro) {
        detile_macro_pieces(t, level, slice, tile_x, tile_y, 1u << shape->shift, shape->count,
                            pieces);
    } else {
        pieces[0] =
            level->offset +
            (uint64_t)(slice / shape->thickness) *
                (((uint64_t)level->pitch * level->height * shape->thickness * t->bits + 7) / 8) +
            ((uint64_t)tile_y * (level->pitch / DETILE_SIDE) + tile_x) * shape->tile_bytes;
    }
}

uint64_t detile_texel(const detile_t* t, const detile_level_t* level, uint32_t slice, uint32_t x,
                      uint32_t y) {
    uint64_t pieces[DETILE_PIECES];
    uint16_t order[64];
    detile_shape_t shape;
    uint32_t in_tile;
    detile_shape_of(t, level, &shape);
    detile_order(t, shape.thickness, slice, order);
    detile_pieces(t, level, &shape, slice, x / DETILE_SIDE, y / DETILE_SIDE, pieces);
    in_tile = order[y % DETILE_SIDE * DETILE_SIDE + x % DETILE_SIDE];
    return pieces[in_tile >> shape.shift] + (in_tile & ((1u << shape.shift) - 1u));
}

uint32_t detile_table_order(const detile_t* t, const detile_level_t* level, uint32_t slice,
                            uint16_t order[64], uint32_t* shift) {
    detile_shape_t shape;
    detile_shape_of(t, level, &shape);
    detile_order(t, shape.thickness, slice, order);
    *shift = shape.shift;
    return shape.count;
}

void detile_table_pieces(const detile_t* t, const detile_level_t* level, uint32_t slice,
                         uint32_t across, uint32_t down, uint32_t base, uint32_t* pieces) {
    uint64_t at[DETILE_PIECES];
    detile_shape_t shape;
    uint32_t tile_x;
    uint32_t tile_y;
    uint32_t p;
    detile_shape_of(t, level, &shape);
    for (tile_y = 0; tile_y < down; ++tile_y) {
        for (tile_x = 0; tile_x < across; ++tile_x) {
            detile_pieces(t, level, &shape, slice, tile_x, tile_y, at);
            for (p = 0; p < shape.count; ++p) {
                *pieces++ = (uint32_t)at[p] + base;
            }
        }
    }
}

void detile_slice(const detile_t* t, const detile_level_t* level, uint32_t slice, const void* tiled,
                  uint64_t size, uint32_t width, uint32_t height, void* rows, size_t row_pitch) {
    uint64_t pieces[DETILE_PIECES];
    uint8_t whole[DETILE_MAX_RUN];
    uint16_t order[64];
    const uint8_t* const from = (const uint8_t*)tiled;
    detile_shape_t shape;
    uint32_t shift;
    uint32_t count;
    uint32_t run;
    uint32_t tile_x;
    uint32_t tile_y;
    detile_shape_of(t, level, &shape);
    detile_order(t, shape.thickness, slice, order);
    shift = shape.shift;
    count = shape.count;
    run = DETILE_PIECES / count;
    if (run > DETILE_MAX_RUN) {
        run = DETILE_MAX_RUN;
    }
    for (tile_y = 0; tile_y * DETILE_SIDE < height; ++tile_y) {
        const uint32_t top = tile_y * DETILE_SIDE;
        const uint32_t lines = height - top < DETILE_SIDE ? height - top : DETILE_SIDE;
        for (tile_x = 0; tile_x * DETILE_SIDE < width; tile_x += run) {
            const uint32_t left = tile_x * DETILE_SIDE;
            const uint32_t across =
                width - left < run * DETILE_SIDE ? width - left : run * DETILE_SIDE;
            const uint32_t tiles = (across + DETILE_SIDE - 1) / DETILE_SIDE;
            uint32_t i;
            uint32_t y;
            for (i = 0; i < tiles; ++i) {
                uint64_t* const at = pieces + i * count;
                uint32_t p;
                detile_pieces(t, level, &shape, slice, tile_x + i, tile_y, at);
                whole[i] = 1;
                for (p = 0; p < count; ++p) {
                    const uint64_t bytes = shape.is_macro ? 1u << shift : shape.tile_bytes;
                    whole[i] = (uint8_t)(whole[i] && at[p] + bytes <= size);
                }
            }
            for (y = 0; y < lines; ++y) {
                uint8_t* const line =
                    (uint8_t*)rows + (top + y) * row_pitch + (size_t)left * t->texel_bytes;
                for (i = 0; i < tiles; ++i) {
                    uint8_t* const out = line + (size_t)i * DETILE_SIDE * t->texel_bytes;
                    const uint32_t texels = across - i * DETILE_SIDE < DETILE_SIDE
                                                ? across - i * DETILE_SIDE
                                                : DETILE_SIDE;
                    if (t->is_turned && t->texel_bytes == 2) {
                        detile_row_turned(out, from, size, pieces + i * count, order + y * 8, shift,
                                          texels);
                    } else if (whole[i]) {
                        detile_row(out, from, pieces + i * count, order + y * 8, shift, texels,
                                   t->texel_bytes);
                    } else {
                        detile_row_short(out, from, size, pieces + i * count, order + y * 8, shift,
                                         texels, t->texel_bytes);
                    }
                }
            }
        }
    }
}
