/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* What the packets that draw, and those that say what the draws after them are of, write into
 * the registers before anything is drawn.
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

RETRO_END_DECLS

#endif
