/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* What the DXIL tests share: their own reader of the bitstream, written apart from the core's
 * writer so that the one checks the other, and the copy of a module that LLVM's tools take. */

#ifndef SHADPS4_TESTS_DXIL_BITCODE_WALK_H
#define SHADPS4_TESTS_DXIL_BITCODE_WALK_H

#include <stddef.h>
#include <stdio.h>
#include <string.h>

/* The test's own reader of the bitstream */
typedef struct reader {
    const unsigned char* in;
    size_t bits;
    size_t bit;
    int bad;
} reader_t;

static unsigned long read_fixed(reader_t* r, unsigned width) {
    unsigned long value = 0;
    unsigned i;
    if (r->bit + width > r->bits) {
        r->bad = 1;
        return 0;
    }
    for (i = 0; i < width; i++) {
        if (r->in[r->bit >> 3] & (1u << (r->bit & 7))) {
            value |= 1ul << i;
        }
        r->bit++;
    }
    return value;
}

static unsigned long read_vbr(reader_t* r, unsigned width) {
    unsigned long value = 0;
    unsigned shift = 0;
    for (;;) {
        const unsigned long chunk = read_fixed(r, width);
        if (shift < 64) {
            value |= (chunk & ((1ul << (width - 1)) - 1)) << shift;
        }
        if (r->bad || !(chunk & (1ul << (width - 1)))) {
            return value;
        }
        shift += width - 1;
    }
}

#define BLOCK_IDS 32
typedef struct walk {
    unsigned blocks[BLOCK_IDS];  /* how many of each block */
    unsigned records[BLOCK_IDS]; /* records in blocks of each id */
    size_t layout_at;            /* the bit the data layout's first character is at */
    unsigned long layout_length;
} walk_t;

/* A block's contents up to its END_BLOCK: every record unabbreviated, every nested block's
 * length the words it really takes */
static void walk_block(reader_t* r, unsigned id, unsigned width, walk_t* walk, unsigned depth) {
    if (depth > 4) {
        r->bad = 1;
    }
    while (!r->bad) {
        const unsigned long abbrev = read_fixed(r, width);
        if (abbrev == 0) {
            r->bit = (r->bit + 31) & ~(size_t)31;
            return;
        } else if (abbrev == 1) {
            const unsigned long inner = read_vbr(r, 8);
            const unsigned long inner_width = read_vbr(r, 4);
            unsigned long words;
            size_t start;
            r->bit = (r->bit + 31) & ~(size_t)31;
            words = read_fixed(r, 32);
            start = r->bit;
            if (inner >= BLOCK_IDS || inner_width < 2 || inner_width > 8) {
                r->bad = 1;
                return;
            }
            walk->blocks[inner]++;
            walk_block(r, (unsigned)inner, (unsigned)inner_width, walk, depth + 1);
            if (r->bit != start + words * 32) {
                r->bad = 1;
            }
        } else if (abbrev == 3) {
            unsigned long count;
            const unsigned long code = read_vbr(r, 6);
            count = read_vbr(r, 6);
            if (id == 8 && code == 3) {
                walk->layout_at = r->bit;
                walk->layout_length = count;
            }
            while (count-- != 0 && !r->bad) {
                (void)read_vbr(r, 6);
            }
            walk->records[id]++;
        } else {
            r->bad = 1;
        }
    }
}

static int walk_module(const unsigned char* data, size_t size, walk_t* walk) {
    reader_t r;
    memset(walk, 0, sizeof(*walk));
    r.in = data;
    r.bits = size * 8;
    r.bit = 0;
    r.bad = 0;
    if (size < 8 || (size & 3) != 0 || read_fixed(&r, 32) != 0xdec04342ul) {
        return 0;
    }
    if (read_fixed(&r, 2) != 1 || read_vbr(&r, 8) != 8 || read_vbr(&r, 4) != 3) {
        return 0;
    }
    r.bit = (r.bit + 31) & ~(size_t)31;
    if (read_fixed(&r, 32) != (size - 12) / 4) {
        return 0;
    }
    walk->blocks[8]++;
    walk_block(&r, 8, 3, walk, 0);
    return !r.bad && r.bit == r.bits;
}

/* The module as LLVM's own tools will read it. DXIL's data layout has i8 aligned to 32 bits,
 * as Direct3D's compilers want it, and a current LLVM refuses that outright. So the copy
 * given to llvm-dis has that one entry changed, in place, from "i8:32" to "i8:08": every
 * character of the layout is two VBR6 chunks, so nothing moves. The module the core writes is
 * not touched. */
static int for_llvm(unsigned char* data, size_t size) {
    static const char dxil_layout[] = "e-m:e-p:32:32-i1:32-i8:32-";
    walk_t walk;
    reader_t r;
    unsigned i;
    size_t bit;
    static const char patch[2] = {'0', '8'};
    if (!walk_module(data, size, &walk) || walk.layout_length < sizeof(dxil_layout) - 1) {
        return 0;
    }
    r.in = data;
    r.bits = size * 8;
    r.bit = walk.layout_at;
    r.bad = 0;
    for (i = 0; i < sizeof(dxil_layout) - 1; i++) {
        if (read_vbr(&r, 6) != (unsigned long)dxil_layout[i] || r.bit != walk.layout_at + (i + 1) * 12) {
            return 0;
        }
    }
    /* The "32" of "i8:32" */
    bit = walk.layout_at + 23 * 12;
    for (i = 0; i < 2; i++) {
        const unsigned value = ((unsigned)patch[i] & 31) | 32 | ((unsigned)patch[i] >> 5) << 6;
        unsigned b;
        for (b = 0; b < 12; b++, bit++) {
            data[bit >> 3] = (unsigned char)((data[bit >> 3] & ~(1u << (bit & 7))) |
                                             (((value >> b) & 1u) << (bit & 7)));
        }
    }
    return 1;
}

/* Writes @data as @dir/@name for a tool to read; nothing to do without a @dir. Returns 0 if
 * the file could not be written. */
static int save(const char* dir, const char* name, const unsigned char* data, size_t size) {
    char path[512];
    FILE* file;
    int ok;
    if (!dir) {
        return 1;
    }
    if (strlen(dir) + strlen(name) + 2 > sizeof(path)) {
        return 0;
    }
    sprintf(path, "%s/%s", dir, name);
    file = fopen(path, "wb");
    ok = file && fwrite(data, 1, size, file) == size;
    if (file) {
        fclose(file);
    }
    return ok;
}

#endif
