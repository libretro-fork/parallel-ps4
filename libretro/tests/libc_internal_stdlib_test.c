/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The core's own libSceLibcInternal: its heap (malloc, calloc, realloc, memalign, free) and
 * what __cxa_atexit registers, which __cxa_finalize calls once each, newest first, a
 * module's alone or everything. The game's mutex, the log and the emulator's stop are
 * stand-ins here. */

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "common/c_bridge.h"
#include "common/run_once.h"
#include "core/libraries/libc_internal/libc_internal_stdlib.h"
#include "core/libraries/libc_internal/libc_internal_threads.h"

#define CHECK(cond)                                                                            \
    do {                                                                                       \
        if (!(cond)) {                                                                         \
            printf("libc_internal_stdlib_test: line %d: %s\n", __LINE__, #cond);               \
            return 1;                                                                          \
        }                                                                                      \
    } while (0)

static int locked, logged;

s32 PS4_SYSV_ABI internal__Mtxinit(kernel_pthread_mutex_t* mtx, const char* name) {
    (void)mtx;
    (void)name;
    return 0;
}
s32 PS4_SYSV_ABI internal__Mtxlock(kernel_pthread_mutex_t* mtx) {
    (void)mtx;
    locked++;
    return 0;
}
s32 PS4_SYSV_ABI internal__Mtxunlock(kernel_pthread_mutex_t* mtx) {
    (void)mtx;
    locked--;
    return 0;
}
void c_log(enum c_log_class log_class, enum c_log_level level, const char* func, const char* fmt,
           ...) {
    (void)log_class;
    (void)level;
    (void)func;
    (void)fmt;
    logged++;
}
/* The stop, a stand-in: what it was called with is kept */
static const char* stop_func;
static const char* stop_msg;
static int stops;
void c_unreachable(const char* file, int line, const char* func, const char* msg) {
    (void)file;
    (void)line;
    stop_func = func;
    stop_msg = msg;
    stops++;
}

static int order[8];
static int calls;

static void PS4_SYSV_ABI note(void* arg) {
    if (calls < 8) {
        order[calls] = (int)(size_t)arg;
    }
    calls++;
}

int main(void) {
    static int dso_a, dso_b;
    char* p;
    char* q;
    void* r = NULL;
    int i;
    run_once_setup();

    p = (char*)internal_malloc(100);
    CHECK(p != NULL && ((size_t)p & 15) == 0 && internal_malloc_usable_size(p) >= 100);
    memset(p, 0x5a, 100);
    q = (char*)internal_realloc(p, 5000);
    CHECK(q != NULL && q[0] == 0x5a && q[99] == 0x5a);
    p = (char*)internal_calloc(10, 30);
    CHECK(p != NULL);
    for (i = 0; i < 300; i++) {
        CHECK(p[i] == 0);
    }
    CHECK(internal_calloc((size_t)-1, 16) == NULL);
    CHECK(((size_t)internal_memalign(4096, 10) & 4095) == 0);
    CHECK(internal_posix_memalign(&r, 256, 10) == 0 && r != NULL && ((size_t)r & 255) == 0);
    CHECK(internal_posix_memalign(&r, 3, 10) == 22);
    internal_free(r);
    internal_free(q);
    internal_free(p);
    internal_free(NULL);
    CHECK(logged == 0);
    internal_free(&dso_a); /* not the heap's: said, and left alone */
    CHECK(logged == 1);
    CHECK(internal_malloc(LIBC_HEAP_BYTES) == NULL && logged == 2);
    CHECK(internal_malloc(LIBC_HEAP_BYTES) == NULL && logged == 2); /* said once */
    CHECK(locked == 0);

    CHECK(internal___cxa_atexit(NULL, NULL, &dso_a) == -1);
    CHECK(internal___cxa_atexit(note, (void*)1, &dso_a) == 0);
    CHECK(internal___cxa_atexit(note, (void*)2, &dso_b) == 0);
    CHECK(internal___cxa_atexit(note, (void*)3, &dso_a) == 0);
    CHECK(internal___cxa_atexit(note, (void*)4, NULL) == 0);
    internal___cxa_finalize(&dso_a);
    CHECK(calls == 2 && order[0] == 3 && order[1] == 1);
    internal___cxa_finalize(&dso_a);
    CHECK(calls == 2);
    CHECK(internal_atexit(note) == 0);
    internal___cxa_finalize(NULL);
    CHECK(calls == 5 && order[2] == 0 && order[3] == 4 && order[4] == 2);
    internal___cxa_finalize(NULL);
    CHECK(calls == 5);

    for (i = 5; i < LIBC_ATEXIT_MAX; i++) {
        CHECK(internal___cxa_atexit(note, NULL, &dso_b) == 0);
    }
    CHECK(internal___cxa_atexit(note, NULL, &dso_b) == -1 && logged == 3);
    CHECK(internal___cxa_atexit(note, NULL, &dso_b) == -1 && logged == 3);
    internal___cxa_finalize(&dso_b);
    CHECK(calls == LIBC_ATEXIT_MAX);
    /* The C++ library's throwers stop with which it was and its message */
    internal_xout_of_range("invalid string position");
    CHECK(stops == 1 && strcmp(stop_func, "std::out_of_range") == 0 &&
          strcmp(stop_msg, "invalid string position") == 0);
    internal_xlength_error(NULL);
    CHECK(stops == 2 && strcmp(stop_func, "std::length_error") == 0 &&
          strcmp(stop_msg, "(no message)") == 0);
    internal_xbad_alloc();
    CHECK(stops == 3 && strstr(stop_msg, "std::bad_alloc") != NULL);
    internal_xbad_function_call();
    internal_terminate();
    internal_stack_chk_fail();
    CHECK(stops == 6 && strcmp(stop_func, "__stack_chk_fail") == 0);
    /* exit: what is registered is called (all of it has been here), then the stop */
    calls = 0;
    internal_exit(0);
    CHECK(calls == 0 && stops == 7 && strcmp(stop_func, "exit") == 0);
    internal__Exit(1);
    CHECK(stops == 8 && strcmp(stop_func, "_Exit") == 0);
    printf("libc_internal_stdlib_test: ok\n");
    return 0;
}
