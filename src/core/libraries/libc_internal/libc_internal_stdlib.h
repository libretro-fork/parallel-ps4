/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef SHADPS4_LIBC_INTERNAL_STDLIB_H
#define SHADPS4_LIBC_INTERNAL_STDLIB_H

/* libSceLibcInternal's own heap (malloc, free and the rest, operator new and delete), what
 * is registered to run at the end (__cxa_atexit, __cxa_finalize), abort and
 * __cxa_pure_virtual.
 *
 * The heap is one piece of the core's own memory, LIBC_HEAP_BYTES of it, there from the
 * start (nothing is taken from the host when a caller allocates), kept by mspace_heap.c and
 * guarded by a mutex of the game's as the library's own heap is. When it is full an
 * allocation gives NULL, and says so in the log once.
 *
 * Defined in libc_internal_stdlib.c, registered in libs.cpp. */

#include <stddef.h>

#include <retro_common_api.h>

#include "common/types.h"

RETRO_BEGIN_DECLS

#define LIBC_HEAP_BYTES (32u * 1024u * 1024u)

/* How many __cxa_atexit can register; past it they are refused (-1) */
#define LIBC_ATEXIT_MAX 1024

typedef void(PS4_SYSV_ABI* libc_atexit_fn)(void* arg);

void* PS4_SYSV_ABI internal_malloc(size_t size);
void PS4_SYSV_ABI internal_free(void* ptr);
void* PS4_SYSV_ABI internal_calloc(size_t count, size_t size);
void* PS4_SYSV_ABI internal_realloc(void* ptr, size_t size);
void* PS4_SYSV_ABI internal_memalign(size_t boundary, size_t size);
s32 PS4_SYSV_ABI internal_posix_memalign(void** ptr, size_t boundary, size_t size);
size_t PS4_SYSV_ABI internal_malloc_usable_size(void* ptr);
void* PS4_SYSV_ABI internal_aligned_alloc(size_t boundary, size_t size);
/* Aligned to a page of the console's (16 KiB) */
#define LIBC_PAGE_BYTES 16384
void* PS4_SYSV_ABI internal_valloc(size_t size);
/* operator new with an alignment (its arguments the other way round from memalign's). The
 * other forms of operator new and delete (nothrow, sized, aligned) are malloc and free: the
 * arguments after the first are not looked at. */
void* PS4_SYSV_ABI internal_new_aligned(size_t size, size_t boundary);

/* @fn(@arg) to be called when the module @dso ends (or at __cxa_finalize(NULL)): 0, or -1
 * when the table is full */
s32 PS4_SYSV_ABI internal___cxa_atexit(libc_atexit_fn fn, void* arg, void* dso);
/* Calls what was registered for @dso (for anything, when NULL), newest first, each once */
void PS4_SYSV_ABI internal___cxa_finalize(void* dso);
/* atexit: registered for no module, so called at __cxa_finalize(NULL); the function takes no
 * argument and is given a NULL one, which it does not see */
s32 PS4_SYSV_ABI internal_atexit(libc_atexit_fn fn);

/* Both stop the emulator with a line in the log saying which it was */
void PS4_SYSV_ABI internal_abort(void);
void PS4_SYSV_ABI internal___cxa_pure_virtual(void);

/* The C++ library's throwers (std::_Xout_of_range and the rest), std::terminate and
 * __stack_chk_fail: each stops the emulator with a line in the log saying which it was,
 * with the message it was given */
void PS4_SYSV_ABI internal_xout_of_range(const char* message);
void PS4_SYSV_ABI internal_xlength_error(const char* message);
void PS4_SYSV_ABI internal_xinvalid_argument(const char* message);
void PS4_SYSV_ABI internal_xruntime_error(const char* message);
void PS4_SYSV_ABI internal_xoverflow_error(const char* message);
void PS4_SYSV_ABI internal_xlogic_error(const char* message);
void PS4_SYSV_ABI internal_xrange_error(const char* message);
void PS4_SYSV_ABI internal_xbad_alloc(void);
void PS4_SYSV_ABI internal_xbad_function_call(void);
void PS4_SYSV_ABI internal_terminate(void);
void PS4_SYSV_ABI internal_stack_chk_fail(void);

/* exit calls what atexit and __cxa_atexit registered, then stops the emulator with a line
 * in the log, as abort does; _Exit and quick_exit stop it at once */
void PS4_SYSV_ABI internal_exit(s32 status);
void PS4_SYSV_ABI internal__Exit(s32 status);

RETRO_END_DECLS

#endif
