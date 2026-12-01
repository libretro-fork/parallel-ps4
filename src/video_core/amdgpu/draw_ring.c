/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <stdlib.h>
#include <string.h>

#include <retro_atomic.h>
#include <retro_spsc.h>
#include <rthreads/retro_eventcount.h>

#include "video_core/amdgpu/draw_ring.h"

/* A packet in the ring: two words of header (its kind, its payload's length), then the
 * payload, rounded up to 8 bytes. Kind 0 is the padding to the end of a ring that is not
 * mapped twice, when a packet would run over its end; stage B skips it. */
#define DRAW_RING_PAD 0u
#define DRAW_RING_HEADER_BYTES 8u

struct draw_ring {
    retro_spsc_t queue;
    retro_eventcount_t readable; /* stage A published a packet */
    retro_eventcount_t writable; /* stage B freed one */
    retro_atomic_int_t cancelled;
    int readable_ok;
    int writable_ok;
    /* Stage A's */
    uint32_t* pending;
    size_t pending_bytes;
    uint32_t pending_words;
    uint64_t full_waits;
    /* Stage B's */
    size_t current_bytes;
};

static size_t draw_ring_record_bytes(uint32_t words) {
    return DRAW_RING_HEADER_BYTES + (((size_t)words + 1u) & ~(size_t)1u) * 4u;
}

static int draw_ring_is_cancelled(const draw_ring_t* r) {
    return retro_atomic_load_acquire_int((retro_atomic_int_t*)&r->cancelled) != 0;
}

static draw_ring_t* draw_ring_make(size_t bytes, int mirrored) {
    draw_ring_t* r;
    const size_t least = (size_t)16u * DRAW_RING_MAX_WORDS * 4u;
    if (bytes < least)
        bytes = least;
    r = (draw_ring_t*)calloc(1, sizeof(*r));
    if (!r)
        return NULL;
    retro_atomic_int_init(&r->cancelled, 0);
    r->readable_ok = retro_eventcount_init_lock_free(&r->readable) ? 1 : 0;
    r->writable_ok = r->readable_ok && retro_eventcount_init_lock_free(&r->writable) ? 1 : 0;
    if (!r->writable_ok || !(mirrored ? retro_spsc_init_mirrored(&r->queue, bytes)
                                      : retro_spsc_init(&r->queue, bytes))) {
        draw_ring_free(r);
        return NULL;
    }
    return r;
}

draw_ring_t* draw_ring_new(size_t bytes) {
    return draw_ring_make(bytes, 1);
}

draw_ring_t* draw_ring_new_plain(size_t bytes) {
    return draw_ring_make(bytes, 0);
}

void draw_ring_free(draw_ring_t* r) {
    if (!r)
        return;
    retro_spsc_free(&r->queue);
    if (r->readable_ok)
        retro_eventcount_free(&r->readable);
    if (r->writable_ok)
        retro_eventcount_free(&r->writable);
    free(r);
}

uint32_t* draw_ring_begin(draw_ring_t* r, uint32_t words) {
    const size_t need = draw_ring_record_bytes(words);
    void* p = NULL;
    if (words > DRAW_RING_MAX_WORDS)
        return NULL;
    for (;;) {
        int key;
        if (draw_ring_is_cancelled(r))
            return NULL;
        if (retro_spsc_write_reserve(&r->queue, &p, need)) {
            r->pending = (uint32_t*)p;
            r->pending_bytes = need;
            r->pending_words = words;
            return (uint32_t*)p + 2;
        }
        if (retro_spsc_write_avail(&r->queue) >= need) {
            /* Room, but not in one piece before the ring's end: the rest of the ring up
             * to its end is padding, and the packet goes at its start */
            const size_t span = retro_spsc_write_begin(&r->queue, &p);
            if (span >= DRAW_RING_HEADER_BYTES && span < need) {
                uint32_t* const pad = (uint32_t*)p;
                pad[0] = DRAW_RING_PAD;
                pad[1] = (uint32_t)((span - DRAW_RING_HEADER_BYTES) / 4u);
                retro_spsc_write_end(&r->queue, span);
                retro_eventcount_notify(&r->readable);
            } else {
                retro_spsc_write_end(&r->queue, 0);
            }
            continue;
        }
        /* Full: the one wait, until stage B frees room */
        key = retro_eventcount_prepare_wait(&r->writable);
        if (retro_spsc_write_avail(&r->queue) >= need || draw_ring_is_cancelled(r)) {
            retro_eventcount_cancel_wait(&r->writable);
            continue;
        }
        r->full_waits++;
        retro_eventcount_commit_wait(&r->writable, key);
    }
}

void draw_ring_end(draw_ring_t* r, uint32_t kind) {
    r->pending[0] = kind;
    r->pending[1] = r->pending_words;
    retro_spsc_write_end(&r->queue, r->pending_bytes);
    r->pending = NULL;
    retro_eventcount_notify(&r->readable);
}

const uint32_t* draw_ring_next(draw_ring_t* r, uint32_t* kind, uint32_t* words) {
    for (;;) {
        const void* p = NULL;
        int key;
        /* A packet was published whole and in one piece, so all of it is here */
        if (retro_spsc_read_begin(&r->queue, &p) >= DRAW_RING_HEADER_BYTES) {
            const uint32_t* const h = (const uint32_t*)p;
            const size_t bytes = draw_ring_record_bytes(h[1]);
            if (h[0] == DRAW_RING_PAD) {
                retro_spsc_read_end(&r->queue, bytes);
                retro_eventcount_notify(&r->writable);
                continue;
            }
            r->current_bytes = bytes;
            *kind = h[0];
            *words = h[1];
            return h + 2;
        }
        retro_spsc_read_end(&r->queue, 0);
        key = retro_eventcount_prepare_wait(&r->readable);
        if (retro_spsc_read_avail(&r->queue) > 0) {
            retro_eventcount_cancel_wait(&r->readable);
            continue;
        }
        if (draw_ring_is_cancelled(r)) {
            retro_eventcount_cancel_wait(&r->readable);
            return NULL;
        }
        retro_eventcount_commit_wait(&r->readable, key);
    }
}

void draw_ring_done(draw_ring_t* r) {
    retro_spsc_read_end(&r->queue, r->current_bytes);
    r->current_bytes = 0;
    retro_eventcount_notify(&r->writable);
}

void draw_ring_cancel(draw_ring_t* r) {
    retro_atomic_store_release_int(&r->cancelled, 1);
    retro_eventcount_notify(&r->readable);
    retro_eventcount_notify(&r->writable);
}

int draw_ring_cancelled(const draw_ring_t* r) {
    return draw_ring_is_cancelled(r);
}

uint64_t draw_ring_full_waits(const draw_ring_t* r) {
    return r->full_waits;
}
