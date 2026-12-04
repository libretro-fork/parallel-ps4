/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The code that counts calls to an imported function (call_notes.h): it is run, as the game
 * would run it */

#include <stdio.h>
#include <string.h>

#include <streams/file_stream.h>

#include "core/call_notes.h"

static int failed;

static void check(int ok, const char* what) {
    if (!ok) {
        printf("FAIL %s\n", what);
        failed = 1;
    }
}

static int twice(int v) {
    return v * 2;
}

static int plus_one(int v) {
    return v + 1;
}

typedef int (*fn_t)(int);

int main(int argc, char** argv) {
#if defined(__x86_64__) || defined(_M_X64)
    const char* path = argc > 1 ? argv[1] : "call_notes_test.txt";
    char text[512];
    RFILE* file;
    int64_t got;
    int i;
    const uint64_t a = call_notes_wrap((uint64_t)(uintptr_t)twice, "twice (lib)");
    const uint64_t b = call_notes_wrap((uint64_t)(uintptr_t)plus_one, "plus_one (lib)");
    fn_t fa, fb;
    memcpy(&fa, &a, sizeof(fa));
    memcpy(&fb, &b, sizeof(fb));

    check(a != (uint64_t)(uintptr_t)twice && b != (uint64_t)(uintptr_t)plus_one, "wrapped");
    check(a != b, "a slot each");
    check(call_notes_wrap((uint64_t)(uintptr_t)twice, "again") == a, "one slot a function");
    check(call_notes_wrap(a, "its own code") == a, "its own code is left");
    check(call_notes_wrap(0, "nothing") == 0, "no function");
    check(call_notes_count() == 2, "two wrapped");

    /* Calls before a frame's start are not that frame's */
    check(fa(21) == 42, "the function is reached");
    call_notes_flip(NULL);
    for (i = 0; i < 5; ++i)
        check(fa(i) == i * 2, "its arguments and result pass through");
    check(fb(1) == 2, "the other");

    file = filestream_open(path, RETRO_VFS_FILE_ACCESS_WRITE, RETRO_VFS_FILE_ACCESS_HINT_NONE);
    check(file != NULL, "file");
    if (file) {
        call_notes_flip(file);
        /* A frame with no calls writes nothing */
        call_notes_flip(file);
        filestream_close(file);
    }
    file = filestream_open(path, RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_NONE);
    got = file ? filestream_read(file, text, sizeof(text) - 1) : 0;
    if (file)
        filestream_close(file);
    text[got > 0 ? got : 0] = '\0';
    check(strstr(text, "call: twice (lib) | 5\n") != NULL, "five calls noted");
    check(strstr(text, "call: plus_one (lib) | 1\n") != NULL, "one call noted");
    check(strlen(text) == strlen("call: twice (lib) | 5\n") + strlen("call: plus_one (lib) | 1\n"),
          "and nothing else");

    /* All the calls since the start, then only those since */
    file = filestream_open(path, RETRO_VFS_FILE_ACCESS_WRITE, RETRO_VFS_FILE_ACCESS_HINT_NONE);
    check(file != NULL, "file again");
    if (file) {
        call_notes_since(file);
        (void)fa(1);
        call_notes_since(file);
        call_notes_since(file);
        filestream_close(file);
    }
    file = filestream_open(path, RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_NONE);
    got = file ? filestream_read(file, text, sizeof(text) - 1) : 0;
    if (file)
        filestream_close(file);
    text[got > 0 ? got : 0] = '\0';
    check(strstr(text, "since: twice (lib) | 6\n") != NULL, "six calls since the start");
    check(strstr(text, "since: plus_one (lib) | 1\n") != NULL, "one call since the start");
    check(strstr(text, "since: twice (lib) | 1\n") != NULL, "one call since the last list");
    remove(path);
#else
    (void)argc;
    (void)argv;
#endif
    if (!failed)
        printf("call_notes_test: ok\n");
    return failed;
}
