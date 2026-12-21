/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef SHADPS4_COMMON_STREAM_READ_AT_H
#define SHADPS4_COMMON_STREAM_READ_AT_H

/* A read at an offset of a stream that is read from many places in no order (a sound bank,
 * a movie's boxes): one positional read, which neither moves the stream's position nor
 * empties its read-ahead, where a seek and a read were two calls and did both. Where the
 * stream has no positional read (libretro-common says so with -1: an older VFS, a path that is
 * not a plain file) it seeks and reads as before. */

#include <stdint.h>

#include <retro_inline.h>
#include <streams/file_stream.h>

/* The bytes read (short at the end of the file), or -1 */
static INLINE int64_t stream_read_at(RFILE* file, void* dst, int64_t size, int64_t offset) {
    const int64_t got = filestream_read_at(file, dst, size, offset);
    if (got >= 0) {
        return got;
    }
    if (filestream_seek(file, offset, RETRO_VFS_SEEK_POSITION_START) != 0) {
        return -1;
    }
    return filestream_read(file, dst, size);
}

#endif
