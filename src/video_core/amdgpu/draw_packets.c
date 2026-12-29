/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "video_core/amdgpu/draw_packets.h"

#include <stddef.h>

#include "video_core/amdgpu/registers.h"

static void draw_packets_set(uint32_t* regs, reg_blocks_t* writes, uint32_t index, uint32_t value) {
    regs[index] = value;
    if (writes) {
        reg_blocks_mark(writes, index, 1);
    }
}

/* Where the indices are: the upper word's low eight bits, and the lower word after it */
static void draw_packets_set_base(uint32_t* regs, reg_blocks_t* writes, uint32_t lower,
                                  uint32_t upper) {
    regs[AMDGPU_REG_INDEX_BASE + 1] = lower;
    regs[AMDGPU_REG_INDEX_BASE] = (regs[AMDGPU_REG_INDEX_BASE] & ~0xFFu) | (upper & 0xFFu);
    if (writes) {
        reg_blocks_mark(writes, AMDGPU_REG_INDEX_BASE, 2);
    }
}

void amdgpu_packet_index_type(uint32_t* regs, reg_blocks_t* writes, const uint32_t* body) {
    draw_packets_set(regs, writes, AMDGPU_REG_INDEX_TYPE, body[0]);
}

void amdgpu_packet_instances(uint32_t* regs, reg_blocks_t* writes, const uint32_t* body) {
    draw_packets_set(regs, writes, AMDGPU_REG_INSTANCE_COUNT, body[0]);
}

void amdgpu_packet_index_base(uint32_t* regs, reg_blocks_t* writes, const uint32_t* body) {
    draw_packets_set_base(regs, writes, body[0], body[1]);
}

void amdgpu_packet_index_most(uint32_t* regs, reg_blocks_t* writes, uint32_t most) {
    draw_packets_set(regs, writes, AMDGPU_REG_INDEX_MOST, most);
}

void amdgpu_packet_draw_index_2(uint32_t* regs, reg_blocks_t* writes, const uint32_t* body) {
    draw_packets_set(regs, writes, AMDGPU_REG_INDEX_MOST, body[0]);
    draw_packets_set_base(regs, writes, body[1], body[2]);
    draw_packets_set(regs, writes, AMDGPU_REG_INDEX_COUNT, body[3]);
    draw_packets_set(regs, writes, AMDGPU_REG_DRAW_INITIATOR, body[4]);
}

uint32_t amdgpu_packet_draw_index_multi_inst(uint32_t* regs, reg_blocks_t* writes,
                                             const uint32_t* body) {
    const uint32_t before = regs[AMDGPU_REG_INSTANCE_COUNT];
    draw_packets_set(regs, writes, AMDGPU_REG_INSTANCE_COUNT, body[0]);
    amdgpu_packet_draw_index_2(regs, writes, body + 3);
    return before;
}

uint32_t amdgpu_packet_draw_index_offset_2(uint32_t* regs, reg_blocks_t* writes,
                                           const uint32_t* body) {
    draw_packets_set(regs, writes, AMDGPU_REG_INDEX_MOST, body[0]);
    draw_packets_set(regs, writes, AMDGPU_REG_INDEX_COUNT, body[2]);
    draw_packets_set(regs, writes, AMDGPU_REG_DRAW_INITIATOR, body[3]);
    return body[1];
}

void amdgpu_packet_draw_index_auto(uint32_t* regs, reg_blocks_t* writes, const uint32_t* body) {
    draw_packets_set(regs, writes, AMDGPU_REG_INDEX_COUNT, body[0]);
    draw_packets_set(regs, writes, AMDGPU_REG_DRAW_INITIATOR, body[1]);
}
