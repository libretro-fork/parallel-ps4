/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <string.h>

#include <retro_atomic.h>
#include <rthreads/rthreads.h>

#include "common/thread_name.h"

#if defined(_MSC_VER)
#define THREAD_NAME_LOCAL __declspec(thread)
#else
#define THREAD_NAME_LOCAL __thread
#endif

static THREAD_NAME_LOCAL char thread_name_buf[THREAD_NAME_MAX + 1];

#define THREAD_NAME_EMULATOR 64
#define THREAD_NAME_KEPT 40

typedef struct {
    retro_atomic_int_t ready;
    unsigned long id;
    char name[THREAD_NAME_KEPT];
} thread_name_entry_t;

static thread_name_entry_t thread_name_emulators[THREAD_NAME_EMULATOR];
static retro_atomic_int_t thread_name_emulators_count;

void thread_name_set(const char* name) {
    size_t len = name ? strlen(name) : 0;
    if (len > THREAD_NAME_MAX)
        len = THREAD_NAME_MAX;
    if (len)
        memcpy(thread_name_buf, name, len);
    thread_name_buf[len] = '\0';
    sthread_setname(thread_name_buf);
    if (len > 8 && memcmp(name, "shadPS4:", 8) == 0) {
        const int i = retro_atomic_fetch_add_int(&thread_name_emulators_count, 1);
        if (i >= 0 && i < THREAD_NAME_EMULATOR) {
            thread_name_entry_t* const e = &thread_name_emulators[i];
            const size_t kept = len < THREAD_NAME_KEPT - 1 ? len : THREAD_NAME_KEPT - 1;
            memcpy(e->name, name, kept);
            e->name[kept] = '\0';
            e->id = (unsigned long)sthread_get_current_thread_id();
            retro_atomic_store_release_int(&e->ready, 1);
        }
    }
}

int thread_name_emulator(unsigned i, char* name, size_t size, unsigned long* id) {
    int count = retro_atomic_load_acquire_int(&thread_name_emulators_count);
    const thread_name_entry_t* e;
    if (count > THREAD_NAME_EMULATOR)
        count = THREAD_NAME_EMULATOR;
    if (i >= (unsigned)count || size == 0)
        return 0;
    e = &thread_name_emulators[i];
    if (!retro_atomic_load_acquire_int((retro_atomic_int_t*)&e->ready)) {
        name[0] = '\0';
        *id = 0;
        return 1;
    }
    strncpy(name, e->name, size - 1);
    name[size - 1] = '\0';
    *id = e->id;
    return 1;
}

const char* thread_name_get(void) {
    return thread_name_buf;
}
