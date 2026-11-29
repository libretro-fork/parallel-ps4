/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef SHADPS4_COMMON_KRAKEN_DECODE_H
#define SHADPS4_COMMON_KRAKEN_DECODE_H

/* A decoder for the part of Oodle's Kraken format that FromSoftware's DCX
 * "KRAK" files use (Sekiro's event scripts): blocks of up to 256 KB, each
 * either stored or split in chunks of up to 128 KB; a chunk stored, or LZ
 * (literals added to the bytes at the last match's distance, or taken as they
 * are) with its streams stored or Huffman-coded (code lengths in the older
 * form), its distances in the older form. Anything else (checksums, tANS, RLE,
 * nested streams, the newer code lengths or distances, far distances) is
 * refused: such a file is left to the game. Every read and write is checked
 * against its buffer: the input is the game's file, not trusted. */

#include <stddef.h>

#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* The Kraken stream @src (@src_len bytes, all of it used) decoded into @dst,
 * which it fills exactly (@dst_len bytes). 0 when it is; -1 when the stream
 * is malformed, is not all used, or uses a part of the format this decoder
 * does not do (@dst is then partly written). Memory for its work (about 1.3 MB)
 * is taken and given back in the call. */
int kraken_decode(const unsigned char* src, size_t src_len, unsigned char* dst, size_t dst_len);

RETRO_END_DECLS

#endif
