/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* What the packets that copy memory, wait on it and count in it say: IT_DMA_DATA,
 * IT_WAIT_REG_MEM, IT_MEM_SEMAPHORE, IT_REWIND, IT_COND_EXEC.
 *
 * Each takes the packet's words after its header. Those that look at the game's memory read it
 * where the packet says, as the console's command processor does: the caller sees to it that
 * what the GPU has written there is in it (gpu_rasterizer_before_memory_read) where that
 * matters. Nothing waits here: the caller does that, between two asks. */

#ifndef SHADPS4_VIDEO_CORE_AMDGPU_MEMORY_PACKETS_H
#define SHADPS4_VIDEO_CORE_AMDGPU_MEMORY_PACKETS_H

#include <retro_common_api.h>
#include <stdint.h>

RETRO_BEGIN_DECLS

/* IT_DMA_DATA: bytes filled with a word or copied, to or from the game's memory or the GDS */
enum amdgpu_dma_kind {
    AMDGPU_DMA_UNKNOWN = 0, /* a source or destination that is not done */
    AMDGPU_DMA_FILL,        /* @bytes at @dst with @value */
    AMDGPU_DMA_COPY         /* @bytes from @src to @dst */
};

typedef struct amdgpu_dma {
    uint64_t dst;   /* an address, or a place in the GDS */
    uint64_t src;   /* the same, of a copy */
    uint32_t value; /* what a fill fills with */
    uint32_t bytes;
    uint32_t dst_low; /* the destination's low word, whatever it is of */
    uint8_t dst_is_gds;
    uint8_t src_is_gds;
    uint8_t dst_is_register; /* the packet's "das" bit: the destination is a register (not done) */
    uint8_t src_select;      /* the packet's own numbers, for a log line */
    uint8_t dst_select;
} amdgpu_dma_t;

/* Returns an enum amdgpu_dma_kind */
int amdgpu_packet_dma(const uint32_t* body, amdgpu_dma_t* dma);

/* IT_WAIT_REG_MEM: wait until a register or a word of memory, under a mask, compares with a
 * reference as the packet says */
typedef struct amdgpu_wait {
    uint64_t place;    /* the address, or the register's number */
    uint32_t function; /* 0 always, 1 <, 2 <=, 3 ==, 4 !=, 5 >=, 6 > */
    uint32_t reference;
    uint32_t mask;
    uint8_t is_memory;
    uint8_t is_of_pfp; /* the engine that waits: the prefetch parser, not the micro engine */
} amdgpu_wait_t;

void amdgpu_packet_wait(const uint32_t* body, amdgpu_wait_t* wait);

/* Whether @value, read where the packet polls, meets it. A function the packet cannot have
 * (7) is met: nothing can be waited on for it. */
int amdgpu_wait_meets(const amdgpu_wait_t* wait, uint32_t value);

/* What is there now: the word of memory, or of the register file at @regs (0 for a register
 * past the @regs_count there are) */
uint32_t amdgpu_wait_value(const amdgpu_wait_t* wait, const uint32_t* regs, uint32_t regs_count);

/* IT_MEM_SEMAPHORE: a count of 64 bits in the game's memory, raised by one queue and waited on
 * and lowered by another */
#define AMDGPU_SEMAPHORE_BODY_WORDS 2u

uint64_t amdgpu_packet_semaphore_address(const uint32_t* body);

/* Whether the packet raises the count; else it waits on it */
int amdgpu_packet_semaphore_is_signal(const uint32_t* body);

/* Raises it as the packet says: by one, or to one */
void amdgpu_packet_semaphore_signal(const uint32_t* body);

/* Whether it is above zero, and lowering it by one after a wait */
int amdgpu_packet_semaphore_is_signaled(const uint32_t* body);
void amdgpu_packet_semaphore_take(const uint32_t* body);

/* IT_REWIND: whether the packets after it are valid yet (the game sets the bit in the packet
 * itself, so it is read anew each ask) */
int amdgpu_packet_rewind_is_valid(const uint32_t* body);

/* IT_COND_EXEC: a byte of memory says whether the next words run */
typedef struct amdgpu_cond_exec {
    uint64_t address;     /* of the byte */
    uint32_t skip_words;  /* how many words after the packet are skipped when it is zero */
    uint32_t is_reserved; /* the packet has a command that is not known */
} amdgpu_cond_exec_t;

void amdgpu_packet_cond_exec(const uint32_t* body, amdgpu_cond_exec_t* cond);

/* IT_WRITE_DATA: words written at an address */
typedef struct amdgpu_write_data {
    uint64_t address;
    const uint32_t* data;
    uint32_t words;         /* how many @data has: 0 for a packet too short to have any */
    uint8_t dst_select;     /* 2 and 5 are memory, which is all that is done */
    uint8_t is_one_address; /* all of them go to the one address (not done) */
} amdgpu_write_data_t;

/* @body_words: how many words the packet has after its header */
void amdgpu_packet_write_data(const uint32_t* body, uint32_t body_words,
                              amdgpu_write_data_t* write);

/* IT_COPY_DATA and IT_STRMOUT_BUFFER_UPDATE are not done: what a log line says of one */
typedef struct amdgpu_copy_data {
    uint8_t src_select;
    uint8_t dst_select;
    uint8_t count_select;
    uint8_t wr_confirm;
    uint8_t engine;
} amdgpu_copy_data_t;

void amdgpu_packet_copy_data(const uint32_t* body, amdgpu_copy_data_t* copy);

typedef struct amdgpu_stream_out_update {
    uint8_t updates_memory;
    uint8_t source_select;
    uint8_t buffer;
} amdgpu_stream_out_update_t;

void amdgpu_packet_stream_out_update(const uint32_t* body, amdgpu_stream_out_update_t* update);

/* IT_WRITE_CONST_RAM: the packet's words after the first into the constant engine's memory of
 * @heap_bytes at @heap, at the place the first gives. IT_DUMP_CONST_RAM: so many words of it
 * from a place, out to an address. Neither goes past the end of @heap. */
void amdgpu_packet_const_ram_write(uint8_t* heap, uint32_t heap_bytes, const uint32_t* body,
                                   uint32_t body_words);
void amdgpu_packet_const_ram_dump(const uint8_t* heap, uint32_t heap_bytes, const uint32_t* body);

/* IT_INDIRECT_BUFFER and IT_INDIRECT_BUFFER_CNST: more packets elsewhere. Returns where, in 48
 * bits; *@words: how many words of them. */
uint64_t amdgpu_packet_indirect_buffer(const uint32_t* body, uint32_t* words);

/* IT_SET_QUEUE_REG (not done): which queue's register it sets */
void amdgpu_packet_set_queue_reg(const uint32_t* body, uint32_t* queue, uint32_t* reg);

RETRO_END_DECLS

#endif
