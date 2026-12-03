/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <string.h>

#include <retro_atomic.h>

#include "common/c_bridge.h"
#include "common/run_once.h"
#include "core/libraries/libc_internal/libc_internal_stdlib.h"
#include "core/libraries/libc_internal/libc_internal_threads.h"
#include "core/libraries/libc_internal/mspace_heap.h"

#define POSIX_EINVAL 22
#define POSIX_ENOMEM 12

/* The heap's memory: 16-byte aligned by its first member */
static union {
    u64 align[2];
    u8 bytes[LIBC_HEAP_BYTES];
} heap_memory;
static mspace_heap_t* heap;
static run_once_t heap_once = RUN_ONCE_INIT;
static run_once_t heap_full_once = RUN_ONCE_INIT;

static kernel_pthread_mutex_t* heap_mutex(void) {
    return (kernel_pthread_mutex_t*)mspace_heap_user(heap);
}

static void heap_make(void* arg) {
    (void)arg;
    heap = mspace_heap_create(heap_memory.bytes, sizeof(heap_memory.bytes), "libcInternal");
    if (heap != NULL && internal__Mtxinit(heap_mutex(), "libcInternalHeap") != 0) {
        c_log(C_LOG_LIB_LIBC_INTERNAL, C_LOG_LEVEL_ERROR, "malloc", "no mutex for the heap");
    }
}

static void* heap_resize(void* ptr, size_t size, size_t boundary) {
    void* p;
    run_once(&heap_once, heap_make, NULL);
    internal__Mtxlock(heap_mutex());
    p = mspace_heap_realloc(heap, ptr, size, boundary);
    internal__Mtxunlock(heap_mutex());
    if (p == NULL && run_once_first(&heap_full_once)) {
        c_log(C_LOG_LIB_LIBC_INTERNAL, C_LOG_LEVEL_ERROR, "malloc",
              "the library's heap (0x%x bytes) has no room for 0x%llx: NULL from here on "
              "when it has none",
              (unsigned)LIBC_HEAP_BYTES, (unsigned long long)size);
    }
    return p;
}

void* PS4_SYSV_ABI internal_malloc(size_t size) {
    return heap_resize(NULL, size, 0);
}

void PS4_SYSV_ABI internal_free(void* ptr) {
    int freed;
    if (ptr == NULL) {
        return;
    }
    run_once(&heap_once, heap_make, NULL);
    internal__Mtxlock(heap_mutex());
    freed = mspace_heap_free(heap, ptr);
    internal__Mtxunlock(heap_mutex());
    if (!freed) {
        c_log(C_LOG_LIB_LIBC_INTERNAL, C_LOG_LEVEL_WARNING, "free",
              "%p is not a block in use of the library's heap: left alone", ptr);
    }
}

void* PS4_SYSV_ABI internal_calloc(size_t count, size_t size) {
    void* p;
    if (size != 0 && count > (size_t)-1 / size) {
        return NULL;
    }
    p = heap_resize(NULL, count * size, 0);
    if (p != NULL) {
        memset(p, 0, count * size);
    }
    return p;
}

void* PS4_SYSV_ABI internal_realloc(void* ptr, size_t size) {
    return heap_resize(ptr, size, 0);
}

void* PS4_SYSV_ABI internal_memalign(size_t boundary, size_t size) {
    return heap_resize(NULL, size, boundary);
}

s32 PS4_SYSV_ABI internal_posix_memalign(void** ptr, size_t boundary, size_t size) {
    void* p;
    if (ptr == NULL || boundary < sizeof(void*) || (boundary & (boundary - 1)) != 0) {
        return POSIX_EINVAL;
    }
    p = heap_resize(NULL, size, boundary);
    if (p == NULL) {
        return POSIX_ENOMEM;
    }
    *ptr = p;
    return 0;
}

size_t PS4_SYSV_ABI internal_malloc_usable_size(void* ptr) {
    return mspace_heap_usable_any(ptr);
}

/* What __cxa_atexit registered. A slot is taken by the count going up, filled, then marked
 * ready; __cxa_finalize takes a ready one by marking it done, so each is called once
 * whichever threads register and finalize at the same time. No lock. */
enum { ATEXIT_EMPTY = 0, ATEXIT_READY = 1, ATEXIT_DONE = 2 };

typedef struct atexit_entry {
    libc_atexit_fn fn;
    void* arg;
    void* dso;
    retro_atomic_int_t state;
} atexit_entry_t;

static atexit_entry_t atexit_table[LIBC_ATEXIT_MAX];
static retro_atomic_int_t atexit_count;
static run_once_t atexit_full_once = RUN_ONCE_INIT;

s32 PS4_SYSV_ABI internal___cxa_atexit(libc_atexit_fn fn, void* arg, void* dso) {
    int at;
    if (fn == NULL) {
        return -1;
    }
    if (retro_atomic_load_acquire_int(&atexit_count) >= LIBC_ATEXIT_MAX ||
        (at = retro_atomic_fetch_add_int(&atexit_count, 1)) >= LIBC_ATEXIT_MAX) {
        if (run_once_first(&atexit_full_once)) {
            c_log(C_LOG_LIB_LIBC_INTERNAL, C_LOG_LEVEL_ERROR, "__cxa_atexit",
                  "more than %d registered: refused from here on", LIBC_ATEXIT_MAX);
        }
        return -1;
    }
    atexit_table[at].fn = fn;
    atexit_table[at].arg = arg;
    atexit_table[at].dso = dso;
    retro_atomic_store_release_int(&atexit_table[at].state, ATEXIT_READY);
    return 0;
}

void PS4_SYSV_ABI internal___cxa_finalize(void* dso) {
    int at = retro_atomic_load_acquire_int(&atexit_count);
    if (at > LIBC_ATEXIT_MAX) {
        at = LIBC_ATEXIT_MAX;
    }
    while (at-- > 0) {
        atexit_entry_t* const e = &atexit_table[at];
        if (retro_atomic_load_acquire_int(&e->state) != ATEXIT_READY ||
            (dso != NULL && e->dso != dso)) {
            continue;
        }
        if (retro_atomic_cas_int(&e->state, ATEXIT_READY, ATEXIT_DONE)) {
            e->fn(e->arg);
        }
    }
}

void PS4_SYSV_ABI internal_abort(void) {
    c_unreachable(__FILE__, __LINE__, "abort", "a library of the game called abort");
}

void PS4_SYSV_ABI internal___cxa_pure_virtual(void) {
    c_unreachable(__FILE__, __LINE__, "__cxa_pure_virtual",
                  "a library of the game called a pure virtual function");
}

s32 PS4_SYSV_ABI internal_atexit(libc_atexit_fn fn) {
    return internal___cxa_atexit(fn, NULL, NULL);
}

void* PS4_SYSV_ABI internal_aligned_alloc(size_t boundary, size_t size) {
    return internal_memalign(boundary, size);
}

void* PS4_SYSV_ABI internal_valloc(size_t size) {
    return internal_memalign(LIBC_PAGE_BYTES, size);
}

void* PS4_SYSV_ABI internal_new_aligned(size_t size, size_t boundary) {
    return internal_memalign(boundary, size);
}

/* The C++ library's throwers: a library of the game calls one where it would throw (a
 * string too long, an index out of range, no memory). An exception of the game's cannot be
 * raised from here, and returning goes on into code written for the throw never to return:
 * the emulator stops, the log saying which it was and with what message. */
void PS4_SYSV_ABI internal_xout_of_range(const char* message) {
    c_unreachable(__FILE__, __LINE__, "std::out_of_range",
                  message != NULL ? message : "(no message)");
}

void PS4_SYSV_ABI internal_xlength_error(const char* message) {
    c_unreachable(__FILE__, __LINE__, "std::length_error",
                  message != NULL ? message : "(no message)");
}

void PS4_SYSV_ABI internal_xinvalid_argument(const char* message) {
    c_unreachable(__FILE__, __LINE__, "std::invalid_argument",
                  message != NULL ? message : "(no message)");
}

void PS4_SYSV_ABI internal_xruntime_error(const char* message) {
    c_unreachable(__FILE__, __LINE__, "std::runtime_error",
                  message != NULL ? message : "(no message)");
}

void PS4_SYSV_ABI internal_xoverflow_error(const char* message) {
    c_unreachable(__FILE__, __LINE__, "std::overflow_error",
                  message != NULL ? message : "(no message)");
}

void PS4_SYSV_ABI internal_xlogic_error(const char* message) {
    c_unreachable(__FILE__, __LINE__, "std::logic_error",
                  message != NULL ? message : "(no message)");
}

void PS4_SYSV_ABI internal_xrange_error(const char* message) {
    c_unreachable(__FILE__, __LINE__, "std::range_error",
                  message != NULL ? message : "(no message)");
}

void PS4_SYSV_ABI internal_xbad_alloc(void) {
    c_unreachable(__FILE__, __LINE__, "xbad_alloc",
                  "std::bad_alloc: an allocation of a library of the game failed");
}

void PS4_SYSV_ABI internal_xbad_function_call(void) {
    c_unreachable(__FILE__, __LINE__, "xbad_function_call",
                  "std::bad_function_call: a library of the game called an empty std::function");
}

void PS4_SYSV_ABI internal_terminate(void) {
    c_unreachable(__FILE__, __LINE__, "terminate",
                  "a library of the game called std::terminate");
}

void PS4_SYSV_ABI internal_stack_chk_fail(void) {
    c_unreachable(__FILE__, __LINE__, "__stack_chk_fail",
                  "a library of the game found its stack overwritten (__stack_chk_fail)");
}

void PS4_SYSV_ABI internal_exit(s32 status) {
    (void)status;
    internal___cxa_finalize(NULL);
    c_unreachable(__FILE__, __LINE__, "exit", "a library of the game called exit");
}

void PS4_SYSV_ABI internal__Exit(s32 status) {
    (void)status;
    c_unreachable(__FILE__, __LINE__, "_Exit", "a library of the game called _Exit");
}
