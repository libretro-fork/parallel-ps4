/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "video_core/amdgpu/copy_dispatch.h"

/* A group's copy. The shader counts in 32 bits, and so is this. */
static void copy_dispatch_read(const uint32_t* control, uint32_t group, uint32_t stride,
                               amdgpu_copy_dispatch_copy_t* copy) {
    const volatile uint32_t* const words = control + group * AMDGPU_COPY_DISPATCH_CONTROL_WORDS;
    copy->dst = (uint32_t)(words[0] * stride);
    copy->src = (uint32_t)(words[1] * stride);
    copy->bytes = (uint32_t)((words[2] + 1u) * stride);
}

uint32_t amdgpu_copy_dispatch_take(const uint32_t* control, uint32_t at, uint32_t groups,
                                   uint32_t stride, amdgpu_copy_dispatch_batch_t* batch) {
    uint64_t src_low = 0;
    uint64_t src_high = 0;
    uint64_t dst_low = 0;
    uint64_t dst_high = 0;
    batch->count = 0;
    for (; at < groups && batch->count < AMDGPU_COPY_DISPATCH_BATCH; at++) {
        amdgpu_copy_dispatch_copy_t* const copy = &batch->copies[batch->count];
        copy_dispatch_read(control, at, stride, copy);
        if (batch->count == 0) {
            src_low = copy->src;
            src_high = copy->src + copy->bytes;
            dst_low = copy->dst;
            dst_high = copy->dst + copy->bytes;
        } else {
            const uint64_t new_src_low = copy->src < src_low ? copy->src : src_low;
            const uint64_t new_src_high =
                copy->src + copy->bytes > src_high ? copy->src + copy->bytes : src_high;
            const uint64_t new_dst_low = copy->dst < dst_low ? copy->dst : dst_low;
            const uint64_t new_dst_high =
                copy->dst + copy->bytes > dst_high ? copy->dst + copy->bytes : dst_high;
            if (new_src_high - new_src_low > AMDGPU_COPY_DISPATCH_SPAN ||
                new_dst_high - new_dst_low > AMDGPU_COPY_DISPATCH_SPAN) {
                break;
            }
            src_low = new_src_low;
            src_high = new_src_high;
            dst_low = new_dst_low;
            dst_high = new_dst_high;
        }
        batch->count++;
    }
    batch->src_first = src_low;
    batch->src_bytes = src_high - src_low;
    batch->dst_first = dst_low;
    batch->dst_bytes = dst_high - dst_low;
    return at;
}

void amdgpu_copy_dispatch_written(const uint32_t* control, uint32_t group, uint32_t stride,
                                  uint64_t dst_address, uint64_t* begin, uint64_t* end) {
    amdgpu_copy_dispatch_copy_t copy;
    copy_dispatch_read(control, group, stride, &copy);
    *begin = dst_address + copy.dst;
    *end = *begin + copy.bytes;
}

void amdgpu_copy_dispatch_ranges_init(amdgpu_copy_dispatch_ranges_t* ranges) {
    ranges->count = 0;
    ranges->oldest = 0;
}

int amdgpu_copy_dispatch_ranges_add(amdgpu_copy_dispatch_ranges_t* ranges, uint64_t begin,
                                    uint64_t end, uint64_t* out_begin, uint64_t* out_end) {
    uint32_t i;
    for (i = 0; i < ranges->count; i++) {
        if (begin <= ranges->end[i] && end >= ranges->begin[i]) {
            if (begin < ranges->begin[i]) {
                ranges->begin[i] = begin;
            }
            if (end > ranges->end[i]) {
                ranges->end[i] = end;
            }
            return 0;
        }
    }
    if (ranges->count < AMDGPU_COPY_DISPATCH_OPEN) {
        ranges->begin[ranges->count] = begin;
        ranges->end[ranges->count] = end;
        ranges->count++;
        return 0;
    }
    /* Full: the oldest goes out, and this takes its place as the newest */
    i = ranges->oldest;
    *out_begin = ranges->begin[i];
    *out_end = ranges->end[i];
    ranges->begin[i] = begin;
    ranges->end[i] = end;
    ranges->oldest = (i + 1u) % AMDGPU_COPY_DISPATCH_OPEN;
    return 1;
}

int amdgpu_copy_dispatch_ranges_take(amdgpu_copy_dispatch_ranges_t* ranges, uint64_t* out_begin,
                                     uint64_t* out_end) {
    if (ranges->count == 0) {
        return 0;
    }
    ranges->count--;
    *out_begin = ranges->begin[ranges->count];
    *out_end = ranges->end[ranges->count];
    return 1;
}
