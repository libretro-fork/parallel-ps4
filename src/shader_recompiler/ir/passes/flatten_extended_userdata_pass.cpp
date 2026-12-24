// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <array>
#include <cstring>
#include <encodings/xxh3.h>
#include <memmap.h>
#include "common/arch.h"
#include "common/io_file.h"
#include "common/logging/log.h"
#include "common/path_util.h"
#include "common/run_once.h"
#include "common/signal_context.h"
#include "common/string_util.h"
#include "common/x64_decode.h"
#include "common/x64_emit.h"
#include "core/emulator_settings.h"
#include "core/signals.h"
#include "shader_recompiler/info.h"
#include "shader_recompiler/ir/passes/ir_passes.h"
#include "shader_recompiler/ir/passes/srt.h"
#include "shader_recompiler/ir/passes/srt_program.h"
#include "shader_recompiler/ir/program.h"

// The libretro core on aarch64 emits the same x86-64 walkers, which srt_walker_interpreter.cpp
// runs there (RunSrtWalker)
#if defined(ARCH_X86_64) || (defined(__aarch64__) && defined(__linux__))

// The walkers' code, x86-64 on every host (an aarch64 one interprets it): 32 MB, made
// executable once, at the first walker
static x64_code_t g_srt_code{};
static run_once_t g_srt_code_once = RUN_ONCE_INIT;
static const u8* g_srt_codegen_start = nullptr;

static x64_code_t* SrtCode() {
    run_once(
        &g_srt_code_once,
        [](void*) {
            constexpr size_t size = 32_MB;
            void* mem = mmap(nullptr, size, PROT_READ | PROT_WRITE | PROT_EXEC,
                             MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            ASSERT_MSG(mem != MAP_FAILED, "No executable memory for the SRT walkers");
            x64_init(&g_srt_code, mem, size);
        },
        nullptr);
    return &g_srt_code;
}

namespace Shader {

// What a walker reads a null table's values from (GuardNullTable): never written
alignas(64) static u32 g_srt_zeroes[SrtZeroBytes / sizeof(u32)];

const u32* SrtZeroes() {
    return g_srt_zeroes;
}

// The walkers kept, by their code. The permutations of a program have the same walker, and
// each kept a copy of its own: with the hundreds of permutations a material shader gets, the
// 32 MB of code could run out in a long session, and the game stopped ("code is too big";
// doax3-scarlet-pc, from The Order). A walker is straight-line code with nothing in it that
// depends on where it is, so one copy serves them all. A fixed table: nothing is allocated.
struct KeptWalker {
    u64 hash;
    const u8* code;
    u64 size;
};
static std::array<KeptWalker, 16384> g_srt_walkers{};

static u64 WalkerHash(const u8* code, size_t size) {
    return xxh3_64(code, size, 0) | 1; // 0 is an empty slot
}

/// The kept walker with this code, or null after keeping this one (when there is room).
static const u8* FindOrKeepWalker(const u8* code, size_t size) {
    const u64 hash = WalkerHash(code, size);
    for (u64 probe = 0; probe < 32; ++probe) {
        KeptWalker& kept = g_srt_walkers[(hash + probe) % g_srt_walkers.size()];
        if (kept.hash == 0) {
            kept = {hash, code, size};
            return nullptr;
        }
        // One the fault handler has patched no longer has its code: not reused
        if (kept.hash == hash && kept.size == size && kept.code != code &&
            std::memcmp(kept.code, code, size) == 0) {
            return kept.code;
        }
    }
    return nullptr;
}

PFN_SrtWalker RegisterWalkerCode(const u8* ptr, size_t size) {
    x64_code_t* c = SrtCode();
    const size_t start = c->size;
    const auto func_addr = (PFN_SrtWalker)x64_curr(c);
    x64_db(c, ptr, size);
    ASSERT_MSG(!c->error, "SRT walker code is too big");
    if (const u8* kept = FindOrKeepWalker(reinterpret_cast<const u8*>(func_addr), size)) {
        c->size = start;
        return reinterpret_cast<PFN_SrtWalker>(const_cast<u8*>(kept));
    }
    return func_addr;
}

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

static bool SrtWalkerSignalHandler(void* context, void* fault_address) {
    // Only handle if the fault address is within the SRT code range
    const u8* code_start = g_srt_codegen_start;
    const u8* code_end = g_srt_code.p + g_srt_code.size;
    const void* code = Common::GetRip(context);
    if (code < code_start || code >= code_end) {
        return false; // Not in SRT code range
    }

    // Patch instruction to zero register
    x64_insn_t instruction;
    x64_operand_t operands[X64_MAX_OPERANDS];
    const size_t len = x64_decode(static_cast<const u8*>(code), 15, &instruction);
    if (len) {
        x64_operands(&instruction, operands);
    }

    ASSERT(len != 0 &&
           (instruction.mnemonic == X64_MN_MOV || instruction.mnemonic == X64_MN_VMOVUPS) &&
           operands[0].type == X64_OPERAND_REGISTER && operands[1].type == X64_OPERAND_MEMORY);

    size_t patch_size = 3;
    u8* code_patch = const_cast<u8*>(reinterpret_cast<const u8*>(code));

    // What a walker reads tables into (srt_program.c, and r10d alone in walkers kept from
    // before it)
    switch (operands[0].reg) {
    case X64_REG_RDI:
        // mov rdi, [rdi + (off_dw << 2)] -> xor rdi, rdi
        code_patch[0] = 0x48;
        code_patch[1] = 0x31;
        code_patch[2] = 0xFF;
        break;
    case X64_REG_XMM0:
        // vmovups xmm0, [rdi + (off_dw << 2)] -> vxorps xmm0, xmm0, xmm0
        code_patch[0] = 0xC5;
        code_patch[1] = 0xF8;
        code_patch[2] = 0x57;
        code_patch[3] = 0xC0;
        patch_size = 4;
        break;
    case X64_REG_R10:
    case X64_REG_R10D:
        // mov r10d, [rdi + (off_dw << 2)] -> xor r10d, r10d
        code_patch[0] = 0x45;
        code_patch[1] = 0x31;
        code_patch[2] = 0xD2;
        break;
    default:
        UNREACHABLE_MSG("Unsupported register for SRT walker patch");
        return false;
    }

    // Fill nops
    memset(code_patch + patch_size, 0x90, len - patch_size);

    LOG_WARNING(Render_Recompiler, "Patched SRT walker at 0x%llx, fault address 0x%llx",
                static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(code)),
                static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(fault_address)));

    return true;
}

} // namespace

namespace Shader::Optimization {

namespace {

static void GenerateSrtProgram(Info& info, srt_program_t& srt) {
    x64_code_t* c = SrtCode();

    // Register the signal handler for SRT walker, if not already registered
#ifdef ARCH_X86_64
    if (g_srt_codegen_start == nullptr) {
#else
    // The interpreter reads a bad guest pointer as 0 itself; the x86-64 code is not run
    if (false) {
#endif
        g_srt_codegen_start = x64_curr(c);
        Core::SignalDispatch* signals = Core::Signals::Instance();
        // Call after the memory invalidation handler
        constexpr u32 priority = 1;
        signals->RegisterAccessViolationHandler(SrtWalkerSignalHandler, priority);
    }

    ASSERT(info.srt_info.flattened_bufsize_dw == NUM_USER_DATA_REGS);
    const size_t walker_start = c->size;
    const u8* const code = x64_curr(c);
    const u32 end = srt_program_compile(&srt, c, NUM_USER_DATA_REGS, SrtZeroBytes);
    ASSERT_MSG(!c->error, "SRT walker code is too big");
    if (end == NUM_USER_DATA_REGS) {
        return;
    }
    const size_t size = c->size - walker_start;

    info.srt_info.walker_func = reinterpret_cast<PFN_SrtWalker>(const_cast<u8*>(code));
    info.srt_info.walker_func_size = size;
    info.srt_info.flattened_bufsize_dw = end;
    // The walker as made, for the pipeline cache: the fault handler rewrites the code it runs
    // where a pointer was bad at that moment, and that rewrite must not be kept for later starts
    info.srt_walker_code.assign(code, code + size);
    // Another permutation's identical walker is used, and this copy is dropped
    if (const u8* kept = FindOrKeepWalker(code, size)) {
        c->size = walker_start;
        info.srt_info.walker_func = reinterpret_cast<PFN_SrtWalker>(const_cast<u8*>(kept));
    }

    if (emu_settings_get_dump_shaders()) {
        DumpSrtProgram(info, reinterpret_cast<const u8*>(info.srt_info.walker_func), size);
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
