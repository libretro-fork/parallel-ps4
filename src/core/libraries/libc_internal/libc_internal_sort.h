/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef SHADPS4_LIBC_INTERNAL_SORT_H
#define SHADPS4_LIBC_INTERNAL_SORT_H

/* libSceLibcInternal's qsort and bsearch (the comparison is the caller's function, called
 * as the game calls), rand, and the integer helpers abs and div. qsort sorts in place as a
 * heap: no memory of its own, no recursion, and never slower than n log n. Defined in
 * libc_internal_sort.c, registered in libs.cpp. */

#include <stddef.h>

#include <retro_common_api.h>

#include "common/types.h"

RETRO_BEGIN_DECLS

typedef s32(PS4_SYSV_ABI* libc_compare_fn)(const void* a, const void* b);

void PS4_SYSV_ABI internal_qsort(void* base, size_t count, size_t size, libc_compare_fn compare);
void* PS4_SYSV_ABI internal_bsearch(const void* key, const void* base, size_t count, size_t size,
                                    libc_compare_fn compare);

/* The C standard's example generator: 0 to 32767. One state for all threads, as there. */
s32 PS4_SYSV_ABI internal_rand(void);
void PS4_SYSV_ABI internal_srand(u32 seed);
s32 PS4_SYSV_ABI internal_rand_r(u32* state);

typedef struct libc_div {
    s32 quot;
    s32 rem;
} libc_div_t;

typedef struct libc_lldiv {
    s64 quot;
    s64 rem;
} libc_lldiv_t;

s32 PS4_SYSV_ABI internal_abs(s32 x);
/* labs too: the caller's long is 64 bits */
s64 PS4_SYSV_ABI internal_llabs(s64 x);
libc_div_t PS4_SYSV_ABI internal_div(s32 num, s32 den);
/* ldiv too */
libc_lldiv_t PS4_SYSV_ABI internal_lldiv(s64 num, s64 den);

/* random's numbers are from 0 to 2^31 - 1, from a generator of its own */
s64 PS4_SYSV_ABI internal_random(void);
void PS4_SYSV_ABI internal_srandom(u32 seed);

/* The bounds-checked forms (Annex K): the comparison gets @context as its third argument.
 * qsort_s gives 22 for a NULL array or comparison with something to sort. */
typedef s32(PS4_SYSV_ABI* libc_compare_s_fn)(const void* a, const void* b, void* context);
s32 PS4_SYSV_ABI internal_qsort_s(void* base, size_t count, size_t size,
                                  libc_compare_s_fn compare, void* context);
void* PS4_SYSV_ABI internal_bsearch_s(const void* key, const void* base, size_t count,
                                      size_t size, libc_compare_s_fn compare, void* context);

RETRO_END_DECLS

#endif
