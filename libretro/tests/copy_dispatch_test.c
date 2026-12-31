/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The copies a game's copy shader does, in batches, and the ranges they write (copy_dispatch.h):
 * that every group is copied once and in order whatever the batches, and that what is marked
 * is exactly what was written, as a marker that sorts everything first would have it. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "video_core/amdgpu/copy_dispatch.h"

static int failures;

static void check(int ok, const char* what) {
    if (!ok) {
        printf("copy_dispatch_test: FAILED: %s\n", what);
        failures++;
    }
}

#define GROUPS 1000u
static uint32_t control[GROUPS * AMDGPU_COPY_DISPATCH_CONTROL_WORDS];
static amdgpu_copy_dispatch_batch_t batch;

static void set(uint32_t group, uint32_t dst, uint32_t src, uint32_t records) {
    control[group * 3u] = dst;
    control[group * 3u + 1u] = src;
    control[group * 3u + 2u] = records - 1u;
}

static unsigned seed = 7;
static unsigned rnd(void) {
    seed = seed * 1103515245u + 12345u;
    return (seed >> 8) & 0xFFFFFFu;
}

/* All the batches of @groups: every copy is its group's, within its batch's stretches, and a
 * batch is no wider than it may be. Returns how many batches. */
static unsigned walk(uint32_t groups, uint32_t stride) {
    uint32_t at = 0;
    uint32_t group = 0;
    unsigned batches = 0;
    while (at < groups) {
        uint32_t i;
        const uint32_t next = amdgpu_copy_dispatch_take(control, at, groups, stride, &batch);
        check(next > at && batch.count == next - at, "a batch takes the groups it is of");
        check(batch.count <= AMDGPU_COPY_DISPATCH_BATCH, "no more than it has room for");
        check(batch.count == 1 || (batch.src_bytes <= AMDGPU_COPY_DISPATCH_SPAN &&
                                   batch.dst_bytes <= AMDGPU_COPY_DISPATCH_SPAN),
              "nor wider than a batch of several may be");
        for (i = 0; i < batch.count; i++, group++) {
            const amdgpu_copy_dispatch_copy_t* const copy = &batch.copies[i];
            check(copy->dst == (uint64_t)control[group * 3u] * stride &&
                      copy->src == (uint64_t)control[group * 3u + 1u] * stride &&
                      copy->bytes == (uint64_t)(control[group * 3u + 2u] + 1u) * stride,
                  "each copy is its group's, in order");
            check(copy->src >= batch.src_first &&
                      copy->src + copy->bytes <= batch.src_first + batch.src_bytes &&
                      copy->dst >= batch.dst_first &&
                      copy->dst + copy->bytes <= batch.dst_first + batch.dst_bytes,
                  "and within the batch's stretches");
        }
        at = next;
        batches++;
    }
    check(group == groups, "every group is copied");
    return batches;
}

static void test_batches(void) {
    uint32_t i;
    /* Copies next to each other: 16 bytes each, so 96 fit a batch by its room alone */
    for (i = 0; i < GROUPS; i++) {
        set(i, i, 5000u + i, 1);
    }
    check(walk(GROUPS, 16) ==
              (GROUPS + AMDGPU_COPY_DISPATCH_BATCH - 1u) / AMDGPU_COPY_DISPATCH_BATCH,
          "copies side by side fill each batch");
    amdgpu_copy_dispatch_take(control, 0, GROUPS, 16, &batch);
    check(batch.src_first == 5000u * 16u && batch.src_bytes == 96u * 16u && batch.dst_first == 0 &&
              batch.dst_bytes == 96u * 16u,
          "the stretch of a batch is from its first byte to its last");
    /* Far apart in the destination alone, and in the source alone: one a batch */
    for (i = 0; i < 10; i++) {
        set(i, i * 0x10000u, i, 1);
    }
    check(walk(10, 4) == 10, "copies far apart in the destination are a batch each");
    for (i = 0; i < 10; i++) {
        set(i, i, i * 0x10000u, 1);
    }
    check(walk(10, 4) == 10, "and far apart in the source");
    /* Exactly as wide as a batch may be, and one byte more */
    set(0, 0, 0, 1);
    set(1, 0x10000u - 1u, 1, 1);
    check(walk(2, 1) == 1, "two copies that span the most a batch may");
    set(1, 0x10000u, 1, 1);
    check(walk(2, 1) == 2, "and one byte more");
    /* One copy wider than a batch may be is still a batch */
    set(0, 0, 0, 0x100000u);
    check(walk(1, 4) == 1 && batch.count == 1 && batch.dst_bytes == 0x400000u,
          "one large copy is a batch by itself");
    check(amdgpu_copy_dispatch_take(control, 5, 5, 4, &batch) == 5 && batch.count == 0,
          "none left: a batch of none");
    /* Any which way */
    for (i = 0; i < GROUPS; i++) {
        set(i, rnd() % 200000u, rnd() % 200000u, 1 + rnd() % 300u);
    }
    walk(GROUPS, 4);
    walk(GROUPS, 1);
}

/* What is marked, against memory painted byte by byte */
#define MEMORY 0x40000u
static unsigned char written[MEMORY];
static unsigned char marked[MEMORY];
static unsigned marks;

static void mark(uint64_t begin, uint64_t end) {
    marks++;
    if (end > MEMORY || begin > end) {
        check(0, "a mark outside what was written");
        return;
    }
    memset(marked + begin, 1, (size_t)(end - begin));
}

static void run_marks(uint32_t groups, uint32_t stride, uint64_t base) {
    amdgpu_copy_dispatch_ranges_t ranges;
    uint64_t begin, end, out_begin, out_end;
    uint32_t i;
    memset(written, 0, sizeof(written));
    memset(marked, 0, sizeof(marked));
    marks = 0;
    amdgpu_copy_dispatch_ranges_init(&ranges);
    for (i = 0; i < groups; i++) {
        amdgpu_copy_dispatch_written(control, i, stride, base, &begin, &end);
        check(begin == base + (uint64_t)control[i * 3u] * stride &&
                  end == begin + (uint64_t)(control[i * 3u + 2u] + 1u) * stride,
              "what a group writes");
        memset(written + (begin - base), 1, (size_t)(end - begin));
        if (amdgpu_copy_dispatch_ranges_add(&ranges, begin - base, end - base, &out_begin,
                                            &out_end)) {
            mark(out_begin, out_end);
        }
    }
    while (amdgpu_copy_dispatch_ranges_take(&ranges, &out_begin, &out_end)) {
        mark(out_begin, out_end);
    }
    check(!memcmp(written, marked, sizeof(written)),
          "what is marked is what was written: no gap marked, nothing written left out");
}

static void test_marks(void) {
    uint32_t i;
    /* One stretch written by many copies, forwards and backwards: marked once */
    for (i = 0; i < GROUPS; i++) {
        set(i, i * 2u, 0, 2);
    }
    run_marks(GROUPS, 8, 0x1234500000ull);
    check(marks == 1, "one stretch written forwards is marked once");
    for (i = 0; i < GROUPS; i++) {
        set(i, (GROUPS - 1u - i) * 2u, 0, 2);
    }
    run_marks(GROUPS, 8, 0);
    check(marks == 1, "and backwards");
    /* Two stretches written in turn: once each */
    for (i = 0; i < GROUPS; i++) {
        set(i, (i & 1u ? 8000u : 0u) + i, 0, 2);
    }
    run_marks(GROUPS, 8, 0);
    check(marks == 2, "two stretches written in turn are marked once each");
    /* Stretches with a gap between: each by itself, gaps left alone, more than the window */
    for (i = 0; i < 100; i++) {
        set(i, i * 10u, 0, 9);
    }
    run_marks(100, 16, 0);
    check(marks == 100, "stretches with a gap between them stay apart");
    /* Any which way */
    for (i = 0; i < GROUPS; i++) {
        set(i, rnd() % 60000u, 0, 1 + rnd() % 40u);
    }
    run_marks(GROUPS, 4, 0);
    for (i = 0; i < GROUPS; i++) {
        set(i, rnd() % 2000u, 0, 1 + rnd() % 4u);
    }
    run_marks(GROUPS, 4, 0);
}

int main(void) {
    test_batches();
    test_marks();
    if (failures) {
        printf("copy_dispatch_test: %d did not pass\n", failures);
        return 1;
    }
    printf("copy_dispatch_test: ok\n");
    return 0;
}
