/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The compute shader a game copies buffers with (the same program in every game that has it:
 * AMDGPU_COPY_DISPATCH_HASH), done as copies between buffers in place of a dispatch.
 *
 * The shader reads a control buffer of three words a group: the record in the destination the
 * copy starts at, the record in the source, and one less than how many records are copied.
 * A record is the buffers' stride long.
 *
 * Nothing is allocated: the copies are handed out a batch at a time, and the ranges written
 * are merged through a small window. */

#ifndef SHADPS4_VIDEO_CORE_AMDGPU_COPY_DISPATCH_H
#define SHADPS4_VIDEO_CORE_AMDGPU_COPY_DISPATCH_H

#include <retro_common_api.h>
#include <stdint.h>

RETRO_BEGIN_DECLS

#define AMDGPU_COPY_DISPATCH_HASH 0xfefebf9fu

/* The words of the control buffer for one group */
#define AMDGPU_COPY_DISPATCH_CONTROL_WORDS 3u

/* How far apart a batch's copies may be, in the source and in the destination: the whole of
 * each is made current and one buffer is found for it, and the copies of a dispatch are a few
 * KiB each spread over tens of MiB. At 64 MiB a batch took in all that lay between them
 * (Bloodborne's recomp: the copy shader's GPU time 1.5 ms a frame then, 0.6 ms at 64 KiB,
 * with no frame rate lost). */
#define AMDGPU_COPY_DISPATCH_SPAN 0x10000u

/* The most copies of a batch: what fits on the stack with room to spare */
#define AMDGPU_COPY_DISPATCH_BATCH 96u

typedef struct amdgpu_copy_dispatch_copy {
    uint64_t src; /* bytes into the source buffer */
    uint64_t dst; /* and into the destination */
    uint64_t bytes;
} amdgpu_copy_dispatch_copy_t;

typedef struct amdgpu_copy_dispatch_batch {
    /* The stretch of each buffer the batch's copies are within */
    uint64_t src_first;
    uint64_t src_bytes;
    uint64_t dst_first;
    uint64_t dst_bytes;
    uint32_t count;
    amdgpu_copy_dispatch_copy_t copies[AMDGPU_COPY_DISPATCH_BATCH];
} amdgpu_copy_dispatch_batch_t;

/* The next batch: the copies of the groups from @at on, of the @groups whose control is at
 * @control, while they stay within AMDGPU_COPY_DISPATCH_SPAN of each other and there is room.
 * Each group's control is read once for the batch it goes into (the game may write it
 * meanwhile). Returns the group the batch after it starts at: @groups when this is the last.
 * A batch has at least one copy when @at is less than @groups. */
uint32_t amdgpu_copy_dispatch_take(const uint32_t* control, uint32_t at, uint32_t groups,
                                   uint32_t stride, amdgpu_copy_dispatch_batch_t* batch);

/* The ranges written, for marking them as the GPU's: those that touch or overlap are made one,
 * so many copies into one stretch of memory mark it once; ranges with a gap between them stay
 * apart (the gap is the CPU's). A window of a few open ranges: one that touches none of them
 * when it is full sends the oldest out. */
#define AMDGPU_COPY_DISPATCH_OPEN 16u

typedef struct amdgpu_copy_dispatch_ranges {
    uint64_t begin[AMDGPU_COPY_DISPATCH_OPEN];
    uint64_t end[AMDGPU_COPY_DISPATCH_OPEN];
    uint32_t count;
    uint32_t oldest;
} amdgpu_copy_dispatch_ranges_t;

void amdgpu_copy_dispatch_ranges_init(amdgpu_copy_dispatch_ranges_t* ranges);

/* Adds the bytes from @begin up to @end. Returns 1 when a range is done with and to be marked:
 * *@out_begin up to *@out_end. */
int amdgpu_copy_dispatch_ranges_add(amdgpu_copy_dispatch_ranges_t* ranges, uint64_t begin,
                                    uint64_t end, uint64_t* out_begin, uint64_t* out_end);

/* After the last: each call takes one of the ranges still open; 0 when there are none left */
int amdgpu_copy_dispatch_ranges_take(amdgpu_copy_dispatch_ranges_t* ranges, uint64_t* out_begin,
                                     uint64_t* out_end);

/* The bytes of memory group @group writes, from *@begin up to *@end, in a destination buffer
 * at @dst_address */
void amdgpu_copy_dispatch_written(const uint32_t* control, uint32_t group, uint32_t stride,
                                  uint64_t dst_address, uint64_t* begin, uint64_t* end);

RETRO_END_DECLS

#endif
