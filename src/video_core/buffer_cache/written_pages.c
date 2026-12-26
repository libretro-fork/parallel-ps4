/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <stdlib.h>
#include <string.h>

#include <retro_atomic.h>
#include <retro_inline.h>

#if defined(_MSC_VER) && !defined(__clang__)
#include <intrin.h>
#endif

#include "common/combine.h"
#include "video_core/buffer_cache/written_pages.h"

#define PAGES_WORDS WRITTEN_PAGES_WORDS
#define PAGES_REGIONS (1u << (WRITTEN_PAGES_ADDRESS_BITS - WRITTEN_PAGES_REGION_BITS))
#define PAGES_REGION_SIZE ((uint64_t)1 << WRITTEN_PAGES_REGION_BITS)
/* Regions made at once: for 8 GB of memory, all a console has. More are made when a game has its
 * memory in more places than that. */
#define PAGES_POOL 512u

/* A bit a page, and one for each word that has any set, or any clear, so that a long stretch is
 * asked about at once */
typedef struct pages_bits {
    uint64_t any_set;
    uint64_t any_clear;
    uint64_t words[PAGES_WORDS];
} pages_bits_t;

typedef struct pages_region {
    pages_bits_t cpu;
    pages_bits_t gpu;
    uint64_t region_base;
    combiner_t changes;
} pages_region_t;

typedef struct pages_pool {
    struct pages_pool* next_pool;
    uint32_t used_count;
    pages_region_t regions[PAGES_POOL];
} pages_pool_t;

struct written_pages {
    written_pages_host_t host;
    pages_pool_t* pools; /* the last made first */
    /* Put there by the GPU's thread, once made; read by any */
    retro_atomic_ptr_t regions[PAGES_REGIONS];
};

static INLINE uint32_t pages_lowest(uint64_t word) {
#if defined(_MSC_VER) && !defined(__clang__)
    unsigned long at;
#if defined(_M_X64) || defined(_M_ARM64)
    _BitScanForward64(&at, word);
#else
    if (!_BitScanForward(&at, (unsigned long)word)) {
        _BitScanForward(&at, (unsigned long)(word >> 32));
        at += 32;
    }
#endif
    return at;
#else
    return (uint32_t)__builtin_ctzll(word);
#endif
}

static INLINE uint32_t pages_highest(uint64_t word) {
#if defined(_MSC_VER) && !defined(__clang__)
    unsigned long at;
#if defined(_M_X64) || defined(_M_ARM64)
    _BitScanReverse64(&at, word);
#else
    if (_BitScanReverse(&at, (unsigned long)(word >> 32))) {
        at += 32;
    } else {
        _BitScanReverse(&at, (unsigned long)word);
    }
#endif
    return at;
#else
    return 63u - (uint32_t)__builtin_clzll(word);
#endif
}

/* --- A stretch of a region --- */

typedef struct pages_span {
    uint32_t first_word;
    uint32_t last_word;
    uint64_t first_mask; /* its pages in the first word, and in the last */
    uint64_t last_mask;
} pages_span_t;

static INLINE pages_span_t pages_span_of(uint32_t offset, uint32_t size) {
    const uint32_t first = offset >> WRITTEN_PAGES_PAGE_BITS;
    const uint32_t last = (offset + size - 1u) >> WRITTEN_PAGES_PAGE_BITS;
    pages_span_t span;
    span.first_word = first / 64u;
    span.last_word = last / 64u;
    span.first_mask = ~(uint64_t)0 << (first & 63u);
    span.last_mask = ~(uint64_t)0 >> (63u - (last & 63u));
    if (span.first_word == span.last_word) {
        span.first_mask &= span.last_mask;
        span.last_mask = span.first_mask;
    }
    return span;
}

static INLINE uint64_t pages_mask(const pages_span_t* span, uint32_t word) {
    return word == span->first_word  ? span->first_mask
           : word == span->last_word ? span->last_mask
                                     : ~(uint64_t)0;
}

/* The words between the first and the last, a bit each */
static INLINE uint64_t pages_between(const pages_span_t* span) {
    return span->last_word - span->first_word < 2u
               ? 0u
               : ((uint64_t)1 << span->last_word) - ((uint64_t)2 << span->first_word);
}

static INLINE int pages_any_set(const pages_bits_t* bits, const pages_span_t* span) {
    return (bits->words[span->first_word] & span->first_mask) != 0 ||
           (bits->words[span->last_word] & span->last_mask) != 0 ||
           (bits->any_set & pages_between(span)) != 0;
}

static INLINE int pages_any_clear(const pages_bits_t* bits, const pages_span_t* span) {
    return (~bits->words[span->first_word] & span->first_mask) != 0 ||
           (~bits->words[span->last_word] & span->last_mask) != 0 ||
           (bits->any_clear & pages_between(span)) != 0;
}

static INLINE void pages_put(pages_bits_t* bits, uint32_t at, uint64_t word) {
    const uint64_t bit = (uint64_t)1 << at;
    bits->words[at] = word;
    bits->any_set = word ? bits->any_set | bit : bits->any_set & ~bit;
    bits->any_clear = ~word ? bits->any_clear | bit : bits->any_clear & ~bit;
}

/* --- Changes --- */

/* What becomes of the bits of a stretch */
typedef enum pages_op { PAGES_KEEP = 0, PAGES_SET, PAGES_CLEAR } pages_op_t;

typedef struct pages_change {
    const written_pages_t* pages;
    pages_region_t* region;
    pages_span_t span;
    pages_op_t cpu;
    pages_op_t gpu;
    int but_gpu; /* not the pages that hold what the GPU wrote */
} pages_change_t;

static INLINE uint64_t pages_changed(pages_op_t op, uint64_t word, uint64_t mask) {
    return op == PAGES_SET ? ~word & mask : op == PAGES_CLEAR ? word & mask : 0u;
}

/* With the region held */
static void pages_do_change(const pages_change_t* change) {
    pages_region_t* const region = change->region;
    /* Pages the CPU has written need no watch for that, those that hold what the GPU wrote do for
     * reads */
    const int writes_by = change->cpu == PAGES_SET ? -1 : change->cpu == PAGES_CLEAR ? 1 : 0;
    const int reads_by = !change->pages->host.watches_reads ? 0
                         : change->gpu == PAGES_SET         ? 1
                         : change->gpu == PAGES_CLEAR       ? -1
                                                            : 0;
    uint64_t writes[PAGES_WORDS];
    uint64_t reads[PAGES_WORDS];
    uint32_t first = 0;
    uint32_t end = 0;
    uint32_t at;
    for (at = change->span.first_word; at <= change->span.last_word; at++) {
        uint64_t mask = pages_mask(&change->span, at);
        uint64_t changed;
        if (change->but_gpu) {
            mask &= ~region->gpu.words[at];
        }
        writes[at] = pages_changed(change->cpu, region->cpu.words[at], mask);
        reads[at] = pages_changed(change->gpu, region->gpu.words[at], mask);
        changed = (writes_by ? writes[at] : 0u) | (reads_by ? reads[at] : 0u);
        if (changed) {
            if (end == 0) {
                first = at * 64u + pages_lowest(changed);
            }
            end = at * 64u + pages_highest(changed) + 1u;
        }
    }
    if (end != 0) {
        change->pages->host.watch(change->pages->host.ctx, region->region_base, first, end, writes,
                                  writes_by, reads, reads_by);
    }
    for (at = change->span.first_word; at <= change->span.last_word; at++) {
        if (writes[at]) {
            pages_put(&region->cpu, at, region->cpu.words[at] ^ writes[at]);
        }
        if (reads[at]) {
            pages_put(&region->gpu, at, region->gpu.words[at] ^ reads[at]);
        }
    }
}

static void pages_change_call(void* ctx) {
    pages_do_change((const pages_change_t*)ctx);
}

/* Whether it changes anything, asked without holding the region: what is there is most often as it
 * is to be */
static int pages_has_effect(const pages_change_t* change) {
    const pages_region_t* const region = change->region;
    return (change->cpu == PAGES_SET && pages_any_clear(&region->cpu, &change->span)) ||
           (change->cpu == PAGES_CLEAR && pages_any_set(&region->cpu, &change->span)) ||
           (change->gpu == PAGES_SET && pages_any_clear(&region->gpu, &change->span)) ||
           (change->gpu == PAGES_CLEAR && pages_any_set(&region->gpu, &change->span));
}

/* --- Regions --- */

written_pages_t* written_pages_create(const written_pages_host_t* host) {
    written_pages_t* const pages = (written_pages_t*)calloc(1, sizeof(*pages));
    if (!pages) {
        return NULL;
    }
    pages->host = *host;
    pages->pools = (pages_pool_t*)calloc(1, sizeof(pages_pool_t));
    if (!pages->pools) {
        free(pages);
        return NULL;
    }
    return pages;
}

void written_pages_destroy(written_pages_t* pages) {
    pages_pool_t* pool;
    if (!pages) {
        return;
    }
    pool = pages->pools;
    while (pool) {
        pages_pool_t* const next = pool->next_pool;
        while (pool->used_count > 0) {
            combiner_free(&pool->regions[--pool->used_count].changes);
        }
        free(pool);
        pool = next;
    }
    free(pages);
}

static pages_region_t* pages_make_region(written_pages_t* pages, uint32_t number) {
    pages_region_t* region;
    if (pages->pools->used_count == PAGES_POOL) {
        pages_pool_t* const pool = (pages_pool_t*)calloc(1, sizeof(*pool));
        if (!pool) {
            return NULL;
        }
        pool->next_pool = pages->pools;
        pages->pools = pool;
    }
    region = &pages->pools->regions[pages->pools->used_count++];
    memset(&region->cpu, 0xFF, sizeof(region->cpu));
    region->cpu.any_clear = 0;
    region->gpu.any_clear = ~(uint64_t)0;
    region->region_base = (uint64_t)number << WRITTEN_PAGES_REGION_BITS;
    combiner_init(&region->changes);
    retro_atomic_store_release_ptr(&pages->regions[number], region);
    return region;
}

/* A stretch, region after region. What is beyond the addresses there are is left out. */
typedef struct pages_walk {
    uint64_t next_address;
    uint64_t left;
    pages_region_t* region; /* NULL: not made */
    uint32_t number;
    uint32_t offset;
    uint32_t size;
} pages_walk_t;

static INLINE void pages_walk_begin(pages_walk_t* walk, uint64_t address, uint64_t size) {
    walk->next_address = address;
    walk->left = size;
}

static INLINE int pages_walk_next(const written_pages_t* pages, pages_walk_t* walk) {
    const uint64_t address = walk->next_address;
    if (walk->left == 0 || address >> WRITTEN_PAGES_ADDRESS_BITS) {
        return 0;
    }
    walk->number = (uint32_t)(address >> WRITTEN_PAGES_REGION_BITS);
    walk->offset = (uint32_t)(address & (PAGES_REGION_SIZE - 1u));
    walk->size = PAGES_REGION_SIZE - walk->offset < walk->left
                     ? (uint32_t)PAGES_REGION_SIZE - walk->offset
                     : (uint32_t)walk->left;
    walk->next_address = address + walk->size;
    walk->left -= walk->size;
    walk->region = (pages_region_t*)retro_atomic_load_acquire_ptr(
        (retro_atomic_ptr_t*)&pages->regions[walk->number]);
    return 1;
}

bool written_pages_by_gpu(const written_pages_t* pages, uint64_t address, uint64_t size) {
    pages_walk_t walk;
    pages_walk_begin(&walk, address, size);
    while (pages_walk_next(pages, &walk)) {
        const pages_span_t span = pages_span_of(walk.offset, walk.size);
        if (walk.region && pages_any_set(&walk.region->gpu, &span)) {
            return true;
        }
    }
    return false;
}

/* @makes: regions that are not there are made, false for no memory; if not, there is nothing to
 * change in them */
static bool pages_change_all(written_pages_t* pages, uint64_t address, uint64_t size,
                             pages_op_t cpu, pages_op_t gpu, int but_gpu, int makes) {
    pages_change_t change;
    pages_walk_t walk;
    change.pages = pages;
    change.cpu = cpu;
    change.gpu = gpu;
    change.but_gpu = but_gpu;
    pages_walk_begin(&walk, address, size);
    while (pages_walk_next(pages, &walk)) {
        change.region = walk.region;
        if (!walk.region) {
            if (!makes) {
                continue;
            }
            change.region = pages_make_region(pages, walk.number);
            if (!change.region) {
                return false;
            }
        }
        change.span = pages_span_of(walk.offset, walk.size);
        if (pages_has_effect(&change)) {
            combiner_run(&change.region->changes, pages_change_call, &change);
        }
    }
    return true;
}

void written_pages_cpu_wrote(written_pages_t* pages, uint64_t address, uint64_t size) {
    pages_change_all(pages, address, size, PAGES_SET, PAGES_KEEP, 0, 0);
}

bool written_pages_gpu_wrote(written_pages_t* pages, uint64_t address, uint64_t size) {
    return pages_change_all(pages, address, size, PAGES_KEEP, PAGES_SET, 0, 1);
}

void written_pages_gpu_landed(written_pages_t* pages, uint64_t address, uint64_t size,
                              int is_cpu_newer) {
    pages_change_all(pages, address, size, is_cpu_newer ? PAGES_SET : PAGES_KEEP, PAGES_CLEAR, 0,
                     0);
}

void written_pages_gpu_landed_but(written_pages_t* pages, uint64_t address, uint64_t size,
                                  const address_set_t* newer) {
    const uint64_t in_page = WRITTEN_PAGES_PAGE - 1u;
    const uint64_t end = (address + size + in_page) & ~in_page;
    uint64_t at = address & ~in_page;
    size_t number = address_set_from(newer, at);
    address_stretch_t part;
    while (address_set_next(newer, &at, end, &number, true, &part)) {
        const uint64_t first = (part.begin + in_page) & ~in_page;
        const uint64_t last = part.end & ~in_page;
        if (first < last) {
            written_pages_gpu_landed(pages, first, last - first, 0);
        }
    }
}

void written_pages_cpu_goes_on(written_pages_t* pages, uint64_t address, uint64_t size) {
    pages_change_all(pages, address, size, PAGES_SET, PAGES_KEEP, 1, 0);
}

/* --- Writes of the CPU's --- */

typedef struct pages_write {
    pages_change_t change;
    write_snapshots_t* snapshots;
    int has_gpus;
} pages_write_t;

static void pages_write_call(void* ctx) {
    pages_write_t* const write = (pages_write_t*)ctx;
    if (pages_any_set(&write->change.region->gpu, &write->change.span)) {
        write->has_gpus = 1;
        return;
    }
    pages_do_change(&write->change);
}

bool written_pages_cpu_writes(written_pages_t* pages, uint64_t address, uint64_t size) {
    pages_write_t write;
    pages_walk_t walk;
    memset(&write, 0, sizeof(write));
    write.change.pages = pages;
    write.change.cpu = PAGES_SET;
    pages_walk_begin(&walk, address, size);
    while (pages_walk_next(pages, &walk)) {
        if (walk.region) {
            write.change.region = walk.region;
            write.change.span = pages_span_of(walk.offset, walk.size);
            combiner_run(&walk.region->changes, pages_write_call, &write);
        }
    }
    return write.has_gpus != 0;
}

static void pages_write_over_call(void* ctx) {
    const pages_write_t* const write = (const pages_write_t*)ctx;
    const pages_region_t* const region = write->change.region;
    uint32_t at;
    for (at = write->change.span.first_word; at <= write->change.span.last_word; at++) {
        uint64_t kept =
            region->gpu.words[at] & ~region->cpu.words[at] & pages_mask(&write->change.span, at);
        while (kept) {
            const uint64_t page = region->region_base + (((uint64_t)at * 64u + pages_lowest(kept))
                                                         << WRITTEN_PAGES_PAGE_BITS);
            write_snapshots_take(write->snapshots, page, (const void*)(uintptr_t)page);
            kept &= kept - 1u;
        }
    }
    pages_do_change(&write->change);
}

void written_pages_cpu_writes_over(written_pages_t* pages, uint64_t address, uint64_t size,
                                   write_snapshots_t* snapshots) {
    pages_write_t write;
    pages_walk_t walk;
    memset(&write, 0, sizeof(write));
    write.change.pages = pages;
    write.change.cpu = PAGES_SET;
    write.snapshots = snapshots;
    pages_walk_begin(&walk, address, size);
    while (pages_walk_next(pages, &walk)) {
        if (walk.region) {
            write.change.region = walk.region;
            write.change.span = pages_span_of(walk.offset, walk.size);
            combiner_run(&walk.region->changes, pages_write_over_call, &write);
        }
    }
}

/* --- Stretches --- */

typedef struct pages_runs {
    pages_change_t change;
    const pages_bits_t* bits;
    written_pages_run_fn run;
    void* ctx;
} pages_runs_t;

static void pages_runs_call(void* ctx) {
    const pages_runs_t* const runs = (const pages_runs_t*)ctx;
    const pages_span_t* const span = &runs->change.span;
    const uint64_t base = runs->change.region->region_base;
    uint32_t first = 0;
    uint32_t end = 0; /* of the run so far, 0 for none */
    uint32_t at;
    for (at = span->first_word; at <= span->last_word; at++) {
        uint64_t word = runs->bits->words[at] & pages_mask(span, at);
        while (word) {
            const uint32_t begins = pages_lowest(word);
            /* The first page after it that is not in it */
            const uint64_t rest = ~word & (~(uint64_t)0 << begins);
            const uint32_t ends = rest ? pages_lowest(rest) : 64u;
            if (end == 0 || end != at * 64u + begins) {
                if (end != 0) {
                    runs->run(runs->ctx, base + ((uint64_t)first << WRITTEN_PAGES_PAGE_BITS),
                              (uint64_t)(end - first) << WRITTEN_PAGES_PAGE_BITS);
                }
                first = at * 64u + begins;
            }
            end = at * 64u + ends;
            word = ends == 64u ? 0u : word & (~(uint64_t)0 << ends);
        }
    }
    if (end != 0) {
        runs->run(runs->ctx, base + ((uint64_t)first << WRITTEN_PAGES_PAGE_BITS),
                  (uint64_t)(end - first) << WRITTEN_PAGES_PAGE_BITS);
    }
    if (runs->change.cpu != PAGES_KEEP || runs->change.gpu != PAGES_KEEP) {
        pages_do_change(&runs->change);
    }
}

bool written_pages_upload(written_pages_t* pages, uint64_t address, uint64_t size, int is_gpu_next,
                          written_pages_run_fn run, void* ctx) {
    pages_runs_t runs;
    pages_walk_t walk;
    pages_walk_begin(&walk, address, size);
    while (pages_walk_next(pages, &walk)) {
        pages_region_t* const region =
            walk.region ? walk.region : pages_make_region(pages, walk.number);
        const pages_span_t span = pages_span_of(walk.offset, walk.size);
        if (!region) {
            return false;
        }
        /* Every buffer of every draw comes by here, and most have nothing new */
        if (!pages_any_set(&region->cpu, &span) &&
            !(is_gpu_next && pages_any_clear(&region->gpu, &span))) {
            continue;
        }
        runs.change.pages = pages;
        runs.change.region = region;
        runs.change.span = span;
        runs.change.cpu = PAGES_CLEAR;
        runs.change.gpu = is_gpu_next ? PAGES_SET : PAGES_KEEP;
        runs.change.but_gpu = 0;
        runs.bits = &region->cpu;
        runs.run = run;
        runs.ctx = ctx;
        combiner_run(&region->changes, pages_runs_call, &runs);
    }
    return true;
}

void written_pages_each_by_gpu(written_pages_t* pages, uint64_t address, uint64_t size,
                               written_pages_run_fn run, void* ctx) {
    pages_runs_t runs;
    pages_walk_t walk;
    runs.change.pages = pages;
    runs.change.cpu = PAGES_KEEP;
    runs.change.gpu = PAGES_KEEP;
    runs.change.but_gpu = 0;
    runs.run = run;
    runs.ctx = ctx;
    pages_walk_begin(&walk, address, size);
    while (pages_walk_next(pages, &walk)) {
        if (!walk.region) {
            continue;
        }
        runs.change.region = walk.region;
        runs.change.span = pages_span_of(walk.offset, walk.size);
        if (pages_any_set(&walk.region->gpu, &runs.change.span)) {
            runs.bits = &walk.region->gpu;
            combiner_run(&walk.region->changes, pages_runs_call, &runs);
        }
    }
}
