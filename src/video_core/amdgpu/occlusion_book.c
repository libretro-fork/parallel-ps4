/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <string.h>

#include "video_core/amdgpu/occlusion_book.h"

static retro_atomic_int_t occ_book_visible;

void occ_book_set_all_visible(int on) {
    retro_atomic_store_release_int(&occ_book_visible, on ? 1 : 0);
}

int occ_book_all_visible(void) {
    return retro_atomic_load_acquire_int(&occ_book_visible);
}

void occ_book_init(occ_book_t* b, uint32_t capacity) {
    memset(b, 0, sizeof(*b));
    b->capacity = capacity;
    retro_atomic_int_init(&b->freed, 0);
}

int occ_book_open(const occ_book_t* b) {
    return b->num_open != 0;
}

uint32_t occ_book_freed(const occ_book_t* b) {
    return (uint32_t)retro_atomic_load_acquire_int((retro_atomic_int_t*)&b->freed);
}

void occ_book_set_freed(occ_book_t* b, uint32_t count) {
    retro_atomic_store_release_int(&b->freed, (int)count);
}

int occ_book_draw(occ_book_t* b, uint32_t* slot) {
    uint32_t i;
    if (b->num_open == 0)
        return 0;
    if (b->head - occ_book_freed(b) >= b->capacity) {
        for (i = 0; i < b->num_open; i++)
            b->overflow[i] = 1;
        return 0;
    }
    *slot = b->head & (b->capacity - 1);
    b->head++;
    return 1;
}

void occ_book_missed(occ_book_t* b) {
    uint32_t i;
    for (i = 0; i < b->num_open; i++)
        b->overflow[i] = 1;
}

int occ_book_dump(occ_book_t* b, uint64_t addr, uint32_t* first, uint32_t* end, uint32_t* bound,
                  int* overflow) {
    uint32_t i, k;
    for (k = 0; k < b->num_open; k++) {
        if (b->begin_addr[k] + 8 == addr)
            break;
    }
    if (k == b->num_open) {
        /* A window begins; with too many open, the oldest is given up (it reads as
         * overflowed if it ends after all: its draws from here on are not counted) */
        if (b->num_open == OCC_BOOK_WINDOWS) {
            memmove(&b->begin_addr[0], &b->begin_addr[1],
                    (OCC_BOOK_WINDOWS - 1) * sizeof(b->begin_addr[0]));
            memmove(&b->first[0], &b->first[1], (OCC_BOOK_WINDOWS - 1) * sizeof(b->first[0]));
            memmove(&b->overflow[0], &b->overflow[1],
                    (OCC_BOOK_WINDOWS - 1) * sizeof(b->overflow[0]));
            b->num_open--;
        }
        b->begin_addr[b->num_open] = addr;
        b->first[b->num_open] = b->head;
        b->overflow[b->num_open] = 0;
        b->num_open++;
        return 1;
    }
    *first = b->first[k];
    *end = b->head;
    *overflow = b->overflow[k];
    for (i = k + 1; i < b->num_open; i++) {
        b->begin_addr[i - 1] = b->begin_addr[i];
        b->first[i - 1] = b->first[i];
        b->overflow[i - 1] = b->overflow[i];
    }
    b->num_open--;
    /* The windows still open need their slots from their first on */
    *bound = *end;
    for (i = 0; i < b->num_open; i++) {
        if ((int32_t)(b->first[i] - *bound) < 0)
            *bound = b->first[i];
    }
    return 0;
}
