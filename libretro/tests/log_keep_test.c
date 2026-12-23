/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The logs kept of earlier runs (common/logging/log_keep.c): runs started one after the other,
 * some of which end badly. Its argument is a directory to write in. */

#include <stdio.h>
#include <string.h>

#include <file/file_path.h>
#include <streams/file_stream.h>

#include "common/logging/log_keep.h"

static int failures = 0;
#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            printf("FAIL line %d: %s\n", __LINE__, #cond);                                         \
            ++failures;                                                                            \
        }                                                                                          \
    } while (0)

static char dir[512];

static const char* at(const char* name) {
    static char path[1024];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    return path;
}

/* A run: the log before goes, and this one says who it is, with @filler lines after */
static void run(const char* log, const char* who, int is_bad, unsigned filler) {
    char path[1024];
    FILE* file;
    snprintf(path, sizeof(path), "%s", at(log));
    log_keep_rotate(path);
    CHECK(!path_is_valid(path));
    file = fopen(path, "wb");
    if (!file) {
        CHECK(0);
        return;
    }
    fprintf(file, "%s\n", who);
    if (is_bad)
        fprintf(file, "[Debug] <Critical> (x) The emulator crashed\n");
    while (filler--)
        fprintf(file, "[Kernel.Fs] <Info> (Game:Main) a < b <Crit\n");
    fclose(file);
}

static int is_from(const char* log, const char* who) {
    char line[64] = "";
    FILE* const file = fopen(at(log), "rb");
    if (!file)
        return who == NULL;
    if (!fgets(line, sizeof(line), file))
        line[0] = '\0';
    fclose(file);
    line[strcspn(line, "\n")] = '\0';
    return who && strcmp(line, who) == 0;
}

int main(int argc, char** argv) {
    static const char* const names[] = {"log.txt", "log.prev.txt", "log.crash.txt",
                                        "bare",    "bare.prev",    "bare.crash"};
    unsigned i;
    snprintf(dir, sizeof(dir), "%s", argc > 1 ? argv[1] : ".");
    for (i = 0; i < sizeof(names) / sizeof(names[0]); i++)
        remove(at(names[i]));
    run("log.txt", "1", 0, 3);
    CHECK(is_from("log.prev.txt", NULL));
    run("log.txt", "2", 1, 200);
    CHECK(is_from("log.prev.txt", "1") && is_from("log.crash.txt", NULL));
    /* The one that ended badly: the run before, then kept however often the game is started */
    run("log.txt", "3", 0, 3);
    CHECK(is_from("log.prev.txt", "2") && is_from("log.crash.txt", NULL));
    run("log.txt", "4", 0, 0);
    CHECK(is_from("log.prev.txt", "3") && is_from("log.crash.txt", "2"));
    run("log.txt", "5", 1, 0);
    run("log.txt", "6", 0, 3);
    CHECK(is_from("log.txt", "6") && is_from("log.prev.txt", "5"));
    CHECK(is_from("log.crash.txt", "2"));
    run("log.txt", "7", 0, 3);
    CHECK(is_from("log.prev.txt", "6") && is_from("log.crash.txt", "5"));
    /* Only the end of a long one is looked at */
    run("log.txt", "8", 1, 60000);
    CHECK(!log_keep_is_critical(at("log.txt")));
    CHECK(!log_keep_is_critical(at("none.txt")));
    /* A name without an extension */
    run("bare", "1", 1, 0);
    run("bare", "2", 0, 0);
    run("bare", "3", 0, 0);
    CHECK(is_from("bare.prev", "2") && is_from("bare.crash", "1"));
    if (failures) {
        printf("log_keep_test: %d failed\n", failures);
        return 1;
    }
    printf("log_keep_test: ok\n");
    return 0;
}
