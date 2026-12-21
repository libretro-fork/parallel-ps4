/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "shader_recompiler/backend/dxil/dxil_bitstream.h"

/* The abbreviation ids every block has */
#define DXIL_BITS_END_BLOCK 0u
#define DXIL_BITS_ENTER_SUBBLOCK 1u
#define DXIL_BITS_UNABBREV_RECORD 3u

void dxil_bits_init(dxil_bits_t* bits, void* out, size_t capacity) {
    bits->out = (uint8_t*)out;
    bits->capacity = capacity;
    bits->bit = 0;
    bits->width = 2;
    bits->depth = 0;
    bits->failed = 0;
}

void dxil_bits_fixed(dxil_bits_t* bits, uint32_t value, unsigned width) {
    size_t byte;
    unsigned shift;
    uint64_t word;
    unsigned left;
    if (bits->failed) {
        return;
    }
    /* Validate first: the whole value fits, or none of it is written */
    if (width == 0 || width > 32 || (bits->bit + width + 7) / 8 > bits->capacity) {
        bits->failed = 1;
        return;
    }
    if (width < 32) {
        value &= ((uint32_t)1 << width) - 1;
    }
    byte = bits->bit >> 3;
    shift = (unsigned)(bits->bit & 7);
    /* The bits already in the first byte are kept; every byte after it is new */
    word = (uint64_t)value << shift;
    if (shift != 0) {
        word |= bits->out[byte] & (((unsigned)1 << shift) - 1);
    }
    left = shift + width;
    while (left > 0) {
        bits->out[byte++] = (uint8_t)word;
        word >>= 8;
        left = left > 8 ? left - 8 : 0;
    }
    bits->bit += width;
}

void dxil_bits_vbr(dxil_bits_t* bits, uint64_t value, unsigned width) {
    uint32_t more;
    uint64_t mask;
    if (width < 2 || width > 32) {
        bits->failed = 1;
        return;
    }
    more = (uint32_t)1 << (width - 1);
    mask = more - 1;
    while (value > mask) {
        dxil_bits_fixed(bits, (uint32_t)(value & mask) | more, width);
        value >>= width - 1;
    }
    dxil_bits_fixed(bits, (uint32_t)value, width);
}

void dxil_bits_align32(dxil_bits_t* bits) {
    unsigned over = (unsigned)(bits->bit & 31);
    if (over != 0) {
        dxil_bits_fixed(bits, 0, 32 - over);
    }
}

void dxil_bits_enter(dxil_bits_t* bits, unsigned id, unsigned width) {
    if (bits->depth >= DXIL_BITS_DEPTH) {
        bits->failed = 1;
        return;
    }
    dxil_bits_fixed(bits, DXIL_BITS_ENTER_SUBBLOCK, bits->width);
    dxil_bits_vbr(bits, id, 8);
    dxil_bits_vbr(bits, width, 4);
    dxil_bits_align32(bits);
    bits->blocks[bits->depth].length_at = bits->bit >> 3;
    bits->blocks[bits->depth].width = bits->width;
    bits->depth++;
    bits->width = width;
    dxil_bits_fixed(bits, 0, 32); /* the length, filled in by dxil_bits_exit */
}

void dxil_bits_exit(dxil_bits_t* bits) {
    size_t at;
    uint32_t words;
    if (bits->depth == 0) {
        bits->failed = 1;
        return;
    }
    dxil_bits_fixed(bits, DXIL_BITS_END_BLOCK, bits->width);
    dxil_bits_align32(bits);
    bits->depth--;
    bits->width = bits->blocks[bits->depth].width;
    if (bits->failed) {
        return;
    }
    /* In 32-bit words, not counting the length word itself */
    at = bits->blocks[bits->depth].length_at;
    words = (uint32_t)(((bits->bit >> 3) - at - 4) / 4);
    bits->out[at] = (uint8_t)words;
    bits->out[at + 1] = (uint8_t)(words >> 8);
    bits->out[at + 2] = (uint8_t)(words >> 16);
    bits->out[at + 3] = (uint8_t)(words >> 24);
}

void dxil_bits_record(dxil_bits_t* bits, unsigned code, const uint64_t* operands,
                      unsigned count) {
    unsigned i;
    dxil_bits_fixed(bits, DXIL_BITS_UNABBREV_RECORD, bits->width);
    dxil_bits_vbr(bits, code, 6);
    dxil_bits_vbr(bits, count, 6);
    for (i = 0; i < count; i++) {
        dxil_bits_vbr(bits, operands[i], 6);
    }
}

void dxil_bits_record_text(dxil_bits_t* bits, unsigned code, const char* text, size_t length) {
    size_t i;
    dxil_bits_fixed(bits, DXIL_BITS_UNABBREV_RECORD, bits->width);
    dxil_bits_vbr(bits, code, 6);
    dxil_bits_vbr(bits, length, 6);
    for (i = 0; i < length; i++) {
        dxil_bits_vbr(bits, (unsigned char)text[i], 6);
    }
}

int dxil_bits_ok(const dxil_bits_t* bits) {
    return !bits->failed;
}

size_t dxil_bits_size(const dxil_bits_t* bits) {
    return (bits->bit + 7) >> 3;
}
