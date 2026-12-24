/* SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "shader_recompiler/ir/passes/srt_program.h"

#include <stdlib.h>
#include <string.h>

/* The registers of a walker: rdi is the table being read, rsi the flat buffer, rdx zeroes.
 * Offsets are worked out in r10, with rax and rcx for what that takes. */
#define SRT_TABLE X64_RDI
#define SRT_FLAT X64_RSI
#define SRT_ZEROES X64_RDX
#define SRT_VALUE X64_R10

/* More than this is not worked out: an operand used twice is worked out twice */
#define SRT_WEIGHT_MAX 256
/* The furthest dword a memory operand reaches */
#define SRT_OFFSET_MAX 0x1FFFFFFFu
#define SRT_SLOTS_MAX 0xFFFFu
#define SRT_USER_DATA_REGS 128

int srt_program_begin(srt_program_t* program) {
    if (!program->nodes) {
        program->nodes = (srt_node_t*)malloc(256 * sizeof(*program->nodes));
        program->buckets = (uint32_t*)malloc(256 * sizeof(*program->buckets));
        program->capacity = 256;
        program->num_buckets = 256;
        if (!program->nodes || !program->buckets) {
            srt_program_free(program);
            return 0;
        }
    }
    memset(program->buckets, 0, program->num_buckets * sizeof(*program->buckets));
    memset(&program->nodes[0], 0, sizeof(program->nodes[0]));
    program->count = 1;
    return 1;
}

void srt_program_free(srt_program_t* program) {
    free(program->nodes);
    free(program->buckets);
    free(program->walker_code);
    memset(program, 0, sizeof(*program));
}

static uint32_t srt_hash(unsigned op, const srt_arg_t* args, unsigned num_args) {
    uint32_t hash = op * 0x9E3779B1u;
    unsigned i;

    for (i = 0; i < num_args; i++) {
        hash = (hash ^ args[i].value) * 0x85EBCA77u;
        hash ^= hash >> 15;
        hash = (hash ^ args[i].is_node) * 0xC2B2AE3Du;
        hash ^= hash >> 13;
    }
    return hash;
}

static int srt_grow(srt_program_t* program) {
    const uint32_t capacity = program->capacity * 2;
    srt_node_t* nodes = (srt_node_t*)realloc(program->nodes, capacity * sizeof(*nodes));
    uint32_t* buckets;
    uint32_t i;

    if (!nodes) {
        return 0;
    }
    program->nodes = nodes;
    buckets = (uint32_t*)calloc(capacity, sizeof(*buckets));
    if (!buckets) {
        return 0;
    }
    free(program->buckets);
    program->buckets = buckets;
    program->num_buckets = capacity;
    program->capacity = capacity;
    for (i = 1; i < program->count; i++) {
        srt_node_t* node = &nodes[i];
        uint32_t* bucket =
            &buckets[srt_hash(node->op, node->args, node->num_args) & (capacity - 1)];
        node->next_same_hash = *bucket;
        *bucket = i;
    }
    return 1;
}

/* A shift's count is its low five bits, as the console's and x86's are */
static uint32_t srt_evaluate(srt_op_t op, uint32_t a, uint32_t b, uint32_t c) {
    switch (op) {
    case SRT_ADD:
        return a + b;
    case SRT_SUB:
        return a - b;
    case SRT_MUL:
        return a * b;
    case SRT_SHL:
        return a << (b & 31u);
    case SRT_SHR:
        return a >> (b & 31u);
    case SRT_AND:
        return a & b;
    case SRT_OR:
        return a | b;
    case SRT_XOR:
        return a ^ b;
    case SRT_NOT:
        return ~a;
    case SRT_UMIN:
        return a < b ? a : b;
    case SRT_UMAX:
        return a > b ? a : b;
    default: /* SRT_UBFE */
        a >>= b & 31u;
        return c >= 32u ? a : a & ((1u << c) - 1u);
    }
}

/* Files the read @index among those of its table */
static void srt_file_read(srt_program_t* program, uint32_t index) {
    srt_node_t* nodes = program->nodes;
    const srt_arg_t offset = nodes[index].args[1];
    uint32_t* link = &nodes[nodes[index].args[0].value].first_read;

    while (*link) {
        const srt_arg_t other = nodes[*link].args[1];
        if (offset.is_node != other.is_node ? other.is_node : offset.value < other.value) {
            break;
        }
        link = &nodes[*link].next_read;
    }
    nodes[index].next_read = *link;
    *link = index;
}

srt_arg_t srt_program_add(srt_program_t* program, srt_op_t op, const srt_arg_t* args,
                          unsigned num_args) {
    const uint32_t hash = srt_hash(op, args, num_args);
    int all_numbers = op >= SRT_ADD;
    unsigned weight = 1;
    srt_node_t* node;
    srt_arg_t result;
    uint32_t index;
    unsigned i;

    result.is_node = 1;
    if (op != SRT_OPAQUE) {
        for (index = program->buckets[hash & (program->num_buckets - 1)]; index;
             index = program->nodes[index].next_same_hash) {
            node = &program->nodes[index];
            if (node->op == op && node->num_args == num_args &&
                memcmp(node->args, args, num_args * sizeof(*args)) == 0) {
                result.value = index;
                return result;
            }
        }
        for (i = 0; i < num_args; i++) {
            if (args[i].is_node) {
                all_numbers = 0;
                weight += op == SRT_READ ? 0 : program->nodes[args[i].value].weight;
            }
        }
        if (all_numbers) {
            result.is_node = 0;
            result.value = srt_evaluate(op, args[0].value, num_args > 1 ? args[1].value : 0,
                                        num_args > 2 ? args[2].value : 0);
            return result;
        }
    }
    if (program->count == program->capacity && !srt_grow(program)) {
        result.value = 0;
        return result;
    }
    index = program->count++;
    node = &program->nodes[index];
    memset(node, 0, sizeof(*node));
    memcpy(node->args, args, num_args * sizeof(*args));
    node->op = (uint8_t)op;
    node->num_args = (uint8_t)num_args;
    node->weight = (uint16_t)(weight > SRT_WEIGHT_MAX ? SRT_WEIGHT_MAX + 1 : weight);
    node->next_same_hash = program->buckets[hash & (program->num_buckets - 1)];
    program->buckets[hash & (program->num_buckets - 1)] = index;
    if (op == SRT_READ) {
        srt_file_read(program, index);
    }
    result.value = index;
    return result;
}

uint32_t srt_program_slot(const srt_program_t* program, uint32_t node) {
    return program->nodes[node].slot;
}

/* Whether the walker can work out @node where it is: nothing opaque is in it, and what it
 * reads has been read */
static int srt_is_known(const srt_program_t* program, uint32_t index) {
    const srt_node_t* node = &program->nodes[index];
    unsigned i;

    switch (node->op) {
    case SRT_OPAQUE:
        return 0;
    case SRT_USER_DATA:
        return 1;
    case SRT_READ:
        return node->slot != 0;
    default:
        break;
    }
    if (node->weight > SRT_WEIGHT_MAX) {
        return 0;
    }
    for (i = 0; i < node->num_args; i++) {
        if (node->args[i].is_node && !srt_is_known(program, node->args[i].value)) {
            return 0;
        }
    }
    return 1;
}

static int srt_offset_is_known(const srt_program_t* program, srt_arg_t offset) {
    return offset.is_node ? srt_is_known(program, offset.value) : offset.value <= SRT_OFFSET_MAX;
}

/* Works out @node into r10 */
static void srt_emit_value(const srt_program_t* program, x64_code_t* c, uint32_t index) {
    const srt_node_t* node = &program->nodes[index];
    const srt_arg_t a = node->args[0];
    const srt_arg_t b = node->args[1];
    int alu = X64_ADD;

    switch (node->op) {
    case SRT_USER_DATA:
        /* The flat buffer begins with it */
        x64_mov_rm(c, 32, SRT_VALUE, x64_m(SRT_FLAT, (int32_t)(a.value << 2)));
        return;
    case SRT_READ:
        x64_mov_rm(c, 32, SRT_VALUE, x64_m(SRT_FLAT, (int32_t)((uint32_t)node->slot << 2)));
        return;
    case SRT_NOT:
        srt_emit_value(program, c, a.value);
        x64_not(c, 32, SRT_VALUE);
        return;
    case SRT_SHL:
    case SRT_SHR:
        alu = node->op == SRT_SHL ? X64_SHL : X64_SHR;
        if (!b.is_node) {
            srt_emit_value(program, c, a.value);
            x64_shift_ri(c, alu, 32, SRT_VALUE, (uint8_t)(b.value & 31u));
            return;
        }
        srt_emit_value(program, c, b.value);
        if (a.is_node) {
            x64_push(c, SRT_VALUE);
            srt_emit_value(program, c, a.value);
            x64_pop(c, X64_RCX);
        } else {
            x64_mov_rr(c, 32, X64_RCX, SRT_VALUE);
            x64_mov_ri(c, 32, SRT_VALUE, a.value);
        }
        x64_shift_rcl(c, alu, 32, SRT_VALUE);
        return;
    case SRT_UBFE: {
        const srt_arg_t bits = node->args[2];
        if (a.is_node) {
            srt_emit_value(program, c, a.value);
        } else {
            x64_mov_ri(c, 32, SRT_VALUE, a.value);
        }
        if (b.is_node) {
            x64_push(c, SRT_VALUE);
            srt_emit_value(program, c, b.value);
            x64_mov_rr(c, 32, X64_RCX, SRT_VALUE);
            x64_pop(c, SRT_VALUE);
            x64_shift_rcl(c, X64_SHR, 32, SRT_VALUE);
        } else {
            x64_shift_ri(c, X64_SHR, 32, SRT_VALUE, (uint8_t)(b.value & 31u));
        }
        if (bits.is_node) {
            x64_push(c, SRT_VALUE);
            srt_emit_value(program, c, bits.value);
            x64_mov_rr(c, 32, X64_RCX, SRT_VALUE);
            x64_mov_ri(c, 32, X64_RAX, 1);
            x64_shift_rcl(c, X64_SHL, 32, X64_RAX);
            x64_dec(c, 32, X64_RAX);
            x64_pop(c, SRT_VALUE);
            x64_alu_rr(c, X64_AND, 32, SRT_VALUE, X64_RAX);
        } else if (bits.value < 32u) {
            x64_alu_ri(c, X64_AND, 32, SRT_VALUE, (1u << bits.value) - 1u);
        }
        return;
    }
    default:
        break;
    }

    /* Of two operands, the first in r10 and the second a number or on the stack; the other way
     * around where that is the same */
    if (!a.is_node) {
        srt_emit_value(program, c, b.value);
        if (node->op == SRT_SUB) {
            x64_neg(c, 32, SRT_VALUE);
            x64_alu_ri(c, X64_ADD, 32, SRT_VALUE, a.value);
            return;
        }
    } else if (b.is_node) {
        srt_emit_value(program, c, b.value);
        x64_push(c, SRT_VALUE);
        srt_emit_value(program, c, a.value);
    } else {
        srt_emit_value(program, c, a.value);
    }
    if (a.is_node && b.is_node) {
        x64_pop(c, X64_RCX);
    } else {
        x64_mov_ri(c, 32, X64_RCX, a.is_node ? b.value : a.value);
    }
    switch (node->op) {
    case SRT_MUL:
        /* imul with a register for its operand: there is only the one with memory */
        x64_push(c, X64_RCX);
        x64_imul_rm(c, 32, SRT_VALUE, x64_m(X64_RSP, 0));
        x64_pop(c, X64_RCX);
        return;
    case SRT_UMIN:
        x64_alu_rr(c, X64_CMP, 32, SRT_VALUE, X64_RCX);
        x64_cmov_rr(c, X64_CC_A, 32, SRT_VALUE, X64_RCX);
        return;
    case SRT_UMAX:
        x64_alu_rr(c, X64_CMP, 32, SRT_VALUE, X64_RCX);
        x64_cmov_rr(c, X64_CC_B, 32, SRT_VALUE, X64_RCX);
        return;
    case SRT_SUB:
        alu = X64_SUB;
        break;
    case SRT_AND:
        alu = X64_AND;
        break;
    case SRT_OR:
        alu = X64_OR;
        break;
    case SRT_XOR:
        alu = X64_XOR;
        break;
    default:
        break;
    }
    x64_alu_rr(c, alu, 32, SRT_VALUE, X64_RCX);
}

/* The dword at @offset of the table */
static x64_mem_t srt_table_at(const srt_program_t* program, x64_code_t* c, srt_arg_t offset) {
    if (!offset.is_node) {
        return x64_m(SRT_TABLE, (int32_t)(offset.value << 2));
    }
    srt_emit_value(program, c, offset.value);
    x64_shift_ri(c, X64_SHL, 32, SRT_VALUE, 2);
    return x64_mi(SRT_TABLE, SRT_VALUE, 1, 0);
}

/* Whether there is something the walker can read now in the table of @pointer, or in one
 * that is got to through it */
static int srt_has_work(const srt_program_t* program, uint32_t pointer) {
    uint32_t read;

    for (read = program->nodes[pointer].first_read; read; read = program->nodes[read].next_read) {
        const srt_node_t* node = &program->nodes[read];
        if (node->slot ? srt_has_work(program, read)
                       : srt_offset_is_known(program, node->args[1])) {
            return 1;
        }
    }
    return 0;
}

/* Copies from the table to the flat buffer the reads from @read on that are at fixed offsets
 * in a row, up to four of them. Gives the one after them. */
static uint32_t srt_copy_fixed(srt_program_t* program, x64_code_t* c, uint32_t read,
                               uint32_t* slot) {
    srt_node_t* nodes = program->nodes;
    const uint32_t offset = nodes[read].args[1].value;
    const x64_mem_t from = x64_m(SRT_TABLE, (int32_t)(offset << 2));
    const x64_mem_t to = x64_m(SRT_FLAT, (int32_t)(*slot << 2));
    uint32_t next = read;
    unsigned count = 0;

    while (count < 4 && next && !nodes[next].slot && !nodes[next].args[1].is_node &&
           nodes[next].args[1].value == offset + count) {
        next = nodes[next].next_read;
        count++;
    }
    if (count == 4) {
        x64_vmovups_rm(c, 0, 0, from);
        x64_vmovups_mr(c, 0, to, 0);
    } else {
        count = count >= 2 ? 2 : 1;
        x64_mov_rm(c, count == 2 ? 64 : 32, SRT_VALUE, from);
        x64_mov_mr(c, count == 2 ? 64 : 32, to, SRT_VALUE);
    }
    for (; count; count--) {
        nodes[read].slot = (uint16_t)(*slot)++;
        read = nodes[read].next_read;
    }
    return read;
}

/* Reads what is known of the table of @pointer, itself read at @at of the table around it, and
 * goes on to the tables pointed to from there */
static void srt_visit(srt_program_t* program, x64_code_t* c, uint32_t pointer, srt_arg_t at,
                      uint32_t* slot, uint32_t zero_bytes) {
    srt_node_t* nodes = program->nodes;
    uint64_t end = 0;
    uint32_t read;

    x64_push(c, SRT_TABLE);
    x64_mov_rm(c, 64, SRT_TABLE, srt_table_at(program, c, at));
    /* 48 bits of it are the address */
    x64_mov_ri(c, 64, SRT_VALUE, ((uint64_t)0xFFFFu << 32) | 0xFFFFFFFFu);
    x64_alu_rr(c, X64_AND, 64, SRT_TABLE, SRT_VALUE);

    /* A null table (a pointer the game left at 0) is the zeroes, when every read from it is at
     * a fixed offset within them: its values, and those of tables below it, read 0 with no
     * fault, as a PS4 reads them. A table read at a computed offset, or far into it, is left to
     * the fault handler. */
    for (read = nodes[pointer].first_read; read; read = nodes[read].next_read) {
        const srt_arg_t offset = nodes[read].args[1];
        /* A pointer, of 64 bits, at most */
        end = offset.is_node ? ~(uint64_t)0 : ((uint64_t)offset.value << 2) + 8;
    }
    if (end <= zero_bytes) {
        x64_alu_ri(c, X64_CMP, 64, SRT_TABLE, 1);
        x64_cmov_rr(c, X64_CC_B, 64, SRT_TABLE, SRT_ZEROES);
    }

    /* All of this table first: what is side by side in it is so in the flat buffer too */
    for (read = nodes[pointer].first_read; read;) {
        const srt_arg_t offset = nodes[read].args[1];
        if (nodes[read].slot || !srt_offset_is_known(program, offset) ||
            *slot + 4 > SRT_SLOTS_MAX) {
            read = nodes[read].next_read;
        } else if (!offset.is_node) {
            read = srt_copy_fixed(program, c, read, slot);
        } else {
            x64_mov_rm(c, 32, SRT_VALUE, srt_table_at(program, c, offset));
            x64_mov_mr(c, 32, x64_m(SRT_FLAT, (int32_t)(*slot << 2)), SRT_VALUE);
            nodes[read].slot = (uint16_t)(*slot)++;
            read = nodes[read].next_read;
        }
    }
    for (read = nodes[pointer].first_read; read; read = nodes[read].next_read) {
        if (nodes[read].slot && srt_has_work(program, read)) {
            srt_visit(program, c, read, nodes[read].args[1], slot, zero_bytes);
        }
    }
    x64_pop(c, SRT_TABLE);
}

uint32_t srt_program_compile(srt_program_t* program, x64_code_t* code, uint32_t first_slot,
                             uint32_t zero_bytes) {
    uint32_t roots[SRT_USER_DATA_REGS];
    uint32_t slot = first_slot;
    uint32_t before;
    uint32_t i;

    memset(roots, 0, sizeof(roots));
    for (i = 1; i < program->count; i++) {
        const srt_node_t* node = &program->nodes[i];
        if (node->op == SRT_USER_DATA && node->args[0].value < SRT_USER_DATA_REGS) {
            roots[node->args[0].value] = i;
        }
    }
    /* Again as long as there is more to read: an offset may be read from a table that comes
     * after the one it is an offset into */
    do {
        before = slot;
        for (i = 0; i < SRT_USER_DATA_REGS; i++) {
            if (roots[i] && srt_has_work(program, roots[i])) {
                srt_arg_t at;
                at.value = i;
                at.is_node = 0;
                srt_visit(program, code, roots[i], at, &slot, zero_bytes);
            }
        }
    } while (slot != before && !code->error);
    if (slot != first_slot) {
        x64_ret(code);
    }
    return slot;
}

const uint8_t* srt_program_walker(srt_program_t* program, uint32_t first_slot, uint32_t zero_bytes,
                                  size_t* size, uint32_t* end) {
    size_t capacity = program->walker_capacity ? program->walker_capacity : 4096;

    for (;; capacity *= 2) {
        x64_code_t code;
        uint32_t i;

        if (capacity > program->walker_capacity) {
            uint8_t* bytes;
            free(program->walker_code);
            bytes = (uint8_t*)malloc(capacity);
            program->walker_code = bytes;
            program->walker_capacity = bytes ? capacity : 0;
            if (!bytes) {
                return NULL;
            }
        }
        x64_init(&code, program->walker_code, program->walker_capacity);
        *end = srt_program_compile(program, &code, first_slot, zero_bytes);
        *size = code.size;
        if (!code.error) {
            return program->walker_code;
        }
        /* From the start again, with no read placed */
        for (i = 0; i < program->count; i++) {
            program->nodes[i].slot = 0;
        }
    }
}
