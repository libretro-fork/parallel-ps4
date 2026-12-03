/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "core/libraries/libc_internal/libc_internal_sort.h"

static void swap_bytes(u8* a, u8* b, size_t size) {
    while (size-- > 0) {
        const u8 t = *a;
        *a++ = *b;
        *b++ = t;
    }
}

/* Lets the element at @root sink to its place in the heap of @count elements */
static void sift_down(u8* base, size_t root, size_t count, size_t size,
                      libc_compare_fn compare) {
    for (;;) {
        size_t child = root * 2 + 1;
        if (child >= count) {
            return;
        }
        if (child + 1 < count &&
            compare(base + child * size, base + (child + 1) * size) < 0) {
            child++;
        }
        if (compare(base + root * size, base + child * size) >= 0) {
            return;
        }
        swap_bytes(base + root * size, base + child * size, size);
        root = child;
    }
}

void PS4_SYSV_ABI internal_qsort(void* base, size_t count, size_t size, libc_compare_fn compare) {
    u8* const b = (u8*)base;
    size_t i;
    if (count < 2 || size == 0) {
        return;
    }
    for (i = count / 2; i-- > 0;) {
        sift_down(b, i, count, size, compare);
    }
    for (i = count - 1; i > 0; i--) {
        swap_bytes(b, b + i * size, size);
        sift_down(b, 0, i, size, compare);
    }
}

void* PS4_SYSV_ABI internal_bsearch(const void* key, const void* base, size_t count, size_t size,
                                    libc_compare_fn compare) {
    const u8* b = (const u8*)base;
    while (count > 0) {
        const u8* const mid = b + (count / 2) * size;
        const s32 order = compare(key, mid);
        if (order == 0) {
            return (void*)mid;
        }
        if (order > 0) {
            b = mid + size;
            count -= count / 2 + 1;
        } else {
            count /= 2;
        }
    }
    return NULL;
}

static u32 rand_state = 1;

s32 PS4_SYSV_ABI internal_rand_r(u32* state) {
    *state = *state * 1103515245u + 12345u;
    return (s32)((*state >> 16) & 0x7fffu);
}

s32 PS4_SYSV_ABI internal_rand(void) {
    return internal_rand_r(&rand_state);
}

void PS4_SYSV_ABI internal_srand(u32 seed) {
    rand_state = seed;
}

s32 PS4_SYSV_ABI internal_abs(s32 x) {
    return x < 0 ? (s32)(0u - (u32)x) : x;
}

s64 PS4_SYSV_ABI internal_llabs(s64 x) {
    return x < 0 ? (s64)((u64)0 - (u64)x) : x;
}

libc_div_t PS4_SYSV_ABI internal_div(s32 num, s32 den) {
    libc_div_t r;
    r.quot = num / den;
    r.rem = num % den;
    return r;
}

libc_lldiv_t PS4_SYSV_ABI internal_lldiv(s64 num, s64 den) {
    libc_lldiv_t r;
    r.quot = num / den;
    r.rem = num % den;
    return r;
}

/* random and srandom: a generator of their own beside rand's, 31 bits a call */
static u64 random_state = 1;

s64 PS4_SYSV_ABI internal_random(void) {
    /* A 64-bit linear congruential step (the multiplier is Knuth's MMIX one), its top 31 bits */
    random_state = random_state * (((u64)0x5851f42d << 32) | 0x4c957f2du) +
                   (((u64)0x14057b7e << 32) | 0xf767814fu);
    return (s64)(random_state >> 33);
}

void PS4_SYSV_ABI internal_srandom(u32 seed) {
    random_state = seed;
}

/* qsort_s and bsearch_s (Annex K): the comparison is handed @context as its third argument */
static void sift_down_s(u8* base, size_t root, size_t count, size_t size,
                        libc_compare_s_fn compare, void* context) {
    for (;;) {
        size_t child = root * 2 + 1;
        if (child >= count) {
            return;
        }
        if (child + 1 < count &&
            compare(base + child * size, base + (child + 1) * size, context) < 0) {
            child++;
        }
        if (compare(base + root * size, base + child * size, context) >= 0) {
            return;
        }
        swap_bytes(base + root * size, base + child * size, size);
        root = child;
    }
}

s32 PS4_SYSV_ABI internal_qsort_s(void* base, size_t count, size_t size,
                                  libc_compare_s_fn compare, void* context) {
    u8* const b = (u8*)base;
    size_t i;
    if (count != 0 && (base == NULL || compare == NULL)) {
        return 22;
    }
    if (count < 2 || size == 0) {
        return 0;
    }
    for (i = count / 2; i-- > 0;) {
        sift_down_s(b, i, count, size, compare, context);
    }
    for (i = count - 1; i > 0; i--) {
        swap_bytes(b, b + i * size, size);
        sift_down_s(b, 0, i, size, compare, context);
    }
    return 0;
}

void* PS4_SYSV_ABI internal_bsearch_s(const void* key, const void* base, size_t count,
                                      size_t size, libc_compare_s_fn compare, void* context) {
    const u8* b = (const u8*)base;
    if (count != 0 && (key == NULL || base == NULL || compare == NULL)) {
        return NULL;
    }
    while (count > 0) {
        const u8* const mid = b + (count / 2) * size;
        const s32 order = compare(key, mid, context);
        if (order == 0) {
            return (void*)mid;
        }
        if (order > 0) {
            b = mid + size;
            count -= count / 2 + 1;
        } else {
            count /= 2;
        }
    }
    return NULL;
}
