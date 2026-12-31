/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* What the packets that draw write into the registers (draw_packets.h), and that all of it is
 * marked: a second register file that gets only the marked blocks ends the same. */

#include <stdio.h>
#include <string.h>

#include "video_core/amdgpu/draw_packets.h"
#include "video_core/amdgpu/packet_header.h"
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

    /* Packets that set registers by their place in a part */
    {
        amdgpu_compute_regs_t compute;
        uint32_t set[32];
        uint32_t target = 9;
        uint32_t extent = 9;
        uint32_t i;
        memset(&compute, 0, sizeof(compute));
        memcpy(others, regs, sizeof(regs));
        set[0] = 0x10u | 0xF0000000u; /* (bits above the place are not it) */
        set[1] = 0x11111111u;
        set[2] = 0x22222222u;
        check(amdgpu_packet_set(regs, &writes, AMDGPU_REGS_CONTEXT, set, 3) ==
                      AMDGPU_REGS_CONTEXT + 0x10u &&
                  regs[AMDGPU_REGS_CONTEXT + 0x10] == 0x11111111u &&
                  regs[AMDGPU_REGS_CONTEXT + 0x11] == 0x22222222u,
              "context registers set from a place on");
        handed("which are marked");
        /* One that says more than the file has: what fits is written, and no more */
        set[0] = 0xFFFu;
        for (i = 1; i < 32; i++) {
            set[i] = 0xABCD0000u + i;
        }
        check(amdgpu_packet_set(regs, &writes, AMDGPU_REGS_USER_CONFIG, set, 32) ==
                      AMDGPU_REGS_COUNT - 1u &&
                  regs[AMDGPU_REGS_COUNT - 1u] == 0xABCD0001u,
              "a packet past the end of the file writes what fits");
        handed("and marks that");
        set[0] = 0xFFFFu;
        check(amdgpu_packet_set(regs, &writes, AMDGPU_REGS_USER_CONFIG, set, 4) >=
                  AMDGPU_REGS_COUNT,
              "one that starts past the end writes nothing");
        handed("and marks nothing");

        /* The shader part: the compute program's registers are the queue's own */
        set[0] = 0x200u + 1u;
        set[1] = 16;
        set[2] = 8;
        check((amdgpu_packet_set_shader(regs, &writes, &compute, set, 3), 1) &&
                  compute.words[AMDGPU_COMPUTE_GROUPS_X] == 16 &&
                  compute.words[AMDGPU_COMPUTE_GROUPS_X + 1] == 8 &&
                  regs[AMDGPU_REGS_SHADER + 0x201] == 0,
              "a compute program's registers go to the queue's own");
        handed("and none of the file's is marked for them");
        set[0] = 0x200u + AMDGPU_COMPUTE_WORDS - 1u;
        amdgpu_packet_set_shader(regs, &writes, &compute, set, 4);
        check(compute.words[AMDGPU_COMPUTE_WORDS - 1u] == 16,
              "no more of them than the program has is written");
        set[0] = 0x200u + AMDGPU_COMPUTE_WORDS;
        set[1] = 0x77u;
        amdgpu_packet_set_shader(regs, &writes, &compute, set, 2);
        check(regs[AMDGPU_REGS_SHADER + 0x200 + AMDGPU_COMPUTE_WORDS] == 0x77u,
              "the register after them is the file's");
        handed("and marked");
        set[0] = 0x8u;
        set[1] = 0x1234u;
        amdgpu_packet_set_shader(regs, &writes, &compute, set, 2);
        check(regs[AMDGPU_REG_PS_PROGRAM] == 0x1234u, "a pixel program's is the file's too");
        handed("and marked");

        /* The size a target's setup is followed by: fifteen words of the third colour target,
         * a NOP, the size */
        memset(set, 0, sizeof(set));
        set[15] = 0xC0001000u;
        set[16] = 0x04380780u;
        check(amdgpu_packet_extent_hint(AMDGPU_REG_COLOR_BUFFERS + 30u, set, 15, &target,
                                        &extent) == AMDGPU_EXTENT_COLOUR &&
                  target == 2 && extent == 0x04380780u,
              "a colour target's size after its registers");
        set[15] = 0;
        check(amdgpu_packet_extent_hint(AMDGPU_REG_COLOR_BUFFERS + 30u, set, 15, &target,
                                        &extent) == AMDGPU_EXTENT_MISSING,
              "the NOP that should be there and is not");
        check(amdgpu_packet_extent_hint(AMDGPU_REG_COLOR_BUFFERS + 30u, set, 4, &target, &extent) ==
                      AMDGPU_EXTENT_COLOUR &&
                  target == 2 && extent == 0,
              "a base set by a packet of another length: no size");
        set[5] = 0xC0001000u;
        set[6] = 0x00100010u;
        check(amdgpu_packet_extent_hint(AMDGPU_REG_COLOR_BUFFERS + 7u, set, 5, &target, &extent) ==
                      AMDGPU_EXTENT_COLOUR &&
                  target == 0 && extent == 0x00100010u,
              "the size after a CMASK set by four values");
        check(amdgpu_packet_extent_hint(AMDGPU_REG_COLOR_BUFFERS + 7u, set, 3, &target, &extent) ==
                      AMDGPU_EXTENT_NONE &&
                  amdgpu_packet_extent_hint(AMDGPU_REG_COLOR_BUFFERS + 3u, set, 5, &target,
                                            &extent) == AMDGPU_EXTENT_NONE &&
                  amdgpu_packet_extent_hint(AMDGPU_REG_COLOR_BUFFERS + 120u, set, 5, &target,
                                            &extent) == AMDGPU_EXTENT_NONE &&
                  amdgpu_packet_extent_hint(AMDGPU_REG_BLEND_CONSTANTS, set, 5, &target, &extent) ==
                      AMDGPU_EXTENT_NONE,
              "packets that say nothing of a size");
        set[21] = 0xC0001000u;
        set[22] = 0x02D00500u;
        check(amdgpu_packet_extent_hint(AMDGPU_REG_DEPTH_BUFFER, set, 9, &target, &extent) ==
                      AMDGPU_EXTENT_DEPTH &&
                  extent == 0x02D00500u,
              "the depth target's size, two packets after its eight registers");
        check(amdgpu_packet_extent_hint(AMDGPU_REG_DEPTH_BUFFER, set, 3, &target, &extent) ==
                      AMDGPU_EXTENT_DEPTH &&
                  extent == 0,
              "depth registers set another way: no size");
        set[21] = 0;
        check(amdgpu_packet_extent_hint(AMDGPU_REG_DEPTH_BUFFER, set, 9, &target, &extent) ==
                  AMDGPU_EXTENT_MISSING,
              "and its NOP missing");
        memcpy(others, regs, sizeof(regs));
        reg_blocks_clear(&writes);
    }

    /* Draws whose numbers are in memory */
    {
        amdgpu_indirect_draw_t draw;
        uint32_t packet[9];
        int is_of_draws = 0;
        packet[0] = 0x40u;       /* where the numbers are */
        packet[1] = 0xABCD0003u; /* the base vertex's register (16 bits) */
        packet[2] = 0x12340004u; /* the first instance's */
        packet[3] = 0x7u;        /* MULTI: how many; COUNT_MULTI: flags */
        packet[4] = 0x30u;       /* MULTI: stride; COUNT_MULTI: how many */
        packet[5] = 0x89ABCDE0u; /* COUNT_MULTI: where how many is, */
        packet[6] = 0x00000012u; /* in two words */
        packet[7] = 0x28u;       /* COUNT_MULTI: stride */
        packet[8] = 0;
        amdgpu_packet_draw_indirect(packet, AMDGPU_INDIRECT_ONE, 0, &draw);
        check(draw.offset == 0x40u && draw.vertex_place == 3 && draw.instance_place == 4 &&
                  draw.count == 1 && draw.stride == AMDGPU_DRAW_ARGS_BYTES &&
                  draw.count_address == 0,
              "one draw from memory");
        amdgpu_packet_draw_indirect(packet, AMDGPU_INDIRECT_ONE, 1, &draw);
        check(draw.count == 1 && draw.stride == AMDGPU_DRAW_INDEXED_ARGS_BYTES,
              "one indexed draw: five words");
        amdgpu_packet_draw_indirect(packet, AMDGPU_INDIRECT_MULTI, 1, &draw);
        check(draw.count == 7 && draw.stride == 0x30u && draw.count_address == 0 &&
                  draw.offset == 0x40u && draw.vertex_place == 3 && draw.instance_place == 4,
              "several, the packet's stride apart");
        amdgpu_packet_draw_indirect(packet, AMDGPU_INDIRECT_COUNT_MULTI, 0, &draw);
        check(draw.count == 0x30u && draw.stride == 0x28u && draw.count_address == 0,
              "how many in the packet when it does not say it is in memory");
        packet[3] = 0x40000007u;
        amdgpu_packet_draw_indirect(packet, AMDGPU_INDIRECT_COUNT_MULTI, 1, &draw);
        check(draw.count == 0x30u && draw.stride == 0x28u &&
                  draw.count_address == (((uint64_t)0x12u << 32) | 0x89ABCDE0u),
              "and where it is when it does");

        packet[0] = 0xFFFFFFF1u;
        packet[1] = 0x11223344u;
        packet[2] = 0xFFFF5566u;
        check(amdgpu_packet_set_base(packet, &is_of_draws) ==
                      (((uint64_t)0x5566u << 32) | 0x11223344u) &&
                  is_of_draws,
              "the base indirect draws go by, in 48 bits");
        packet[0] = 0x2u;
        check((amdgpu_packet_set_base(packet, &is_of_draws), !is_of_draws),
              "another base is not it");
        check(amdgpu_packet_dispatch_indirect_address(packet + 1) ==
                  (((uint64_t)0x5566u << 32) | 0x11223344u),
              "where a compute queue's dispatch has its groups");
    }

    /* A packet's first word */
    {
        /* Type 3, opcode 0x2D, a count of 4 (five words follow); the two low bits are of the
         * shader's kind and a predicate */
        const uint32_t draw = 0xC0042D03u;
        /* Type 0 from register 0xA123 on, a count of 2 */
        const uint32_t write = 0x0002A123u;
        check(AMDGPU_PACKET_TYPE(draw) == 3 && AMDGPU_PACKET3_OPCODE(draw) == 0x2Du &&
                  AMDGPU_PACKET_COUNT(draw) == 4 && AMDGPU_PACKET3_BODY_WORDS(draw) == 5,
              "a packet with an opcode");
        check(AMDGPU_PACKET3_BODY_WORDS(0xFFFF1000u) == 0 &&
                  AMDGPU_PACKET_COUNT(0xFFFF1000u) == 0x3FFFu,
              "a count of all ones is a packet of its header alone");
        check(AMDGPU_PACKET_TYPE(write) == 0 && AMDGPU_PACKET0_BASE(write) == 0xA123u &&
                  AMDGPU_PACKET0_BODY_WORDS(write) == 3,
              "a packet that writes registers from a base on");
        check(AMDGPU_PACKET0_BODY_WORDS(0x3FFF0000u) == 0x4000u, "the most it can write");
        check(AMDGPU_PACKET_TYPE(0x80000000u) == 2, "a word of padding");

        /* Such a packet's words into the registers */
        {
            static uint32_t values[0x4000];
            uint32_t i;
            for (i = 0; i < 0x4000u; i++) {
                values[i] = 0x51000000u + i;
            }
            memcpy(others, regs, sizeof(regs));
            reg_blocks_clear(&writes);
            amdgpu_packet_type0(regs, &writes, write, values, 100);
            check(regs[0xA123] == 0x51000000u && regs[0xA125] == 0x51000002u &&
                      regs[0xA126] != 0x51000003u,
                  "as many registers as the header says");
            handed("which are marked");
            amdgpu_packet_type0(regs, &writes, 0x00FF2000u, values, 2);
            check(regs[0x2001] == 0x51000001u && regs[0x2002] != 0x51000002u,
                  "no more than there are words for");
            handed("and no more marked");
            /* From near the end of the file on, more than it has */
            amdgpu_packet_type0(regs, &writes, 0x3FFF0000u | (AMDGPU_REGS_COUNT - 2u), values,
                                0x4000);
            check(regs[AMDGPU_REGS_COUNT - 2u] == 0x51000000u &&
                      regs[AMDGPU_REGS_COUNT - 1u] == 0x51000001u,
                  "those inside the register file are written");
            handed("and marked");
            amdgpu_packet_type0(regs, &writes, 0x0003FFFFu, values, 4);
            handed("one from past its end writes nothing");
            amdgpu_packet_type0(regs, NULL, 0x00002005u, values + 7, 1);
            check(regs[0x2005] == 0x51000007u, "and without marks it is written all the same");
            memcpy(others, regs, sizeof(regs));
            reg_blocks_clear(&writes);
        }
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
