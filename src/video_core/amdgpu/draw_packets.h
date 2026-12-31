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
#include <stddef.h>
#include <stdint.h>

#include "video_core/amdgpu/reg_blocks.h"
#include "video_core/amdgpu/registers.h"

RETRO_BEGIN_DECLS

/* A packet of type 0, whose first word is @header (packet_header.h): the @available words at
 * @body, or as many as the header says where that is fewer, are values for the registers from
 * its base on. Those inside the register file are written and marked. */
void amdgpu_packet_type0(uint32_t* regs, reg_blocks_t* writes, uint32_t header,
                         const uint32_t* body, size_t available);

/* IT_SET_CONFIG_REG, IT_SET_CONTEXT_REG, IT_SET_UCONFIG_REG: the packet's @body_words words are
 * where in the part at @part (registers.h's AMDGPU_REGS_*) the first register is, in the low half
 * of the first, and then a value for it and each after it. Returns the first register's number.
 * Nothing past the end of the file is written, whatever the packet says. */
uint32_t amdgpu_packet_set(uint32_t* regs, reg_blocks_t* writes, uint32_t part,
                           const uint32_t* body, uint32_t body_words);

/* IT_SET_SH_REG: the same in the shader part, but for the compute program's registers, which are
 * the queue's own (@compute) and are not marked: 0x200 into the part and AMDGPU_COMPUTE_WORDS
 * long. Nothing past the end of either is written. */
void amdgpu_packet_set_shader(uint32_t* regs, reg_blocks_t* writes, amdgpu_compute_regs_t* compute,
                              const uint32_t* body, uint32_t body_words);

/* What a packet that set context registers from @first on says of a target's true size. The
 * registers of a target have its size only in whole tiles; the console's library follows them
 * with a NOP packet that has the size, and where that is depends on which registers were set.
 * AMDGPU_EXTENT_COLOUR: of colour target *@target it is *@extent (0: this packet says there is
 * none). AMDGPU_EXTENT_DEPTH: the same of the depth target. AMDGPU_EXTENT_MISSING: the NOP should
 * be there and is not. AMDGPU_EXTENT_NONE: the packet says nothing of it.
 * Reads up to 23 words from @body, past the packet's own: they are the packets after it. */
enum amdgpu_extent_hint {
    AMDGPU_EXTENT_NONE = 0,
    AMDGPU_EXTENT_COLOUR,
    AMDGPU_EXTENT_DEPTH,
    AMDGPU_EXTENT_MISSING
};
int amdgpu_packet_extent_hint(uint32_t first, const uint32_t* body, uint32_t body_words,
                              uint32_t* target, uint32_t* extent);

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

/* The bytes of what a draw, an indexed draw and a dispatch read from memory for one of them:
 * four words (vertices, instances, first vertex, first instance), five (indices, instances,
 * first index, base vertex, first instance), three (groups each way) */
#define AMDGPU_DRAW_ARGS_BYTES 16u
#define AMDGPU_DRAW_INDEXED_ARGS_BYTES 20u
#define AMDGPU_DISPATCH_ARGS_BYTES 12u

/* The packets of a draw whose numbers are in memory */
enum amdgpu_indirect_packet {
    AMDGPU_INDIRECT_ONE = 0,    /* IT_DRAW_INDIRECT, IT_DRAW_INDEX_INDIRECT */
    AMDGPU_INDIRECT_MULTI,      /* ..._MULTI: so many of them, a stride apart */
    AMDGPU_INDIRECT_COUNT_MULTI /* ..._COUNT_MULTI: and how many may itself be in memory */
};

typedef struct amdgpu_indirect_draw {
    uint64_t count_address;  /* where how many there are is read from; 0: @count is it */
    uint32_t offset;         /* of the first one's numbers from the base IT_SET_BASE gave */
    uint32_t stride;         /* bytes from one to the next */
    uint32_t count;          /* how many, at most */
    uint32_t vertex_place;   /* the shader's register the base vertex goes to */
    uint32_t instance_place; /* and the one the first instance goes to */
} amdgpu_indirect_draw_t;

/* What the body of a packet of @kind (enum amdgpu_indirect_packet) says; @is_indexed: of the
 * indexed ones */
void amdgpu_packet_draw_indirect(const uint32_t* body, int kind, int is_indexed,
                                 amdgpu_indirect_draw_t* draw);

/* IT_SET_BASE: which base in the low four bits of the first word, then its address in 48 bits.
 * Returns the address; *@is_of_draws: it is the one indirect draws and dispatches go by (the
 * only one that is used). */
uint64_t amdgpu_packet_set_base(const uint32_t* body, int* is_of_draws);

/* IT_DISPATCH_INDIRECT as a compute queue has it: the address of the groups, in 48 bits */
uint64_t amdgpu_packet_dispatch_indirect_address(const uint32_t* body);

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
