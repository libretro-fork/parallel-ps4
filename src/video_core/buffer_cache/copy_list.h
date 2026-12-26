/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* A list of copies between two buffers, kept from use to use with the room it has once had. A copy
 * that goes on where the last one ended, in both, is made part of it. */

#ifndef SHADPS4_VIDEO_CORE_BUFFER_CACHE_COPY_LIST_H
#define SHADPS4_VIDEO_CORE_BUFFER_CACHE_COPY_LIST_H

#include <boolean.h>
#include <retro_common_api.h>
#include <stdint.h>

#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include <vulkan/vulkan.h>

RETRO_BEGIN_DECLS

typedef struct copy_list {
    VkBufferCopy* copies;
    uint32_t copy_count;
    uint32_t copy_room;
    int is_short; /* there was no memory for one of them */
} copy_list_t;

/* Returns false for no memory */
bool copy_list_init(copy_list_t* list, uint32_t room);
void copy_list_free(copy_list_t* list);
void copy_list_clear(copy_list_t* list);

/* Without memory for it nothing is added, and is_short is set until the list is cleared */
void copy_list_add(copy_list_t* list, uint64_t from, uint64_t to, uint64_t size);

/* Where each goes to is one after another from 0 on, each at a multiple of @alignment, a power of
 * two. Returns how much room that takes. */
uint64_t copy_list_pack(copy_list_t* list, uint64_t alignment);
/* Moves where all of them come from and go to */
void copy_list_move(copy_list_t* list, uint64_t from_by, uint64_t to_by);

/* Each takes the other's */
void copy_list_swap(copy_list_t* a, copy_list_t* b);

RETRO_END_DECLS

#endif
