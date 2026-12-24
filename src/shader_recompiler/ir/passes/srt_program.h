/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef SHADPS4_SHADER_RECOMPILER_IR_PASSES_SRT_PROGRAM_H
#define SHADPS4_SHADER_RECOMPILER_IR_PASSES_SRT_PROGRAM_H

/* What a shader reads from the tables its user data points to (its SRT), and the x86-64 code
 * that reads it all ahead of a draw, into one flat buffer: the walker.
 *
 * The reads are described by nodes. A node like one there already is that one, so equal reads
 * share a place in the flat buffer however often the shader has them. */

#include <stddef.h>
#include <stdint.h>

#include <retro_common_api.h>

#include "common/x64_emit.h"

RETRO_BEGIN_DECLS

typedef enum srt_op {
    SRT_OPAQUE = 0, /* not worked out by the walker; each is a node of its own */
    SRT_USER_DATA,  /* of a number: a register of the user data */
    SRT_READ,       /* the dword at (the pointer whose low half is a node)[an offset in dwords] */
    SRT_ADD,
    SRT_SUB,
    SRT_MUL,
    SRT_SHL,
    SRT_SHR,
    SRT_AND,
    SRT_OR,
    SRT_XOR,
    SRT_NOT,
    SRT_UMIN,
    SRT_UMAX,
    SRT_UBFE /* value, first bit, bits */
} srt_op_t;

/* A node's operand: a number or another node */
typedef struct srt_arg {
    uint32_t value;
    uint32_t is_node;
} srt_arg_t;

typedef struct srt_node {
    srt_arg_t args[3];
    uint32_t next_same_hash;
    /* Of a pointer: what is read from its table, by offset, fixed ones first */
    uint32_t first_read;
    /* Of a read: the next one from the same table */
    uint32_t next_read;
    uint16_t slot;   /* of a read: where its value goes in the flat buffer; 0: nowhere */
    uint16_t weight; /* how much code working it out takes, about */
    uint8_t op;
    uint8_t num_args;
} srt_node_t;

/* Nodes, in storage kept from one shader to the next */
typedef struct srt_program {
    srt_node_t* nodes; /* nodes[0] is not used: 0 is no node */
    uint32_t count;
    uint32_t capacity;
    uint32_t* buckets;
    uint32_t num_buckets; /* a power of two */
    /* The walker made last (srt_program_walker) */
    uint8_t* walker_code;
    size_t walker_capacity;
} srt_program_t;

/* Empties @program (zeroed before its first use). 0 if there is no memory for it */
int srt_program_begin(srt_program_t* program);
void srt_program_free(srt_program_t* program);

/* @op of the @num_args operands @args: a node, or a number where those are all numbers. A node
 * of 0: no memory. */
srt_arg_t srt_program_add(srt_program_t* program, srt_op_t op, const srt_arg_t* args,
                          unsigned num_args);

/* Writes the walker for every read of @program there is a way to: a function of the user data
 * (rdi), the flat buffer (rsi) and @zero_bytes bytes of zeroes (rdx), System V. Their values
 * go to the flat buffer from dword @first_slot on; gives the first dword after them. Nothing
 * is written if there is none. */
uint32_t srt_program_compile(srt_program_t* program, x64_code_t* code, uint32_t first_slot,
                             uint32_t zero_bytes);

/* srt_program_compile into memory of @program's own, as much as it takes. Gives the walker, good
 * until the next, and in @size how long it is, 0 if there is nothing to read; and in @end what
 * srt_program_compile gives. NULL if there is no memory for it. */
const uint8_t* srt_program_walker(srt_program_t* program, uint32_t first_slot, uint32_t zero_bytes,
                                  size_t* size, uint32_t* end);

/* Where the walker puts the read @node: a dword of the flat buffer, or 0 */
uint32_t srt_program_slot(const srt_program_t* program, uint32_t node);

RETRO_END_DECLS

#endif /* SHADPS4_SHADER_RECOMPILER_IR_PASSES_SRT_PROGRAM_H */
