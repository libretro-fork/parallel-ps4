/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <string.h>

#include "core/libraries/libc_internal/mspace_heap.h"

#define MSPACE_MAGIC 0x3145434150534d53ull /* "SMSPACE1" */
#define MSPACE_ALIGN 16
#define MSPACE_HEAD 16
#define MSPACE_MIN_BLOCK 32
#define MSPACE_BINS 48
#define MSPACE_USED 1

/* A block's head. @size is the whole block's, head included, with MSPACE_USED in its low
 * bit; @prev is the size of the block before it, 0 for the first. */
typedef struct mspace_block {
    u64 size;
    u64 prev;
} mspace_block_t;

/* What a free block keeps where the caller's bytes were */
typedef struct mspace_links {
    mspace_block_t* next;
    mspace_block_t* before;
} mspace_links_t;

struct mspace_heap {
    u64 magic;
    u8* first;
    u8* end;
    u64 capacity;
    u64 in_use;
    u64 max_in_use;
    u64 bin_map;
    void* user;
    char name[32];
    mspace_block_t* bins[MSPACE_BINS];
};

static u64 block_size(const mspace_block_t* b) {
    return b->size & ~(u64)(MSPACE_ALIGN - 1);
}

static mspace_links_t* block_links(mspace_block_t* b) {
    return (mspace_links_t*)((u8*)b + MSPACE_HEAD);
}

static mspace_block_t* block_after(const mspace_heap_t* heap, mspace_block_t* b) {
    u8* const next = (u8*)b + block_size(b);
    return next < heap->end ? (mspace_block_t*)next : NULL;
}

/* The list for blocks of @size: one per power of two from 32 up */
static unsigned bin_of(u64 size) {
    unsigned log = 0;
    if (size >> 32) {
        size >>= 32;
        log += 32;
    }
    if (size >> 16) {
        size >>= 16;
        log += 16;
    }
    if (size >> 8) {
        size >>= 8;
        log += 8;
    }
    if (size >> 4) {
        size >>= 4;
        log += 4;
    }
    if (size >> 2) {
        size >>= 2;
        log += 2;
    }
    if (size >> 1) {
        log += 1;
    }
    log = log < 5 ? 0 : log - 5;
    return log < MSPACE_BINS ? log : MSPACE_BINS - 1;
}

static void bin_insert(mspace_heap_t* heap, mspace_block_t* b) {
    const unsigned bin = bin_of(block_size(b));
    mspace_links_t* const links = block_links(b);
    links->before = NULL;
    links->next = heap->bins[bin];
    if (links->next != NULL) {
        block_links(links->next)->before = b;
    }
    heap->bins[bin] = b;
    heap->bin_map |= (u64)1 << bin;
}

static void bin_remove(mspace_heap_t* heap, mspace_block_t* b) {
    const unsigned bin = bin_of(block_size(b));
    mspace_links_t* const links = block_links(b);
    if (links->before != NULL) {
        block_links(links->before)->next = links->next;
    } else {
        heap->bins[bin] = links->next;
        if (links->next == NULL) {
            heap->bin_map &= ~((u64)1 << bin);
        }
    }
    if (links->next != NULL) {
        block_links(links->next)->before = links->before;
    }
}

/* Tells the block after @b how big @b is now */
static void block_tell_next(const mspace_heap_t* heap, mspace_block_t* b) {
    mspace_block_t* const next = block_after(heap, b);
    if (next != NULL) {
        next->prev = block_size(b);
    }
}

/* Where in the free block @b a block of @need bytes can start so that what the caller gets
 * is aligned to @align, with nothing or a whole block left before it; NULL when it does not
 * fit. */
static u8* block_fit(const mspace_block_t* b, u64 need, u64 align) {
    const u8* const start = (const u8*)b;
    const u64 size = block_size(b);
    const u64 payload = (u64)(size_t)(start + MSPACE_HEAD);
    u64 at = (payload + (align - 1)) & ~(align - 1);
    if (at != payload) {
        while (at - payload < MSPACE_MIN_BLOCK) {
            at += align;
        }
    }
    if (at - payload > size || size - (at - payload) < need) {
        return NULL;
    }
    return (u8*)start + (at - payload);
}

/* Cuts the used block @b down to @need bytes when what is left over makes a block, which
 * goes back to the free ones (joined with a free block after it) */
static void block_trim(mspace_heap_t* heap, mspace_block_t* b, u64 need) {
    const u64 size = block_size(b);
    mspace_block_t* rest;
    mspace_block_t* next;
    if (size - need < MSPACE_MIN_BLOCK) {
        return;
    }
    b->size = need | MSPACE_USED;
    rest = (mspace_block_t*)((u8*)b + need);
    rest->size = size - need;
    rest->prev = need;
    next = block_after(heap, rest);
    if (next != NULL && !(next->size & MSPACE_USED)) {
        bin_remove(heap, next);
        rest->size += block_size(next);
    }
    block_tell_next(heap, rest);
    bin_insert(heap, rest);
}

static void count_in_use(mspace_heap_t* heap, u64 before, u64 after) {
    heap->in_use = heap->in_use - before + after;
    if (heap->in_use > heap->max_in_use) {
        heap->max_in_use = heap->in_use;
    }
}

/* The used block whose bytes start at @p, or NULL when @p is not one */
static mspace_block_t* block_of(const mspace_heap_t* heap, const void* p) {
    const u8* const at = (const u8*)p;
    mspace_block_t* b;
    mspace_block_t* next;
    u64 size;
    if (at < heap->first + MSPACE_HEAD || at >= heap->end ||
        ((u64)(size_t)at & (MSPACE_ALIGN - 1)) != 0) {
        return NULL;
    }
    b = (mspace_block_t*)(size_t)(at - MSPACE_HEAD);
    size = block_size(b);
    if (!(b->size & MSPACE_USED) || size < MSPACE_MIN_BLOCK ||
        size > (u64)(heap->end - (const u8*)b)) {
        return NULL;
    }
    next = block_after(heap, b);
    if (next != NULL && next->prev != size) {
        return NULL;
    }
    return b;
}

static int size_to_need(const mspace_heap_t* heap, size_t size, size_t* align, u64* need) {
    if (*align < MSPACE_ALIGN) {
        *align = MSPACE_ALIGN;
    }
    if ((*align & (*align - 1)) != 0 || (u64)size > heap->capacity ||
        (u64)*align > heap->capacity) {
        return 0;
    }
    *need = (((u64)size + (MSPACE_ALIGN - 1)) & ~(u64)(MSPACE_ALIGN - 1)) + MSPACE_HEAD;
    if (*need < MSPACE_MIN_BLOCK) {
        *need = MSPACE_MIN_BLOCK;
    }
    return 1;
}

mspace_heap_t* mspace_heap_create(void* base, size_t capacity, const char* name) {
    const u64 addr = (u64)(size_t)base;
    const u64 aligned = (addr + (MSPACE_ALIGN - 1)) & ~(u64)(MSPACE_ALIGN - 1);
    const u64 book = (sizeof(mspace_heap_t) + (MSPACE_ALIGN - 1)) & ~(u64)(MSPACE_ALIGN - 1);
    mspace_heap_t* heap;
    mspace_block_t* b;
    u64 room;
    size_t i;
    if (base == NULL || (u64)capacity < (aligned - addr) + book + MSPACE_MIN_BLOCK) {
        return NULL;
    }
    room = ((u64)capacity - (aligned - addr) - book) & ~(u64)(MSPACE_ALIGN - 1);
    heap = (mspace_heap_t*)(size_t)aligned;
    memset(heap, 0, sizeof(*heap));
    heap->first = (u8*)heap + book;
    heap->end = heap->first + room;
    heap->capacity = room;
    if (name != NULL) {
        for (i = 0; i + 1 < sizeof(heap->name) && name[i] != '\0'; i++) {
            heap->name[i] = name[i];
        }
    }
    b = (mspace_block_t*)heap->first;
    b->size = room;
    b->prev = 0;
    bin_insert(heap, b);
    heap->magic = MSPACE_MAGIC;
    return heap;
}

int mspace_heap_valid(const mspace_heap_t* heap) {
    return heap != NULL && ((u64)(size_t)heap & (MSPACE_ALIGN - 1)) == 0 &&
           heap->magic == MSPACE_MAGIC;
}

void mspace_heap_end(mspace_heap_t* heap) {
    heap->magic = 0;
}

void** mspace_heap_user(mspace_heap_t* heap) {
    return &heap->user;
}

const char* mspace_heap_name(const mspace_heap_t* heap) {
    return heap->name;
}

void* mspace_heap_alloc(mspace_heap_t* heap, size_t size, size_t align) {
    u64 need;
    u64 map;
    unsigned bin;
    if (!size_to_need(heap, size, &align, &need)) {
        return NULL;
    }
    bin = bin_of(need);
    map = heap->bin_map >> bin;
    for (; map != 0; map >>= 1, bin++) {
        mspace_block_t* b;
        if (!(map & 1)) {
            continue;
        }
        for (b = heap->bins[bin]; b != NULL; b = block_links(b)->next) {
            u8* const at = block_fit(b, need, align);
            const u64 size_all = block_size(b);
            u64 front;
            if (at == NULL) {
                continue;
            }
            bin_remove(heap, b);
            front = (u64)(at - (u8*)b);
            if (front != 0) {
                mspace_block_t* const cut = (mspace_block_t*)at;
                b->size = front;
                bin_insert(heap, b);
                cut->prev = front;
                cut->size = size_all - front;
                b = cut;
            }
            b->size = block_size(b) | MSPACE_USED;
            block_tell_next(heap, b);
            block_trim(heap, b, need);
            count_in_use(heap, 0, block_size(b));
            return (u8*)b + MSPACE_HEAD;
        }
    }
    return NULL;
}

static void block_release(mspace_heap_t* heap, mspace_block_t* b) {
    mspace_block_t* next;
    count_in_use(heap, block_size(b), 0);
    b->size = block_size(b);
    next = block_after(heap, b);
    if (next != NULL && !(next->size & MSPACE_USED)) {
        bin_remove(heap, next);
        b->size += block_size(next);
    }
    if (b->prev != 0) {
        mspace_block_t* const before = (mspace_block_t*)((u8*)b - b->prev);
        if (!(before->size & MSPACE_USED)) {
            bin_remove(heap, before);
            before->size += b->size;
            b = before;
        }
    }
    block_tell_next(heap, b);
    bin_insert(heap, b);
}

int mspace_heap_free(mspace_heap_t* heap, void* p) {
    mspace_block_t* b;
    if (p == NULL) {
        return 1;
    }
    b = block_of(heap, p);
    if (b == NULL) {
        return 0;
    }
    block_release(heap, b);
    return 1;
}

void* mspace_heap_realloc(mspace_heap_t* heap, void* p, size_t size, size_t align) {
    mspace_block_t* b;
    mspace_block_t* next;
    u64 need;
    u64 have;
    void* moved;
    if (p == NULL) {
        return mspace_heap_alloc(heap, size, align);
    }
    b = block_of(heap, p);
    if (b == NULL || !size_to_need(heap, size, &align, &need)) {
        return NULL;
    }
    have = block_size(b);
    if (((u64)(size_t)p & ((u64)align - 1)) == 0) {
        if (need > have) {
            next = block_after(heap, b);
            if (next != NULL && !(next->size & MSPACE_USED) &&
                have + block_size(next) >= need) {
                bin_remove(heap, next);
                b->size = (have + block_size(next)) | MSPACE_USED;
                block_tell_next(heap, b);
            }
        }
        if (need <= block_size(b)) {
            block_trim(heap, b, need);
            count_in_use(heap, have, block_size(b));
            return p;
        }
    }
    moved = mspace_heap_alloc(heap, size, align);
    if (moved == NULL) {
        return NULL;
    }
    have -= MSPACE_HEAD;
    memcpy(moved, p, (u64)size < have ? size : (size_t)have);
    block_release(heap, b);
    return moved;
}

size_t mspace_heap_usable(const mspace_heap_t* heap, const void* p) {
    const mspace_block_t* const b = block_of(heap, p);
    return b != NULL ? (size_t)(block_size(b) - MSPACE_HEAD) : 0;
}

size_t mspace_heap_usable_any(const void* p) {
    const mspace_block_t* b;
    if (p == NULL || ((u64)(size_t)p & (MSPACE_ALIGN - 1)) != 0) {
        return 0;
    }
    b = (const mspace_block_t*)((const u8*)p - MSPACE_HEAD);
    if (!(b->size & MSPACE_USED) || block_size(b) < MSPACE_MIN_BLOCK) {
        return 0;
    }
    return (size_t)(block_size(b) - MSPACE_HEAD);
}

void mspace_heap_get_stats(const mspace_heap_t* heap, mspace_heap_stats_t* out) {
    out->capacity = heap->capacity;
    out->in_use = heap->in_use;
    out->max_in_use = heap->max_in_use;
}

int mspace_heap_check(const mspace_heap_t* heap) {
    const u8* at = heap->first;
    u64 prev = 0;
    u64 used = 0;
    u64 free_blocks = 0;
    u64 listed = 0;
    int prev_free = 0;
    unsigned bin;
    while (at < heap->end) {
        const mspace_block_t* const b = (const mspace_block_t*)at;
        const u64 size = block_size(b);
        const int is_free = !(b->size & MSPACE_USED);
        if (size < MSPACE_MIN_BLOCK || size > (u64)(heap->end - at) || b->prev != prev ||
            (is_free && prev_free)) {
            return 0;
        }
        if (is_free) {
            free_blocks++;
        } else {
            used += size;
        }
        prev_free = is_free;
        prev = size;
        at += size;
    }
    if (at != heap->end || used != heap->in_use) {
        return 0;
    }
    for (bin = 0; bin < MSPACE_BINS; bin++) {
        mspace_block_t* b = heap->bins[bin];
        const mspace_block_t* before = NULL;
        if ((b != NULL) != (((heap->bin_map >> bin) & 1) != 0)) {
            return 0;
        }
        for (; b != NULL; b = block_links(b)->next) {
            if ((b->size & MSPACE_USED) || bin_of(block_size(b)) != bin ||
                block_links(b)->before != before) {
                return 0;
            }
            before = b;
            listed++;
        }
    }
    return listed == free_blocks;
}
