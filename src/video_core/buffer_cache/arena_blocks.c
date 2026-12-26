/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <stdlib.h>
#include <string.h>

#include "video_core/buffer_cache/arena_blocks.h"

/* A piece of memory is a 64th of what there is, between these */
#define BLOCKS_PIECE_LEAST ((uint64_t)16 << 20)
#define BLOCKS_PIECE_MOST ((uint64_t)128 << 20)
/* What there is room for before any more is asked for */
#define BLOCKS_STRETCHES_ROOM 1024u
#define BLOCKS_BUFFERS_ROOM 16u
#define BLOCKS_BINDS_ROOM 64u
#define BLOCKS_MEMORIES_ROOM 64u

typedef struct blocks_binds {
    VkSparseMemoryBind* binds;
    uint32_t bind_room;
} blocks_binds_t;

typedef struct blocks_list {
    arena_blocks_stretch_t* stretches;
    uint32_t stretch_count;
    uint32_t stretch_room;
} blocks_list_t;

struct arena_blocks {
    arena_blocks_info_t info;
    blocks_list_t resident; /* in order, none overlap */
    blocks_list_t changed;  /* what the last call gives back */
    VkDeviceMemory* memories;
    uint32_t memory_count;
    uint32_t memory_room;
    /* The piece memory is given out from */
    VkDeviceMemory piece;
    uint64_t piece_blocks;
    uint64_t piece_used;
    /* The next submission's, and the room of each */
    VkSparseBufferMemoryBindInfo* buffers;
    blocks_binds_t* binds;
    uint32_t buffer_count;
    uint32_t buffer_room;
};

/* @items has room for one more than @count */
static bool blocks_room(void** items, uint32_t* room, uint32_t count, size_t item_size) {
    if (count == *room) {
        const uint32_t grown_room = *room * 2u + 4u;
        void* const grown = realloc(*items, grown_room * item_size);
        if (!grown) {
            return false;
        }
        *items = grown;
        *room = grown_room;
    }
    return true;
}

static uint64_t blocks_in_piece(const arena_blocks_t* blocks) {
    uint64_t size = blocks->info.gpu_memory / 64u;
    size = size < BLOCKS_PIECE_LEAST ? BLOCKS_PIECE_LEAST : size;
    size = size > BLOCKS_PIECE_MOST ? BLOCKS_PIECE_MOST : size;
    size >>= blocks->info.block_shift;
    return size ? size : 1u;
}

static VkDeviceMemory blocks_allocate(arena_blocks_t* blocks, uint64_t count) {
    VkMemoryAllocateFlagsInfo flags;
    VkMemoryAllocateInfo info;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    if (!blocks_room((void**)&blocks->memories, &blocks->memory_room, blocks->memory_count,
                     sizeof(VkDeviceMemory))) {
        return VK_NULL_HANDLE;
    }
    memset(&flags, 0, sizeof(flags));
    flags.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO;
    flags.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
    memset(&info, 0, sizeof(info));
    info.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    info.pNext = &flags;
    info.allocationSize = count << blocks->info.block_shift;
    info.memoryTypeIndex = blocks->info.memory_type;
    if (blocks->info.allocate_memory(blocks->info.device, &info, NULL, &memory) != VK_SUCCESS) {
        return VK_NULL_HANDLE;
    }
    blocks->memories[blocks->memory_count++] = memory;
    return memory;
}

/* Memory for as many of @count blocks as one place has room for: returns how many, 0 when there is
 * none left */
static uint64_t blocks_take(arena_blocks_t* blocks, uint64_t count, VkDeviceMemory* memory,
                            uint64_t* memory_block) {
    const uint64_t whole = blocks_in_piece(blocks);
    uint64_t left = blocks->piece_blocks - blocks->piece_used;
    if (count > left && count > whole / 2u) {
        /* A large one has memory of its own, and the piece keeps what it has left */
        *memory = blocks_allocate(blocks, count);
        *memory_block = 0;
        if (*memory != VK_NULL_HANDLE) {
            return count;
        }
    }
    if (left == 0) {
        uint64_t size;
        VkDeviceMemory piece = VK_NULL_HANDLE;
        /* A smaller one when there is no room for a whole one */
        for (size = whole; size != 0 && piece == VK_NULL_HANDLE; size /= 2u) {
            piece = blocks_allocate(blocks, size);
            left = size;
        }
        if (piece == VK_NULL_HANDLE) {
            return 0;
        }
        blocks->piece = piece;
        blocks->piece_blocks = left;
        blocks->piece_used = 0;
    }
    count = count < left ? count : left;
    *memory = blocks->piece;
    *memory_block = blocks->piece_used;
    blocks->piece_used += count;
    return count;
}

/* The number of the first stretch that ends after @block */
static uint32_t blocks_from(const blocks_list_t* list, uint64_t block) {
    uint32_t first = 0;
    uint32_t count = list->stretch_count;
    while (count > 0) {
        const uint32_t half = count / 2u;
        if (list->stretches[first + half].end_block <= block) {
            first += half + 1u;
            count -= half + 1u;
        } else {
            count = half;
        }
    }
    return first;
}

static int blocks_goes_on(const arena_blocks_stretch_t* a, const arena_blocks_stretch_t* b) {
    return a->end_block == b->first_block && a->memory == b->memory &&
           a->memory_block + (a->end_block - a->first_block) == b->memory_block;
}

/* Puts @stretch, of blocks that have none, before number @at of those there are; returns the number
 * of the one that has, or that comes next to, the block after it */
static uint32_t blocks_put(blocks_list_t* list, uint32_t at,
                           const arena_blocks_stretch_t* stretch) {
    arena_blocks_stretch_t* const stretches = list->stretches;
    const int is_after = at > 0 && blocks_goes_on(&stretches[at - 1u], stretch);
    const int is_before = at < list->stretch_count && blocks_goes_on(stretch, &stretches[at]);
    if (is_after) {
        stretches[at - 1u].end_block = stretch->end_block;
        if (is_before) {
            stretches[at - 1u].end_block = stretches[at].end_block;
            list->stretch_count--;
            memmove(&stretches[at], &stretches[at + 1u],
                    (list->stretch_count - at) * sizeof(*stretches));
            return at - 1u;
        }
        return at;
    }
    if (is_before) {
        stretches[at].first_block = stretch->first_block;
        stretches[at].memory_block = stretch->memory_block;
        return at;
    }
    memmove(&stretches[at + 1u], &stretches[at], (list->stretch_count - at) * sizeof(*stretches));
    stretches[at] = *stretch;
    list->stretch_count++;
    return at + 1u;
}

/* Has @stretch bound in @buffer, whose first block is @arena_block, by the next submission */
static bool blocks_bind(arena_blocks_t* blocks, VkBuffer buffer, uint64_t arena_block,
                        const arena_blocks_stretch_t* stretch) {
    const uint32_t shift = blocks->info.block_shift;
    const uint64_t resource_offset = (stretch->first_block - arena_block) << shift;
    const uint64_t memory_offset = stretch->memory_block << shift;
    const uint64_t size = (stretch->end_block - stretch->first_block) << shift;
    VkSparseBufferMemoryBindInfo* info;
    VkSparseMemoryBind* bind;
    uint32_t i;
    for (i = 0; i < blocks->buffer_count && blocks->buffers[i].buffer != buffer; i++) {
    }
    if (i == blocks->buffer_count) {
        if (i == blocks->buffer_room) {
            const uint32_t room = blocks->buffer_room * 2u;
            void* grown = realloc(blocks->buffers, room * sizeof(*blocks->buffers));
            if (!grown) {
                return false;
            }
            blocks->buffers = (VkSparseBufferMemoryBindInfo*)grown;
            grown = realloc(blocks->binds, room * sizeof(*blocks->binds));
            if (!grown) {
                return false;
            }
            blocks->binds = (blocks_binds_t*)grown;
            memset(&blocks->binds[i], 0, (room - i) * sizeof(*blocks->binds));
            blocks->buffer_room = room;
        }
        blocks->buffers[i].buffer = buffer;
        blocks->buffers[i].bindCount = 0;
        blocks->buffer_count++;
    }
    info = &blocks->buffers[i];
    if (info->bindCount != 0) {
        /* A game's buffers come one after another: fewer binds are less for the driver to do */
        bind = &blocks->binds[i].binds[info->bindCount - 1u];
        if (bind->memory == stretch->memory &&
            bind->resourceOffset + bind->size == resource_offset &&
            bind->memoryOffset + bind->size == memory_offset) {
            bind->size += size;
            return true;
        }
    }
    if (!blocks_room((void**)&blocks->binds[i].binds, &blocks->binds[i].bind_room, info->bindCount,
                     sizeof(VkSparseMemoryBind))) {
        return false;
    }
    bind = &blocks->binds[i].binds[info->bindCount++];
    bind->resourceOffset = resource_offset;
    bind->size = size;
    bind->memory = stretch->memory;
    bind->memoryOffset = memory_offset;
    bind->flags = 0;
    return true;
}

arena_blocks_t* arena_blocks_create(const arena_blocks_info_t* info) {
    arena_blocks_t* const blocks = (arena_blocks_t*)calloc(1, sizeof(*blocks));
    int is_made;
    uint32_t i;
    if (!blocks) {
        return NULL;
    }
    blocks->info = *info;
    blocks->resident.stretch_room = BLOCKS_STRETCHES_ROOM;
    blocks->resident.stretches =
        (arena_blocks_stretch_t*)malloc(BLOCKS_STRETCHES_ROOM * sizeof(arena_blocks_stretch_t));
    blocks->changed.stretch_room = BLOCKS_STRETCHES_ROOM;
    blocks->changed.stretches =
        (arena_blocks_stretch_t*)malloc(BLOCKS_STRETCHES_ROOM * sizeof(arena_blocks_stretch_t));
    is_made = blocks->resident.stretches && blocks->changed.stretches;
    if (is_made && !info->is_dense) {
        VkDeviceMemory memory;
        uint64_t memory_block;
        blocks->memory_room = BLOCKS_MEMORIES_ROOM;
        blocks->memories = (VkDeviceMemory*)malloc(BLOCKS_MEMORIES_ROOM * sizeof(VkDeviceMemory));
        blocks->buffer_room = BLOCKS_BUFFERS_ROOM;
        blocks->buffers = (VkSparseBufferMemoryBindInfo*)malloc(
            BLOCKS_BUFFERS_ROOM * sizeof(VkSparseBufferMemoryBindInfo));
        blocks->binds = (blocks_binds_t*)calloc(BLOCKS_BUFFERS_ROOM, sizeof(blocks_binds_t));
        is_made = blocks->memories && blocks->buffers && blocks->binds;
        for (i = 0; is_made && i < BLOCKS_BUFFERS_ROOM; i++) {
            blocks->binds[i].bind_room = BLOCKS_BINDS_ROOM;
            blocks->binds[i].binds =
                (VkSparseMemoryBind*)malloc(BLOCKS_BINDS_ROOM * sizeof(VkSparseMemoryBind));
            is_made = blocks->binds[i].binds != NULL;
        }
        if (is_made) {
            blocks_take(blocks, 0, &memory, &memory_block);
        }
    }
    if (!is_made) {
        arena_blocks_destroy(blocks);
        return NULL;
    }
    return blocks;
}

void arena_blocks_destroy(arena_blocks_t* blocks) {
    uint32_t i;
    if (!blocks) {
        return;
    }
    for (i = 0; i < blocks->memory_count; i++) {
        blocks->info.free_memory(blocks->info.device, blocks->memories[i], NULL);
    }
    for (i = 0; blocks->binds && i < blocks->buffer_room; i++) {
        free(blocks->binds[i].binds);
    }
    free(blocks->memories);
    free(blocks->binds);
    free(blocks->buffers);
    free(blocks->changed.stretches);
    free(blocks->resident.stretches);
    free(blocks);
}

int arena_blocks_ensure(arena_blocks_t* blocks, VkBuffer buffer, uint64_t arena_block,
                        uint64_t first, uint64_t end, const arena_blocks_stretch_t** made) {
    blocks_list_t* const resident = &blocks->resident;
    blocks_list_t* const changed = &blocks->changed;
    uint32_t at = blocks_from(resident, first);
    changed->stretch_count = 0;
    while (first < end) {
        const arena_blocks_stretch_t* const next =
            at < resident->stretch_count ? &resident->stretches[at] : NULL;
        arena_blocks_stretch_t stretch;
        uint64_t count;
        if (next && next->first_block <= first) {
            first = next->end_block;
            at++;
            continue;
        }
        count = (next && next->first_block < end ? next->first_block : end) - first;
        stretch.memory = VK_NULL_HANDLE;
        stretch.memory_block = first;
        if (!blocks_room((void**)&resident->stretches, &resident->stretch_room,
                         resident->stretch_count, sizeof(stretch)) ||
            !blocks_room((void**)&changed->stretches, &changed->stretch_room,
                         changed->stretch_count, sizeof(stretch))) {
            return -1;
        }
        if (!blocks->info.is_dense) {
            count = blocks_take(blocks, count, &stretch.memory, &stretch.memory_block);
            if (count == 0) {
                return -1;
            }
        }
        stretch.first_block = first;
        stretch.end_block = first + count;
        if (!blocks->info.is_dense && !blocks_bind(blocks, buffer, arena_block, &stretch)) {
            return -1;
        }
        changed->stretches[changed->stretch_count++] = stretch;
        at = blocks_put(resident, at, &stretch);
        first += count;
    }
    *made = changed->stretches;
    return (int)changed->stretch_count;
}

int arena_blocks_move(arena_blocks_t* blocks, VkBuffer buffer, uint64_t first, uint64_t end,
                      const arena_blocks_stretch_t** moved) {
    const blocks_list_t* const resident = &blocks->resident;
    blocks_list_t* const changed = &blocks->changed;
    uint32_t at;
    changed->stretch_count = 0;
    for (at = blocks_from(resident, first);
         at < resident->stretch_count && resident->stretches[at].first_block < end; at++) {
        arena_blocks_stretch_t stretch = resident->stretches[at];
        if (stretch.first_block < first) {
            stretch.memory_block += first - stretch.first_block;
            stretch.first_block = first;
        }
        stretch.end_block = stretch.end_block < end ? stretch.end_block : end;
        if (!blocks_room((void**)&changed->stretches, &changed->stretch_room,
                         changed->stretch_count, sizeof(stretch)) ||
            (!blocks->info.is_dense && !blocks_bind(blocks, buffer, first, &stretch))) {
            return -1;
        }
        changed->stretches[changed->stretch_count++] = stretch;
    }
    *moved = changed->stretches;
    return (int)changed->stretch_count;
}

uint32_t arena_blocks_all(const arena_blocks_t* blocks, const arena_blocks_stretch_t** all) {
    *all = blocks->resident.stretches;
    return blocks->resident.stretch_count;
}

uint32_t arena_blocks_take_binds(arena_blocks_t* blocks,
                                 const VkSparseBufferMemoryBindInfo** binds) {
    const uint32_t count = blocks->buffer_count;
    uint32_t i;
    for (i = 0; i < count; i++) {
        blocks->buffers[i].pBinds = blocks->binds[i].binds;
    }
    blocks->buffer_count = 0;
    *binds = blocks->buffers;
    return count;
}
