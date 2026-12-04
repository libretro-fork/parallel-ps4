/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <string.h>

#include <memmap.h>
#include <retro_atomic.h>
#include <streams/file_stream.h>

#include "core/call_notes.h"

#define SLOTS 16384u /* a power of two */
#define NAME 72u
#define CODE 16u /* a slot's code: 14 bytes of it */
#define DATA 16u /* a slot's data: its count, then where it jumps */
#define CODE_SIZE (SLOTS * CODE)
#define MEMORY_SIZE (CODE_SIZE + SLOTS * DATA)

/* The code of every slot comes first, the data of every slot after it, on pages of their own
 * (CODE_SIZE is a whole number of pages). They were side by side, the count in the cache line
 * its own code runs from: a processor takes a write next to code it is running for the code
 * being changed and starts over, at every call, which a game that calls its C library
 * millions of times while it loads was slowed to a crawl by.
 *
 * lock inc qword [rip+CODE_SIZE-8]; jmp qword [rip+CODE_SIZE-6]; two bytes unused: slot i's
 * count is at CODE_SIZE + i * DATA and its target 8 bytes on, so both distances are the same
 * for every slot. Flags are the only thing changed, and nothing is kept in them across a
 * call. */
#define D_COUNT (CODE_SIZE - 8u)
#define D_TARGET (CODE_SIZE - 6u)
static const unsigned char code_bytes[16] = {
    0xf0, 0x48, 0xff, 0x05,
    (unsigned char)D_COUNT, (unsigned char)(D_COUNT >> 8), (unsigned char)(D_COUNT >> 16),
    (unsigned char)(D_COUNT >> 24),
    0xff, 0x25,
    (unsigned char)D_TARGET, (unsigned char)(D_TARGET >> 8), (unsigned char)(D_TARGET >> 16),
    (unsigned char)(D_TARGET >> 24),
    0xcc, 0xcc};

static retro_atomic_64_t keys[SLOTS];   /* the function a slot counts, 0: free */
static retro_atomic_int_t ready[SLOTS]; /* its code and name are written */
static char names[SLOTS][NAME];
static uint64_t last[SLOTS];
static uint64_t since[SLOTS]; /* each count when call_notes_since last wrote */
static retro_atomic_ptr_t code; /* MEMORY_SIZE bytes: the code the game runs, then the data */
static retro_atomic_int_t used;

static unsigned char* code_memory(void) {
    unsigned char* p = (unsigned char*)retro_atomic_load_acquire_ptr(&code);
    void* made;
    if (p)
        return p;
    made = mmap(NULL, MEMORY_SIZE, PROT_READ | PROT_WRITE | PROT_EXEC,
                MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (made == MAP_FAILED || !made)
        return NULL;
    if (retro_atomic_cas_ptr(&code, NULL, made))
        return (unsigned char*)made;
    /* Another thread's is the one kept */
    munmap(made, MEMORY_SIZE);
    return (unsigned char*)retro_atomic_load_acquire_ptr(&code);
}

uint64_t call_notes_wrap(uint64_t target, const char* name) {
    unsigned char* memory;
    unsigned i, tries;
    if (!target)
        return target;
    memory = code_memory();
    if (!memory)
        return target;
    /* Its own code is not counted twice */
    if (target >= (uint64_t)(uintptr_t)memory &&
        target < (uint64_t)(uintptr_t)memory + CODE_SIZE)
        return target;
    i = (unsigned)((target * 0x9e3779b97f4a7c15ull) >> 50) & (SLOTS - 1);
    for (tries = 0; tries < SLOTS; ++tries, i = (i + 1) & (SLOTS - 1)) {
        const int64_t key = retro_atomic_load_acquire_64(&keys[i]);
        if (key == (int64_t)target) {
            /* Claimed by another thread and not written yet: left uncounted here */
            return retro_atomic_load_acquire_int(&ready[i])
                       ? (uint64_t)(uintptr_t)(memory + i * CODE)
                       : target;
        }
        if (key != 0)
            continue;
        if (!retro_atomic_cas_64(&keys[i], 0, (int64_t)target)) {
            --i; /* taken meanwhile: looked at again */
            --tries;
            i &= SLOTS - 1;
            continue;
        }
        {
            unsigned char* slot = memory + i * CODE;
            unsigned char* data = memory + CODE_SIZE + i * DATA;
            const uint64_t zero = 0;
            size_t length = name ? strlen(name) : 0;
            if (length >= NAME)
                length = NAME - 1;
            memcpy(names[i], name ? name : "", length);
            names[i][length] = '\0';
            memcpy(data, &zero, sizeof(zero));
            memcpy(data + 8, &target, sizeof(target));
            memcpy(slot, code_bytes, sizeof(code_bytes));
            retro_atomic_store_release_int(&ready[i], 1);
            retro_atomic_fetch_add_int(&used, 1);
            return (uint64_t)(uintptr_t)slot;
        }
    }
    return target;
}

void call_notes_flip(RFILE* out) {
    const unsigned char* memory = (const unsigned char*)retro_atomic_load_acquire_ptr(&code);
    unsigned i;
    if (!memory)
        return;
    for (i = 0; i < SLOTS; ++i) {
        uint64_t count;
        if (!retro_atomic_load_acquire_int(&ready[i]))
            continue;
        memcpy(&count, memory + CODE_SIZE + i * DATA, sizeof(count));
        if (out && count != last[i])
            filestream_printf(out, "call: %s | %lu\n", names[i], (unsigned long)(count - last[i]));
        last[i] = count;
    }
}

void call_notes_since(RFILE* out) {
    const unsigned char* memory = (const unsigned char*)retro_atomic_load_acquire_ptr(&code);
    unsigned i;
    if (!memory)
        return;
    for (i = 0; i < SLOTS; ++i) {
        uint64_t count;
        if (!retro_atomic_load_acquire_int(&ready[i]))
            continue;
        memcpy(&count, memory + CODE_SIZE + i * DATA, sizeof(count));
        if (out && count != since[i])
            filestream_printf(out, "since: %s | %lu\n", names[i],
                              (unsigned long)(count - since[i]));
        since[i] = count;
    }
}

unsigned call_notes_count(void) {
    return (unsigned)retro_atomic_load_acquire_int(&used);
}
