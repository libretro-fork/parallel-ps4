/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <string.h>

#include "video_core/texture_cache/image_watch.h"

#define WATCH_IN_PAGE ((uint64_t)IMAGE_WATCH_PAGE - 1u)

typedef struct watch_call {
    image_watch_t* watch;
    const image_watch_host_t* host;
    uint64_t address;
    uint64_t size;
} watch_call_t;

static uint64_t watch_begins(const image_watch_t* watch) {
    return (uint64_t)retro_atomic_load_acquire_size((retro_atomic_size_t*)&watch->watched_begin);
}

static uint64_t watch_ends(const image_watch_t* watch) {
    return (uint64_t)retro_atomic_load_acquire_size((retro_atomic_size_t*)&watch->watched_end);
}

static void watch_set(image_watch_t* watch, uint64_t begin, uint64_t end) {
    if (begin >= end) {
        begin = 0;
        end = 0;
    }
    retro_atomic_store_release_size(&watch->watched_begin, (size_t)begin);
    retro_atomic_store_release_size(&watch->watched_end, (size_t)end);
}

void image_watch_init(image_watch_t* watch, uint64_t address, uint64_t size) {
    memset(watch, 0, sizeof(*watch));
    combiner_init(&watch->changes);
    watch->image_begin = address;
    watch->image_end = address + size;
    retro_atomic_size_init(&watch->watched_begin, 0);
    retro_atomic_size_init(&watch->watched_end, 0);
    retro_atomic_int_init(&watch->is_written, 1);
}

void image_watch_free(image_watch_t* watch) {
    combiner_free(&watch->changes);
}

int image_watch_is_on(const image_watch_t* watch) {
    return watch_ends(watch) != 0;
}

int image_watch_is_written(const image_watch_t* watch) {
    return retro_atomic_load_acquire_int((retro_atomic_int_t*)&watch->is_written);
}

/* --- With the image held --- */

static void watch_forget(image_watch_t* watch) {
    watch->head.is_known = 0;
    watch->tail.is_known = 0;
}

static void watch_note(image_watch_t* watch, const image_watch_host_t* host,
                       image_watch_part_t* part, uint64_t begin, uint64_t end) {
    part->is_known = watch->landing_count == 0;
    if (part->is_known) {
        part->part_hash = host->hash(host->ctx, begin, end - begin);
    }
}

static int watch_is_same(const image_watch_host_t* host, const image_watch_part_t* part,
                         uint64_t begin, uint64_t end) {
    return !part->is_known || part->part_hash == host->hash(host->ctx, begin, end - begin);
}

/* Where the first page ends, and the last begins, for the image */
static uint64_t watch_head_end(const image_watch_t* watch) {
    const uint64_t end = (watch->image_begin | WATCH_IN_PAGE) + 1u;
    return end < watch->image_end ? end : watch->image_end;
}

static uint64_t watch_tail_begin(const image_watch_t* watch) {
    return (watch->image_end - 1u) & ~WATCH_IN_PAGE;
}

static void watch_begin_call(void* ctx) {
    const watch_call_t* const call = (const watch_call_t*)ctx;
    image_watch_t* const watch = call->watch;
    const image_watch_host_t* const host = call->host;
    const uint64_t first = watch->image_begin;
    const uint64_t last = watch->image_end;
    const uint64_t begins = watch_begins(watch);
    const uint64_t ends = watch_ends(watch);
    if (host->is_gone(host->ctx, first, last - first)) {
        return;
    }
    if (ends == 0) {
        host->watch(host->ctx, first, last - first, 1);
    } else {
        if (first < begins) {
            host->watch(host->ctx, first, begins - first, 1);
        }
        if (ends < last) {
            host->watch(host->ctx, ends, last - ends, 1);
        }
    }
    watch_set(watch, first, last);
    /* A write from here on is seen: whether there was one before is in the memory */
    if (!image_watch_is_written(watch) &&
        (!watch_is_same(host, &watch->head, first, watch_head_end(watch)) ||
         !watch_is_same(host, &watch->tail, watch_tail_begin(watch), last))) {
        retro_atomic_store_release_int(&watch->is_written, 1);
    }
    watch_forget(watch);
}

static void watch_end_call(void* ctx) {
    const watch_call_t* const call = (const watch_call_t*)ctx;
    const uint64_t begins = watch_begins(call->watch);
    const uint64_t ends = watch_ends(call->watch);
    if (ends != 0) {
        call->host->watch(call->host->ctx, begins, ends - begins, -1);
        watch_set(call->watch, 0, 0);
    }
}

static void watch_write_call(void* ctx) {
    const watch_call_t* const call = (const watch_call_t*)ctx;
    image_watch_t* const watch = call->watch;
    const image_watch_host_t* const host = call->host;
    const uint64_t pages_begin = call->address & ~WATCH_IN_PAGE;
    const uint64_t pages_end = (call->address + call->size + WATCH_IN_PAGE) & ~WATCH_IN_PAGE;
    const uint64_t begins = watch_begins(watch);
    const uint64_t ends = watch_ends(watch);
    if (call->address < watch->image_end && watch->image_begin < call->address + call->size) {
        watch_end_call(ctx);
        watch_forget(watch);
        retro_atomic_store_release_int(&watch->is_written, 1);
        return;
    }
    if (ends == 0) {
        return;
    }
    if (pages_begin <= watch->image_begin && watch->image_begin < pages_end &&
        begins == watch->image_begin) {
        /* In the page the image begins in, and the write is before it, or after all of it */
        const uint64_t head_end = watch_head_end(watch);
        watch_note(watch, host, &watch->head, watch->image_begin, head_end);
        host->watch(host->ctx, watch->image_begin, head_end - watch->image_begin, -1);
        watch_set(watch, head_end, ends);
        return;
    }
    if (pages_begin < watch->image_end && watch->image_end <= pages_end &&
        ends == watch->image_end) {
        const uint64_t tail_begin = watch_tail_begin(watch);
        watch_note(watch, host, &watch->tail, tail_begin, watch->image_end);
        host->watch(host->ctx, tail_begin, watch->image_end - tail_begin, -1);
        watch_set(watch, begins, tail_begin);
    }
}

static void watch_land_call(void* ctx) {
    const watch_call_t* const call = (const watch_call_t*)ctx;
    image_watch_t* const watch = call->watch;
    const uint64_t begins = watch_begins(watch);
    const uint64_t ends = watch_ends(watch);
    watch->landing_count += (int)call->size;
    watch_forget(watch);
    if (watch->landing_count != 0 || watch->image_begin == watch->image_end) {
        return;
    }
    /* It is there: from here on a page that is not watched can be told by what is in it again */
    if (ends == 0 || begins > watch->image_begin) {
        watch_note(watch, call->host, &watch->head, watch->image_begin, watch_head_end(watch));
    }
    if (ends < watch->image_end && watch_tail_begin(watch) > watch->image_begin) {
        watch_note(watch, call->host, &watch->tail, watch_tail_begin(watch), watch->image_end);
    }
}

/* --- */

static void watch_run(image_watch_t* watch, const image_watch_host_t* host, uint64_t address,
                      uint64_t size, void (*call)(void* ctx)) {
    watch_call_t with;
    with.watch = watch;
    with.host = host;
    with.address = address;
    with.size = size;
    combiner_run(&watch->changes, call, &with);
}

void image_watch_begin(image_watch_t* watch, const image_watch_host_t* host) {
    if (watch->image_begin == watch->image_end ||
        (watch_begins(watch) == watch->image_begin && watch_ends(watch) == watch->image_end)) {
        return;
    }
    watch_run(watch, host, 0, 0, watch_begin_call);
}

void image_watch_end(image_watch_t* watch, const image_watch_host_t* host) {
    watch_run(watch, host, 0, 0, watch_end_call);
}

void image_watch_cpu_writes(image_watch_t* watch, const image_watch_host_t* host, uint64_t address,
                            uint64_t size) {
    if (size != 0) {
        watch_run(watch, host, address, size, watch_write_call);
    }
}

void image_watch_land(image_watch_t* watch, const image_watch_host_t* host, int by) {
    watch_run(watch, host, 0, (uint64_t)(int64_t)by, watch_land_call);
}

int image_watch_take_written(image_watch_t* watch, const image_watch_host_t* host) {
    /* Most often there is nothing to take, and nothing to write */
    if (!image_watch_is_written(watch) || !retro_atomic_exchange_int(&watch->is_written, 0)) {
        return 0;
    }
    if (host) {
        /* A thread that said so since the watch was last looked at has given it up, and is about to
         * write: that is seen when it is watched again now, or it says so again */
        image_watch_begin(watch, host);
    }
    return 1;
}
