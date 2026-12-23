/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The game's memory read where the GPU thread is waiting for the reader (backing_lend.h): one
 * piece of memory mapped twice, as the emulator has it, the game's side protected. What is lent
 * is read with no fault, holds what the game wrote, and is not lent where it is in two pieces. */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "../../src/common/backing_lend.h"

#define PAGE 4096u
#define PAGES 4u

static unsigned char* guest;
static unsigned char* backing;
/* Which page of the backing each of the game's is; the last two are turned round */
static const unsigned places[PAGES] = {0, 1, 3, 2};

static uint64_t run_of(void* ctx, uint64_t addr, uint64_t size, uint64_t* offset) {
    const uint64_t at = addr - (uint64_t)(size_t)guest;
    uint64_t page = at / PAGE;
    uint64_t run;
    (void)ctx;
    if (at >= PAGES * PAGE) {
        *offset = ~(uint64_t)0; /* the emulator's own */
        return size;
    }
    *offset = places[page] * PAGE + at % PAGE;
    run = PAGE - at % PAGE;
    while (run < size && page + 1 < PAGES && places[page + 1] == places[page] + 1) {
        run += PAGE;
        ++page;
    }
    return run < size ? run : size;
}

static void faulted(int number) {
    static const char text[] = "FAIL backing_lend: the read faulted\n";
    (void)number;
    if (write(1, text, sizeof(text) - 1) < 0) {
        _exit(2);
    }
    _exit(1);
}

static int fail(const char* what) {
    printf("FAIL backing_lend: %s\n", what);
    return 1;
}

int main(void) {
    static const unsigned char own[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    const int fd = memfd_create("backing", 0);
    const unsigned char* lent;
    uint64_t at;
    unsigned i;
    if (fd < 0 || ftruncate(fd, PAGES * PAGE) != 0) {
        return fail("no memory");
    }
    backing = (unsigned char*)mmap(NULL, PAGES * PAGE, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    guest = (unsigned char*)mmap(NULL, PAGES * PAGE, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (backing == MAP_FAILED || guest == MAP_FAILED) {
        return fail("no memory");
    }
    for (i = 0; i < PAGES; ++i) {
        if (mmap(guest + i * PAGE, PAGE, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, fd,
                 (off_t)(places[i] * PAGE)) == MAP_FAILED) {
            return fail("no memory");
        }
    }
    for (i = 0; i < PAGES * PAGE; ++i) {
        guest[i] = (unsigned char)(i * 7u + i / 256u);
    }
    if (mprotect(guest, PAGES * PAGE, PROT_NONE) != 0) {
        return fail("not protected");
    }
    signal(SIGSEGV, faulted);
    signal(SIGBUS, faulted);

    /* Over the edge of two pages that follow each other */
    at = (uint64_t)(size_t)guest + PAGE - 100u;
    lent = (const unsigned char*)backing_lend(run_of, NULL, backing, at, 300);
    if (!lent || lent == guest + PAGE - 100u) {
        return fail("nothing lent");
    }
    for (i = 0; i < 300; ++i) {
        const unsigned place = PAGE - 100u + i;
        if (lent[i] != (unsigned char)(place * 7u + place / 256u)) {
            return fail("not what the game has there");
        }
    }
    /* Over one where they do not */
    if (backing_lend(run_of, NULL, backing, at + PAGE, 300)) {
        return fail("lent in two pieces");
    }
    if (backing_lend(run_of, NULL, backing, (uint64_t)(size_t)own, sizeof(own)) != own) {
        return fail("the emulator's own is read where it is");
    }
    printf("backing_lend: all passed\n");
    return 0;
}
