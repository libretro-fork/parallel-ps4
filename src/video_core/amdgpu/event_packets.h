/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* What the packets that tell the game how far the GPU has come say: IT_EVENT_WRITE,
 * IT_EVENT_WRITE_EOP, IT_EVENT_WRITE_EOS and IT_RELEASE_MEM.
 *
 * Each takes the packet's words after its header. Nothing is written or signalled here: the
 * three that end in a fence are read into one description of it, which the caller acts on in
 * the order the GPU would come to it. */

#ifndef SHADPS4_VIDEO_CORE_AMDGPU_EVENT_PACKETS_H
#define SHADPS4_VIDEO_CORE_AMDGPU_EVENT_PACKETS_H

#include <retro_common_api.h>
#include <stdint.h>

RETRO_BEGIN_DECLS

/* What a fence writes at its address */
enum amdgpu_fence_data {
    AMDGPU_FENCE_NONE = 0,
    AMDGPU_FENCE_DATA32,       /* the low 32 bits of @value */
    AMDGPU_FENCE_DATA64,       /* @value */
    AMDGPU_FENCE_CLOCK,        /* the GPU's clock, 64 bits */
    AMDGPU_FENCE_PERF_COUNTER, /* its cycle counter, 64 bits */
    AMDGPU_FENCE_GDS,          /* @gds_words words of the GDS from @gds_offset on */
    AMDGPU_FENCE_UNKNOWN       /* something the packet cannot say */
};

typedef struct amdgpu_fence {
    uint64_t address;
    uint64_t value;
    uint32_t data; /* enum amdgpu_fence_data */
    uint32_t gds_offset;
    uint32_t gds_words;
    uint8_t interrupts;       /* the game is interrupted after the write */
    uint8_t is_bad_interrupt; /* the packet asks for an interrupt in a way it cannot */
} amdgpu_fence_t;

/* The words of each with its header, which is how much of it is kept for later */
#define AMDGPU_EVENT_EOP_WORDS 6u
#define AMDGPU_EVENT_EOS_WORDS 5u
#define AMDGPU_RELEASE_MEM_WORDS 7u

void amdgpu_packet_event_eop(const uint32_t* body, amdgpu_fence_t* fence);
void amdgpu_packet_event_eos(const uint32_t* body, amdgpu_fence_t* fence);
void amdgpu_packet_release_mem(const uint32_t* body, amdgpu_fence_t* fence);

/* How many bytes the fence writes of a value: 4, 8, or 0 where it is not a value */
uint32_t amdgpu_fence_bytes(const amdgpu_fence_t* fence);

/* IT_EVENT_WRITE: an event (VGT_EVENT_INITIATOR's EVENT_TYPE), what kind of thing it is of,
 * and for some kinds an address */
#define AMDGPU_EVENT_SO_VGT_STREAMOUT_FLUSH 31u
#define AMDGPU_EVENT_PIXEL_PIPE_STAT_DUMP 57u
#define AMDGPU_EVENT_INDEX_ZPASS_DONE 1u

typedef struct amdgpu_event {
    uint64_t address; /* 0 where the event has none */
    uint32_t type;
    uint32_t index;
} amdgpu_event_t;

void amdgpu_packet_event_write(const uint32_t* body, amdgpu_event_t* event);

RETRO_END_DECLS

#endif
