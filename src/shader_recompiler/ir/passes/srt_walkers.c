/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "shader_recompiler/ir/passes/srt_walkers.h"

#include <stdlib.h>
#include <string.h>

#include <encodings/xxh3.h>

#include "common/x64_decode.h"

#define WALKER_ALIGNMENT 16u
/* How many places a walker may be at from the one its hash gives */
#define WALKER_PROBES 32u

#define ALIGNED(size) (((size) + WALKER_ALIGNMENT - 1) & ~(size_t)(WALKER_ALIGNMENT - 1))

void srt_walkers_init(srt_walkers_t* walkers, void* memory, size_t memory_size, int has_steps) {
    size_t i;

    walkers->walker_memory = (unsigned char*)memory;
    /* srt_walker_read_zero writes a few bytes more than it changes */
    walkers->walker_memory_size = memory_size - WALKER_ALIGNMENT;
    walkers->has_steps = has_steps;
    retro_atomic_size_init(&walkers->walker_memory_used, 0);
    for (i = 0; i < SRT_WALKERS_MAX; i++) {
        retro_atomic_ptr_init(&walkers->walker_slots[i], NULL);
    }
    for (i = 0; i < SRT_FAULTS_MAX; i++) {
        retro_atomic_ptr_init(&walkers->walker_faults[i].fault_code, NULL);
        retro_atomic_int_init(&walkers->walker_faults[i].fault_count, 0);
    }
}

int srt_walkers_contain(srt_walkers_t* walkers, const void* address) {
    const uintptr_t start = (uintptr_t)walkers->walker_memory;

    return (uintptr_t)address >= start && (uintptr_t)address < start + walkers->walker_memory_size;
}

int srt_walker_is_same(const srt_walker_t* walker, const srt_walker_t* other) {
    return walker == other ||
           (walker && other && walker->walker_hash == other->walker_hash &&
            walker->walker_size == other->walker_size &&
            memcmp(walker->walker_made, other->walker_made, walker->walker_size) == 0);
}

/* A walker of these bytes that runs @code, in memory of its own */
static srt_walker_t* write_walker(srt_walkers_t* walkers, const void* bytes, size_t size,
                                  uint64_t hash, const void* code, size_t code_size) {
    const size_t made_at = ALIGNED(sizeof(srt_walker_t));
    const size_t code_at = made_at + ALIGNED(size);
    const size_t taken = code_at + ALIGNED(code_size);
    srt_walker_t* walker;
    unsigned char* memory;
    size_t at;

    /* Checked first, so that walkers there is no room for do not add up past what a size holds */
    if (retro_atomic_load_acquire_size(&walkers->walker_memory_used) + taken >
        walkers->walker_memory_size) {
        return NULL;
    }
    at = retro_atomic_fetch_add_size(&walkers->walker_memory_used, taken);
    if (at + taken > walkers->walker_memory_size) {
        return NULL;
    }
    memory = walkers->walker_memory + at;
    memcpy(memory + made_at, bytes, size);
    memcpy(memory + code_at, code, code_size);
    walker = (srt_walker_t*)(void*)memory;
    walker->walker_hash = hash;
    walker->walker_size = size;
    walker->walker_made = memory + made_at;
    walker->walker_code = memory + code_at;
    return walker;
}

static srt_walker_t* copy_walker(srt_walkers_t* walkers, const void* bytes, size_t size,
                                 uint64_t hash) {
    srt_walker_t* walker = NULL;
    srt_step_t* steps;
    size_t count;

    if (!walkers->has_steps) {
        return write_walker(walkers, bytes, size, hash, bytes, size);
    }
    steps = (srt_step_t*)malloc(size * sizeof(*steps));
    count = steps ? srt_steps_decode((const uint8_t*)bytes, size, steps, size) : 0;
    if (count) {
        walker = write_walker(walkers, bytes, size, hash, steps, count * sizeof(*steps));
    }
    free(steps);
    return walker;
}

const srt_walker_t* srt_walkers_keep(srt_walkers_t* walkers, const void* bytes, size_t size) {
    const uint64_t hash = xxh3_64(bytes, size, 0);
    srt_walker_t* own = NULL;
    srt_walker_t looked_for;
    uint32_t i;

    looked_for.walker_hash = hash;
    looked_for.walker_size = size;
    looked_for.walker_made = (const uint8_t*)bytes;
    for (i = 0; i < WALKER_PROBES; i++) {
        retro_atomic_ptr_t* const slot = &walkers->walker_slots[(hash + i) % SRT_WALKERS_MAX];
        const srt_walker_t* kept = (const srt_walker_t*)retro_atomic_load_acquire_ptr(slot);

        if (!kept) {
            if (!own) {
                own = copy_walker(walkers, bytes, size, hash);
                if (!own) {
                    return NULL;
                }
            }
            if (retro_atomic_cas_ptr(slot, NULL, own)) {
                return own;
            }
            /* Another thread's came first: perhaps the same */
            kept = (const srt_walker_t*)retro_atomic_load_acquire_ptr(slot);
        }
        if (srt_walker_is_same(kept, &looked_for)) {
            return kept;
        }
    }
    /* Too many alike: a copy nobody else finds */
    return own ? own : copy_walker(walkers, bytes, size, hash);
}

/* How often the instruction at @code faulted, with this time; 0: it is not counted */
static int count_fault(srt_walkers_t* walkers, uint8_t* code) {
    const size_t first = ((uintptr_t)code * 2654435761u) >> 8;
    size_t i;

    for (i = 0; i < SRT_FAULTS_MAX; i++) {
        srt_faults_t* const faults = &walkers->walker_faults[(first + i) % SRT_FAULTS_MAX];
        void* const counted = retro_atomic_load_acquire_ptr(&faults->fault_code);

        if (counted == code ||
            (!counted && (retro_atomic_cas_ptr(&faults->fault_code, NULL, code) ||
                          retro_atomic_load_acquire_ptr(&faults->fault_code) == code))) {
            return retro_atomic_fetch_add_int(&faults->fault_count, 1) + 1;
        }
    }
    return 0;
}

enum srt_fault_action srt_walkers_fault(srt_walkers_t* walkers, uint8_t* code, srt_fault_t* fault) {
    x64_insn_t inst;
    x64_operand_t operands[X64_MAX_OPERANDS];
    int count;

    memset(fault, 0, sizeof(*fault));
    if (!srt_walkers_contain(walkers, code)) {
        return SRT_FAULT_REFUSED;
    }
    count = count_fault(walkers, code);
    fault->is_first = count == 1;
    if (count == 0 || count > SRT_FAULTS_SKIPPED) {
        return srt_walker_read_zero(code) ? SRT_FAULT_CHANGED : SRT_FAULT_REFUSED;
    }
    fault->length = x64_decode(code, 15, &inst);
    if (fault->length) {
        x64_operands(&inst, operands);
        if ((inst.mnemonic == X64_MN_MOV || inst.mnemonic == X64_MN_VMOVUPS) &&
            operands[0].type == X64_OPERAND_REGISTER && operands[1].type == X64_OPERAND_MEMORY) {
            switch (operands[0].reg) {
            case X64_REG_RDI:
                fault->target = SRT_FAULT_RDI;
                return SRT_FAULT_SKIP;
            case X64_REG_R10:
            case X64_REG_R10D:
                fault->target = SRT_FAULT_R10;
                return SRT_FAULT_SKIP;
            case X64_REG_XMM0:
                fault->target = SRT_FAULT_XMM0;
                return SRT_FAULT_SKIP;
            default:
                break;
            }
        }
    }
    /* Another thread, one fault behind, may have changed it by now */
    return srt_walker_read_zero(code) ? SRT_FAULT_CHANGED : SRT_FAULT_REFUSED;
}

int srt_walker_read_zero(uint8_t* code) {
    /* What tables are read into (srt_program.c): xor rdi, rdi; vxorps xmm0, xmm0, xmm0;
     * xor r10d, r10d. Nothing walkers have besides begins like one. */
    static const uint8_t clear_table[4] = {0x48, 0x31, 0xFF, 0x90};
    static const uint8_t clear_copy[4] = {0xC5, 0xF8, 0x57, 0xC0};
    static const uint8_t clear_value[4] = {0x45, 0x31, 0xD2, 0x90};
    const uint8_t* clear;
    x64_insn_t inst;
    x64_operand_t operands[X64_MAX_OPERANDS];
    uint8_t bytes[8];
    unsigned length;

    if (memcmp(code, clear_table, 3) == 0 || memcmp(code, clear_copy, 4) == 0 ||
        memcmp(code, clear_value, 3) == 0) {
        return 1; /* another thread faulted here too */
    }
    length = x64_decode(code, 15, &inst);
    if (length < 3 || length > sizeof(bytes)) {
        return 0;
    }
    x64_operands(&inst, operands);
    if ((inst.mnemonic != X64_MN_MOV && inst.mnemonic != X64_MN_VMOVUPS) ||
        operands[0].type != X64_OPERAND_REGISTER || operands[1].type != X64_OPERAND_MEMORY) {
        return 0;
    }
    switch (operands[0].reg) {
    case X64_REG_RDI:
        clear = clear_table;
        break;
    case X64_REG_XMM0:
        clear = clear_copy;
        break;
    case X64_REG_R10:
    case X64_REG_R10D:
        clear = clear_value;
        break;
    default:
        return 0;
    }
    /* All of it in one store: another thread may be running it */
    memcpy(bytes, code, sizeof(bytes));
    memset(bytes, 0x90, length);
    memcpy(bytes, clear, length < 4 ? length : 4);
    memcpy(code, bytes, sizeof(bytes));
    return 1;
}

/* --- Without x86-64 --- */

/* A read of a table goes wrong where the game's pointer to it is bad: at one instruction of each
 * of these, which has the result's register for its address too */
#if defined(__aarch64__) && defined(__linux__)
uint32_t srt_table_load_32(uint64_t address);
uint64_t srt_table_load_64(uint64_t address);
__asm__("    .text\n"
        "    .p2align 2\n"
        "    .hidden srt_table_load_32\n"
        "    .globl srt_table_load_32\n"
        "    .type srt_table_load_32, %function\n"
        "srt_table_load_32:\n"
        "    ldr w0, [x0]\n"
        "    ret\n"
        "    .size srt_table_load_32, .-srt_table_load_32\n"
        "    .hidden srt_table_load_64\n"
        "    .globl srt_table_load_64\n"
        "    .type srt_table_load_64, %function\n"
        "srt_table_load_64:\n"
        "    ldr x0, [x0]\n"
        "    ret\n"
        "    .size srt_table_load_64, .-srt_table_load_64\n");

int srt_is_table_load(uint64_t address) {
    return address == (uint64_t)(uintptr_t)&srt_table_load_32 ||
           address == (uint64_t)(uintptr_t)&srt_table_load_64;
}
#else
static uint32_t srt_table_load_32(uint64_t address) {
    uint32_t number;

    memcpy(&number, (const void*)(uintptr_t)address, sizeof(number));
    return number;
}

static uint64_t srt_table_load_64(uint64_t address) {
    uint64_t number;

    memcpy(&number, (const void*)(uintptr_t)address, sizeof(number));
    return number;
}

int srt_is_table_load(uint64_t address) {
    (void)address;
    return 0;
}
#endif

enum step_op {
    STEP_END,
    STEP_LOAD_TABLE,    /* to = table[offset], the table's address in register rdi */
    STEP_LOAD_TABLE_AT, /* the same, and the register from added */
    STEP_COPY_TABLE,    /* 16 bytes of it for STEP_STORE_COPY */
    STEP_STORE_COPY,
    STEP_LOAD_FLAT,
    STEP_STORE_FLAT, /* flat[offset] = from */
    STEP_MOVE,       /* to = from, or the number: from is REGISTER_NUMBER */
    STEP_ADD,
    STEP_SUB,
    STEP_AND,
    STEP_OR,
    STEP_XOR,
    STEP_MUL,
    STEP_MUL_STACK, /* by what was pushed last */
    STEP_SHL,
    STEP_SHR,
    STEP_NEG,
    STEP_NOT,
    STEP_DEC,
    STEP_COMPARE,
    STEP_MOVE_ABOVE,
    STEP_MOVE_BELOW,
    STEP_PUSH,
    STEP_POP
};

#define REGISTER_RDX 2u
#define REGISTER_RSP 4u
#define REGISTER_RSI 6u
#define REGISTER_RDI 7u
#define REGISTER_NUMBER 16u /* the step's number */
#define REGISTER_NONE 0xFFu
#define STACK_WORDS 448u /* as deep as a walker's tables and offsets may go */

static uint8_t register_of(unsigned name) {
    const unsigned whole = name == X64_REG_NONE ? 0 : x64_register_largest(name);

    return whole >= X64_REG_RAX && whole <= X64_REG_R15 ? (uint8_t)(whole - X64_REG_RAX)
                                                        : REGISTER_NONE;
}

static int is_wide_or_word(const x64_operand_t* operand) {
    return operand->size == 32 || operand->size == 64;
}

/* A move between registers and memory. 0 if walkers have none like it. */
static int decode_move(const x64_operand_t* to, const x64_operand_t* from, srt_step_t* step) {
    const x64_operand_t* const memory = to->type == X64_OPERAND_MEMORY ? to : from;
    uint8_t base;

    if (memory->type != X64_OPERAND_MEMORY) {
        step->step_op = STEP_MOVE;
        return 1; /* its operands are any instruction's */
    }
    base = register_of(memory->mem.base);
    step->offset = (int32_t)memory->mem.disp;
    if (memory->mem.disp != step->offset) {
        return 0;
    }
    if (to->type == X64_OPERAND_MEMORY) {
        step->step_op = STEP_STORE_FLAT;
        step->from = register_of(from->reg);
        return from->type == X64_OPERAND_REGISTER && base == REGISTER_RSI &&
               memory->mem.index == X64_REG_NONE && step->from != REGISTER_NONE;
    }
    step->to = register_of(to->reg);
    if (step->to == REGISTER_NONE) {
        return 0;
    }
    if (base == REGISTER_RSI && memory->mem.index == X64_REG_NONE) {
        step->step_op = STEP_LOAD_FLAT;
        return 1;
    }
    if (memory->mem.index == X64_REG_NONE) {
        step->step_op = STEP_LOAD_TABLE;
        return base == REGISTER_RDI;
    }
    step->step_op = STEP_LOAD_TABLE_AT;
    step->from = register_of(memory->mem.index);
    return base == REGISTER_RDI && memory->mem.scale == 1 && step->from != REGISTER_NONE;
}

static int decode_copy(const x64_operand_t* to, const x64_operand_t* from, srt_step_t* step) {
    const int is_load = from->type == X64_OPERAND_MEMORY;
    const x64_operand_t* const memory = is_load ? from : to;
    const x64_operand_t* const vector = is_load ? to : from;

    step->step_op = is_load ? STEP_COPY_TABLE : STEP_STORE_COPY;
    step->offset = (int32_t)memory->mem.disp;
    return memory->type == X64_OPERAND_MEMORY && vector->type == X64_OPERAND_REGISTER &&
           vector->reg == X64_REG_XMM0 && memory->mem.index == X64_REG_NONE &&
           memory->mem.disp == step->offset &&
           register_of(memory->mem.base) == (is_load ? REGISTER_RDI : REGISTER_RSI);
}

static uint8_t arithmetic_step(unsigned mnemonic) {
    switch (mnemonic) {
    case X64_MN_ADD:
        return STEP_ADD;
    case X64_MN_SUB:
        return STEP_SUB;
    case X64_MN_AND:
        return STEP_AND;
    case X64_MN_OR:
        return STEP_OR;
    case X64_MN_XOR:
        return STEP_XOR;
    case X64_MN_IMUL:
        return STEP_MUL;
    case X64_MN_SHL:
        return STEP_SHL;
    case X64_MN_SHR:
        return STEP_SHR;
    case X64_MN_NEG:
        return STEP_NEG;
    case X64_MN_NOT:
        return STEP_NOT;
    case X64_MN_DEC:
        return STEP_DEC;
    case X64_MN_CMP:
        return STEP_COMPARE;
    case X64_MN_CMOVNBE:
        return STEP_MOVE_ABOVE;
    case X64_MN_CMOVB:
        return STEP_MOVE_BELOW;
    case X64_MN_PUSH:
        return STEP_PUSH;
    case X64_MN_POP:
        return STEP_POP;
    default:
        return STEP_END;
    }
}

static int decode_step(const x64_insn_t* inst, const x64_operand_t* operands, srt_step_t* step) {
    const x64_operand_t* const from = &operands[1];

    memset(step, 0, sizeof(*step));
    if (inst->mnemonic == X64_MN_RET) {
        step->step_op = STEP_END;
        return 1;
    }
    if (inst->mnemonic == X64_MN_VMOVUPS) {
        return inst->operand_count_visible == 2 && decode_copy(&operands[0], from, step);
    }
    if (!is_wide_or_word(&operands[0])) {
        return 0;
    }
    step->is_wide = operands[0].size == 64;
    if (inst->mnemonic == X64_MN_MOV) {
        if (!decode_move(&operands[0], from, step)) {
            return 0;
        }
        if (step->step_op != STEP_MOVE) {
            return 1;
        }
    } else {
        step->step_op = arithmetic_step(inst->mnemonic);
        if (step->step_op == STEP_END) {
            return 0;
        }
    }
    step->to = register_of(operands[0].reg);
    if (operands[0].type != X64_OPERAND_REGISTER || step->to == REGISTER_NONE) {
        return 0;
    }
    if (inst->operand_count_visible == 1) {
        return step->step_op >= STEP_NEG && step->step_op != STEP_COMPARE &&
               step->step_op != STEP_MOVE_ABOVE && step->step_op != STEP_MOVE_BELOW;
    }
    if (inst->operand_count_visible != 2) {
        return 0;
    }
    if (from->type == X64_OPERAND_IMMEDIATE) {
        step->from = REGISTER_NUMBER;
        step->number = step->is_wide ? from->imm.value : (uint32_t)from->imm.value;
        return 1;
    }
    if (from->type == X64_OPERAND_MEMORY && step->step_op == STEP_MUL &&
        register_of(from->mem.base) == REGISTER_RSP && from->mem.index == X64_REG_NONE &&
        from->mem.disp == 0) {
        step->step_op = STEP_MUL_STACK;
        return 1;
    }
    step->from = register_of(from->reg);
    return from->type == X64_OPERAND_REGISTER && step->from != REGISTER_NONE;
}

size_t srt_steps_decode(const uint8_t* code, size_t size, srt_step_t* steps, size_t max_steps) {
    size_t at = 0;
    size_t count = 0;
    size_t depth = 0;

    while (at < size && count < max_steps) {
        x64_insn_t inst;
        x64_operand_t operands[X64_MAX_OPERANDS];
        const unsigned length = x64_decode(code + at, size - at, &inst);

        if (!length) {
            return 0;
        }
        x64_operands(&inst, operands);
        if (!decode_step(&inst, operands, &steps[count])) {
            return 0;
        }
        if (steps[count].step_op == STEP_PUSH && ++depth > STACK_WORDS) {
            return 0;
        }
        if ((steps[count].step_op == STEP_POP && depth-- == 0) ||
            (steps[count].step_op == STEP_MUL_STACK && depth == 0)) {
            return 0;
        }
        if (steps[count++].step_op == STEP_END) {
            return count;
        }
        at += length;
    }
    return 0;
}

void srt_steps_run(const srt_step_t* steps, const uint32_t* user_data, uint32_t* flat,
                   const uint32_t* zeroes) {
    uint64_t registers[REGISTER_NUMBER + 1];
    uint64_t stack[STACK_WORDS];
    uint64_t copied[2];
    uint64_t left = 0;
    uint64_t right = 0;
    uint64_t* top = stack;
    unsigned char* const flat_bytes = (unsigned char*)flat;
    const srt_step_t* step;

    memset(registers, 0, sizeof(registers));
    copied[0] = copied[1] = 0;
    registers[REGISTER_RDI] = (uint64_t)(uintptr_t)user_data;
    registers[REGISTER_RDX] = (uint64_t)(uintptr_t)zeroes;
    for (step = steps;; step++) {
        const uint64_t mask = step->is_wide ? ~(uint64_t)0 : 0xFFFFFFFFu;
        const uint64_t table = registers[REGISTER_RDI] + (uint64_t)(int64_t)step->offset;
        uint64_t to;
        uint64_t from;

        registers[REGISTER_NUMBER] = step->number;
        to = registers[step->to] & mask;
        from = registers[step->from] & mask;
        switch (step->step_op) {
        case STEP_LOAD_TABLE:
            to = step->is_wide ? srt_table_load_64(table) : srt_table_load_32(table);
            break;
        case STEP_LOAD_TABLE_AT:
            to = table + registers[step->from];
            to = step->is_wide ? srt_table_load_64(to) : srt_table_load_32(to);
            break;
        case STEP_COPY_TABLE:
            copied[0] = srt_table_load_64(table);
            copied[1] = srt_table_load_64(table + 8);
            continue;
        case STEP_STORE_COPY:
            memcpy(flat_bytes + step->offset, copied, sizeof(copied));
            continue;
        case STEP_LOAD_FLAT:
            to = 0;
            memcpy(&to, flat_bytes + step->offset, step->is_wide ? 8 : 4);
            break;
        case STEP_STORE_FLAT:
            memcpy(flat_bytes + step->offset, &from, step->is_wide ? 8 : 4);
            continue;
        case STEP_MOVE:
            to = from;
            break;
        case STEP_ADD:
            to += from;
            break;
        case STEP_SUB:
            to -= from;
            break;
        case STEP_AND:
            to &= from;
            break;
        case STEP_OR:
            to |= from;
            break;
        case STEP_XOR:
            to ^= from;
            break;
        case STEP_MUL:
            to *= from;
            break;
        case STEP_MUL_STACK:
            to *= top[-1];
            break;
        case STEP_SHL:
            to <<= from & (step->is_wide ? 63 : 31);
            break;
        case STEP_SHR:
            to >>= from & (step->is_wide ? 63 : 31);
            break;
        case STEP_NEG:
            to = (uint64_t)0 - to;
            break;
        case STEP_NOT:
            to = ~to;
            break;
        case STEP_DEC:
            to--;
            break;
        case STEP_COMPARE:
            left = to;
            right = from;
            continue;
        case STEP_MOVE_ABOVE:
            to = left > right ? from : to;
            break;
        case STEP_MOVE_BELOW:
            to = left < right ? from : to;
            break;
        case STEP_PUSH:
            *top++ = registers[step->to];
            continue;
        case STEP_POP:
            to = *--top;
            break;
        default:
            return;
        }
        /* The upper half of a register is cleared where only the lower is written */
        registers[step->to] = to & mask;
    }
}
