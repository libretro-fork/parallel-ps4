/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* stream_read_at: the bytes at an offset, in any order, short at the end, nothing past it, and
 * the stream's own position left where it was */

#include <stdio.h>
#include <string.h>

#include "common/stream_read_at.h"

static int failures;

static void check(int ok, const char* what) {
    if (!ok) {
        printf("stream_read_at_test: %s\n", what);
        failures++;
    }
}

int main(int argc, char** argv) {
    static unsigned char data[70000];
    unsigned char got[256];
    char path[512];
    RFILE* file;
    unsigned i;
    int64_t at;

    if (argc < 2 || strlen(argv[1]) + 32 > sizeof(path)) {
        printf("stream_read_at_test: a directory to write in is needed\n");
        return 1;
    }
    sprintf(path, "%s/stream_read_at.bin", argv[1]);
    for (i = 0; i < sizeof(data); i++) {
        data[i] = (unsigned char)(i * 7 + (i >> 8));
    }
    check(filestream_write_file(path, data, (int64_t)sizeof(data)), "the file is written");
    file = filestream_open(path, RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_NONE);
    check(file != NULL, "the file opens");
    if (file) {
        /* The stream's own position, taken by an ordinary read first */
        check(filestream_read(file, got, 16) == 16 && memcmp(got, data, 16) == 0,
              "an ordinary read");
        at = filestream_tell(file);
        check(stream_read_at(file, got, 200, 65500) == 200 && memcmp(got, data + 65500, 200) == 0,
              "200 bytes far in");
        check(stream_read_at(file, got, 100, 3) == 100 && memcmp(got, data + 3, 100) == 0,
              "100 bytes back near the start");
        check(stream_read_at(file, got, 256, (int64_t)sizeof(data) - 10) == 10 &&
                  memcmp(got, data + sizeof(data) - 10, 10) == 0,
              "short at the end");
        check(stream_read_at(file, got, 16, (int64_t)sizeof(data)) == 0, "nothing at the end");
        check(stream_read_at(file, got, 16, (int64_t)sizeof(data) + 4096) <= 0,
              "nothing past the end");
        if (filestream_read_at(file, got, 1, 0) >= 0) {
            /* Positional here: the stream's position has not moved */
            check(filestream_tell(file) == at, "the position is left where it was");
            check(filestream_read(file, got, 16) == 16 && memcmp(got, data + 16, 16) == 0,
                  "and an ordinary read goes on from it");
        }
        filestream_close(file);
    }
    filestream_delete(path);
    if (failures) {
        return 1;
    }
    printf("stream_read_at_test: ok\n");
    return 0;
}
