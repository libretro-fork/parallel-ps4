/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "video_core/amdgpu/event_packets.h"

static uint64_t event_packets_wide(uint32_t low, uint32_t high) {
    return (uint64_t)low | ((uint64_t)high << 32);
}

static void event_packets_clear(amdgpu_fence_t* fence) {
    fence->address = 0;
    fence->value = 0;
    fence->data = AMDGPU_FENCE_NONE;
    fence->gds_offset = 0;
    fence->gds_words = 0;
    fence->interrupts = 0;
    fence->is_bad_interrupt = 0;
}

/* The selector of what is written, which IT_EVENT_WRITE_EOP and IT_RELEASE_MEM share:
 * 0 nothing, 1 and 2 a value, 3 the clock, 4 the counter, 5 words of the GDS */
static uint32_t event_packets_data(uint32_t select) {
    static const uint8_t data[8] = {
        AMDGPU_FENCE_NONE,         AMDGPU_FENCE_DATA32, AMDGPU_FENCE_DATA64,  AMDGPU_FENCE_CLOCK,
        AMDGPU_FENCE_PERF_COUNTER, AMDGPU_FENCE_GDS,    AMDGPU_FENCE_UNKNOWN, AMDGPU_FENCE_UNKNOWN};
    return data[select & 7u];
}

void amdgpu_packet_event_eop(const uint32_t* body, amdgpu_fence_t* fence) {
    const uint32_t interrupt = (body[2] >> 24) & 3u;
    event_packets_clear(fence);
    fence->address = event_packets_wide(body[1], body[2] & 0xFFFFu);
    fence->value = event_packets_wide(body[3], body[4]);
    fence->data = event_packets_data(body[2] >> 29);
    if (fence->data == AMDGPU_FENCE_GDS) {
        /* Not from the end of the pipe */
        fence->data = AMDGPU_FENCE_UNKNOWN;
    }
    /* 1: an interrupt alone, which goes with no write; 2: one after the write */
    fence->interrupts = (uint8_t)(interrupt == 1u || interrupt == 2u);
    fence->is_bad_interrupt =
        (uint8_t)(interrupt == 3u || (interrupt == 1u && fence->data != AMDGPU_FENCE_NONE));
}

void amdgpu_packet_event_eos(const uint32_t* body, amdgpu_fence_t* fence) {
    event_packets_clear(fence);
    fence->address = event_packets_wide(body[1], body[2] & 0xFFFFu);
    switch (body[2] >> 29) {
    case 1:
        fence->data = AMDGPU_FENCE_GDS;
        fence->gds_offset = body[3] & 0xFFFFu;
        fence->gds_words = body[3] >> 16;
        break;
    case 2:
        fence->data = AMDGPU_FENCE_DATA32;
        fence->value = body[3];
        break;
    default:
        fence->data = AMDGPU_FENCE_UNKNOWN;
        break;
    }
}

void amdgpu_packet_release_mem(const uint32_t* body, amdgpu_fence_t* fence) {
    const uint32_t interrupt = (body[1] >> 24) & 7u;
    event_packets_clear(fence);
    fence->address = event_packets_wide(body[2], body[3]);
    fence->value = event_packets_wide(body[4], body[5]);
    fence->data = event_packets_data(body[1] >> 29);
    if (fence->data == AMDGPU_FENCE_NONE) {
        /* A release that releases nothing */
        fence->data = AMDGPU_FENCE_UNKNOWN;
    } else if (fence->data == AMDGPU_FENCE_GDS) {
        fence->gds_offset = body[4] & 0xFFFFu;
        fence->gds_words = body[4] >> 16;
    }
    fence->interrupts = (uint8_t)(interrupt == 2u || interrupt == 3u);
    fence->is_bad_interrupt = (uint8_t)(interrupt != 0u && !fence->interrupts);
}

uint32_t amdgpu_fence_bytes(const amdgpu_fence_t* fence) {
    switch (fence->data) {
    case AMDGPU_FENCE_DATA32:
        return 4;
    case AMDGPU_FENCE_DATA64:
    case AMDGPU_FENCE_CLOCK:
    case AMDGPU_FENCE_PERF_COUNTER:
        return 8;
    default:
        return 0;
    }
}

void amdgpu_packet_event_write(const uint32_t* body, amdgpu_event_t* event) {
    event->type = body[0] & 0x3Fu;
    event->index = (body[0] >> 8) & 0xFu;
    /* Of the depth pass, the pipeline's statistics and stream-out's: where they are written */
    event->address =
        event->index >= 1u && event->index <= 3u ? event_packets_wide(body[1], body[2]) : 0;
}
