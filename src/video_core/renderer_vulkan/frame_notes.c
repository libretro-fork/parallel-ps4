/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <stdio.h>
#include <string.h>

#include <retro_atomic.h>
#include <streams/file_stream.h>

#include "common/io_stats.h"
#include "core/call_notes.h"
#include "video_core/renderer_vulkan/frame_notes.h"
#include "video_core/renderer_vulkan/vk_device_fault.h"

#define BUSY 400u   /* draws in a frame from which it counts as one of the game proper */
#define APART 300u  /* frames from one written frame to the next of a run */
#define PER_RUN 3u  /* frames written in a run */
#define RUNS 3u     /* runs in all: once the game is first shown, and after each of two loads */
#define CALLS_APART 600u /* frames from one list of the game's calls to the next */
#define LOADING 60u /* frames in a row with few draws that count as a loading screen */

static RFILE* file;
static unsigned long flips;
static unsigned written, runs;
static unsigned long draws, last_written, quiet;
static const char* frame_dir;
/* A run asked for (frame_notes_again), from any thread; and whether one ever was */
static retro_atomic_int_t asked, ever_asked;

static void note(const char* what, const uint64_t* v) {
    filestream_printf(file, "%s | %lx%08lx %lx%08lx %lx%08lx %lx%08lx\n", what,
                      (unsigned long)(v[0] >> 32), (unsigned long)(v[0] & 0xffffffffu),
                      (unsigned long)(v[1] >> 32), (unsigned long)(v[1] & 0xffffffffu),
                      (unsigned long)(v[2] >> 32), (unsigned long)(v[2] & 0xffffffffu),
                      (unsigned long)(v[3] >> 32), (unsigned long)(v[3] & 0xffffffffu));
}

void frame_notes_flip(const char* dir) {
    uint64_t io[4];
    /* The frame's file reads, taken every frame so each count is one frame's */
    io_stats_flip(io);
    io[3] = 0;
    if (file) {
        note("file reads: done|asynchronous asked<<32, kilobytes, longest asynchronous wait in "
             "frames|asynchronous not done<<32",
             io);
        /* And the functions of other modules the game called during it */
        call_notes_flip(file);
        vk_device_fault_sink(NULL);
        filestream_close(file);
        file = NULL;
    } else if (dir && call_notes_count() && flips % CALLS_APART == 0 && strlen(dir) < 3900) {
        /* And every so often by themselves, with nothing to switch on: a game that sits
         * waiting is caught by leaving it to wait */
        char path[4096];
        RFILE* calls;
        sprintf(path, "%s/calls_%05lu.txt", dir, flips);
        calls = filestream_open(path, RETRO_VFS_FILE_ACCESS_WRITE, RETRO_VFS_FILE_ACCESS_HINT_NONE);
        call_notes_flip(calls);
        /* And all of them since the last of these files: what happened in between */
        call_notes_since(calls);
        if (calls)
            filestream_close(calls);
    } else {
        call_notes_flip(NULL);
    }
    ++flips;
    if (draws < BUSY) {
        ++quiet;
    } else {
        /* The first busy frame, or the first after a loading screen (a warp, a death): a new
         * run, so a frame before a load can be set beside one after it */
        if (!runs || (quiet >= LOADING && runs < RUNS)) {
            ++runs;
            written = 0;
        }
        /* A run asked for: begun at this frame, whatever was written before */
        if (retro_atomic_load_acquire_int(&asked) && retro_atomic_exchange_int(&asked, 0)) {
            written = 0;
        }
        quiet = 0;
        /* The frame after a busy one, so not a logo or a loading screen */
        if (dir && written < PER_RUN && (!written || flips - last_written >= APART) &&
            strlen(dir) < 3900) {
            char path[4096];
            sprintf(path, "%s/frame_%05lu.txt", dir, flips);
            file = filestream_open(path, RETRO_VFS_FILE_ACCESS_WRITE,
                                   RETRO_VFS_FILE_ACCESS_HINT_NONE);
            if (file) {
                ++written;
                last_written = flips;
                frame_dir = dir;
                vk_device_fault_sink(note);
            }
        }
    }
    draws = 0;
}

void frame_notes_again(void) {
    retro_atomic_store_release_int(&ever_asked, 1);
    retro_atomic_store_release_int(&asked, 1);
}

int frame_notes_was_asked(void) {
    return retro_atomic_load_relaxed_int(&ever_asked);
}

void frame_notes_draw(void) {
    ++draws;
}

unsigned long frame_notes_frame(void) {
    return file ? flips : 0;
}

int frame_notes_image_path(char* path, size_t size, unsigned seq, unsigned long address_high,
                           unsigned long address_low, unsigned format, unsigned width,
                           unsigned height, unsigned step) {
    if (!file || !frame_dir || strlen(frame_dir) + 128 > size)
        return 0;
    sprintf(path, "%s/frame_%05lu_img%03u_%lx%08lx_f%u_%ux%u_s%u.raw", frame_dir, flips, seq,
            address_high, address_low, format, width, height, step);
    return 1;
}
