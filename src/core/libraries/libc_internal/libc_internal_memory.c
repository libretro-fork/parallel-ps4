/* SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <string.h>

#include "common/c_bridge.h"
#include "core/libraries/libc_internal/libc_internal_memory.h"
#include "core/libraries/libc_internal/libc_internal_threads.h"
#include "core/libraries/libc_internal/mspace_heap.h"

void* PS4_SYSV_ABI internal_memset(void* s, int c, size_t n) {
    return memset(s, c, n);
}

void* PS4_SYSV_ABI internal_memcpy(void* dest, const void* src, size_t n) {
    return memcpy(dest, src, n);
}

/* Annex K's, the same on every host: a copy that does not fit is not made, the destination
 * zeroed, and 22 (a NULL) or 34 (too long) given */
s32 PS4_SYSV_ABI internal_memcpy_s(void* dest, size_t destsz, const void* src, size_t count) {
    if (dest == NULL) {
        return 22;
    }
    if (src == NULL || count > destsz) {
        memset(dest, 0, destsz);
        return src == NULL ? 22 : 34;
    }
    memcpy(dest, src, count);
    return 0;
}

s32 PS4_SYSV_ABI internal_memcmp(const void* s1, const void* s2, size_t n) {
    return memcmp(s1, s2, n);
}

void* PS4_SYSV_ABI internal_memmove(void* dest, const void* src, size_t n) {
    return memmove(dest, src, n);
}

static u64 g_mspace_atomic_id_mask = 0;
static u64 g_mstate_table[64] = {0};

void PS4_SYSV_ABI sceLibcHeapGetTraceInfo(HeapInfoInfo* info) {
    info->mspace_atomic_id_mask = &g_mspace_atomic_id_mask;
    info->mstate_table = g_mstate_table;
    info->getSegmentInfo = 0;
}

/* The heaps a game's library makes in memory it mapped itself. The handle is the heap's book
 * at the start of that memory (mspace_heap.c); the book's spare pointer is the game's mutex
 * that guards it, as the library's own heaps have one. A handle that is not a heap (NULL
 * from a creation that failed, or one destroyed) gets nothing. */

#define POSIX_EINVAL 22
#define POSIX_ENOMEM 12

static kernel_pthread_mutex_t* mspace_mutex(mspace_heap_t* heap) {
    return (kernel_pthread_mutex_t*)mspace_heap_user(heap);
}

static mspace_heap_t* mspace_enter(void* msp) {
    mspace_heap_t* const heap = (mspace_heap_t*)msp;
    if (!mspace_heap_valid(heap)) {
        return NULL;
    }
    internal__Mtxlock(mspace_mutex(heap));
    return heap;
}

static void mspace_leave(mspace_heap_t* heap) {
    internal__Mtxunlock(mspace_mutex(heap));
}

void* PS4_SYSV_ABI sceLibcMspaceCreate(const char* name, void* base, size_t capacity, u32 flag) {
    mspace_heap_t* const heap = mspace_heap_create(base, capacity, name);
    if (heap == NULL) {
        c_log(C_LOG_LIB_LIBC_INTERNAL, C_LOG_LEVEL_ERROR, "sceLibcMspaceCreate",
              "no heap for '%s' in 0x%llx bytes at %p", name != NULL ? name : "",
              (unsigned long long)capacity, base);
        return NULL;
    }
    if (internal__Mtxinit(mspace_mutex(heap), mspace_heap_name(heap)) != 0) {
        c_log(C_LOG_LIB_LIBC_INTERNAL, C_LOG_LEVEL_ERROR, "sceLibcMspaceCreate",
              "no mutex for the heap '%s'", mspace_heap_name(heap));
        mspace_heap_end(heap);
        return NULL;
    }
    c_log(C_LOG_LIB_LIBC_INTERNAL, C_LOG_LEVEL_INFO, "sceLibcMspaceCreate",
          "heap '%s': 0x%llx bytes at %p, flag 0x%x", mspace_heap_name(heap),
          (unsigned long long)capacity, base, flag);
    return heap;
}

s32 PS4_SYSV_ABI sceLibcMspaceDestroy(void* msp) {
    mspace_heap_t* const heap = mspace_enter(msp);
    if (heap == NULL) {
        return -1;
    }
    mspace_heap_end(heap);
    mspace_leave(heap);
    internal__Mtxdst(mspace_mutex(heap));
    return 0;
}

static void* mspace_resize(void* msp, void* ptr, size_t size, size_t boundary) {
    mspace_heap_t* const heap = mspace_enter(msp);
    void* p;
    if (heap == NULL) {
        return NULL;
    }
    p = mspace_heap_realloc(heap, ptr, size, boundary);
    mspace_leave(heap);
    return p;
}

void* PS4_SYSV_ABI sceLibcMspaceMalloc(void* msp, size_t size) {
    return mspace_resize(msp, NULL, size, 0);
}

void* PS4_SYSV_ABI sceLibcMspaceMemalign(void* msp, size_t boundary, size_t size) {
    return mspace_resize(msp, NULL, size, boundary);
}

void* PS4_SYSV_ABI sceLibcMspaceRealloc(void* msp, void* ptr, size_t size) {
    return mspace_resize(msp, ptr, size, 0);
}

void* PS4_SYSV_ABI sceLibcMspaceReallocalign(void* msp, void* ptr, size_t boundary, size_t size) {
    return mspace_resize(msp, ptr, size, boundary);
}

void* PS4_SYSV_ABI sceLibcMspaceCalloc(void* msp, size_t count, size_t size) {
    void* p;
    if (size != 0 && count > (size_t)-1 / size) {
        return NULL;
    }
    p = mspace_resize(msp, NULL, count * size, 0);
    if (p != NULL) {
        memset(p, 0, count * size);
    }
    return p;
}

s32 PS4_SYSV_ABI sceLibcMspacePosixMemalign(void* msp, void** ptr, size_t boundary, size_t size) {
    void* p;
    if (ptr == NULL || boundary < sizeof(void*) || (boundary & (boundary - 1)) != 0) {
        return POSIX_EINVAL;
    }
    p = mspace_resize(msp, NULL, size, boundary);
    if (p == NULL) {
        return POSIX_ENOMEM;
    }
    *ptr = p;
    return 0;
}

s32 PS4_SYSV_ABI sceLibcMspaceFree(void* msp, void* ptr) {
    mspace_heap_t* const heap = mspace_enter(msp);
    int freed;
    if (heap == NULL) {
        return -1;
    }
    freed = mspace_heap_free(heap, ptr);
    mspace_leave(heap);
    if (!freed) {
        c_log(C_LOG_LIB_LIBC_INTERNAL, C_LOG_LEVEL_WARNING, "sceLibcMspaceFree",
              "%p is not a block in use of the heap '%s': left alone", ptr,
              mspace_heap_name(heap));
    }
    return 0;
}

size_t PS4_SYSV_ABI sceLibcMspaceMallocUsableSize(void* ptr) {
    return mspace_heap_usable_any(ptr);
}

s32 PS4_SYSV_ABI sceLibcMspaceMallocStats(void* msp, SceLibcMallocManagedSize* out) {
    mspace_heap_t* const heap = out != NULL ? mspace_enter(msp) : NULL;
    mspace_heap_stats_t stats;
    if (heap == NULL) {
        return -1;
    }
    mspace_heap_get_stats(heap, &stats);
    mspace_leave(heap);
    /* All of the caller's memory is the heap's from the start: it never grows */
    out->max_system_size = stats.capacity;
    out->current_system_size = stats.capacity;
    out->max_inuse_size = stats.max_in_use;
    out->current_inuse_size = stats.in_use;
    return 0;
}

s32 PS4_SYSV_ABI sceLibcMspaceIsHeapEmpty(void* msp) {
    mspace_heap_t* const heap = mspace_enter(msp);
    mspace_heap_stats_t stats;
    if (heap == NULL) {
        return -1;
    }
    mspace_heap_get_stats(heap, &stats);
    mspace_leave(heap);
    return stats.in_use == 0;
}
