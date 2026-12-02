/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Frame notes (video_core/renderer_vulkan/frame_notes.h): which frames are
 * written. A run of three once the game is first shown, five seconds apart, and
 * another after each of the next two loading screens; none after that. And
 * the file reads each frame notes (common/io_stats.h). */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common/io_stats.h"
#include "video_core/renderer_vulkan/frame_notes.h"
#include "video_core/renderer_vulkan/vk_device_fault.h"

/* What frame_notes.c needs of vk_device_fault.c: where notes go */
static void (*sink_now)(const char* what, const uint64_t* v);
void vk_device_fault_sink(void (*sink)(const char* what, const uint64_t* v)) {
    sink_now = sink;
}

static unsigned long flip_no;
static char dir[256];
static unsigned long written[16];
static unsigned num_written;

/* @n frames of @draws draws each */
static void frames(unsigned long n, unsigned draws) {
    unsigned long i;
    for (i = 0; i < n; ++i) {
        unsigned d;
        char path[512];
        FILE* f;
        for (d = 0; d < draws; ++d)
            frame_notes_draw();
        frame_notes_flip(dir);
        ++flip_no;
        sprintf(path, "%s/frame_%05lu.txt", dir, flip_no);
        f = fopen(path, "rb");
        if (f) {
            fclose(f);
            if (frame_notes_frame() != flip_no) {
                printf("FAIL: frame %lu written, but %lu said\n", flip_no, frame_notes_frame());
                exit(1);
            }
            if (num_written < 16)
                written[num_written] = flip_no;
            ++num_written;
            remove(path);
        }
    }
}

int main(int argc, char** argv) {
    static const unsigned long want[9] = {1, 301, 601, 1101, 1401, 1701, 2201, 2501, 2801};
    unsigned i;
    if (argc < 2 || strlen(argv[1]) > 200) {
        printf("usage: frame_notes_test <empty directory>\n");
        return 1;
    }
    strcpy(dir, argv[1]);
    {
        /* A frame's reads: two done (2 KB and a byte, 3 KB counted), three asked
         * asynchronously; done a frame later, the longest wait is a frame */
        uint64_t v[3];
        unsigned asked;
        io_stats_flip(v);
        io_stats_read(2048);
        io_stats_read(1);
        asked = io_stats_asked(3);
        io_stats_flip(v);
        if (v[0] != (2u | (uint64_t)3u << 32) || v[1] != 3u || v[2] != ((uint64_t)3u << 32)) {
            printf("FAIL: a frame's reads counted as %llx %llx %llx\n", (unsigned long long)v[0],
                   (unsigned long long)v[1], (unsigned long long)v[2]);
            return 1;
        }
        io_stats_done(asked, 3);
        io_stats_flip(v);
        if (v[0] != 0u || v[1] != 0u || v[2] != 1u) {
            printf("FAIL: the next frame's counted as %llx %llx %llx\n", (unsigned long long)v[0],
                   (unsigned long long)v[1], (unsigned long long)v[2]);
            return 1;
        }
    }
    /* The game, a load, the game, a load, the game, a load, the game */
    frames(1000, 500);
    frames(100, 10);
    frames(1000, 500);
    frames(100, 10);
    frames(1000, 500);
    frames(100, 10);
    frames(1000, 500);
    /* No fourth run on its own; one asked for is written at once, with its two more, and
     * one asked for in a loading screen at the first frame of the game after it */
    frames(100, 10);
    frames(100, 500);
    if (num_written != 9 || frame_notes_was_asked()) {
        printf("FAIL: %u frames written before a run was asked for\n", num_written);
        return 1;
    }
    frame_notes_again();
    frames(700, 500);
    frame_notes_again();
    frames(50, 10);
    frames(10, 500);
    if (num_written != 13 || written[9] != 4501 || written[10] != 4801 || written[11] != 5101 ||
        written[12] != 5251 || !frame_notes_was_asked()) {
        printf("FAIL: asked-for runs wrote %u frames (%lu %lu %lu %lu)\n", num_written,
               written[9], written[10], written[11], written[12]);
        return 1;
    }
    num_written = 9;
    frame_notes_flip(NULL);
    if (num_written != 9) {
        printf("FAIL: %u frames written, 9 wanted\n", num_written);
        return 1;
    }
    for (i = 0; i < 9; ++i) {
        if (written[i] != want[i]) {
            printf("FAIL: frame %u written was %lu, %lu wanted\n", i, written[i], want[i]);
            return 1;
        }
    }
    if (sink_now) {
        printf("FAIL: notes still taken with no frame being written\n");
        return 1;
    }
    printf("frame_notes_test: ok\n");
    return 0;
}
