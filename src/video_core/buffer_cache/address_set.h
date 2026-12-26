/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* A set of addresses, to the byte: stretches of them in order, none of which overlap or touch. One
 * thread's. Room is made at the start, and doubled when there are more stretches than that. */

#ifndef SHADPS4_VIDEO_CORE_BUFFER_CACHE_ADDRESS_SET_H
#define SHADPS4_VIDEO_CORE_BUFFER_CACHE_ADDRESS_SET_H

#include <boolean.h>
#include <retro_common_api.h>
#include <stddef.h>
#include <stdint.h>

RETRO_BEGIN_DECLS

typedef struct address_stretch {
    uint64_t begin;
    uint64_t end;
} address_stretch_t;

typedef struct address_set {
    address_stretch_t* stretches;
    size_t stretch_count;
    size_t stretch_room;
} address_set_t;

/* All that return false do so for no memory, with nothing changed */
bool address_set_init(address_set_t* set, size_t room);
void address_set_free(address_set_t* set);
void address_set_clear(address_set_t* set);

bool address_set_add(address_set_t* set, uint64_t begin, uint64_t end);
bool address_set_remove(address_set_t* set, uint64_t begin, uint64_t end);

/* Whether any of them is in it */
bool address_set_has(const address_set_t* set, uint64_t begin, uint64_t end);

/* The number of the first stretch that ends after @address: those from there on that begin before
 * an address are what there is up to it */
size_t address_set_from(const address_set_t* set, uint64_t address);

/* The next part of [*@at, @end) that is in the set, or with @is_out that is not, from *@at on,
 * which is moved past it. Begins with *@number as address_set_from(*@at); nothing changes the set
 * meanwhile. Returns false when there is no more. */
bool address_set_next(const address_set_t* set, uint64_t* at, uint64_t end, size_t* number,
                      bool is_out, address_stretch_t* part);

RETRO_END_DECLS

#endif
