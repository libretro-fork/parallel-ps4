/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* guest_read: a game's read() into memory the GPU's tracker protects.
 *   - what is read is the file's, and only that, for reads of every size and alignment, at a
 *     position and at the file's, up to and past its end, tracked or not;
 *   - a large tracked read goes straight into place but for the parts of a page at its ends:
 *     those, small reads and what a protected page stops go through the buffer;
 *   - with a thread that takes copies of the pages and protects them all the while, as the
 *     GPU's does, the last copy taken of every page is what the file has: no write to a page
 *     goes unnoticed. */

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include <retro_atomic.h>

#include "common/guest_read.h"

#define PAGE 4096u
#define PAGES 160u
#define FILE_SIZE (100u * PAGE + 1234u)
#define BOUNCE (64u * 1024u)

static int failures = 0;

#define CHECK(cond, what)                                                                          \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            printf("FAIL %s (line %d)\n", what, __LINE__);                                         \
            ++failures;                                                                            \
        }                                                                                          \
    } while (0)

static unsigned char* memory; /* the game's */
static unsigned char* gpu;    /* the GPU's copy */
static unsigned char content[FILE_SIZE];
static unsigned char bounce[BOUNCE];
static retro_atomic_int_t dirty[PAGES]; /* written since the GPU took its copy */
static retro_atomic_int_t stop;
static retro_atomic_int_t copies;
static int fd;
static unsigned long direct_bytes, bounced_bytes, stopped;

static void mark(size_t first, size_t last) {
    size_t i;
    for (i = first; i <= last; ++i) {
        mprotect(memory + i * PAGE, PAGE, PROT_READ | PROT_WRITE);
        retro_atomic_store_release_int(&dirty[i], 1);
    }
}

static void on_fault(int sig, siginfo_t* info, void* context) {
    const unsigned char* at = (const unsigned char*)info->si_addr;
    (void)sig;
    (void)context;
    if (at < memory || at >= memory + PAGES * PAGE) {
        _exit(3);
    }
    mark((size_t)(at - memory) / PAGE, (size_t)(at - memory) / PAGE);
}

static void take_copies(void) {
    size_t i;
    for (i = 0; i < PAGES; ++i) {
        if (retro_atomic_exchange_int(&dirty[i], 0)) {
            mprotect(memory + i * PAGE, PAGE, PROT_READ);
            memcpy(gpu + i * PAGE, memory + i * PAGE, PAGE);
            retro_atomic_fetch_add_int(&copies, 1);
        }
    }
}

static void* gpu_thread(void* arg) {
    (void)arg;
    while (!retro_atomic_load_acquire_int(&stop)) {
        take_copies();
    }
    return NULL;
}

static void note(const void* dst, int64_t got, uint64_t n) {
    if (got > 0) {
        if (dst == bounce) {
            bounced_bytes += (unsigned long)got;
        } else {
            direct_bytes += (unsigned long)got;
        }
    }
    if (dst != bounce && got < (int64_t)n) {
        ++stopped;
    }
}

static int64_t at_position(void* ctx, void* dst, uint64_t n, uint64_t offset) {
    const int64_t got = pread(fd, dst, n, (off_t)offset);
    (void)ctx;
    note(dst, got, n);
    return got;
}

static int64_t at_file(void* ctx, void* dst, uint64_t n, uint64_t offset) {
    int64_t got;
    CHECK(lseek(fd, 0, SEEK_CUR) == (off_t)offset, "the file's position");
    got = read(fd, dst, n);
    (void)ctx;
    note(dst, got, n);
    return got;
}

static int seek_to(void* ctx, uint64_t offset) {
    (void)ctx;
    return lseek(fd, (off_t)offset, SEEK_SET) == (off_t)offset;
}

static void written(void* ctx, void* addr, uint64_t size) {
    const size_t at = (size_t)((unsigned char*)addr - memory);
    (void)ctx;
    CHECK(at % PAGE == 0 && size != 0, "told of whole pages");
    mark(at / PAGE, (at + size - 1) / PAGE);
}

static void one(size_t at, uint64_t n, uint64_t offset, int tracked, int positional) {
    guest_read_file_t file;
    const uint64_t left = offset < FILE_SIZE ? FILE_SIZE - offset : 0;
    const uint64_t want = n < left ? n : left;
    int64_t got;
    memset(&file, 0, sizeof(file));
    file.read = positional ? at_position : at_file;
    file.seek = positional ? NULL : seek_to;
    file.written = written;
    file.size = FILE_SIZE;
    if (!positional) {
        seek_to(NULL, offset);
    }
    if (tracked && n) {
        mark(at / PAGE, (at + n - 1) / PAGE); /* let go of, as before every read */
    }
    got = guest_read(&file, memory + at, n, offset, tracked, bounce, BOUNCE);
    CHECK(got == (int64_t)want, "bytes read");
    CHECK(memcmp(memory + at, content + offset, (size_t)want) == 0 || !want, "what was read");
    CHECK(positional || lseek(fd, 0, SEEK_CUR) == (off_t)(offset + want), "position after");
}

static unsigned seed = 1;
static unsigned rnd(void) {
    seed = seed * 1103515245u + 12345u;
    return (seed >> 8) & 0xFFFFFFu;
}

static void quiet(void) {
    static const uint64_t sizes[] = {0,     1,     100,    4096,   65535,
                                     65536, 65537, 200000, 409600, 100u * PAGE + 1234u};
    static const size_t places[] = {0, 1, 256, 4095, 4096};
    size_t s, p, i;
    int mode;
    for (mode = 0; mode < 4; ++mode) {
        for (s = 0; s < sizeof(sizes) / sizeof(sizes[0]); ++s) {
            for (p = 0; p < sizeof(places) / sizeof(places[0]); ++p) {
                const size_t at = PAGE + places[p];
                const uint64_t n = sizes[s];
                mark(0, PAGES - 1);
                memset(memory, 0xEE, PAGES * PAGE);
                one(at, n, 0, mode & 1, mode >> 1);
                for (i = 0; i < PAGES * PAGE; ++i) {
                    if ((i < at || i >= at + n) && memory[i] != 0xEE) {
                        break;
                    }
                }
                CHECK(i == PAGES * PAGE, "nothing else is written");
            }
        }
    }
    direct_bytes = bounced_bytes = 0;
    one(PAGE + 256, 80u * PAGE, 77, 1, 1);
    CHECK(direct_bytes == 79u * PAGE && bounced_bytes == PAGE, "whole pages straight into place");
    direct_bytes = bounced_bytes = 0;
    one(0, 64u * PAGE, 0, 1, 1);
    CHECK(direct_bytes == 64u * PAGE && bounced_bytes == 0, "all of it when it is whole pages");
    direct_bytes = bounced_bytes = 0;
    one(PAGE, 8192, 0, 1, 1);
    CHECK(direct_bytes == 0 && bounced_bytes == 8192, "a small one through the buffer");
    one(0, 100, FILE_SIZE, 1, 1);
    one(0, 100000, FILE_SIZE - 10, 1, 0);
    one(0, 130u * PAGE, 5, 1, 0);
}

static void contended(void) {
    pthread_t thread;
    int i;
    stopped = 0;
    pthread_create(&thread, NULL, gpu_thread, NULL);
    /* 800 reads, and more while the other thread has not yet been given the CPU often enough to
     * stop one (seen on a loaded machine of two CPUs): the reads are the wait */
    for (i = 0; i < 800 || (stopped == 0 && i < 200000); ++i) {
        const size_t at = rnd() % (20u * PAGE);
        const uint64_t offset = rnd() % (8u * PAGE);
        one(at, 1 + rnd() % (110u * PAGE), offset, 1, i & 1);
    }
    retro_atomic_store_release_int(&stop, 1);
    pthread_join(thread, NULL);
    take_copies();
    CHECK(memcmp(memory, gpu, PAGES * PAGE) == 0, "no write the GPU was not told of");
    printf("guest_read: %lu direct reads stopped by a protected page, %d pages copied\n", stopped,
           retro_atomic_load_acquire_int(&copies));
    CHECK(stopped != 0, "the thread got in the way");
}

int main(void) {
    char name[] = "/tmp/guest_read_XXXXXX";
    struct sigaction action;
    size_t i;
    for (i = 0; i < FILE_SIZE; ++i) {
        content[i] = (unsigned char)rnd();
    }
    fd = mkstemp(name);
    if (fd < 0 || write(fd, content, FILE_SIZE) != (ssize_t)FILE_SIZE) {
        return 2;
    }
    unlink(name);
    memory = (unsigned char*)mmap(NULL, PAGES * PAGE, PROT_READ | PROT_WRITE,
                                  MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    gpu = (unsigned char*)calloc(PAGES, PAGE);
    memset(&action, 0, sizeof(action));
    action.sa_sigaction = on_fault;
    action.sa_flags = SA_SIGINFO | SA_NODEFER;
    sigaction(SIGSEGV, &action, NULL);
    sigaction(SIGBUS, &action, NULL);
    quiet();
    mark(0, PAGES - 1);
    contended();
    if (failures) {
        printf("%d failure(s)\n", failures);
        return 1;
    }
    puts("guest_read: ok");
    return 0;
}
