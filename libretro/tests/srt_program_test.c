/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The walker of a shader's tables (srt_program.c): made-up reads through made-up tables that
 * point to one another, some of them null, at fixed and at worked out offsets. The walker is
 * run and what it puts in the flat buffer compared with each read worked out on its own. */

#if !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif

#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(__linux__)
#include <ucontext.h>
#endif

#include <rthreads/rthreads.h>

#include "shader_recompiler/ir/passes/srt_program.h"
#include "shader_recompiler/ir/passes/srt_walkers.h"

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
run_native_to(const uint8_t* code, const uint32_t* data, uint32_t* out) {
    walker_t walker;

    memcpy(&walker, &code, sizeof(walker));
    walker(data, out, zeroes);
}

#define WALKER_MAX ((size_t)1 << 20)

static srt_step_t steps[1 << 16];
static uint32_t steps_flat[sizeof(flat) / sizeof(flat[0])];

static int run_steps(const uint8_t* code, size_t size) {
    if (!srt_steps_decode(code, size, steps, sizeof(steps) / sizeof(steps[0]))) {
        return 0;
    }
    srt_steps_run(steps, user_data, flat, zeroes);
    return 1;
}

static void test_walkers(srt_program_t* program, uint8_t* mem) {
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

        code.p = (uint8_t*)(uintptr_t)srt_program_walker(program, USER_DATA, ZERO_BYTES, &code.size,
                                                         &end);
        if (!code.p || code.size > WALKER_MAX || end > sizeof(flat) / sizeof(flat[0])) {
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
        if (!run_steps(code.p, code.size)) {
            fail("a walker is not decoded", round);
            continue;
        }
        if (mem) {
            /* As x86-64 too: the same */
            memcpy(steps_flat, flat, sizeof(flat));
            memset(flat, 0xEE, sizeof(flat));
            memcpy(flat, user_data, sizeof(user_data));
            memcpy(mem, code.p, code.size);
            run_native_to(mem, user_data, flat);
            if (memcmp(steps_flat, flat, sizeof(flat)) != 0) {
                fail("the steps are not the walker", round);
            }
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

#define KEPT_MAX 200u
#define KEEPERS 4

static srt_walkers_t walkers;
static uint64_t kept_memory[1 << 15];
static const srt_walker_t* kept_by[KEEPERS][KEPT_MAX];

static size_t made_up_walker(unsigned index, uint8_t* bytes) {
    const size_t size = 20 + index % 90;
    size_t i;

    for (i = 0; i < size; i++) {
        bytes[i] = (uint8_t)(index * 31u + i * (index % 7u + 1u));
    }
    memcpy(bytes, &index, sizeof(index));
    return size;
}

static void keep_all(void* data) {
    const srt_walker_t** const kept = (const srt_walker_t**)data;
    unsigned i;

    for (i = 0; i < KEPT_MAX; i++) {
        uint8_t bytes[128];
        const size_t size = made_up_walker(i, bytes);
        kept[i] = srt_walkers_keep(&walkers, bytes, size);
    }
}

/* The same walkers kept by several threads at once: one copy of each */
static void test_store(void) {
    sthread_t* threads[KEEPERS];
    uint8_t bytes[128];
    unsigned i;
    unsigned k;
    int round;

    for (round = 0; round < 50; round++) {
        memset(kept_memory, 0, sizeof(kept_memory));
        srt_walkers_init(&walkers, kept_memory, sizeof(kept_memory), 0);
        for (k = 0; k < KEEPERS; k++) {
            threads[k] = sthread_create(keep_all, (void*)kept_by[k]);
        }
        for (k = 0; k < KEEPERS; k++) {
            sthread_join(threads[k]);
        }
        for (i = 0; i < KEPT_MAX; i++) {
            const size_t size = made_up_walker(i, bytes);
            const srt_walker_t* const kept = kept_by[0][i];
            if (!kept || !srt_walkers_contain(&walkers, kept->walker_code) ||
                ((size_t)kept->walker_code & 15) || kept->walker_size != size ||
                memcmp(kept->walker_code, bytes, size) != 0 ||
                memcmp(kept->walker_made, bytes, size) != 0) {
                fail("a walker was not kept", (int)i);
                return;
            }
            for (k = 1; k < KEEPERS; k++) {
                if (kept_by[k][i] != kept) {
                    fail("a walker was kept twice", (int)i);
                }
            }
        }
        /* One changed since is still that one, and has what it was made as */
        i = (unsigned)round;
        ((uint8_t*)(uintptr_t)kept_by[0][i]->walker_code)[5] ^= 0xFF;
        k = (unsigned)made_up_walker(i, bytes);
        if (srt_walkers_keep(&walkers, bytes, k) != kept_by[0][i] ||
            memcmp(kept_by[0][i]->walker_made, bytes, k) != 0) {
            fail("a changed walker was lost", (int)i);
        }
        if (srt_walker_is_same(kept_by[0][i], kept_by[0][i + 1]) ||
            srt_walker_is_same(kept_by[0][i], NULL) || !srt_walker_is_same(NULL, NULL) ||
            !srt_walker_is_same(kept_by[0][i], kept_by[1][i])) {
            fail("which walkers are the same", (int)i);
        }
    }
    /* Full: none, however often it is asked, and what was kept is still found */
    srt_walkers_init(&walkers, kept_memory, 2048, 0);
    for (i = 0; i < KEPT_MAX; i++) {
        const size_t size = made_up_walker(i, bytes);
        const srt_walker_t* const kept = srt_walkers_keep(&walkers, bytes, size);
        kept_by[0][i] = kept;
        if (kept && (const uint8_t*)kept->walker_code + size > (const uint8_t*)kept_memory + 2048) {
            fail("a walker is past the end", (int)i);
        }
    }
    if (!kept_by[0][0] || kept_by[0][KEPT_MAX - 1]) {
        fail("the end of the memory", 0);
    }
    k = (unsigned)made_up_walker(0, bytes);
    if (srt_walkers_keep(&walkers, bytes, k) != kept_by[0][0]) {
        fail("a walker kept is not found once it is full", 0);
    }
    if (srt_walkers_contain(&walkers, kept_memory + 256) ||
        !srt_walkers_contain(&walkers, kept_memory)) {
        fail("what memory is the walkers'", 0);
    }
}

/* What a walker with steps is kept as, and that made-up bytes are none */
static void test_store_steps(void) {
    static const uint32_t table[8] = {11, 22, 33, 44, 55, 66, 77, 88};
    const srt_walker_t* kept;
    uint8_t bytes[64];
    uint32_t out[4];
    x64_code_t code;

    memset(kept_memory, 0, sizeof(kept_memory));
    srt_walkers_init(&walkers, kept_memory, sizeof(kept_memory), 1);
    x64_init(&code, bytes, sizeof(bytes));
    x64_mov_rm(&code, 32, X64_R10, x64_m(X64_RDI, 12));
    x64_mov_mr(&code, 32, x64_m(X64_RSI, 4), X64_R10);
    x64_ret(&code);
    kept = srt_walkers_keep(&walkers, bytes, code.size);
    if (!kept || memcmp(kept->walker_made, bytes, code.size) != 0 ||
        srt_walkers_keep(&walkers, bytes, code.size) != kept) {
        fail("a walker with steps was not kept", 0);
        return;
    }
    memset(out, 0, sizeof(out));
    srt_steps_run((const srt_step_t*)kept->walker_code, table, out, zeroes);
    if (out[0] || out[1] != 44 || out[2]) {
        fail("the steps of a kept walker", (int)out[1]);
    }
    if (srt_walkers_keep(&walkers, table, sizeof(table))) {
        fail("what is no walker was kept", 0);
    }
}

#if defined(__x86_64__) && defined(__linux__)
static int skipped;
static int changed;
static int firsts;

static void on_walker_fault(int sig, siginfo_t* info, void* context) {
    greg_t* const registers = ((ucontext_t*)context)->uc_mcontext.gregs;
    srt_fault_t fault;

    (void)sig;
    (void)info;
    switch (srt_walkers_fault(&walkers, (uint8_t*)registers[REG_RIP], &fault)) {
    case SRT_FAULT_SKIP:
        skipped++;
        firsts += fault.is_first;
        registers[REG_RIP] += fault.length;
        if (fault.target == SRT_FAULT_XMM0) {
            memset(&((ucontext_t*)context)->uc_mcontext.fpregs->_xmm[0], 0, 16);
        } else {
            registers[fault.target == SRT_FAULT_RDI ? REG_RDI : REG_R10] = 0;
        }
        break;
    case SRT_FAULT_CHANGED:
        changed++;
        break;
    default:
        _exit(1);
    }
}

/* A walker whose tables come and go: what is read is there again as soon as they are, until it
 * was bad too often */
static void test_faults(void) {
    static uint32_t table[8] = {11, 22, 33, 44, 55, 66, 77, 88};
    static uint32_t root[4];
    const srt_walker_t* kept;
    uint8_t* const mem = make_code(1 << 16);
    const uint64_t good = (uint64_t)(uintptr_t)table;
    const uint64_t bad = 0x7000000000000ull; /* no address at all */
    struct sigaction action;
    struct sigaction before;
    uint8_t bytes[64];
    uint32_t out[8];
    x64_code_t code;
    int i;

    if (!mem) {
        return;
    }
    x64_init(&code, bytes, sizeof(bytes));
    x64_mov_rm(&code, 64, X64_RDI, x64_m(X64_RDI, 0));
    x64_vmovups_rm(&code, 0, 0, x64_m(X64_RDI, 16));
    x64_vmovups_mr(&code, 0, x64_m(X64_RSI, 0), 0);
    x64_mov_rm(&code, 32, X64_R10, x64_m(X64_RDI, 4));
    x64_mov_mr(&code, 32, x64_m(X64_RSI, 16), X64_R10);
    x64_ret(&code);
    srt_walkers_init(&walkers, mem, 1 << 16, 0);
    kept = srt_walkers_keep(&walkers, bytes, code.size);
    memset(&action, 0, sizeof(action));
    action.sa_sigaction = on_walker_fault;
    action.sa_flags = SA_SIGINFO;
    sigaction(SIGSEGV, &action, &before);
    for (i = 0; i < SRT_FAULTS_SKIPPED + 40; i++) {
        const int is_for_good = i >= SRT_FAULTS_SKIPPED;

        memcpy(root, &bad, sizeof(bad));
        memset(out, 0xEE, sizeof(out));
        run_native_to(kept->walker_code, root, out);
        if (out[0] || out[1] || out[2] || out[3] || out[4] || out[5] != 0xEEEEEEEEu) {
            fail("a bad pointer's table is not 0", i);
            break;
        }
        memcpy(root, &good, sizeof(good));
        run_native_to(kept->walker_code, root, out);
        if (out[0] != (is_for_good ? 0u : 55u) || out[3] != (is_for_good ? 0u : 88u) ||
            out[4] != (is_for_good ? 0u : 22u)) {
            fail("a good table after a bad one", i);
            break;
        }
    }
    sigaction(SIGSEGV, &before, NULL);
    if (skipped != 2 * SRT_FAULTS_SKIPPED || changed != 2 || firsts != 2) {
        fail("how often a read is skipped", skipped);
    }
    if (memcmp(kept->walker_made, bytes, code.size) != 0) {
        fail("what a walker was made as is lost", 0);
    }
    munmap(mem, 1 << 16);
}
#endif

/* A read through a bad pointer made one of 0, for each kind there is */
static void test_read_zero(void) {
    static const uint32_t table[8] = {11, 22, 33, 44, 55, 66, 77, 88};
    int kind;

    for (kind = 0; kind < 6; kind++) {
        uint8_t bytes[64];
        uint32_t out[16];
        const uint8_t* at;
        x64_code_t code;
        x64_mem_t from = x64_m(X64_RDI, kind == 5 ? 0x1000 : 8);
        srt_step_t made[8];
        uint8_t after[16];
        size_t start;
        size_t next;

        memset(bytes, 0xCC, sizeof(bytes));
        x64_init(&code, bytes, sizeof(bytes));
        x64_push(&code, X64_RDI);
        start = code.size;
        if (kind == 0) {
            x64_mov_rm(&code, 32, X64_R10, from);
        } else if (kind == 1 || kind == 5) {
            x64_mov_rm(&code, 64, X64_R10, from);
        } else if (kind == 2) {
            x64_mov_rm(&code, 64, X64_RDI, from);
        } else if (kind == 3) {
            x64_vmovups_rm(&code, 0, 0, from);
        } else {
            x64_mov_rm(&code, 32, X64_R10, x64_mi(X64_RDI, X64_R10, 1, 0));
        }
        next = code.size;
        if (kind == 3) {
            x64_vmovups_mr(&code, 0, x64_m(X64_RSI, 0), 0);
        } else {
            x64_mov_mr(&code, 64, x64_m(X64_RSI, 0), kind == 2 ? X64_RDI : X64_R10);
        }
        x64_pop(&code, X64_RDI);
        x64_ret(&code);
        /* As it is, first */
        memset(out, 0xEE, sizeof(out));
        if (kind != 5) {
            if (!srt_steps_decode(bytes, code.size, made, 8)) {
                fail("a read not decoded", kind);
                continue;
            }
            srt_steps_run(made, table, out, zeroes);
            if (out[0] != table[kind == 4 ? 0 : 2] || (kind == 3 && out[3] != table[5])) {
                fail("a read as it is", kind);
            }
        }
        memcpy(after, bytes + next, sizeof(after));
        if (!srt_walker_read_zero(bytes + start) || bytes[0] != 0x57 ||
            memcmp(after, bytes + next, sizeof(after)) != 0) {
            fail("a read not cleared", kind);
        }
        for (at = bytes + start + (kind == 3 ? 4 : 3); at < bytes + next; at++) {
            if (*at != 0x90) {
                fail("what is left of a cleared read", kind);
            }
        }
        /* A second thread that faulted there */
        if (!srt_walker_read_zero(bytes + start) ||
            memcmp(after, bytes + next, sizeof(after)) != 0) {
            fail("a read cleared before", kind);
        }
#if defined(__x86_64__) && !defined(_WIN32)
        {
            uint8_t* const mem = make_code(4096);
            memset(out, 0xEE, sizeof(out));
            memcpy(mem, bytes, sizeof(bytes));
            run_native_to(mem, table, out);
            if (out[0] || out[1] || (kind == 3 && (out[2] || out[3])) || out[4] != 0xEEEEEEEEu) {
                fail("a cleared read is not 0", kind);
            }
            munmap(mem, 4096);
        }
#endif
        /* What is no read of a table is not touched */
        memcpy(after, bytes + next, sizeof(after));
        if (srt_walker_read_zero(bytes + next) || memcmp(after, bytes + next, sizeof(after)) != 0) {
            fail("a write taken for a read", kind);
        }
    }
}

/* A walker of many pages: its memory is made larger as it goes, and nothing is lost in that. And
 * one of an offset that goes around: 32 bits of it count. */
static void test_long(srt_program_t* program) {
    enum { READS = 2000 };
    static uint32_t table[READS * 2];
    static uint32_t out[READS + USER_DATA + 1];
    static uint32_t nodes[READS];
    uint64_t pointer = (uint64_t)(uintptr_t)table;
    uint32_t data[USER_DATA];
    uint8_t bytes[64];
    srt_step_t made[8];
    x64_code_t code;
    srt_arg_t args[2];
    srt_arg_t ud;
    const uint8_t* walker;
    uint32_t end;
    size_t size;
    unsigned i;

    memset(data, 0, sizeof(data));
    memcpy(data, &pointer, sizeof(pointer));
    for (i = 0; i < READS * 2; i++) {
        table[i] = i * 2654435761u;
    }
    srt_program_begin(program);
    args[0] = number(0);
    ud = srt_program_add(program, SRT_USER_DATA, args, 1);
    args[0] = ud;
    for (i = 0; i < READS; i++) {
        args[1] = number(i * 2);
        nodes[i] = srt_program_add(program, SRT_READ, args, 2).value;
    }
    walker = srt_program_walker(program, USER_DATA, ZERO_BYTES, &size, &end);
    if (!walker || size < 8192 || end != USER_DATA + READS ||
        !srt_steps_decode(walker, size, steps, sizeof(steps) / sizeof(steps[0]))) {
        fail("a long walker", (int)size);
        return;
    }
    srt_steps_run(steps, data, out, zeroes);
    for (i = 0; i < READS; i++) {
        if (srt_program_slot(program, nodes[i]) != USER_DATA + i ||
            out[USER_DATA + i] != table[i * 2]) {
            fail("a read of a long walker", (int)i);
            return;
        }
    }

    x64_init(&code, bytes, sizeof(bytes));
    x64_mov_ri(&code, 32, X64_R10, 0x40000003u);
    x64_shift_ri(&code, X64_SHL, 32, X64_R10, 2);
    x64_mov_rm(&code, 32, X64_R10, x64_mi(X64_RDI, X64_R10, 1, 0));
    x64_mov_mr(&code, 32, x64_m(X64_RSI, 0), X64_R10);
    x64_ret(&code);
    if (!srt_steps_decode(bytes, code.size, made, 8)) {
        fail("an offset that goes around", 0);
        return;
    }
    srt_steps_run(made, table, out, zeroes);
    if (out[0] != table[3]) {
        fail("an offset that goes around", 1);
    }
}

/* Code that is no walker's, or stops short */
static void test_not_decoded(void) {
    static const uint8_t push_ret[] = {0x57, 0x5F, 0xC3};
    static const uint8_t no_ret[] = {0x57, 0x5F};
    static const uint8_t pop_first[] = {0x5F, 0xC3};
    static const uint8_t call_it[] = {0xFF, 0xD0, 0xC3};
    static const uint8_t store_to_table[] = {0x44, 0x89, 0x17, 0xC3};
    static uint8_t deep[2000];
    srt_step_t made[4];

    memset(deep, 0x57, sizeof(deep) - 1);
    deep[sizeof(deep) - 1] = 0xC3;
    if (srt_steps_decode(push_ret, sizeof(push_ret), made, 4) != 3 ||
        srt_steps_decode(push_ret, sizeof(push_ret), made, 2) ||
        srt_steps_decode(no_ret, sizeof(no_ret), made, 4) ||
        srt_steps_decode(pop_first, sizeof(pop_first), made, 4) ||
        srt_steps_decode(call_it, sizeof(call_it), made, 4) ||
        srt_steps_decode(store_to_table, sizeof(store_to_table), made, 4) ||
        srt_steps_decode(deep, sizeof(deep), steps, sizeof(steps) / sizeof(steps[0]))) {
        fail("what is a walker and what is not", 0);
    }
}

#if defined(__aarch64__) && defined(__linux__)
static void on_fault(int number, siginfo_t* info, void* context) {
    mcontext_t* const machine = &((ucontext_t*)context)->uc_mcontext;

    (void)info;
    if (!srt_is_table_load(machine->pc)) {
        signal(number, SIG_DFL);
        return;
    }
    machine->regs[0] = 0;
    machine->pc = machine->regs[30];
}

/* Reads through bad pointers, with the emulator's handler of their faults */
static void test_faults(void) {
    static const uint32_t bad[2] = {8, 0};
    uint8_t bytes[64];
    uint32_t out[8];
    x64_code_t code;
    srt_step_t made[8];
    struct sigaction action;

    memset(&action, 0, sizeof(action));
    action.sa_sigaction = on_fault;
    action.sa_flags = SA_SIGINFO;
    sigaction(SIGSEGV, &action, NULL);
    x64_init(&code, bytes, sizeof(bytes));
    x64_mov_rm(&code, 64, X64_RDI, x64_m(X64_RDI, 0));
    x64_vmovups_rm(&code, 0, 0, x64_m(X64_RDI, 16));
    x64_vmovups_mr(&code, 0, x64_m(X64_RSI, 0), 0);
    x64_mov_rm(&code, 32, X64_R10, x64_m(X64_RDI, 4));
    x64_mov_mr(&code, 32, x64_m(X64_RSI, 16), X64_R10);
    x64_ret(&code);
    memset(out, 0xEE, sizeof(out));
    if (!srt_steps_decode(bytes, code.size, made, 8)) {
        fail("a walker of bad pointers not decoded", 0);
        return;
    }
    srt_steps_run(made, bad, out, zeroes);
    if (out[0] || out[1] || out[2] || out[3] || out[4] || out[5] != 0xEEEEEEEEu) {
        fail("a bad pointer's table is not 0", 0);
    }
}
#endif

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
    static uint8_t bytes[4096];
    uint8_t* mem = make_code(WALKER_MAX);
    srt_program_t program;

    memset(&program, 0, sizeof(program));
    test_shapes(&program, bytes, sizeof(bytes));
    test_walkers(&program, mem);
    test_store();
    srt_program_free(&program);
    test_long(&program);
    test_store_steps();
    test_read_zero();
    test_not_decoded();
#if (defined(__aarch64__) || defined(__x86_64__)) && defined(__linux__)
    test_faults();
#endif
    srt_program_free(&program);
    if (failures) {
        return 1;
    }
    printf("srt_program_test: ok%s\n", mem ? "" : " (no x86-64 code runs here)");
    return 0;
}
