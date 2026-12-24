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
#include "common/small_vector.h"
#include "common/string_util.h"
#include "common/x64_decode.h"
#include "common/x64_emit.h"
#include "core/emulator_settings.h"
#include "core/signals.h"
#include "shader_recompiler/info.h"
#include "shader_recompiler/ir/ir_emitter.h"
#include "shader_recompiler/ir/opcodes.h"
#include "shader_recompiler/ir/passes/ir_passes.h"
#include "shader_recompiler/ir/passes/srt.h"
#include "shader_recompiler/ir/passes/srt_program.h"
#include "shader_recompiler/ir/program.h"
#include "shader_recompiler/ir/reg.h"
#include "shader_recompiler/ir/value.h"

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

static bool IsReadConstSource(const IR::Value base) {
    IR::Inst* inst = base.TryInst();
    if (!inst) {
        return false;
    }
    return inst->GetOpcode() == IR::Opcode::GetUserData ||
           inst->GetOpcode() == IR::Opcode::ReadConst ||
           inst->GetOpcode() == IR::Opcode::ReadConstBuffer;
}

// What the walker reads is described to it (srt_program.h) from the instructions that read it
class Flattener {
public:
    Flattener(srt_program_t& srt_, ir_inst_pool_t* pool)
        : srt{srt_}, numbered{ir_inst_pool_new_mark(pool)}, listed{ir_inst_pool_new_mark(pool)} {}

    /// The node of the ReadConst or ReadConstBuffer @inst, whose place in the flat buffer it is
    /// given later (SetFlatbufOffsets)
    void AddRead(IR::Inst* inst) {
        static_cast<void>(FromInst(inst));
        List(inst);
    }

    void SetFlatbufOffsets() {
        for (IR::Inst* const inst : reads) {
            const u16 offset = static_cast<u16>(srt_program_slot(&srt, inst->scc_index));
            if (inst->GetOpcode() == IR::Opcode::ReadConstBuffer) {
                Shader::IR::BufferInstInfo inst_info = inst->Flags<IR::BufferInstInfo>();
                inst_info.flatbuf_off_dw.Assign(offset);
                inst->SetFlags(inst_info);
            } else {
                inst->SetFlags(offset);
            }
        }
    }

private:
    void List(IR::Inst* inst) {
        if (inst->Mark(listed)) {
            reads.push_back(inst);
        }
    }

    srt_arg_t Add(srt_op_t op, std::initializer_list<srt_arg_t> args) {
        const srt_arg_t node =
            srt_program_add(&srt, op, args.begin(), static_cast<unsigned>(args.size()));
        ASSERT_MSG(!node.is_node || node.value != 0, "Out of memory for a shader's tables");
        return node;
    }

    srt_arg_t FromValue(const IR::Value& value) {
        if (IR::Inst* const inst = value.TryInst()) {
            return FromInst(inst);
        }
        return value.Type() == IR::Type::U32 ? srt_arg_t{value.U32(), 0} : Add(SRT_OPAQUE, {});
    }

    srt_arg_t FromInst(IR::Inst* inst) {
        if (inst->IsMarked(numbered) || inst->IsMarked(listed)) {
            return {inst->scc_index, 1};
        }
        const srt_arg_t node = Make(inst);
        if (node.is_node) {
            inst->Mark(numbered);
            inst->scc_index = node.value;
        }
        if (inst->GetOpcode() == IR::Opcode::ReadConstBuffer) {
            // Perhaps one of the shader's constants, that an offset is worked out from
            List(inst);
        }
        return node;
    }

    srt_arg_t FromArgs(srt_op_t op, const IR::Inst* inst) {
        const srt_arg_t a = FromValue(inst->Arg(0));
        switch (inst->NumArgs()) {
        case 1:
            return Add(op, {a});
        case 2:
            return Add(op, {a, FromValue(inst->Arg(1))});
        default:
            const srt_arg_t b = FromValue(inst->Arg(1));
            return Add(op, {a, b, FromValue(inst->Arg(2))});
        }
    }

    srt_arg_t Make(IR::Inst* inst) {
        switch (inst->GetOpcode()) {
        case IR::Opcode::GetUserData:
            return Add(SRT_USER_DATA, {{static_cast<u32>(inst->Arg(0).ScalarReg()), 0}});
        case IR::Opcode::ReadConst:
        case IR::Opcode::ReadConstBuffer:
            return MakeRead(inst);
        case IR::Opcode::IAdd32:
            return FromArgs(SRT_ADD, inst);
        case IR::Opcode::ISub32:
            return FromArgs(SRT_SUB, inst);
        case IR::Opcode::IMul32:
            return FromArgs(SRT_MUL, inst);
        case IR::Opcode::ShiftLeftLogical32:
            return FromArgs(SRT_SHL, inst);
        case IR::Opcode::ShiftRightLogical32:
            return FromArgs(SRT_SHR, inst);
        case IR::Opcode::BitwiseAnd32:
            return FromArgs(SRT_AND, inst);
        case IR::Opcode::BitwiseOr32:
            return FromArgs(SRT_OR, inst);
        case IR::Opcode::BitwiseXor32:
            return FromArgs(SRT_XOR, inst);
        case IR::Opcode::BitwiseNot32:
            return FromArgs(SRT_NOT, inst);
        case IR::Opcode::UMin32:
            return FromArgs(SRT_UMIN, inst);
        case IR::Opcode::UMax32:
            return FromArgs(SRT_UMAX, inst);
        case IR::Opcode::BitFieldUExtract:
            return FromArgs(SRT_UBFE, inst);
        default:
            return Add(SRT_OPAQUE, {});
        }
    }

    srt_arg_t MakeRead(IR::Inst* inst) {
        const IR::Inst* const base = inst->Arg(0).Inst();
        const IR::Inst* const low = base->Arg(0).TryInst();
        srt_arg_t pointer;
        if (low && low->GetOpcode() == IR::Opcode::ReadFirstLane) {
            pointer = Add(SRT_OPAQUE, {});
        } else {
            ASSERT_MSG(IsReadConstSource(base->Arg(0)),
                       "ReadConst base low not from constant memory");
            ASSERT_MSG(IsReadConstSource(base->Arg(1)),
                       "ReadConst base high not from constant memory");
            pointer = FromValue(base->Arg(0));
        }
        return Add(SRT_READ, {pointer, FromValue(inst->Arg(1))});
    }

    srt_program_t& srt;
    u32 numbered; // Marks: its scc_index is its node; and it is in the list of reads as well
    u32 listed;
    Common::SmallVector<IR::Inst*, 64> reads;
};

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

void SimplifyReadConstAddressAdd(IR::Inst& inst) {
    // This handles the following pattern by combining the addition with the offset
    // s_add_u32    s12, s2, <offset>
    // s_addc_u32   s13, s3, 0
    // s_load_dword s16, s[12:13], 0x0

    if (inst.GetOpcode() != IR::Opcode::ReadConst) {
        return;
    }
    IR::Inst* addr = inst.Arg(0).Inst();
    IR::Inst* hi = addr->Arg(1).TryInst();
    IR::Inst* lo = addr->Arg(0).TryInst();
    if (!hi || !lo) {
        return;
    }

    if (lo->GetOpcode() != IR::Opcode::IAdd32 || hi->GetOpcode() != IR::Opcode::IAdd32) {
        return;
    }

    IR::Value add_offset;
    IR::Value base;
    if (base = lo->Arg(0); IsReadConstSource(base)) {
        add_offset = lo->Arg(1);
    } else if (base = lo->Arg(1); IsReadConstSource(base)) {
        add_offset = lo->Arg(0);
    } else {
        return;
    }

    IR::Inst* sel = hi->Arg(1).TryInst();
    if (!sel || sel->GetOpcode() != IR::Opcode::SelectU32) {
        return;
    }

    IR::Value sel_true = sel->Arg(1);
    IR::Value sel_false = sel->Arg(2);
    if (!sel_true.IsImmediate() || !sel_false.IsImmediate() || sel_true.U32() != 1 ||
        sel_false.U32() != 0) {
        return;
    }

    addr->SetArg(0, base);
    addr->SetArg(1, hi->Arg(0));
    for (auto [user, operand] : addr->Uses()) {
        ASSERT(user->GetOpcode() == IR::Opcode::ReadConst && operand == 0);
        IR::IREmitter ir{*user->GetParent(), IR::Block::InstructionList::s_iterator_to(*user)};
        IR::U32 offset = IR::U32{user->Arg(1)};
        IR::U32 dw_add_offset =
            add_offset.IsImmediate()
                ? ir.Imm32(add_offset.U32() >> 2u)
                : IR::U32{ir.ShiftRightLogical(IR::U32{add_offset}, ir.Imm32(2u))};
        if (offset.IsImmediate() && dw_add_offset.IsImmediate()) {
            user->SetArg(1, ir.Imm32(offset.U32() + dw_add_offset.U32()));
        } else {
            user->SetArg(1, ir.IAdd(offset, dw_add_offset));
        }
    }
}

} // Anonymous namespace

void FlattenExtendedUserdataPass(IR::Program& program, srt_program_t& srt) {
    if (program.blocks.empty()) {
        return;
    }
    ASSERT_MSG(srt_program_begin(&srt), "Out of memory for a shader's tables");
    Flattener flattener{srt, program.blocks.front()->pool};

    const auto end = program.post_order_blocks.rend();
    for (auto it = program.post_order_blocks.rbegin(); it != end; ++it) {
        for (IR::Inst& inst : **it) {
            if (inst.GetOpcode() == IR::Opcode::ReadConst) {
                SimplifyReadConstAddressAdd(inst);
                flattener.AddRead(&inst);
            } else if (inst.GetOpcode() == IR::Opcode::ReadConstBuffer &&
                       inst.Flags<IR::BufferInstInfo>().sharp_source) {
                // Only flatten ReadConstBuffer if it was marked as a sharp source in the
                // resource discovery pass
                flattener.AddRead(&inst);
            }
        }
    }

    GenerateSrtProgram(program.info, srt);
    flattener.SetFlatbufOffsets();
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
