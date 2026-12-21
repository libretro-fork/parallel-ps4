/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef SHADPS4_SHADER_RECOMPILER_BACKEND_DXIL_BITSTREAM_H
#define SHADPS4_SHADER_RECOMPILER_BACKEND_DXIL_BITSTREAM_H

/* An LLVM bitstream, written into storage the caller gives.
 *
 * DXIL is LLVM 3.7 bitcode, and bitcode is a bitstream: values of any width
 * packed from the low bit of each byte up, in blocks that nest. This writes
 * one, with nothing allocated: the bytes go into the caller's buffer, and a
 * stream that does not fit is marked so (dxil_bits_ok) and written no
 * further, the calls that follow doing nothing.
 *
 * Only what DXIL needs of the format is here. Records are written
 * unabbreviated (code and operands as VBR6), with one exception for speed and
 * size where it counts: none yet. A reader takes either form. */

#include <stddef.h>
#include <stdint.h>

#include <retro_common_api.h>

RETRO_BEGIN_DECLS

#define DXIL_BITS_DEPTH 8 /* blocks nested at most: a module holds 3 deep */

typedef struct dxil_bits {
    uint8_t* out;
    size_t capacity; /* bytes */
    size_t bit;      /* the next bit to write, from the start */
    unsigned width;  /* the abbreviation id's width in the block being written */
    unsigned depth;
    int failed;
    struct {
        size_t length_at; /* byte offset of the block's length word */
        unsigned width;   /* the enclosing block's abbreviation width */
    } blocks[DXIL_BITS_DEPTH];
} dxil_bits_t;

/* Starts a stream at the top level (abbreviation ids 2 bits wide) */
void dxil_bits_init(dxil_bits_t* bits, void* out, size_t capacity);

/* @width low bits of @value, 1 to 32 */
void dxil_bits_fixed(dxil_bits_t* bits, uint32_t value, unsigned width);
/* A variable bit rate value in chunks of @width bits, 2 to 32 */
void dxil_bits_vbr(dxil_bits_t* bits, uint64_t value, unsigned width);
/* Zero bits up to the next 32-bit boundary */
void dxil_bits_align32(dxil_bits_t* bits);

/* ENTER_SUBBLOCK: block @id, its abbreviation ids @width bits wide */
void dxil_bits_enter(dxil_bits_t* bits, unsigned id, unsigned width);
/* END_BLOCK, and the block's length filled in */
void dxil_bits_exit(dxil_bits_t* bits);

/* UNABBREV_RECORD: @code and @count operands */
void dxil_bits_record(dxil_bits_t* bits, unsigned code, const uint64_t* operands,
                      unsigned count);
/* The same with the operands being the bytes of @text (a name, a string) */
void dxil_bits_record_text(dxil_bits_t* bits, unsigned code, const char* text, size_t length);

/* Nonzero while everything written fitted and every block entered may be left */
int dxil_bits_ok(const dxil_bits_t* bits);
/* The bytes written; a whole number of 32-bit words once every block is left */
size_t dxil_bits_size(const dxil_bits_t* bits);

RETRO_END_DECLS

#endif
