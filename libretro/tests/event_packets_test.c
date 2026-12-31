/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* What the packets that tell the game how far the GPU has come say (event_packets.h) */

#include <stdio.h>
#include <string.h>

#include "video_core/amdgpu/event_packets.h"

static int failures;

static void check(int ok, const char* what) {
    if (!ok) {
        printf("event_packets_test: FAILED: %s\n", what);
        failures++;
    }
}

static const uint64_t address48 = ((uint64_t)0xBEEFu << 32) | 0x11223340u;
static const uint64_t value64 = ((uint64_t)0x55667788u << 32) | 0x99AABBCCu;

static void test_eop(void) {
    /* What each selector of the data is, and how many bytes of it are written */
    static const unsigned char data[8] = {AMDGPU_FENCE_NONE,         AMDGPU_FENCE_DATA32,
                                          AMDGPU_FENCE_DATA64,       AMDGPU_FENCE_CLOCK,
                                          AMDGPU_FENCE_PERF_COUNTER, AMDGPU_FENCE_UNKNOWN,
                                          AMDGPU_FENCE_UNKNOWN,      AMDGPU_FENCE_UNKNOWN};
    static const unsigned char bytes[8] = {0, 4, 8, 8, 8, 0, 0, 0};
    amdgpu_fence_t fence;
    uint32_t body[5];
    uint32_t select, interrupt;
    body[0] = 0x00000528u;
    body[1] = 0x11223340u;
    body[3] = 0x99AABBCCu;
    body[4] = 0x55667788u;
    for (select = 0; select < 8; select++) {
        for (interrupt = 0; interrupt < 4; interrupt++) {
            body[2] = 0xBEEFu | (interrupt << 24) | (select << 29) | 0x00FF0000u;
            memset(&fence, 0xEE, sizeof(fence));
            amdgpu_packet_event_eop(body, &fence);
            check(fence.address == address48 && fence.value == value64 &&
                      fence.data == data[select] && amdgpu_fence_bytes(&fence) == bytes[select],
                  "an end-of-pipe fence's address, value and what it writes");
            check(fence.interrupts == (interrupt == 1 || interrupt == 2), "whether it interrupts");
            check(fence.is_bad_interrupt ==
                      (interrupt == 3 || (interrupt == 1 && data[select] != AMDGPU_FENCE_NONE)),
                  "an interrupt alone goes with no write, and 3 is none");
            check(fence.gds_words == 0 && fence.gds_offset == 0, "it has nothing of the GDS");
        }
    }
}

static void test_eos(void) {
    amdgpu_fence_t fence;
    uint32_t body[4];
    uint32_t command;
    body[0] = 0x00000607u;
    body[1] = 0x11223340u;
    body[3] = 0x0001ABCDu;
    for (command = 0; command < 8; command++) {
        body[2] = 0xBEEFu | (command << 29) | 0x1FFF0000u;
        memset(&fence, 0xEE, sizeof(fence));
        amdgpu_packet_event_eos(body, &fence);
        check(fence.address == address48 && !fence.interrupts && !fence.is_bad_interrupt,
              "an end-of-shader fence's address; it never interrupts");
        if (command == 2) {
            check(fence.data == AMDGPU_FENCE_DATA32 && fence.value == 0x0001ABCDu &&
                      amdgpu_fence_bytes(&fence) == 4,
                  "a fence of 32 bits");
        } else if (command == 1) {
            check(fence.data == AMDGPU_FENCE_GDS && fence.gds_offset == 0xABCDu &&
                      fence.gds_words == 1 && amdgpu_fence_bytes(&fence) == 0,
                  "words of the GDS stored");
        } else {
            check(fence.data == AMDGPU_FENCE_UNKNOWN, "a command there is none of");
        }
    }
}

static void test_release(void) {
    static const unsigned char data[8] = {
        AMDGPU_FENCE_UNKNOWN,      AMDGPU_FENCE_DATA32, AMDGPU_FENCE_DATA64,  AMDGPU_FENCE_CLOCK,
        AMDGPU_FENCE_PERF_COUNTER, AMDGPU_FENCE_GDS,    AMDGPU_FENCE_UNKNOWN, AMDGPU_FENCE_UNKNOWN};
    amdgpu_fence_t fence;
    uint32_t body[6];
    uint32_t select, interrupt;
    body[0] = 0x06030528u;
    body[2] = 0x11223340u;
    body[3] = 0x0000BEEFu;
    body[4] = 0x99AABBCCu;
    body[5] = 0x55667788u;
    for (select = 0; select < 8; select++) {
        for (interrupt = 0; interrupt < 8; interrupt++) {
            body[1] = (interrupt << 24) | (select << 29) | 0x00030000u;
            memset(&fence, 0xEE, sizeof(fence));
            amdgpu_packet_release_mem(body, &fence);
            check(fence.address == address48 && fence.value == value64 &&
                      fence.data == data[select],
                  "a release's address, value and what it writes");
            check(fence.interrupts == (interrupt == 2 || interrupt == 3) &&
                      fence.is_bad_interrupt == (interrupt == 1 || interrupt > 3),
                  "whether it interrupts");
            if (data[select] == AMDGPU_FENCE_GDS) {
                check(fence.gds_offset == 0xBBCCu && fence.gds_words == 0x99AAu,
                      "where in the GDS it copies from and how much");
            } else {
                check(fence.gds_offset == 0 && fence.gds_words == 0, "nothing of the GDS else");
            }
        }
    }
}

static void test_event(void) {
    amdgpu_event_t event;
    uint32_t body[3];
    uint32_t index;
    body[1] = 0x11223340u;
    body[2] = 0x0000BEEFu;
    for (index = 0; index < 16; index++) {
        body[0] = AMDGPU_EVENT_PIXEL_PIPE_STAT_DUMP | (index << 8) | 0xFFF000C0u;
        amdgpu_packet_event_write(body, &event);
        check(event.type == AMDGPU_EVENT_PIXEL_PIPE_STAT_DUMP && event.index == index,
              "an event's type and index");
        check(event.address == (index >= 1 && index <= 3 ? address48 : 0),
              "its address, for the kinds that have one");
    }
    body[0] = AMDGPU_EVENT_SO_VGT_STREAMOUT_FLUSH;
    amdgpu_packet_event_write(body, &event);
    check(event.type == 31 && event.index == 0 && event.address == 0, "an event with none");
}

int main(void) {
    test_eop();
    test_eos();
    test_release();
    test_event();
    if (failures) {
        printf("event_packets_test: %d did not pass\n", failures);
        return 1;
    }
    printf("event_packets_test: ok\n");
    return 0;
}
