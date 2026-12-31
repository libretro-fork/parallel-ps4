/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "video_core/amdgpu/draw_packets.h"
#include "video_core/amdgpu/packet_header.h"

#include <stddef.h>
#include <string.h>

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

void amdgpu_packet_type0(uint32_t* regs, reg_blocks_t* writes, uint32_t header,
                         const uint32_t* body, size_t available) {
    const uint32_t base = AMDGPU_PACKET0_BASE(header);
    uint32_t count = AMDGPU_PACKET0_BODY_WORDS(header);
    if (count > available) {
        count = (uint32_t)available;
    }
    if (base >= AMDGPU_REGS_COUNT) {
        return;
    }
    if (count > AMDGPU_REGS_COUNT - base) {
        count = AMDGPU_REGS_COUNT - base;
    }
    memcpy(&regs[base], body, count * sizeof(regs[0]));
    if (writes && count) {
        reg_blocks_mark(writes, base, count);
    }
}

uint32_t amdgpu_packet_set(uint32_t* regs, reg_blocks_t* writes, uint32_t part,
                           const uint32_t* body, uint32_t body_words) {
    const uint32_t first = part + (body[0] & 0xFFFFu);
    uint32_t count = body_words ? body_words - 1u : 0u;
    if (first >= AMDGPU_REGS_COUNT) {
        return first;
    }
    if (count > AMDGPU_REGS_COUNT - first) {
        count = AMDGPU_REGS_COUNT - first;
    }
    memcpy(&regs[first], body + 1, count * sizeof(regs[0]));
    if (writes && count) {
        reg_blocks_mark(writes, first, count);
    }
    return first;
}

/* Where in the shader part the compute program's registers are */
#define DRAW_PACKETS_COMPUTE 0x200u

void amdgpu_packet_set_shader(uint32_t* regs, reg_blocks_t* writes, amdgpu_compute_regs_t* compute,
                              const uint32_t* body, uint32_t body_words) {
    const uint32_t offset = body[0] & 0xFFFFu;
    if (offset >= DRAW_PACKETS_COMPUTE && offset < DRAW_PACKETS_COMPUTE + AMDGPU_COMPUTE_WORDS) {
        const uint32_t at = offset - DRAW_PACKETS_COMPUTE;
        uint32_t count = body_words ? body_words - 1u : 0u;
        if (count > AMDGPU_COMPUTE_WORDS - at) {
            count = AMDGPU_COMPUTE_WORDS - at;
        }
        memcpy(&compute->words[at], body + 1, count * sizeof(compute->words[0]));
        return;
    }
    (void)amdgpu_packet_set(regs, writes, AMDGPU_REGS_SHADER, body, body_words);
}

/* The header of a NOP packet of one word, which the size follows */
#define DRAW_PACKETS_HINT_NOP 0xC0001000u
/* A colour target's registers: fifteen words, the first its base and the eighth its CMASK */
#define DRAW_PACKETS_COLOUR_WORDS 15u
#define DRAW_PACKETS_COLOUR_CMASK 7u

int amdgpu_packet_extent_hint(uint32_t first, const uint32_t* body, uint32_t body_words,
                              uint32_t* target, uint32_t* extent) {
    /* How many values the packet has: the NOP is right after them */
    const uint32_t values = body_words ? body_words - 1u : 0u;
    *target = 0;
    *extent = 0;
    if (first == AMDGPU_REG_DEPTH_BUFFER) {
        /* Eight values, and the NOP after two more packets: 21 words from the first value */
        if (values != 8u) {
            return AMDGPU_EXTENT_DEPTH;
        }
        if (body[21] != DRAW_PACKETS_HINT_NOP) {
            return AMDGPU_EXTENT_MISSING;
        }
        *extent = body[22];
        return AMDGPU_EXTENT_DEPTH;
    }
    if (first < AMDGPU_REG_COLOR_BUFFERS ||
        first >= AMDGPU_REG_COLOR_BUFFERS + 8u * DRAW_PACKETS_COLOUR_WORDS) {
        return AMDGPU_EXTENT_NONE;
    }
    *target = (first - AMDGPU_REG_COLOR_BUFFERS) / DRAW_PACKETS_COLOUR_WORDS;
    switch ((first - AMDGPU_REG_COLOR_BUFFERS) % DRAW_PACKETS_COLOUR_WORDS) {
    case 0:
        /* From its base on: all fifteen, all but the last, or all but the last four */
        if (values != 0x0Eu && values != 0x0Du && values != 0x0Bu) {
            return AMDGPU_EXTENT_COLOUR;
        }
        break;
    case DRAW_PACKETS_COLOUR_CMASK:
        if (values != 0x04u) {
            return AMDGPU_EXTENT_NONE;
        }
        break;
    default:
        return AMDGPU_EXTENT_NONE;
    }
    if (body[body_words] != DRAW_PACKETS_HINT_NOP) {
        return AMDGPU_EXTENT_MISSING;
    }
    *extent = body[body_words + 1u];
    return AMDGPU_EXTENT_COLOUR;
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

void amdgpu_draw_indices(const uint32_t* regs, uint32_t index_offset, int is_indirect,
                         amdgpu_draw_indices_t* indices) {
    const uint32_t most = regs[AMDGPU_REG_INDEX_MOST];
    const uint32_t count = regs[AMDGPU_REG_INDEX_COUNT];
    /* (VGT_INDEX_TYPE's low two bits: 0 is sixteen bits an index) */
    indices->is_32_bits = (regs[AMDGPU_REG_INDEX_TYPE] & 3u) != 0;
    indices->index_size = indices->is_32_bits ? 4u : 2u;
    /* (the upper word's low eight bits; the lower word's lowest bit is none of the address) */
    indices->base = (uint64_t)(regs[AMDGPU_REG_INDEX_BASE] & 0xFFu) << 32 |
                    (regs[AMDGPU_REG_INDEX_BASE + 1] & ~1u);
    indices->address = indices->base + (uint64_t)index_offset * indices->index_size;
    indices->count = count;
    indices->readable = is_indirect || count > most ? most : count;
}

uint32_t amdgpu_draw_instances(const uint32_t* regs) {
    const uint32_t count = regs[AMDGPU_REG_INSTANCE_COUNT];
    return count ? count : 1u;
}

int amdgpu_packet_dispatch_direct(uint32_t* compute, const uint32_t* body) {
    compute[AMDGPU_COMPUTE_GROUPS_X] = body[0];
    compute[AMDGPU_COMPUTE_GROUPS_X + 1] = body[1];
    compute[AMDGPU_COMPUTE_GROUPS_X + 2] = body[2];
    compute[0] = body[3];
    return amdgpu_dispatch_runs(compute);
}

void amdgpu_packet_draw_indirect(const uint32_t* body, int kind, int is_indexed,
                                 amdgpu_indirect_draw_t* draw) {
    draw->count_address = 0;
    draw->offset = body[0];
    draw->vertex_place = body[1] & 0xFFFFu;
    draw->instance_place = body[2] & 0xFFFFu;
    draw->stride = is_indexed ? AMDGPU_DRAW_INDEXED_ARGS_BYTES : AMDGPU_DRAW_ARGS_BYTES;
    draw->count = 1;
    switch (kind) {
    case AMDGPU_INDIRECT_MULTI:
        draw->count = body[3];
        draw->stride = body[4];
        break;
    case AMDGPU_INDIRECT_COUNT_MULTI:
        /* body[3]: where the draw's number goes (not done) and, in bit 30, whether how many
         * there are is in memory */
        draw->count = body[4];
        if (body[3] & (1u << 30)) {
            draw->count_address = (uint64_t)body[5] | ((uint64_t)body[6] << 32);
        }
        draw->stride = body[7];
        break;
    default:
        break;
    }
}

uint64_t amdgpu_packet_set_base(const uint32_t* body, int* is_of_draws) {
    *is_of_draws = (body[0] & 0xFu) == 1u;
    return (uint64_t)body[1] | ((uint64_t)(body[2] & 0xFFFFu) << 32);
}

uint64_t amdgpu_packet_dispatch_indirect_address(const uint32_t* body) {
    return (uint64_t)body[0] | ((uint64_t)(body[1] & 0xFFFFu) << 32);
}

int amdgpu_dispatch_runs(const uint32_t* compute) {
    /* (the initiator's lowest bit: the compute shader is on) */
    return (int)(compute[0] & 1u);
}
