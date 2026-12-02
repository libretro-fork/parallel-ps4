/* SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef SHADPS4_LIBC_INTERNAL_MEMORY_H
#define SHADPS4_LIBC_INTERNAL_MEMORY_H

/* libSceLibcInternal's memory functions: the host's, the heap's trace info, which shows
 * an empty heap, and the heaps a caller makes in memory of its own (sceLibcMspaceCreate and
 * the rest, over mspace_heap.c). Defined in libc_internal_memory.c, registered in libs.cpp. */

#include <stddef.h>

#include <retro_common_api.h>

#include "common/types.h"

RETRO_BEGIN_DECLS

typedef struct HeapInfoInfo {
    u64 size;
    u32 flag;
    u32 getSegmentInfo;
    u64* mspace_atomic_id_mask;
    u64* mstate_table;
} HeapInfoInfo;

void* PS4_SYSV_ABI internal_memset(void* s, int c, size_t n);
void* PS4_SYSV_ABI internal_memcpy(void* dest, const void* src, size_t n);
s32 PS4_SYSV_ABI internal_memcpy_s(void* dest, size_t destsz, const void* src, size_t count);
s32 PS4_SYSV_ABI internal_memcmp(const void* s1, const void* s2, size_t n);
void* PS4_SYSV_ABI internal_memmove(void* dest, const void* src, size_t n);
void PS4_SYSV_ABI sceLibcHeapGetTraceInfo(HeapInfoInfo* info);

/* What sceLibcMspaceMallocStats fills in (the caller sets @size and @version) */
typedef struct SceLibcMallocManagedSize {
    u16 size;
    u16 version;
    u32 reserved1;
    u64 max_system_size;
    u64 current_system_size;
    u64 max_inuse_size;
    u64 current_inuse_size;
} SceLibcMallocManagedSize;

/* A heap in @capacity bytes at @base, which the caller has mapped: the handle, or NULL.
 * Each heap has a mutex of the game's (recursive, as the library's), taken around every
 * call, whatever @flag says of the caller's threads. */
void* PS4_SYSV_ABI sceLibcMspaceCreate(const char* name, void* base, size_t capacity, u32 flag);
s32 PS4_SYSV_ABI sceLibcMspaceDestroy(void* msp);
void* PS4_SYSV_ABI sceLibcMspaceMalloc(void* msp, size_t size);
s32 PS4_SYSV_ABI sceLibcMspaceFree(void* msp, void* ptr);
void* PS4_SYSV_ABI sceLibcMspaceCalloc(void* msp, size_t count, size_t size);
void* PS4_SYSV_ABI sceLibcMspaceRealloc(void* msp, void* ptr, size_t size);
void* PS4_SYSV_ABI sceLibcMspaceMemalign(void* msp, size_t boundary, size_t size);
void* PS4_SYSV_ABI sceLibcMspaceReallocalign(void* msp, void* ptr, size_t boundary, size_t size);
s32 PS4_SYSV_ABI sceLibcMspacePosixMemalign(void* msp, void** ptr, size_t boundary, size_t size);
size_t PS4_SYSV_ABI sceLibcMspaceMallocUsableSize(void* ptr);
s32 PS4_SYSV_ABI sceLibcMspaceMallocStats(void* msp, SceLibcMallocManagedSize* out);
s32 PS4_SYSV_ABI sceLibcMspaceIsHeapEmpty(void* msp);

RETRO_END_DECLS

#endif
