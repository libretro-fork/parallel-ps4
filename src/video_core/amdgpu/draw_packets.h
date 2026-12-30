/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* What the packets that draw, and those that say what the draws after them are of, write into
 * the registers before anything is drawn; and what a draw is of, read from them after.
 *
 * Each takes the register file, the packet's words after its header, and where the registers
 * written are marked for the thread that records the draws (reg_blocks.h; NULL: they are not
 * kept track of). Nothing is drawn here: the caller does that after. */

#ifndef SHADPS4_VIDEO_CORE_AMDGPU_DRAW_PACKETS_H
#define SHADPS4_VIDEO_CORE_AMDGPU_DRAW_PACKETS_H

#include <retro_common_api.h>
#include <stdint.h>

#include "video_core/amdgpu/reg_blocks.h"

RETRO_BEGIN_DECLS

/* IT_INDEX_TYPE: one word, the size of an index and how its bytes are swapped */
void amdgpu_packet_index_type(uint32_t* regs, reg_blocks_t* writes, const uint32_t* body);

/* IT_NUM_INSTANCES: one word */
void amdgpu_packet_instances(uint32_t* regs, reg_blocks_t* writes, const uint32_t* body);

/* IT_INDEX_BASE: the lower word of where the indices are, then the eight bits above it */
void amdgpu_packet_index_base(uint32_t* regs, reg_blocks_t* writes, const uint32_t* body);

/* The most indices there are, of a draw whose arguments are in memory: the game's
 * IT_INDEX_BUFFER_SIZE, which the caller has */
void amdgpu_packet_index_most(uint32_t* regs, reg_blocks_t* writes, uint32_t most);

/* IT_DRAW_INDEX_2: the most indices, where they are (lower word, upper), how many, the draw
 * initiator */
void amdgpu_packet_draw_index_2(uint32_t* regs, reg_blocks_t* writes, const uint32_t* body);

/* IT_DRAW_INDEX_MULTI_INST (as sceGnmDrawIndexMultiInstanced writes it): how many instances, two
 * words that are not used, then as IT_DRAW_INDEX_2. Returns how many instances the registers
 * had: to be put back after the draw (amdgpu_packet_instances). */
uint32_t amdgpu_packet_draw_index_multi_inst(uint32_t* regs, reg_blocks_t* writes,
                                             const uint32_t* body);

/* IT_DRAW_INDEX_OFFSET_2: the most indices, the first index (returned), how many, the draw
 * initiator */
uint32_t amdgpu_packet_draw_index_offset_2(uint32_t* regs, reg_blocks_t* writes,
                                           const uint32_t* body);

/* IT_DRAW_INDEX_AUTO: how many, the draw initiator */
void amdgpu_packet_draw_index_auto(uint32_t* regs, reg_blocks_t* writes, const uint32_t* body);

/* IT_DISPATCH_DIRECT: how many groups there are each way, then the dispatch initiator, into the
 * words of the compute program at @compute (a queue's own, apart from the register file).
 * Returns whether the initiator has the dispatch run. */
int amdgpu_packet_dispatch_direct(uint32_t* compute, const uint32_t* body);

/* Whether the compute program's initiator has a dispatch run: of one whose groups are in memory */
int amdgpu_dispatch_runs(const uint32_t* compute);

/* The indices of the draw the registers at @regs describe */
typedef struct amdgpu_draw_indices {
    uint64_t base;       /* where the game's indices start; 0: it has none */
    uint64_t address;    /* where the draw's first is: @index_offset of them on */
    uint32_t index_size; /* 2 or 4 bytes */
    uint32_t count;      /* how many the draw takes */
    uint32_t readable;   /* how many may be read from @address: no more than there are */
    uint32_t is_32_bits;
} amdgpu_draw_indices_t;

/* @is_indirect: the draw says elsewhere which of them it takes, and all there are may be read */
void amdgpu_draw_indices(const uint32_t* regs, uint32_t index_offset, int is_indirect,
                         amdgpu_draw_indices_t* indices);

/* How many instances the draw is of: none said is one */
uint32_t amdgpu_draw_instances(const uint32_t* regs);

RETRO_END_DECLS

#endif
