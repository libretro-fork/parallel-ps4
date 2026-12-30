/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* What the packets that draw write into the registers (draw_packets.h), and that all of it is
 * marked: a second register file that gets only the marked blocks ends the same. */

#include <stdio.h>
#include <string.h>

#include "video_core/amdgpu/draw_packets.h"
#include "video_core/amdgpu/registers.h"

static int failures;

static void check(int ok, const char* what) {
    if (!ok) {
        printf("draw_packets_test: FAILED: %s\n", what);
        failures++;
    }
}

static uint32_t regs[REG_BLOCKS_NUM_REGS];
static uint32_t others[REG_BLOCKS_NUM_REGS];
static uint32_t packed[REG_BLOCKS_COUNT * REG_BLOCK_PACKED_WORDS];
static reg_blocks_t writes;

/* The marked blocks go to the other file: is it the same as the first then */
static void handed(const char* what) {
    const size_t words = reg_blocks_pack(&writes, regs, packed, sizeof(packed) / sizeof(packed[0]));
    reg_blocks_apply(others, packed, words);
    check(memcmp(regs, others, sizeof(regs)) == 0, what);
}

int main(void) {
    uint32_t body[8];
    uint32_t before;
    uint32_t first;
    reg_blocks_clear(&writes);
    regs[AMDGPU_REG_INDEX_BASE] = 0xABCDEF00u; /* (bits the packets leave) */
    memcpy(others, regs, sizeof(regs));

    body[0] = 1;
    amdgpu_packet_index_type(regs, &writes, body);
    check(regs[AMDGPU_REG_INDEX_TYPE] == 1, "the index type");
    handed("the index type is marked");

    body[0] = 7;
    amdgpu_packet_instances(regs, &writes, body);
    check(regs[AMDGPU_REG_INSTANCE_COUNT] == 7, "how many instances");
    handed("the instances are marked");

    body[0] = 0x12345678u;
    body[1] = 0xFFFFFF9Au;
    amdgpu_packet_index_base(regs, &writes, body);
    check(regs[AMDGPU_REG_INDEX_BASE + 1] == 0x12345678u &&
              regs[AMDGPU_REG_INDEX_BASE] == 0xABCDEF9Au,
          "where the indices are: the lower word, and eight bits of the upper");
    handed("where the indices are is marked");

    amdgpu_packet_index_most(regs, &writes, 300);
    check(regs[AMDGPU_REG_INDEX_MOST] == 300, "the most indices");
    handed("the most indices are marked");

    body[0] = 600;         /* the most */
    body[1] = 0x00100000u; /* where, lower */
    body[2] = 0x2;         /* upper */
    body[3] = 36;          /* how many */
    body[4] = 2;           /* the initiator */
    amdgpu_packet_draw_index_2(regs, &writes, body);
    check(regs[AMDGPU_REG_INDEX_MOST] == 600 && regs[AMDGPU_REG_INDEX_BASE + 1] == 0x00100000u &&
              (regs[AMDGPU_REG_INDEX_BASE] & 0xFFu) == 2 && regs[AMDGPU_REG_INDEX_COUNT] == 36 &&
              regs[AMDGPU_REG_DRAW_INITIATOR] == 2,
          "an indexed draw");
    handed("an indexed draw is marked");

    body[0] = 5; /* instances */
    body[1] = 0xDEADu;
    body[2] = 0xBEEFu;
    body[3] = 90; /* the most */
    body[4] = 0x00200000u;
    body[5] = 0x1;
    body[6] = 12;
    body[7] = 3;
    before = amdgpu_packet_draw_index_multi_inst(regs, &writes, body);
    check(before == 7 && regs[AMDGPU_REG_INSTANCE_COUNT] == 5 &&
              regs[AMDGPU_REG_INDEX_MOST] == 90 && regs[AMDGPU_REG_INDEX_BASE + 1] == 0x00200000u &&
              (regs[AMDGPU_REG_INDEX_BASE] & 0xFFu) == 1 && regs[AMDGPU_REG_INDEX_COUNT] == 12 &&
              regs[AMDGPU_REG_DRAW_INITIATOR] == 3,
          "an indexed draw with its own instances");
    handed("which is marked");
    amdgpu_packet_instances(regs, &writes, &before);
    check(regs[AMDGPU_REG_INSTANCE_COUNT] == 7, "the instances put back");
    handed("and that is marked");

    body[0] = 44; /* the most */
    body[1] = 9;  /* the first index */
    body[2] = 6;
    body[3] = 4;
    first = amdgpu_packet_draw_index_offset_2(regs, &writes, body);
    check(first == 9 && regs[AMDGPU_REG_INDEX_MOST] == 44 && regs[AMDGPU_REG_INDEX_COUNT] == 6 &&
              regs[AMDGPU_REG_DRAW_INITIATOR] == 4 &&
              regs[AMDGPU_REG_INDEX_BASE + 1] == 0x00200000u,
          "an indexed draw from an index on: where the indices are stays");
    handed("which is marked");

    body[0] = 3;
    body[1] = 5;
    amdgpu_packet_draw_index_auto(regs, &writes, body);
    check(regs[AMDGPU_REG_INDEX_COUNT] == 3 && regs[AMDGPU_REG_DRAW_INITIATOR] == 5 &&
              regs[AMDGPU_REG_INDEX_MOST] == 44,
          "a draw without indices");
    handed("which is marked");

    /* What a draw is of, read back: sixteen bits an index, 6 of 44 from the ninth */
    {
        amdgpu_draw_indices_t indices;
        regs[AMDGPU_REG_INDEX_TYPE] = 0;
        regs[AMDGPU_REG_INDEX_COUNT] = 6;
        regs[AMDGPU_REG_INDEX_BASE + 1] = 0x00200001u; /* (its lowest bit is no address) */
        amdgpu_draw_indices(regs, 9, 0, &indices);
        check(!indices.is_32_bits && indices.index_size == 2 && indices.base == 0x100200000ull &&
                  indices.address == 0x100200012ull && indices.count == 6 && indices.readable == 6,
              "a draw's indices of sixteen bits");
        regs[AMDGPU_REG_INDEX_TYPE] = 1 | 2u << 2; /* (with a swap mode beside it) */
        amdgpu_draw_indices(regs, 9, 0, &indices);
        check(indices.is_32_bits && indices.index_size == 4 && indices.address == 0x100200024ull,
              "of thirty-two");
        regs[AMDGPU_REG_INDEX_COUNT] = 50;
        amdgpu_draw_indices(regs, 0, 0, &indices);
        check(indices.count == 50 && indices.readable == 44 && indices.address == indices.base,
              "no more are read than there are");
        regs[AMDGPU_REG_INDEX_COUNT] = 6;
        amdgpu_draw_indices(regs, 0, 1, &indices);
        check(indices.count == 6 && indices.readable == 44,
              "all there are, of a draw that says elsewhere which it takes");
        check(amdgpu_draw_instances(regs) == 7, "how many instances");
        regs[AMDGPU_REG_INSTANCE_COUNT] = 0;
        check(amdgpu_draw_instances(regs) == 1, "none said is one");
        memcpy(others, regs, sizeof(regs));
    }

    /* A dispatch: its groups and its initiator into the compute program's words */
    {
        uint32_t compute[80];
        memset(compute, 0, sizeof(compute));
        body[0] = 16;
        body[1] = 8;
        body[2] = 4;
        body[3] = 1;
        check(amdgpu_packet_dispatch_direct(compute, body) && compute[0] == 1 &&
                  compute[AMDGPU_COMPUTE_GROUPS_X] == 16 &&
                  compute[AMDGPU_COMPUTE_GROUPS_X + 1] == 8 &&
                  compute[AMDGPU_COMPUTE_GROUPS_X + 2] == 4 && compute[4] == 0,
              "a dispatch that runs");
        check(amdgpu_dispatch_runs(compute), "its initiator has it run");
        body[3] = 0x40;
        check(!amdgpu_packet_dispatch_direct(compute, body) && compute[0] == 0x40 &&
                  !amdgpu_dispatch_runs(compute),
              "one whose initiator has the compute shader off");
    }

    /* Without marks: written all the same */
    body[0] = 2;
    amdgpu_packet_index_type(regs, NULL, body);
    check(regs[AMDGPU_REG_INDEX_TYPE] == 2 && writes.count == 0, "written without being marked");

    if (failures) {
        return 1;
    }
    printf("draw_packets_test: ok\n");
    return 0;
}
