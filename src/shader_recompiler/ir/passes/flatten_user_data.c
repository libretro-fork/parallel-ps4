/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "shader_recompiler/ir/passes/flatten_user_data.h"

#include <string.h>

#include <memmap.h>
#include <streams/file_stream.h>

#include "common/c_bridge.h"
#include "common/run_once.h"
#include "common/x64_decode.h"
#include "shader_recompiler/ir/passes/user_data.h"

#define SHARED_BYTES ((size_t)32 << 20)
/* How far behind a null table a walker finds its values without a fault: a level of tables whose
 * values are all at fixed offsets within these reads them there */
#define ZERO_BYTES ((uint32_t)64 << 10)

/* A walker is made as x86-64 code on every host, for a cache's to be good on any */
#if defined(__x86_64__) || defined(_M_X64)
#define HAS_STEPS 0
#define MEMORY_ACCESS (PROT_READ | PROT_WRITE | PROT_EXEC)
#else
#define HAS_STEPS 1
#define MEMORY_ACCESS (PROT_READ | PROT_WRITE)
#endif

static srt_walkers_t shared_walkers;
static run_once_t shared_once = RUN_ONCE_INIT;
static void (*shared_on_made)(void);
static uint32_t zero_words[ZERO_BYTES / sizeof(uint32_t)]; /* never written */

void srt_shared_walkers_setup(void (*on_made)(void)) {
    shared_on_made = on_made;
}

static void make_shared(void* arg) {
    void* const memory =
        mmap(NULL, SHARED_BYTES, MEMORY_ACCESS, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);

    (void)arg;
    C_ASSERT_MSG(memory != MAP_FAILED, "make_shared", "No memory for the SRT walkers");
    srt_walkers_init(&shared_walkers, memory, SHARED_BYTES, HAS_STEPS);
    if (shared_on_made) {
        shared_on_made();
    }
}

const srt_walker_t* srt_shared_walker(const void* bytes, size_t size) {
    run_once(&shared_once, make_shared, NULL);
    return srt_walkers_keep(&shared_walkers, bytes, size);
}

enum srt_fault_action srt_shared_walkers_fault(void* code, srt_fault_t* fault) {
#if HAS_STEPS
    memset(fault, 0, sizeof(*fault));
    return srt_is_table_load((uint64_t)(uintptr_t)code) ? SRT_FAULT_SKIP : SRT_FAULT_REFUSED;
#else
    return srt_walkers_fault(&shared_walkers, (uint8_t*)code, fault);
#endif
}

void srt_walker_run(const srt_walker_t* walker, const uint32_t* user_data, uint32_t* flat) {
#if HAS_STEPS
    srt_steps_run((const srt_step_t*)walker->walker_code, user_data, flat, zero_words);
#else
    typedef void(__attribute__((sysv_abi)) * walker_fn)(const uint32_t*, uint32_t*,
                                                        const uint32_t*);
    walker_fn run;

    /* (C89 has no way from a pointer to a function) */
    memcpy(&run, &walker->walker_code, sizeof(run));
    run(user_data, flat, zero_words);
#endif
}

const char* ir_flatten_user_data(ir_block_t* const* blocks, uint32_t count, srt_program_t* srt,
                                 uint32_t user_data_words, const srt_walker_t** walker,
                                 uint32_t* flat_words) {
    ir_scratch_list_t reads;
    const uint8_t* code;
    const char* wrong;
    size_t size;
    uint32_t end;

    *walker = NULL;
    *flat_words = user_data_words;
    if (!count) {
        return NULL;
    }
    if (!srt_program_begin(srt)) {
        return "Out of memory for a shader's tables";
    }
    memset(&reads, 0, sizeof(reads));
    wrong = ir_find_table_reads(blocks, count, srt, &reads);
    if (wrong) {
        return wrong;
    }
    code = srt_program_walker(srt, user_data_words, ZERO_BYTES, &size, &end);
    if (!code) {
        return "Out of memory for a shader's walker";
    }
    if (size) {
        *walker = srt_shared_walker(code, size);
        if (!*walker) {
            return "No room for more SRT walkers";
        }
        *flat_words = end;
    }
    ir_place_table_reads(blocks[0]->pool, srt, &reads);
    return NULL;
}

void srt_walker_dump(const srt_walker_t* walker, const char* path) {
    const uint8_t* const code = walker->walker_made;
    RFILE* const file =
        filestream_open(path, RETRO_VFS_FILE_ACCESS_WRITE, RETRO_VFS_FILE_ACCESS_HINT_NONE);
    size_t at = 0;

    while (file && at < walker->walker_size) {
        x64_insn_t inst;
        x64_operand_t operands[X64_MAX_OPERANDS];
        char text[256];
        const unsigned length = x64_decode(code + at, walker->walker_size - at, &inst);
        size_t written;

        if (!length) {
            break;
        }
        x64_operands(&inst, operands);
        /* The text and its line end, cut short as the buffer is */
        written = x64_format(&inst, operands, at, text, sizeof(text) - 1);
        written = written < sizeof(text) - 2 ? written : sizeof(text) - 2;
        text[written++] = '\n';
        filestream_write(file, text, (int64_t)written);
        at += length;
    }
    if (file) {
        filestream_close(file);
    }
}
