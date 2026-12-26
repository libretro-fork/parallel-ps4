/* SPDX-FileCopyrightText: Copyright 2025-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* What of which buffer was read and written since the last barrier, so that the next use knows
 * whether it has to wait.
 *
 * A place is a number in a space. The game's memory is one space, by its address, whichever buffer
 * it is reached through: two can be over the same memory. Any other buffer is a space of its own.
 *
 * Nothing is allocated. When there are more ranges than there is room for, everything counts as
 * used until the next barrier. One thread's: the one that records. */

#ifndef SHADPS4_VIDEO_CORE_RENDERER_VULKAN_BUFFER_USES_H
#define SHADPS4_VIDEO_CORE_RENDERER_VULKAN_BUFFER_USES_H

#include <retro_common_api.h>
#include <stdint.h>

RETRO_BEGIN_DECLS

#define BUFFER_USES_ROOM 1024u
#define BUFFER_USES_GAME 0u /* the space of the game's memory */

typedef struct buffer_uses_range {
    uint64_t space;
    uint64_t begin;
    uint64_t end;
} buffer_uses_range_t;

/* Sorted by space and place; none overlap or touch */
typedef struct buffer_uses_set {
    uint32_t range_count;
    int is_full;
    buffer_uses_range_t ranges[BUFFER_USES_ROOM];
} buffer_uses_set_t;

typedef struct buffer_uses {
    buffer_uses_set_t read;
    buffer_uses_set_t written;
} buffer_uses_t;

/* As new, and after a barrier for all of it */
void buffer_uses_clear(buffer_uses_t* uses);

/* [@begin, @begin + @size) of @space was read or written */
void buffer_uses_add(buffer_uses_t* uses, uint64_t space, uint64_t begin, uint64_t size,
                     int is_read, int is_written);

/* Whether a use of it has to wait: any for what was written, one that writes for what was read
 * too */
int buffer_uses_has(const buffer_uses_t* uses, uint64_t space, uint64_t begin, uint64_t size,
                    int is_write);

/* Whether anything was written: what a use that can be anywhere has to wait for */
int buffer_uses_any_written(const buffer_uses_t* uses);

RETRO_END_DECLS

#endif
