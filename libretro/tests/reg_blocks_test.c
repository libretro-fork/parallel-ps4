/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The register blocks of the draw pipe (video_core/amdgpu/reg_blocks.h): writes marked by
 * block, packed out of one register file and applied to another until the two are the same,
 * in any number of packets, with nothing outside the written blocks carried. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "video_core/amdgpu/reg_blocks.h"

static int failures;

#define CHECK(c, what)                                                                             \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            printf("FAIL %s (line %d)\n", what, __LINE__);                                         \
            failures++;                                                                            \
        }                                                                                          \
    } while (0)

static uint32_t src[REG_BLOCKS_NUM_REGS];
static uint32_t dst[REG_BLOCKS_NUM_REGS];
static uint32_t packet[REG_BLOCKS_COUNT * REG_BLOCK_PACKED_WORDS];

static uint32_t next_random(uint32_t* s) {
    *s = *s * 1664525u + 1013904223u;
    return *s >> 8;
}

int main(void) {
    reg_blocks_t b;
    uint32_t seed = 12345;
    size_t n;
    unsigned round;

    reg_blocks_clear(&b);
    CHECK(reg_blocks_pack(&b, src, packet, 1000) == 0, "nothing marked, nothing packed");

    /* One write in the middle of a block, one across two blocks, one past the file */
    src[0xA010] = 7;
    reg_blocks_mark(&b, 0xA010, 1);
    src[0xA01F] = 8;
    src[0xA020] = 9;
    reg_blocks_mark(&b, 0xA01F, 2);
    reg_blocks_mark(&b, REG_BLOCKS_NUM_REGS - 1, 10);
    reg_blocks_mark(&b, REG_BLOCKS_NUM_REGS + 5, 1);
    CHECK(b.count == 3, "three blocks marked, the one past the file not");
    n = reg_blocks_pack(&b, src, packet, sizeof(packet) / sizeof(packet[0]));
    CHECK(n == 3 * REG_BLOCK_PACKED_WORDS && b.count == 0, "three blocks packed, none left");
    CHECK(packet[0] == 0xA010 / REG_BLOCK_WORDS && packet[REG_BLOCK_PACKED_WORDS] == 0xA020 / 32,
          "lowest block first");
    reg_blocks_apply(dst, packet, n);
    CHECK(dst[0xA010] == 7 && dst[0xA01F] == 8 && dst[0xA020] == 9, "applied");

    /* Random writes over many rounds, packed into small packets: the copy follows */
    for (round = 0; round < 200; round++) {
        unsigned w;
        for (w = 0; w < 50; w++) {
            const uint32_t first = next_random(&seed) % REG_BLOCKS_NUM_REGS;
            const uint32_t count = 1 + next_random(&seed) % 40;
            uint32_t k;
            for (k = 0; k < count && first + k < REG_BLOCKS_NUM_REGS; k++)
                src[first + k] = next_random(&seed);
            reg_blocks_mark(&b, first, count);
        }
        if (round == 100) {
            unsigned k;
            for (k = 0; k < REG_BLOCKS_NUM_REGS; k++)
                src[k] = k * 3u;
            reg_blocks_mark_all(&b);
            CHECK(b.count == REG_BLOCKS_COUNT, "all marked");
        }
        /* At most 5 blocks a packet: several packets a round */
        while (b.count) {
            n = reg_blocks_pack(&b, src, packet, 5 * REG_BLOCK_PACKED_WORDS + 3);
            CHECK(n > 0 && n <= 5 * REG_BLOCK_PACKED_WORDS, "a packet of at most 5 blocks");
            reg_blocks_apply(dst, packet, n);
        }
        if (memcmp(src, dst, sizeof(src)) != 0) {
            CHECK(0, "the copy is the register file after every round");
            break;
        }
    }

    if (failures) {
        printf("reg_blocks: %d failed\n", failures);
        return 1;
    }
    printf("reg_blocks: all passed\n");
    return 0;
}
