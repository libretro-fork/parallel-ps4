// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <vector>
#include <memmap.h>
#include "common/arch.h"
#include "common/io_file.h"
#include "common/logging/log.h"
#include "common/path_util.h"
#include "common/run_once.h"
#include "common/signal_context.h"
#include "common/string_util.h"
#include "common/x64_decode.h"
#include "core/emulator_settings.h"
#include "core/signals.h"
#include "shader_recompiler/info.h"
#include "shader_recompiler/ir/passes/ir_passes.h"
#include "shader_recompiler/ir/passes/srt.h"
#include "shader_recompiler/ir/passes/srt_program.h"
#include "shader_recompiler/ir/passes/srt_walkers.h"
#include "shader_recompiler/ir/program.h"

#if defined(__aarch64__) && defined(__linux__)
#include <ucontext.h>
#endif

// A walker is made as x86-64 code on every host, for a cache's to be good on any; an aarch64 one
// keeps the steps it is decoded into (srt_walkers.h), and runs those
#if defined(ARCH_X86_64) || (defined(__aarch64__) && defined(__linux__))

static bool SrtWalkerSignalHandler(void* context, void* fault_address);

static srt_walkers_t g_srt_walkers;
static run_once_t g_srt_walkers_once = RUN_ONCE_INIT;

/// The memory for walkers is made at the first one, and with it the handler for the faults they
/// run into: also when that first one is a pipeline cache's
static srt_walkers_t& SrtWalkers() {
    run_once(
        &g_srt_walkers_once,
        [](void*) {
            constexpr size_t size = 32_MB;
#ifdef ARCH_X86_64
            constexpr int protection = PROT_READ | PROT_WRITE | PROT_EXEC;
#else
            constexpr int protection = PROT_READ | PROT_WRITE;
#endif
            void* const memory =
                mmap(nullptr, size, protection, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            ASSERT_MSG(memory != MAP_FAILED, "No memory for the SRT walkers");
            srt_walkers_init(&g_srt_walkers, memory, size);
            // Called after the memory invalidation handler
            constexpr u32 priority = 1;
            Core::Signals::Instance()->RegisterAccessViolationHandler(SrtWalkerSignalHandler,
                                                                      priority);
        },
        nullptr);
    return g_srt_walkers;
}

namespace Shader {

// What a walker reads a null table's values from: never written
alignas(64) static u32 g_srt_zeroes[SrtZeroBytes / sizeof(u32)];

const u32* SrtZeroes() {
    return g_srt_zeroes;
}

PFN_SrtWalker RegisterWalkerCode(const u8* ptr, size_t size) {
#ifdef ARCH_X86_64
    const void* const walker = srt_walkers_keep(&SrtWalkers(), ptr, size);
#else
    std::vector<srt_step_t> steps(size);
    const size_t count = srt_steps_decode(ptr, size, steps.data(), steps.size());
    ASSERT_MSG(count != 0, "SRT walker code could not be decoded");
    const void* const walker =
        srt_walkers_keep(&SrtWalkers(), steps.data(), count * sizeof(srt_step_t));
#endif
    ASSERT_MSG(walker, "No room for more SRT walkers");
    return reinterpret_cast<PFN_SrtWalker>(const_cast<void*>(walker));
}

#ifndef ARCH_X86_64
void RunSrtWalker(PFN_SrtWalker walker, const u32* user_data, u32* flat_dst, const u32* zeroes) {
    srt_steps_run(reinterpret_cast<const srt_step_t*>(walker), user_data, flat_dst, zeroes);
}
#endif

} // namespace Shader

namespace {

static void DumpSrtProgram(const Shader::Info& info, const u8* code, size_t codesize) {
    using namespace Common::FS;

    const std::filesystem::path dump_dir = GetUserPath(PathType::ShaderDir) / "dumps";
    if (!Common::FS::Exists(dump_dir)) {
        Common::FS::CreateDirectories(dump_dir);
    }
    const std::string filename = Common::StringFromFormat(
        "%s_0x%016" PRIx64 ".srtprogram.txt", Shader::NameOf(info.hw_stage), info.pgm_hash);
    const Common::FS::IOFile file = IOFile{dump_dir / filename, FileAccessMode::Create};

    const u8* const end = code + codesize;
    for (const u8* ip = code; ip < end;) {
        x64_insn_t instruction;
        x64_operand_t operands[X64_MAX_OPERANDS];
        char text[256];
        const unsigned length = x64_decode(ip, static_cast<size_t>(end - ip), &instruction);
        if (!length) {
            break;
        }
        x64_operands(&instruction, operands);
        // The text and its line end, cut short as the buffer is
        size_t n =
            x64_format(&instruction, operands, reinterpret_cast<u64>(ip), text, sizeof(text) - 1);
        n = n < sizeof(text) - 2 ? n : sizeof(text) - 2;
        text[n++] = '\n';
        file.WriteString(std::span<const char>{text, n});
        ip += length;
    }
}

} // namespace

static bool SrtWalkerSignalHandler(void* context, void* fault_address) {
#ifdef ARCH_X86_64
    u8* const code = static_cast<u8*>(Common::GetRip(context));
    if (!srt_walkers_contain(&g_srt_walkers, code)) {
        return false;
    }
    ASSERT_MSG(srt_walker_read_zero(code), "An SRT walker faulted other than at a table");
    LOG_WARNING(Render_Recompiler, "Patched SRT walker at 0x%llx, fault address 0x%llx",
                static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(code)),
                static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(fault_address)));
#else
    auto& machine = static_cast<ucontext_t*>(context)->uc_mcontext;
    if (!srt_is_table_load(machine.pc)) {
        return false;
    }
    machine.regs[0] = 0;
    machine.pc = machine.regs[30];
#endif
    return true;
}

namespace Shader::Optimization {

namespace {

static void GenerateSrtProgram(Info& info, srt_program_t& srt) {
    ASSERT(info.srt_info.flattened_bufsize_dw == NUM_USER_DATA_REGS);
    size_t size;
    u32 end;
    const u8* const code = srt_program_walker(&srt, NUM_USER_DATA_REGS, SrtZeroBytes, &size, &end);
    ASSERT_MSG(code, "Out of memory for a shader's walker");
    if (size == 0) {
        return;
    }
    info.srt_info.walker_func = RegisterWalkerCode(code, size);
    info.srt_info.walker_func_size = size;
    info.srt_info.flattened_bufsize_dw = end;
    // The walker as made, for the pipeline cache: the fault handler rewrites the code that is run
    // where a pointer was bad at that moment, and that rewrite must not be kept for later starts
    info.srt_walker_code.assign(code, code + size);

    if (emu_settings_get_dump_shaders()) {
        DumpSrtProgram(info, code, size);
    }
}

} // Anonymous namespace

void FlattenExtendedUserdataPass(IR::Program& program, srt_program_t& srt) {
    if (program.blocks.empty()) {
        return;
    }
    ASSERT_MSG(srt_program_begin(&srt), "Out of memory for a shader's tables");
    ir_scratch_list_t reads{};
    const char* const wrong =
        ir_find_table_reads(IR::CBlocks(program.post_order_blocks),
                            static_cast<u32>(program.post_order_blocks.size()), &srt, &reads);
    ASSERT_MSG(!wrong, "%s (shader 0x%" PRIx64 ")", wrong, program.info.pgm_hash);
    GenerateSrtProgram(program.info, srt);
    ir_place_table_reads(program.blocks.front()->pool, &srt, &reads);
    program.info.RefreshFlatBuf();
}

} // namespace Shader::Optimization

#else

namespace Shader {

PFN_SrtWalker RegisterWalkerCode(const u8* ptr, size_t size) {
    UNREACHABLE_MSG("RegisterWalkerCode unimplemented for target architecture.");
}

namespace Optimization {

void FlattenExtendedUserdataPass(IR::Program& program, srt_program_t& srt) {
    UNREACHABLE_MSG("FlattenExtendedUserdataPass unimplemented for target architecture.");
}

} // namespace Optimization

} // namespace Shader

#endif
