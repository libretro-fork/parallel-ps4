/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Which blocks of the game's addresses have memory of the GPU's behind them, where it is, and what
 * the next submission has to bind of it. A block is what a sparse buffer is bound by.
 *
 * The memory is taken in large pieces, and given out from them; it goes when all of this does. An
 * arena without sparse buffers has memory of its own: its blocks are only noted then. */

#ifndef SHADPS4_VIDEO_CORE_BUFFER_CACHE_ARENA_BLOCKS_H
#define SHADPS4_VIDEO_CORE_BUFFER_CACHE_ARENA_BLOCKS_H

#include <boolean.h>
#include <retro_common_api.h>
#include <stdint.h>

#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include <vulkan/vulkan.h>

RETRO_BEGIN_DECLS

typedef struct arena_blocks_info {
    VkDevice device;
    PFN_vkAllocateMemory allocate_memory;
    PFN_vkFreeMemory free_memory;
    uint64_t gpu_memory; /* all there is for the core, in bytes */
    uint32_t memory_type;
    uint32_t block_shift;
    int is_dense; /* the arenas have memory of their own */
} arena_blocks_info_t;

typedef struct arena_blocks_stretch {
    uint64_t first_block;
    uint64_t end_block;
    VkDeviceMemory memory; /* VK_NULL_HANDLE when dense */
    uint64_t memory_block; /* where in it the first one is */
} arena_blocks_stretch_t;

typedef struct arena_blocks arena_blocks_t;

/* NULL for no memory of the CPU's. The first piece of the GPU's is taken here. */
arena_blocks_t* arena_blocks_create(const arena_blocks_info_t* info);
/* The GPU is done with all of it */
void arena_blocks_destroy(arena_blocks_t* blocks);

/* Has all blocks from @first up to @end have memory, those of the arena @buffer that begins at
 * @arena_block. *@made is what had none, in order, to be read before the next call; returns how
 * many, 0 when they all had, which is most often, and -1 when the GPU or the CPU has no memory
 * left. */
int arena_blocks_ensure(arena_blocks_t* blocks, VkBuffer buffer, uint64_t arena_block,
                        uint64_t first, uint64_t end, const arena_blocks_stretch_t** made);

/* @buffer is the arena over @first up to @end from now on, whatever was before it: *@moved is what
 * has memory there. Returns as arena_blocks_ensure. */
int arena_blocks_move(arena_blocks_t* blocks, VkBuffer buffer, uint64_t first, uint64_t end,
                      const arena_blocks_stretch_t** moved);

/* All that have memory, in order: read before anything is changed */
uint32_t arena_blocks_all(const arena_blocks_t* blocks, const arena_blocks_stretch_t** all);

/* What is to be bound with the next submission, a buffer each. It is read before the next call, and
 * is not given again. */
uint32_t arena_blocks_take_binds(arena_blocks_t* blocks,
                                 const VkSparseBufferMemoryBindInfo** binds);

RETRO_END_DECLS

#endif
