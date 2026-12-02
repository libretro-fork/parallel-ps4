/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <stddef.h>
#include <string.h>

#include <retro_atomic.h>
#include <rthreads/retro_eventcount.h>

#include <rthreads/rthreads.h>

#include "common/c_bridge.h"
#include "common/run_once.h"
#include "core/libraries/libc_internal/libc_internal_threads.h"

/* "SceLibcI_" and @name, or "SceLibcI", cut to what @size holds: as snprintf wrote it */
static void getMutexName(char* buf, size_t size, const char* name) {
    static const char prefix[] = "SceLibcI";
    size_t n = 0;
    size_t i;
    for (i = 0; prefix[i] != '\0' && n + 1 < size; i++) {
        buf[n++] = prefix[i];
    }
    if (name != NULL) {
        if (n + 1 < size) {
            buf[n++] = '_';
        }
        for (i = 0; name[i] != '\0' && n + 1 < size; i++) {
            buf[n++] = name[i];
        }
    }
    buf[n] = '\0';
}

s32 PS4_SYSV_ABI internal__Mtxinit(kernel_pthread_mutex_t* mtx, const char* name) {
    char mtx_name[0x20];
    kernel_pthread_mutexattr_t attr = NULL;
    s32 result;
    getMutexName(mtx_name, sizeof(mtx_name), name);

    result = kernel_pthread_mutexattr_init(&attr);
    if (result != 0) {
        return 1;
    }

    result = kernel_pthread_mutexattr_settype(&attr, KERNEL_PTHREAD_MUTEX_RECURSIVE);
    if (result == 0) {
        const s32 mtx_init_result = kernel_pthread_mutex_init_named(mtx, &attr, mtx_name);
        result = kernel_pthread_mutexattr_destroy(&attr);
        if (mtx_init_result == 0 && result == 0) {
            return 0;
        }
    } else {
        kernel_pthread_mutexattr_destroy(&attr);
    }

    return 1;
}

s32 PS4_SYSV_ABI internal__Mtxlock(kernel_pthread_mutex_t* mtx) {
    return kernel_pthread_mutex_lock(mtx) != 0;
}

s32 PS4_SYSV_ABI internal__Mtxunlock(kernel_pthread_mutex_t* mtx) {
    return kernel_pthread_mutex_unlock(mtx) != 0;
}

s32 PS4_SYSV_ABI internal__Mtxdst(kernel_pthread_mutex_t* mtx) {
    return kernel_pthread_mutex_destroy(mtx) != 0;
}

/* The C++ ABI's guards for function-local statics (__cxa_guard_acquire and the rest), which
 * the game's prx files call through libSceLibcInternal. The guard's first word: byte 0 is set
 * once the object is made (the game's own inline check reads that byte before calling here),
 * byte 1 while a thread makes it; the second word, which thread that is.
 *
 * A thread that finds another making it waits as the game's clock counts waits (idle, on an
 * eventcount all guards share), for 5 seconds of the game's time at most: a maker that never
 * ends (one that waits on a service the emulator does not give) would otherwise hold every
 * other thread that reaches that object for ever, and a thread blocked where the clock does
 * not see it held the game's time with it (Code Vein crawled at a frame a second after a
 * scripted scene, its levels pending for ever, once its NpToolkit statics were made). Past
 * that, and for a thread that comes back to an object it is making itself, it is told the
 * object is made, as the stubs before this told every caller. */

#define GUARD_DONE 0x1
#define GUARD_BUSY 0x100
#define GUARD_WAIT_NS 5000000000ull

static retro_eventcount_t guard_ec;
static int guard_ec_ok;
static run_once_t guard_once = RUN_ONCE_INIT;

static void guard_setup(void* arg) {
    (void)arg;
    /* Lock-free wherever the core is built; the plain one only where that cannot be had */
    guard_ec_ok = retro_eventcount_init_lock_free(&guard_ec) || retro_eventcount_init(&guard_ec);
}

typedef struct {
    retro_atomic_int_t* word;
    int seen;
} guard_wait_t;

static int guard_moved(void* ctx) {
    const guard_wait_t* const w = (const guard_wait_t*)ctx;
    return retro_atomic_load_acquire_int(w->word) != w->seen;
}

static int guard_self(void) {
    /* Never 0, which is no thread */
    return (int)(sthread_get_current_thread_id() | 1u);
}

s32 PS4_SYSV_ABI internal___cxa_guard_acquire(u64* guard) {
    retro_atomic_int_t* const word = (retro_atomic_int_t*)guard;
    retro_atomic_int_t* const owner = (retro_atomic_int_t*)guard + 1;
    const int self = guard_self();
    u64 deadline = 0;
    run_once(&guard_once, guard_setup, NULL);
    for (;;) {
        const int v = retro_atomic_load_acquire_int(word);
        guard_wait_t w;
        if (v & GUARD_DONE) {
            return 0;
        }
        if (!(v & GUARD_BUSY)) {
            if (retro_atomic_cas_int(word, v, v | GUARD_BUSY)) {
                retro_atomic_store_release_int(owner, self);
                return 1;
            }
            continue;
        }
        if (retro_atomic_load_acquire_int(owner) == self) {
            c_log(C_LOG_LIB_LIBC_INTERNAL, C_LOG_LEVEL_WARNING, "__cxa_guard_acquire",
                  "the static at %p is reached again by the thread making it: told it is made",
                  (void*)guard);
            return 0;
        }
        if (!guard_ec_ok) {
            return 0;
        }
        if (deadline == 0) {
            deadline = kernel_game_deadline_in(GUARD_WAIT_NS);
        }
        w.word = word;
        w.seen = v;
        if (!kernel_game_wait(&guard_ec, deadline, guard_moved, &w)) {
            c_log(C_LOG_LIB_LIBC_INTERNAL, C_LOG_LEVEL_WARNING, "__cxa_guard_acquire",
                  "the static at %p has been made by another thread for 5 s of the game's "
                  "time: told it is made",
                  (void*)guard);
            return 0;
        }
    }
}

void PS4_SYSV_ABI internal___cxa_guard_release(u64* guard) {
    retro_atomic_int_t* const word = (retro_atomic_int_t*)guard;
    const int v = retro_atomic_load_acquire_int(word);
    retro_atomic_store_release_int((retro_atomic_int_t*)guard + 1, 0);
    retro_atomic_store_release_int(word, (v & ~GUARD_BUSY) | GUARD_DONE);
    if (guard_ec_ok) {
        retro_eventcount_notify(&guard_ec);
    }
}

void PS4_SYSV_ABI internal___cxa_guard_abort(u64* guard) {
    retro_atomic_int_t* const word = (retro_atomic_int_t*)guard;
    const int v = retro_atomic_load_acquire_int(word);
    retro_atomic_store_release_int((retro_atomic_int_t*)guard + 1, 0);
    retro_atomic_store_release_int(word, v & ~GUARD_BUSY);
    if (guard_ec_ok) {
        retro_eventcount_notify(&guard_ec);
    }
}
