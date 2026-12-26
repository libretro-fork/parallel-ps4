/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <stdlib.h>
#include <string.h>

#include "video_core/buffer_cache/copy_list.h"

bool copy_list_init(copy_list_t* list, uint32_t room) {
    memset(list, 0, sizeof(*list));
    list->copies = (VkBufferCopy*)malloc(room * sizeof(VkBufferCopy));
    list->copy_room = list->copies ? room : 0u;
    return list->copies != NULL;
}

void copy_list_free(copy_list_t* list) {
    free(list->copies);
    memset(list, 0, sizeof(*list));
}

void copy_list_clear(copy_list_t* list) {
    list->copy_count = 0;
    list->is_short = 0;
}

void copy_list_add(copy_list_t* list, uint64_t from, uint64_t to, uint64_t size) {
    VkBufferCopy* copy;
    if (size == 0) {
        return;
    }
    if (list->copy_count != 0) {
        copy = &list->copies[list->copy_count - 1u];
        if (copy->srcOffset + copy->size == from && copy->dstOffset + copy->size == to) {
            copy->size += size;
            return;
        }
    }
    if (list->copy_count == list->copy_room) {
        const uint32_t room = list->copy_room * 2u + 4u;
        VkBufferCopy* const grown =
            (VkBufferCopy*)realloc(list->copies, room * sizeof(VkBufferCopy));
        if (!grown) {
            list->is_short = 1;
            return;
        }
        list->copies = grown;
        list->copy_room = room;
    }
    copy = &list->copies[list->copy_count++];
    copy->srcOffset = from;
    copy->dstOffset = to;
    copy->size = size;
}

uint64_t copy_list_pack(copy_list_t* list, uint64_t alignment) {
    uint64_t total = 0;
    uint32_t i;
    for (i = 0; i < list->copy_count; i++) {
        list->copies[i].dstOffset = total;
        total += (list->copies[i].size + alignment - 1u) & ~(alignment - 1u);
    }
    return total;
}

void copy_list_move(copy_list_t* list, uint64_t from_by, uint64_t to_by) {
    uint32_t i;
    for (i = 0; i < list->copy_count; i++) {
        list->copies[i].srcOffset += from_by;
        list->copies[i].dstOffset += to_by;
    }
}

void copy_list_swap(copy_list_t* a, copy_list_t* b) {
    const copy_list_t was = *a;
    *a = *b;
    *b = was;
}
