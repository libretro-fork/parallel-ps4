/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The walker of a shader's tables (srt_program.c): made-up reads through made-up tables that
 * point to one another, some of them null, at fixed and at worked out offsets. The walker is
 * run and what it puts in the flat buffer compared with each read worked out on its own. */

#if !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "shader_recompiler/ir/passes/srt_program.h"

#define USER_DATA 16
#define TABLES 24
#define TABLE_DWORDS 256
#define ZERO_BYTES 65536u
#define NODES_MAX 400
#define ROUNDS 3000

static uint32_t tables[TABLES][TABLE_DWORDS];
static uint32_t user_data[USER_DATA];
static uint32_t flat[4096];
static uint32_t zeroes[ZERO_BYTES / 4];
static int failures;
static uint32_t random_state = 3;

static uint32_t next_random(void) {
    random_state = (random_state * 1103515245u + 12345u) & 0x7FFFFFFFu;
    return random_state >> 8;
}

static void fail(const char* what, int round) {
    printf("srt_program_test: %s (%d)\n", what, round);
    failures++;
}

static void put_pointer(uint32_t* at) {
    /* One in eight is null; the upper 16 bits are not the address's */
    const uint64_t table =
        next_random() % 8 ? (uint64_t)(uintptr_t)tables[next_random() % TABLES] : 0;
    const uint64_t pointer = table | (uint64_t)(next_random() & 0xFFFFu) << 48;
    memcpy(at, &pointer, sizeof(pointer));
}

/* The first quarter of a table is pointers, the rest small numbers */
static void make_tables(void) {
    unsigned i;
    unsigned j;

    for (i = 0; i < USER_DATA; i += 2) {
        if (i < 8) {
            put_pointer(&user_data[i]);
        } else {
            user_data[i] = next_random() % 40;
            user_data[i + 1] = next_random() % 40;
        }
    }
    for (i = 0; i < TABLES; i++) {
        for (j = 0; j < TABLE_DWORDS / 4; j += 2) {
            put_pointer(&tables[i][j]);
        }
        for (; j < TABLE_DWORDS; j++) {
            tables[i][j] = next_random() % 40;
        }
    }
}

static srt_arg_t number(uint32_t value) {
    srt_arg_t arg;
    arg.value = value;
    arg.is_node = 0;
    return arg;
}

static uint32_t work_out(const srt_program_t* program, srt_arg_t arg);

/* The table a pointer @low is of, 0 if null */
static uint64_t table_of(const srt_program_t* program, uint32_t low) {
    const srt_node_t* node = &program->nodes[low];
    uint64_t pointer;

    if (node->op == SRT_USER_DATA) {
        memcpy(&pointer, &user_data[node->args[0].value], sizeof(pointer));
    } else {
        const uint64_t outer = table_of(program, node->args[0].value);
        if (!outer) {
            return 0;
        }
        memcpy(&pointer, (const uint32_t*)(uintptr_t)outer + work_out(program, node->args[1]),
               sizeof(pointer));
    }
    return pointer & (((uint64_t)0xFFFFu << 32) | 0xFFFFFFFFu);
}

/* What @arg is */
static uint32_t work_out(const srt_program_t* program, srt_arg_t arg) {
    const srt_node_t* node = &program->nodes[arg.value];
    uint32_t a;
    uint32_t b;

    if (!arg.is_node) {
        return arg.value;
    }
    if (node->op == SRT_USER_DATA) {
        return user_data[node->args[0].value];
    }
    if (node->op == SRT_READ) {
        const uint64_t table = table_of(program, node->args[0].value);
        const uint32_t offset = work_out(program, node->args[1]);
        return table ? ((const uint32_t*)(uintptr_t)table)[offset] : zeroes[offset];
    }
    a = work_out(program, node->args[0]);
    b = node->num_args > 1 ? work_out(program, node->args[1]) : 0;
    switch (node->op) {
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
    default:
        return (a >> (b & 31u)) & ((1u << work_out(program, node->args[2])) - 1u);
    }
}

/* Whether something on the way to the read @node is read by a worked out offset: with a null
 * table that is the fault handler's, which is not here */
static int is_worked_out(const srt_program_t* program, uint32_t table) {
    uint32_t read;

    for (read = program->nodes[table].first_read; read; read = program->nodes[read].next_read) {
        if (program->nodes[read].args[1].is_node) {
            return 1;
        }
    }
    return 0;
}

/* A number below @limit, whichever way it is come by */
static srt_arg_t make_offset(srt_program_t* program, const srt_arg_t* values, unsigned count,
                             uint32_t limit) {
    srt_arg_t args[3];
    srt_arg_t value;
    srt_op_t op;
    unsigned i;

    if (!count || next_random() % 3) {
        return number(next_random() % limit);
    }
    value = values[next_random() % count];
    for (i = 0; i < next_random() % 4; i++) {
        op = (srt_op_t)(SRT_ADD + next_random() % (SRT_UBFE - SRT_ADD + 1));
        args[0] = value;
        args[1] = next_random() % 2 ? values[next_random() % count] : number(next_random() % 32);
        args[2] = next_random() % 2 ? values[next_random() % count] : number(next_random() % 32);
        if (op == SRT_SHL || op == SRT_SHR || op == SRT_UBFE) {
            args[2].is_node = 0;
            args[2].value %= 32;
            if (args[2].is_node == 0 && next_random() % 2) {
                srt_arg_t bits[2];
                bits[0] = values[next_random() % count];
                bits[1] = number(31);
                args[2] = srt_program_add(program, SRT_AND, bits, 2);
            }
        }
        if (next_random() % 4 == 0) {
            const srt_arg_t swap = args[0];
            args[0] = args[1];
            args[1] = swap;
        }
        value = srt_program_add(program, op, args, op == SRT_NOT ? 1u : op == SRT_UBFE ? 3u : 2u);
    }
    args[0] = value;
    args[1] = number(limit - 1);
    return srt_program_add(program, SRT_AND, args, 2);
}

typedef void(
#if defined(_WIN32)
    __attribute__((sysv_abi))
#endif
    * walker_t)(const uint32_t*, uint32_t*, const uint32_t*);

#if defined(__x86_64__) && !defined(_WIN32)
#include <sys/mman.h>
static uint8_t* make_code(size_t size) {
    void* mem =
        mmap(NULL, size, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    return mem == MAP_FAILED ? NULL : (uint8_t*)mem;
}
#else
static uint8_t* make_code(size_t size) {
    (void)size;
    return NULL;
}
#endif

#if defined(__clang__)
/* The walker has no type for -fsanitize=function to look at */
__attribute__((no_sanitize("function")))
#endif
static void
test_walkers(srt_program_t* program, uint8_t* mem, size_t mem_size) {
    static uint32_t reads[NODES_MAX];
    static srt_arg_t values[NODES_MAX];
    static srt_arg_t pointers[NODES_MAX];
    long compared = 0;
    long worked_out = 0;
    int round;

    for (round = 0; round < ROUNDS && failures < 10; round++) {
        const unsigned wanted = 1 + next_random() % 40;
        unsigned num_reads = 0;
        unsigned num_values = 0;
        unsigned num_pointers = 0;
        x64_code_t code;
        uint32_t end;
        unsigned i;

        make_tables();
        if (!srt_program_begin(program)) {
            fail("no memory", round);
            return;
        }
        for (i = 0; i < 4; i++) {
            const srt_arg_t low = number(i * 2);
            const srt_arg_t high = number(8 + i);
            pointers[num_pointers++] = srt_program_add(program, SRT_USER_DATA, &low, 1);
            values[num_values++] = srt_program_add(program, SRT_USER_DATA, &high, 1);
        }
        for (i = 0; i < wanted; i++) {
            srt_arg_t args[2];
            srt_arg_t read;
            unsigned row = 1;
            args[0] = pointers[next_random() % num_pointers];
            if (next_random() % 3 == 0) {
                /* A pointer: two dwords at an even offset of the first quarter */
                args[1] = number(next_random() % (TABLE_DWORDS / 8) * 2);
                read = srt_program_add(program, SRT_READ, args, 2);
                pointers[num_pointers++] = read;
                reads[num_reads++] = read.value;
                continue;
            }
            args[1] = make_offset(program, values, num_values, 128);
            if (!args[1].is_node) {
                args[1].value += 64;
                row = 1 + next_random() % 9;
            } else {
                srt_arg_t sum[2];
                sum[0] = args[1];
                sum[1] = number(64);
                args[1] = srt_program_add(program, SRT_ADD, sum, 2);
            }
            for (; row; row--) {
                read = srt_program_add(program, SRT_READ, args, 2);
                reads[num_reads++] = read.value;
                values[num_values++] = read;
                args[1].value++;
                if (args[1].is_node) {
                    break;
                }
            }
        }

        x64_init(&code, mem, mem_size);
        end = srt_program_compile(program, &code, USER_DATA, ZERO_BYTES);
        if (code.error || end > sizeof(flat) / sizeof(flat[0])) {
            fail("the walker does not fit", round);
            continue;
        }
        /* A null table read at worked out offsets faults; the emulator has a handler for it */
        for (i = 1; i < program->count; i++) {
            if (program->nodes[i].first_read && is_worked_out(program, i) &&
                !table_of(program, i)) {
                break;
            }
        }
        if (i != program->count) {
            continue;
        }
        memset(flat, 0xEE, sizeof(flat));
        memcpy(flat, user_data, sizeof(user_data));
        {
            walker_t walker;
            memcpy(&walker, &mem, sizeof(walker));
            walker(user_data, flat, zeroes);
        }
        for (i = 0; i < num_reads; i++) {
            const uint32_t slot = srt_program_slot(program, reads[i]);
            srt_arg_t read;
            read.value = reads[i];
            read.is_node = 1;
            if (slot < USER_DATA || slot >= end) {
                fail("a read has no place", round);
            } else if (flat[slot] != work_out(program, read)) {
                fail("a read is not what is in the table", round);
            }
            compared++;
            worked_out += program->nodes[reads[i]].args[1].is_node;
        }
        if (flat[end] != 0xEEEEEEEEu || memcmp(flat, user_data, sizeof(user_data)) != 0) {
            fail("something else was written", round);
        }
    }
    if (compared < 10000 || worked_out < 1000) {
        printf("srt_program_test: only %ld reads were compared, %ld worked out\n", compared,
               worked_out);
        failures++;
    }
}

static void test_shapes(srt_program_t* program, uint8_t* mem, size_t mem_size) {
    x64_code_t code;
    srt_arg_t args[3];
    srt_arg_t ud;
    srt_arg_t first;
    srt_arg_t second;
    srt_arg_t opaque;
    size_t size;

    srt_program_begin(program);
    args[0] = number(0);
    ud = srt_program_add(program, SRT_USER_DATA, args, 1);
    /* The same read twice is one; numbers are worked out here */
    args[0] = ud;
    args[1] = number(5);
    first = srt_program_add(program, SRT_READ, args, 2);
    second = srt_program_add(program, SRT_READ, args, 2);
    if (first.value != second.value) {
        fail("a read there already is another one", 0);
    }
    args[0] = number(12);
    args[1] = number(3);
    if (srt_program_add(program, SRT_SHL, args, 2).value != 96) {
        fail("12 << 3", 0);
    }
    /* What is behind something opaque has no place, and no code is left half made */
    opaque = srt_program_add(program, SRT_OPAQUE, args, 0);
    args[0] = ud;
    args[1] = opaque;
    second = srt_program_add(program, SRT_READ, args, 2);
    x64_init(&code, mem, mem_size);
    if (srt_program_compile(program, &code, USER_DATA, ZERO_BYTES) != USER_DATA + 1 ||
        srt_program_slot(program, first.value) != USER_DATA ||
        srt_program_slot(program, second.value) != 0) {
        fail("an opaque offset", 0);
    }
    size = code.size;
    /* Nothing to read: no code */
    srt_program_begin(program);
    x64_init(&code, mem, mem_size);
    if (srt_program_compile(program, &code, USER_DATA, ZERO_BYTES) != USER_DATA || code.size) {
        fail("a walker of nothing", 0);
    }
    /* Four in a row take one copy: no longer than one of them */
    srt_program_begin(program);
    args[0] = number(0);
    ud = srt_program_add(program, SRT_USER_DATA, args, 1);
    args[0] = ud;
    for (args[1] = number(5); args[1].value < 9; args[1].value++) {
        srt_program_add(program, SRT_READ, args, 2);
    }
    x64_init(&code, mem, mem_size);
    if (srt_program_compile(program, &code, USER_DATA, ZERO_BYTES) != USER_DATA + 4 ||
        code.size > size + 32) {
        fail("four reads in a row", 0);
    }
}

int main(void) {
    const size_t size = (size_t)1 << 20;
    uint8_t* mem = make_code(size);
    srt_program_t program;

    if (!mem) {
        printf("srt_program_test: skipped, no x86-64 code runs here\n");
        return 0;
    }
    memset(&program, 0, sizeof(program));
    test_shapes(&program, mem, size);
    test_walkers(&program, mem, size);
    srt_program_free(&program);
    if (failures) {
        return 1;
    }
    printf("srt_program_test: ok\n");
    return 0;
}
