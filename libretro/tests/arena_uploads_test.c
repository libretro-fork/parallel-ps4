/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* What the buffers over the game's memory are made and filled with: arena_blocks.h with a driver
 * that is not one, copy_list.h, uploads.h played byte for byte against what the GPU should have,
 * and landings.h with a thread that ends them */

#define _DEFAULT_SOURCE /* MAP_ANONYMOUS */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

#include <rthreads/rthreads.h>

#include "video_core/buffer_cache/arena_blocks.h"
#include "video_core/buffer_cache/landings.h"
#include "video_core/buffer_cache/uploads.h"

#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            printf("arena_uploads_test: line %d, step %u: %s\n", __LINE__, test_step, #cond);      \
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

/* --- Blocks --- */

#define SHIFT 16u
#define BLOCKS 4000u
#define ARENA_BLOCKS 1000u
#define BUFFERS 64u

static uint64_t memory_left; /* the GPU's, in blocks */
static uint32_t memory_sizes[4096];
static uint32_t memories_made;
static uint32_t memories_live;
/* What each block of each buffer is bound to: the memory's number and the block in it, from 1 on */
static uint32_t bound[BUFFERS][BLOCKS][2];
static unsigned char block_taken[4096][8192];

static VkResult VKAPI_PTR allocate(VkDevice device, const VkMemoryAllocateInfo* info,
                                   const VkAllocationCallbacks* callbacks, VkDeviceMemory* memory) {
    const uint64_t blocks = info->allocationSize >> SHIFT;
    CHECK(device == (VkDevice)(void*)bound && !callbacks && info->memoryTypeIndex == 3);
    CHECK(info->allocationSize != 0 && (info->allocationSize & ((1u << SHIFT) - 1u)) == 0);
    if (blocks > memory_left) {
        return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    }
    memory_left -= blocks;
    memory_sizes[++memories_made] = (uint32_t)blocks;
    memories_live++;
    *memory = (VkDeviceMemory)(uintptr_t)memories_made;
    return VK_SUCCESS;
}

static void VKAPI_PTR let_go(VkDevice device, VkDeviceMemory memory,
                             const VkAllocationCallbacks* callbacks) {
    const uintptr_t number = (uintptr_t)memory;
    (void)device, (void)callbacks;
    CHECK(number != 0 && number <= memories_made && memory_sizes[number] != 0);
    memory_sizes[number] = 0;
    memories_live--;
}

static void do_binds(arena_blocks_t* blocks) {
    const VkSparseBufferMemoryBindInfo* infos;
    const uint32_t count = arena_blocks_take_binds(blocks, &infos);
    uint32_t i, j, k;
    for (i = 0; i < count; i++) {
        const uintptr_t buffer = (uintptr_t)infos[i].buffer;
        CHECK(infos[i].bindCount != 0);
        for (j = 0; j < i; j++) {
            CHECK(infos[j].buffer != infos[i].buffer);
        }
        for (j = 0; j < infos[i].bindCount; j++) {
            const VkSparseMemoryBind* const bind = &infos[i].pBinds[j];
            const uintptr_t memory = (uintptr_t)bind->memory;
            CHECK(bind->flags == 0 && bind->size != 0);
            CHECK((bind->memoryOffset + bind->size) >> SHIFT <= memory_sizes[memory]);
            for (k = 0; k < bind->size >> SHIFT; k++) {
                uint32_t* const at = bound[buffer][(bind->resourceOffset >> SHIFT) + k];
                CHECK(at[0] == 0);
                at[0] = (uint32_t)memory;
                at[1] = (uint32_t)(bind->memoryOffset >> SHIFT) + k + 1u;
            }
        }
    }
    CHECK(arena_blocks_take_binds(blocks, &infos) == 0);
}

static void test_blocks(int is_dense, uint64_t gpu_memory, uint64_t blocks_left) {
    static unsigned char has[BLOCKS];
    static uint32_t arena_of[BLOCKS]; /* by arena page: the buffer, and where it begins */
    static uint32_t arena_begin[BLOCKS];
    static uint32_t arena_end[BLOCKS];
    arena_blocks_info_t info;
    arena_blocks_t* blocks;
    const arena_blocks_stretch_t* all;
    uint32_t buffers = 0;
    uint32_t i, j, count;
    int is_out = 0;
    memset(&info, 0, sizeof(info));
    memset(has, 0, sizeof(has));
    memset(bound, 0, sizeof(bound));
    info.device = (VkDevice)(void*)bound;
    info.allocate_memory = allocate;
    info.free_memory = let_go;
    info.gpu_memory = gpu_memory;
    info.memory_type = 3;
    info.block_shift = SHIFT;
    info.is_dense = is_dense;
    memory_left = blocks_left;
    memories_made = 0;
    blocks = arena_blocks_create(&info);
    CHECK(blocks && (memories_made == 0) == (is_dense || blocks_left == 0));
    for (i = 0; i < BLOCKS; i++) {
        arena_of[i] = i / ARENA_BLOCKS;
        arena_begin[i] = i / ARENA_BLOCKS * ARENA_BLOCKS;
        arena_end[i] = arena_begin[i] + ARENA_BLOCKS;
    }
    buffers = BLOCKS / ARENA_BLOCKS;
    if (blocks_left > BLOCKS) {
        /* Memory that goes on from one arena into the next, which is then replaced */
        const arena_blocks_stretch_t* part = NULL;
        CHECK(arena_blocks_ensure(blocks, (VkBuffer)(uintptr_t)1u, 0, 990, 1000, &part) == 1);
        CHECK(arena_blocks_ensure(blocks, (VkBuffer)(uintptr_t)2u, 1000, 1000, 1010, &part) == 1);
        CHECK(arena_blocks_all(blocks, &all) == 1 && all[0].end_block == 1010);
        do_binds(blocks);
        CHECK(arena_blocks_move(blocks, (VkBuffer)(uintptr_t)(++buffers), 1000, 2000, &part) == 1);
        CHECK(part[0].first_block == 1000 && part[0].end_block == 1010);
        CHECK(is_dense || part[0].memory_block == all[0].memory_block + 10u);
        for (i = 990; i < 1010; i++) {
            has[i] = 1;
        }
        for (i = 1000; i < 2000; i++) {
            arena_of[i] = buffers - 1u;
        }
    }
    for (test_step = 0; test_step < 1500u && !is_out; test_step++) {
        const uint32_t first = pick(BLOCKS);
        const uint32_t end_wanted = first + 1u + pick(pick(20) ? 12u : 900u);
        const uint32_t end = end_wanted < arena_end[first] ? end_wanted : arena_end[first];
        const arena_blocks_stretch_t* made = NULL;
        uint32_t before = first;
        int num;
        num = arena_blocks_ensure(blocks, (VkBuffer)(uintptr_t)(arena_of[first] + 1u),
                                  arena_begin[first], first, end, &made);
        if (num < 0) {
            is_out = 1;
            CHECK(blocks_left < BLOCKS * 2u && memory_left == 0);
            break;
        }
        for (j = 0; j < (uint32_t)num; j++) {
            CHECK(made[j].first_block >= before && made[j].first_block < made[j].end_block);
            CHECK(made[j].end_block <= end);
            CHECK((made[j].memory == VK_NULL_HANDLE) == is_dense);
            for (i = (uint32_t)made[j].first_block; i < made[j].end_block; i++) {
                CHECK(!has[i]);
                has[i] = 1;
            }
            before = (uint32_t)made[j].end_block;
        }
        for (i = first; i < end; i++) {
            CHECK(has[i]);
        }
        if (pick(4) == 0) {
            do_binds(blocks);
        }
        if (pick(300) == 0 && buffers + 1u < BUFFERS) {
            /* Two arenas made one, or one again */
            const uint32_t begin = arena_begin[pick(BLOCKS)];
            const uint32_t after = arena_end[begin] < BLOCKS && pick(2)
                                       ? arena_end[arena_end[begin]]
                                       : arena_end[begin];
            const arena_blocks_stretch_t* moved = NULL;
            num = arena_blocks_move(blocks, (VkBuffer)(uintptr_t)(buffers + 1u), begin, after,
                                    &moved);
            CHECK(num >= 0);
            before = begin;
            for (j = 0; j < (uint32_t)num; j++) {
                for (; before < moved[j].first_block; before++) {
                    CHECK(!has[before]);
                }
                for (; before < moved[j].end_block; before++) {
                    CHECK(has[before]);
                }
            }
            for (; before < after; before++) {
                CHECK(!has[before]);
            }
            for (i = begin; i < after; i++) {
                arena_of[i] = buffers;
                arena_begin[i] = begin;
                arena_end[i] = after;
            }
            buffers++;
        }
    }
    do_binds(blocks);
    count = arena_blocks_all(blocks, &all);
    memset(block_taken, 0, sizeof(block_taken));
    for (i = 0, j = 0; i < BLOCKS && !is_out; i++) {
        while (j < count && all[j].end_block <= i) {
            j++;
        }
        CHECK(has[i] == (j < count && all[j].first_block <= i));
        if (has[i] && !is_dense) {
            /* Bound in the arena it is of now, to memory that is nobody else's */
            const uint32_t* const at = bound[arena_of[i] + 0u + 1u][i - arena_begin[i]];
            CHECK(at[0] == (uint32_t)(uintptr_t)all[j].memory);
            CHECK(at[1] == all[j].memory_block + (i - all[j].first_block) + 1u);
            CHECK(!block_taken[at[0]][at[1]]);
            block_taken[at[0]][at[1]] = 1;
        }
    }
    arena_blocks_destroy(blocks);
    CHECK(memories_live == 0);
    CHECK(is_out == (blocks_left < BLOCKS));
}

/* --- Uploads --- */

#define PAGE WRITE_SNAPSHOT_PAGE
#define PAGES 24u
#define BYTES (PAGES * PAGE)

static uint8_t* game;        /* the game's memory */
static uint8_t arena[BYTES]; /* the GPU's */
static uint8_t staging[BYTES];
static uint8_t should_be[BYTES]; /* what the GPU has to have, where that is known */
static uint8_t is_known[BYTES];
static written_pages_t* pages;
static write_snapshots_t* snapshots;
static address_set_t gpu_written;

static void no_watch(void* ctx, uint64_t base, uint32_t first, uint32_t end, const uint64_t* writes,
                     int writes_by, const uint64_t* reads, int reads_by) {
    (void)ctx, (void)base, (void)first, (void)end;
    (void)writes, (void)writes_by, (void)reads, (void)reads_by;
}

static const uint8_t* game_page(void* ctx, uint64_t page, uint8_t* room) {
    CHECK(ctx == (void*)arena && page % PAGE == 0);
    if (pick(2)) {
        memcpy(room, (const void*)(uintptr_t)page, PAGE);
        return room;
    }
    return (const uint8_t*)(uintptr_t)page;
}

/* The CPU writes there: the first write to a page that is watched is a fault */
static void cpu_writes(uint32_t begin, uint32_t end) {
    const uint64_t base = (uint64_t)(uintptr_t)game;
    uint32_t i;
    for (i = begin / PAGE; i <= (end - 1u) / PAGE; i++) {
        if (snapshots && written_pages_by_gpu(pages, base + i * PAGE, PAGE)) {
            written_pages_cpu_writes_over(pages, base + i * PAGE, PAGE, snapshots);
        } else {
            written_pages_cpu_wrote(pages, base + i * PAGE, PAGE);
        }
    }
    for (i = begin; i < end; i++) {
        game[i]++; /* not one it had since it was last uploaded, which is as if it was not written
                    */
        should_be[i] = game[i];
        is_known[i] = 1;
    }
}

static void test_uploads(int keeps) {
    const uint64_t base = (uint64_t)(uintptr_t)game;
    written_pages_host_t host;
    uploads_t uploads;
    uint32_t uploaded = 0;
    uint32_t i;
    memset(&host, 0, sizeof(host));
    host.watch = no_watch;
    pages = written_pages_create(&host);
    snapshots = keeps ? write_snapshots_create() : NULL;
    CHECK(address_set_init(&gpu_written, 1));
    CHECK(uploads_init(&uploads, pages, &gpu_written, snapshots, game_page, arena));
    for (i = 0; i < BYTES; i++) {
        game[i] = (uint8_t)pick(256);
        should_be[i] = game[i];
        is_known[i] = 1;
    }
    memset(arena, 0, sizeof(arena));
    for (test_step = 0; test_step < 6000u; test_step++) {
        /* Whole cells of four, as nearly all of a game's are, and far enough from each other: what
         * is near to another write is joined to it (write_snapshots.h) */
        const uint32_t begin = pick(BYTES / 512u) * 512u;
        const uint32_t size = 4u + pick(pick(4) ? 30u : 1000u) * 4u;
        const uint32_t end = begin + size < BYTES ? begin + size : BYTES;
        const uint32_t kind = pick(3);
        if (kind == 0) {
            cpu_writes(begin, end);
            /* Bytes of the GPU's that are close by can go with it */
            for (i = begin < 256u ? 0u : begin - 256u; i < begin; i++) {
                is_known[i] &= !address_set_has(&gpu_written, base + i, base + i + 1u);
            }
            for (i = end; i < end + 256u && i < BYTES; i++) {
                is_known[i] &= !address_set_has(&gpu_written, base + i, base + i + 1u);
            }
            continue;
        }
        CHECK(uploads_collect(&uploads, base + begin, end - begin, kind == 1));
        {
            uint64_t from = 0;
            for (i = 0; i < uploads.copies.copy_count; i++) {
                const VkBufferCopy* const copy = &uploads.copies.copies[i];
                CHECK(copy->srcOffset == from && copy->size != 0);
                CHECK(copy->dstOffset >= base && copy->dstOffset + copy->size <= base + BYTES);
                CHECK(i == 0 || copy->dstOffset > copy[-1].dstOffset + copy[-1].size);
                memcpy(staging + from, (const void*)(uintptr_t)copy->dstOffset, copy->size);
                from += copy->size;
            }
            CHECK(from == uploads.total_size);
            copy_list_move(&uploads.copies, 0, 0u - base);
            for (i = 0; i < uploads.copies.copy_count; i++) {
                const VkBufferCopy* const copy = &uploads.copies.copies[i];
                memcpy(arena + copy->dstOffset, staging + copy->srcOffset, copy->size);
            }
            uploaded += from != 0;
        }
        for (i = begin; i < end; i++) {
            CHECK(!is_known[i] || arena[i] == should_be[i]);
        }
        /* Uploaded once */
        CHECK(uploads_collect(&uploads, base + begin, end - begin, 0) && uploads.total_size == 0);
        if (kind == 1) {
            CHECK(address_set_add(&gpu_written, base + begin, base + end));
            for (i = begin; i < end; i++) {
                arena[i] = (uint8_t)pick(256);
                should_be[i] = arena[i];
                is_known[i] = 1;
            }
            if (!keeps) {
                /* Read back, as it is before the CPU goes on in it */
                memcpy(game + begin, arena + begin, end - begin);
                written_pages_gpu_landed(pages, base + begin, end - begin, 0);
                address_set_clear(&gpu_written);
            }
        }
    }
    CHECK(uploaded > 1000u);
    uploads_free(&uploads);
    address_set_free(&gpu_written);
    write_snapshots_destroy(snapshots);
    written_pages_destroy(pages);
}

/* --- Copies --- */

static void test_copies(void) {
    copy_list_t list;
    copy_list_t other;
    uint32_t i;
    CHECK(copy_list_init(&list, 1) && copy_list_init(&other, 1));
    copy_list_add(&list, 0, 100, 0);
    CHECK(list.copy_count == 0);
    copy_list_add(&list, 0, 100, 10);
    copy_list_add(&list, 10, 110, 5); /* goes on in both */
    copy_list_add(&list, 15, 116, 5); /* in one */
    copy_list_add(&list, 21, 121, 5); /* in the other */
    CHECK(list.copy_count == 3 && list.copies[0].size == 15 && list.copies[2].dstOffset == 121);
    for (i = 0; i < 100; i++) {
        copy_list_add(&list, 1000u + i * 9u, 0, i + 1u);
    }
    CHECK(list.copy_count == 103 && !list.is_short);
    CHECK(copy_list_pack(&list, 64) == (3u + 64u + 2u * 36u) * 64u);
    CHECK(list.copies[1].dstOffset == 64 && list.copies[102].dstOffset == 137u * 64u);
    copy_list_move(&list, 1, 2);
    CHECK(list.copies[1].srcOffset == 16 && list.copies[1].dstOffset == 66);
    copy_list_swap(&list, &other);
    CHECK(list.copy_count == 0 && other.copy_count == 103);
    copy_list_free(&list);
    copy_list_free(&other);
}

/* --- Landings --- */

static landings_t landings;
static retro_atomic_int_t to_end[LANDINGS_ROOM];
static retro_atomic_int_t is_over;
static int landed_data[LANDINGS_ROOM]; /* written before it ends, read once it has */

static void ender(void* ctx) {
    (void)ctx;
    while (!retro_atomic_load_acquire_int(&is_over)) {
        int i;
        for (i = 0; i < LANDINGS_ROOM; i++) {
            if (retro_atomic_load_acquire_int(&to_end[i])) {
                retro_atomic_store_release_int(&to_end[i], 0);
                landed_data[i]++;
                landings_end(&landings, i);
            }
        }
    }
}

static void looker(void* ctx) {
    uint64_t seen = 0;
    (void)ctx;
    while (!retro_atomic_load_acquire_int(&is_over)) {
        seen += landings_find(&landings, seen & 0xFFFFFu, 4096, 0) >= 0;
    }
}

static void test_landings(void) {
    static int begun[LANDINGS_ROOM];
    sthread_t* threads[2];
    int i;
    CHECK(landings_init(&landings));
    for (i = 0; i < LANDINGS_ROOM; i++) {
        CHECK(landings_begin(&landings, (uint64_t)i * 100u, 50, (uint64_t)i) == i);
        CHECK(landings.slots[i].gpu_tick == (uint64_t)i);
    }
    CHECK(landings_begin(&landings, 0, 1, 0) == -1 && landings_live(&landings) == LANDINGS_ROOM);
    CHECK(landings_find(&landings, 550, 50, 0) == -1 && landings_find(&landings, 549, 1, 0) == 5);
    CHECK(landings_find(&landings, 550, 51, 0) == 6 && landings_find(&landings, 0, 700, 3) == 3);
    CHECK(landings_find(&landings, 6000, ~(uint64_t)0, 0) == 60);
    landings_end(&landings, 5);
    landings_end(&landings, -1);
    CHECK(landings_find(&landings, 500, 100, 0) == -1 && !landings_is_live(&landings, 5));
    CHECK(landings_begin(&landings, 7, 1, 0) == 5 && landings_find(&landings, 7, 1, 1) == 5);
    for (i = 0; i < LANDINGS_ROOM; i++) {
        landings_end(&landings, i);
        retro_atomic_int_init(&to_end[i], 0);
    }
    CHECK(landings_live(&landings) == 0 && landings_find(&landings, 0, ~(uint64_t)0, 0) == -1);

    retro_atomic_int_init(&is_over, 0);
    threads[0] = sthread_create(ender, NULL);
    threads[1] = sthread_create(looker, NULL);
    CHECK(threads[0] && threads[1]);
    for (test_step = 0; test_step < 20000u; test_step++) {
        const uint64_t address = pick(1u << 20);
        int slot = landings_begin(&landings, address, 4096, test_step);
        if (slot < 0) {
            slot = (int)pick(LANDINGS_ROOM);
            landings_wait(&landings, slot);
            CHECK(landed_data[slot] == begun[slot]);
            continue;
        }
        CHECK(landed_data[slot] == begun[slot]);
        begun[slot]++;
        retro_atomic_store_release_int(&to_end[slot], 1);
        if (pick(8) == 0) {
            landings_wait(&landings, slot);
            CHECK(landed_data[slot] == begun[slot]);
        }
    }
    for (i = 0; i < LANDINGS_ROOM; i++) {
        landings_wait(&landings, i);
    }
    retro_atomic_store_release_int(&is_over, 1);
    sthread_join(threads[0]);
    sthread_join(threads[1]);
    CHECK(landings_live(&landings) == 0);
    landings_free(&landings);
}

int main(void) {
    /* Within the addresses a game has, below 2^40, and out of the sanitizers' */
    game = (uint8_t*)mmap((void*)((uintptr_t)1 << 28), BYTES, PROT_READ | PROT_WRITE,
                          MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK((uintptr_t)game >> 40 == 0);
    test_blocks(0, (uint64_t)8 << 30, 1u << 20);
    test_blocks(0, (uint64_t)1 << 28, 1u << 20);
    test_blocks(0, (uint64_t)8 << 30, 3000);
    test_blocks(0, (uint64_t)8 << 30, 0);
    test_blocks(1, (uint64_t)8 << 30, 1u << 20);
    test_copies();
    test_uploads(1);
    test_uploads(0);
    test_landings();
    munmap(game, BYTES);
    printf("arena_uploads_test: all passed\n");
    return 0;
}
