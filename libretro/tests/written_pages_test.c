/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* written_pages.h, address_set.h and arena_table.h, each against a model with one entry a page or a
 * byte, through many random steps */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "video_core/buffer_cache/address_set.h"
#include "video_core/buffer_cache/arena_table.h"
#include "video_core/buffer_cache/written_pages.h"

#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            printf("written_pages_test: line %d, step %u: %s\n", __LINE__, test_step, #cond);      \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)

static unsigned test_step;
static uint32_t test_state = 2463534242u;

static uint32_t pick(uint32_t below) {
    test_state ^= test_state << 13;
    test_state ^= test_state >> 17;
    test_state ^= test_state << 5;
    return test_state % below;
}

/* --- Written pages --- */

#define PAGE ((uint64_t)WRITTEN_PAGES_PAGE)
#define REGION_PAGES WRITTEN_PAGES_REGION_PAGES
#define PAGES (REGION_PAGES * 5u)
/* Not at the start of the addresses, and past what 32 bits count */
#define FIRST_PAGE ((uint64_t)REGION_PAGES * 300u)

typedef struct model_page {
    unsigned char is_cpus;
    unsigned char is_gpus;
    signed char writes_watched;
    signed char reads_watched;
} model_page_t;

static model_page_t model[PAGES];
static unsigned char seen[PAGES];
static unsigned watch_calls;
static int seen_in_order;
static uint64_t seen_end;

static void watch(void* ctx, uint64_t base, uint32_t first, uint32_t end, const uint64_t* writes,
                  int writes_by, const uint64_t* reads, int reads_by) {
    const uint64_t base_page = base / PAGE - FIRST_PAGE;
    uint32_t i;
    CHECK(ctx == (void*)model);
    CHECK(base % (PAGE * REGION_PAGES) == 0 && first < end && end <= REGION_PAGES);
    CHECK(writes_by != 0 || reads_by != 0);
    watch_calls++;
    for (i = first; i < end; i++) {
        if (writes_by && (writes[i / 64u] >> (i % 64u) & 1u)) {
            model[base_page + i].writes_watched += (signed char)writes_by;
        }
        if (reads_by && (reads[i / 64u] >> (i % 64u) & 1u)) {
            model[base_page + i].reads_watched += (signed char)reads_by;
        }
    }
    /* Both ends are of pages that change */
    CHECK((writes_by && (writes[first / 64u] >> (first % 64u) & 1u)) ||
          (reads_by && (reads[first / 64u] >> (first % 64u) & 1u)));
    CHECK((writes_by && (writes[(end - 1u) / 64u] >> ((end - 1u) % 64u) & 1u)) ||
          (reads_by && (reads[(end - 1u) / 64u] >> ((end - 1u) % 64u) & 1u)));
}

static void see(void* ctx, uint64_t address, uint64_t size) {
    const uint64_t first = address / PAGE - FIRST_PAGE;
    uint64_t i;
    (void)ctx;
    CHECK(address % PAGE == 0 && size % PAGE == 0 && size != 0);
    /* As few as there can be: they touch only where a region ends */
    if (address < seen_end || (address == seen_end && address % (PAGE * REGION_PAGES) != 0)) {
        seen_in_order = 0;
    }
    seen_end = address + size;
    for (i = 0; i < size / PAGE; i++) {
        seen[first + i]++;
    }
}

/* write_snapshots.h's, in its place */
void write_snapshots_take(write_snapshots_t* snapshots, uint64_t page, const void* data) {
    CHECK(snapshots == (write_snapshots_t*)(void*)seen);
    CHECK(data == (const void*)(uintptr_t)page);
    seen[page / PAGE - FIRST_PAGE]++;
}

static void test_pages(int watches_reads) {
    written_pages_host_t host;
    written_pages_t* pages;
    address_set_t newer;
    uint32_t i;
    CHECK(address_set_init(&newer, 4));
    host.watch = watch;
    host.ctx = model;
    host.watches_reads = watches_reads;
    pages = written_pages_create(&host);
    memset(model, 0, sizeof(model));
    for (i = 0; i < PAGES; i++) {
        model[i].is_cpus = 1;
    }
    for (test_step = 0; test_step < 20000u; test_step++) {
        const uint32_t kind = pick(10);
        const uint32_t room = pick(8) ? 40u : pick(4) ? 700u : 3u * REGION_PAGES;
        const uint32_t first = pick(3) ? pick(PAGES) : pick(5) * REGION_PAGES + pick(3);
        uint32_t last = first + (pick(3) ? pick(room) : 0u);
        const int flag = (int)pick(2);
        uint64_t address;
        uint64_t size;
        int has_gpus = 0;
        int has_change = 0;
        last = last < PAGES ? last : PAGES - 1u;
        address = (FIRST_PAGE + first) * PAGE + pick((uint32_t)PAGE);
        size = (FIRST_PAGE + last) * PAGE + pick((uint32_t)PAGE) + 1u;
        if (size <= address) {
            size = address + 1u;
        }
        size -= address;
        memset(seen, 0, sizeof(seen));
        seen_in_order = 1;
        seen_end = 0;
        watch_calls = 0;
        for (i = first; i <= last; i++) {
            has_gpus |= model[i].is_gpus;
        }
        CHECK(written_pages_by_gpu(pages, address, size) == (has_gpus != 0));
        switch (kind) {
        case 0:
            written_pages_cpu_wrote(pages, address, size);
            break;
        case 1:
            CHECK(written_pages_gpu_wrote(pages, address, size));
            break;
        case 2:
            written_pages_gpu_landed(pages, address, size, flag);
            break;
        case 3:
            CHECK(written_pages_cpu_writes(pages, address, size) == (has_gpus != 0));
            break;
        case 4:
            written_pages_cpu_writes_over(pages, address, size, (write_snapshots_t*)(void*)seen);
            break;
        case 5:
            written_pages_cpu_goes_on(pages, address, size);
            break;
        case 9:
            /* Some of it the GPU has written again, a byte or many */
            address_set_clear(&newer);
            for (i = pick(4); i > 0; i--) {
                const uint64_t begin =
                    (FIRST_PAGE + first) * PAGE + pick((last - first + 1u) * (uint32_t)PAGE);
                CHECK(address_set_add(&newer, begin, begin + 1u + pick(pick(2) ? 9u : 90000u)));
            }
            written_pages_gpu_landed_but(pages, address, size, &newer);
            break;
        case 6:
        case 7:
            CHECK(written_pages_upload(pages, address, size, flag, see, NULL));
            break;
        default:
            written_pages_each_by_gpu(pages, address, size, see, NULL);
            break;
        }
        CHECK(seen_in_order);
        for (i = first; i <= last; i++) {
            model_page_t* const page = &model[i];
            const model_page_t was = *page;
            const uint32_t region = i / REGION_PAGES * REGION_PAGES;
            int is_seen = 0;
            uint32_t j;
            switch (kind) {
            case 0:
                page->is_cpus = 1;
                break;
            case 1:
                page->is_gpus = 1;
                break;
            case 2:
                page->is_gpus = 0;
                page->is_cpus |= (unsigned char)flag;
                break;
            case 3:
                /* A region is done or not as a whole */
                for (j = first > region ? first : region;
                     j <= last && j < region + REGION_PAGES && !model[j].is_gpus; j++) {
                }
                if (j > last || j == region + REGION_PAGES) {
                    page->is_cpus = 1;
                }
                break;
            case 4:
                is_seen = was.is_gpus && !was.is_cpus;
                page->is_cpus = 1;
                break;
            case 5:
                page->is_cpus |= !was.is_gpus;
                break;
            case 9:
                page->is_gpus &=
                    address_set_has(&newer, (FIRST_PAGE + i) * PAGE, (FIRST_PAGE + i + 1u) * PAGE);
                break;
            case 6:
            case 7:
                is_seen = was.is_cpus;
                page->is_cpus = 0;
                page->is_gpus |= (unsigned char)flag;
                break;
            default:
                is_seen = was.is_gpus;
                break;
            }
            CHECK(seen[i] == is_seen);
            has_change |=
                page->is_cpus != was.is_cpus || (watches_reads && page->is_gpus != was.is_gpus);
        }
        /* Watching is a call into the system: none for nothing */
        CHECK((watch_calls != 0) == (has_change != 0));
        for (i = pick(2) ? 0u : first; i < PAGES; i++) {
            CHECK(model[i].writes_watched == !model[i].is_cpus);
            CHECK(model[i].reads_watched == (watches_reads && model[i].is_gpus));
        }
    }
    /* Beyond the addresses there are: nothing */
    CHECK(written_pages_gpu_wrote(pages, (uint64_t)1 << WRITTEN_PAGES_ADDRESS_BITS, PAGE));
    CHECK(!written_pages_by_gpu(pages, (uint64_t)1 << WRITTEN_PAGES_ADDRESS_BITS, PAGE));
    CHECK(!written_pages_by_gpu(pages, FIRST_PAGE * PAGE, 0));
    written_pages_destroy(pages);
    address_set_free(&newer);
}

/* More regions than are made at once */
static void quiet_watch(void* ctx, uint64_t base, uint32_t first, uint32_t end,
                        const uint64_t* writes, int writes_by, const uint64_t* reads,
                        int reads_by) {
    (void)ctx, (void)base, (void)first, (void)end;
    (void)writes, (void)writes_by, (void)reads, (void)reads_by;
}

static void test_many_regions(void) {
    written_pages_host_t host;
    written_pages_t* pages;
    uint32_t i;
    host.watch = quiet_watch;
    host.ctx = NULL;
    host.watches_reads = 1;
    pages = written_pages_create(&host);
    for (i = 0; i < 1200u; i++) {
        CHECK(written_pages_gpu_wrote(pages, i * PAGE * REGION_PAGES * 3u, 1));
    }
    for (i = 0; i < 3600u; i++) {
        CHECK(written_pages_by_gpu(pages, i * PAGE * REGION_PAGES, PAGE * REGION_PAGES) ==
              (i % 3u == 0));
    }
    written_pages_destroy(pages);
}

/* --- Address set --- */

#define BYTES 600u
#define BASE ((uint64_t)7 << 33)

static unsigned char bytes[BYTES];

static void check_set(const address_set_t* set) {
    size_t i;
    uint32_t at = 0;
    for (i = 0; i < set->stretch_count; i++) {
        const uint32_t begin = (uint32_t)(set->stretches[i].begin - BASE);
        const uint32_t end = (uint32_t)(set->stretches[i].end - BASE);
        CHECK(begin < end && end <= BYTES && (i == 0 || begin > at));
        for (; at < begin; at++) {
            CHECK(!bytes[at]);
        }
        for (; at < end; at++) {
            CHECK(bytes[at]);
        }
    }
    for (; at < BYTES; at++) {
        CHECK(!bytes[at]);
    }
}

static void test_set(void) {
    address_set_t set;
    CHECK(address_set_init(&set, 1));
    for (test_step = 0; test_step < 200000u; test_step++) {
        const uint32_t begin = pick(BYTES);
        const uint32_t room = pick(30) ? 12u : BYTES;
        uint32_t end = begin + pick(room);
        uint32_t i;
        end = end < BYTES ? end : BYTES;
        if (pick(5000) == 0) {
            address_set_clear(&set);
            memset(bytes, 0, sizeof(bytes));
        } else if (pick(2)) {
            CHECK(address_set_add(&set, BASE + begin, BASE + end));
            memset(bytes + begin, 1, end - begin);
        } else {
            CHECK(address_set_remove(&set, BASE + begin, BASE + end));
            memset(bytes + begin, 0, end - begin);
        }
        check_set(&set);
        {
            const uint32_t from = pick(BYTES);
            const uint32_t upto = from + pick(BYTES - from + 1u);
            const bool is_out = pick(2) != 0;
            const size_t number = address_set_from(&set, BASE + from);
            uint64_t at = BASE + from;
            size_t next = number;
            address_stretch_t part;
            uint32_t has = 0;
            uint32_t done = from;
            for (i = from; i < upto; i++) {
                has |= bytes[i];
            }
            CHECK(address_set_has(&set, BASE + from, BASE + upto) == (has != 0));
            while (address_set_next(&set, &at, BASE + upto, &next, is_out, &part)) {
                CHECK(part.begin >= BASE + done && part.begin < part.end);
                CHECK(part.end <= BASE + upto && at >= part.end);
                for (; done < part.begin - BASE; done++) {
                    CHECK(bytes[done] == is_out);
                }
                for (; done < part.end - BASE; done++) {
                    CHECK(bytes[done] == !is_out);
                }
                CHECK(done == upto || bytes[done] == is_out);
            }
            for (; done < upto; done++) {
                CHECK(bytes[done] == is_out);
            }
        }
    }
    CHECK(set.stretch_room > 8);
    address_set_free(&set);
}

/* --- Arena table --- */

#define TABLE_PAGES 64u

static void test_arenas(void) {
    static unsigned char names[TABLE_PAGES * 400u];
    uint32_t round;
    for (round = 0; round < 400u; round++) {
        arena_table_t table;
        const void* over[TABLE_PAGES];
        uint32_t made = 0;
        memset(over, 0, sizeof(over));
        CHECK(arena_table_init(&table, TABLE_PAGES));
        for (test_step = 0; test_step < 60u; test_step++) {
            const uint32_t first = pick(TABLE_PAGES);
            uint32_t last = first + pick(pick(6) ? 3u : 12u);
            arena_table_place_t place;
            const void* found;
            uint32_t begin = first;
            uint32_t end;
            uint32_t i;
            int is_one = 1;
            found = arena_table_find(&table, first, last, &place);
            if (last >= TABLE_PAGES) {
                CHECK(!found && place.page_count == 0);
                continue;
            }
            for (i = first; i <= last; i++) {
                is_one &= over[i] != NULL && over[i] == over[first];
            }
            end = last + 1u;
            while (over[begin] && begin > 0 && over[begin - 1u] == over[begin]) {
                begin--;
            }
            while (over[end - 1u] && end < TABLE_PAGES && over[end] == over[end - 1u]) {
                end++;
            }
            CHECK((found != NULL) == is_one && (!is_one || found == over[first]));
            CHECK(place.first_page == begin && place.page_count == end - begin);
            if (!found) {
                place.arena = &names[round * TABLE_PAGES + made++];
                arena_table_put(&table, &place);
                for (i = begin; i < end; i++) {
                    over[i] = place.arena;
                }
            }
            for (i = 0; i < TABLE_PAGES; i++) {
                const arena_table_place_t at = arena_table_at(&table, i);
                CHECK(at.arena == over[i]);
                CHECK(!at.arena || (i >= at.first_page && i < at.first_page + at.page_count &&
                                    over[at.first_page] == at.arena &&
                                    over[at.first_page + at.page_count - 1u] == at.arena));
            }
        }
        CHECK(!arena_table_at(&table, TABLE_PAGES).arena);
        CHECK(!arena_table_at(&table, ~(uint64_t)0).arena);
        arena_table_free(&table);
    }
}

int main(void) {
    test_pages(0);
    test_pages(1);
    test_many_regions();
    test_set();
    test_arenas();
    printf("written_pages_test: all passed\n");
    return 0;
}
