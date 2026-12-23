/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <file/file_path.h>
#include <streams/file_stream.h>

#include "common/logging/log_keep.h"

#define LOG_KEEP_TAIL (1024 * 1024)
#define LOG_KEEP_PATH 2048

int log_keep_is_critical(const char* path) {
    static const char mark[] = "<Critical>";
    const int64_t mark_length = (int64_t)sizeof(mark) - 1;
    int64_t size, length, at;
    int found = 0;
    char* text;
    RFILE* file =
        filestream_open(path, RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_NONE);
    if (!file) {
        return 0;
    }
    size = filestream_get_size(file);
    length = size < LOG_KEEP_TAIL ? size : LOG_KEEP_TAIL;
    text = length >= mark_length ? (char*)malloc((size_t)length) : NULL;
    if (text) {
        if (size > length) {
            filestream_seek(file, size - length, RETRO_VFS_SEEK_POSITION_START);
        }
        length = filestream_read(file, text, length);
        for (at = 0; !found && at + mark_length <= length; at++) {
            const char* const next =
                (const char*)memchr(text + at, mark[0], (size_t)(length - mark_length - at + 1));
            if (!next) {
                break;
            }
            at = next - text;
            found = memcmp(next, mark, (size_t)mark_length) == 0;
        }
        free(text);
    }
    filestream_close(file);
    return found;
}

/* "<name>.@kind<ext>". 0 when it does not fit. */
static int log_keep_name(char* out, size_t size, const char* path, const char* kind) {
    const char* const ext = path_get_extension(path);
    const size_t stem = ext[0] ? (size_t)(ext - path) - 1 : strlen(path);
    const size_t length = stem + 1 + strlen(kind) + (ext[0] ? 1 + strlen(ext) : 0);
    if (length >= size) {
        return 0;
    }
    memcpy(out, path, stem);
    sprintf(out + stem, ".%s%s%s", kind, ext[0] ? "." : "", ext);
    return 1;
}

void log_keep_rotate(const char* path) {
    char prev[LOG_KEEP_PATH];
    char crash[LOG_KEEP_PATH];
    if (!path_is_valid(path) || !log_keep_name(prev, sizeof(prev), path, "prev")) {
        return;
    }
    if (path_is_valid(prev)) {
        if (log_keep_is_critical(prev) && log_keep_name(crash, sizeof(crash), path, "crash")) {
            filestream_delete(crash);
            filestream_rename(prev, crash);
        } else {
            filestream_delete(prev);
        }
    }
    filestream_rename(path, prev);
}
