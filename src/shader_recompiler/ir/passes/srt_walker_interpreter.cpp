// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

// The SRT walkers on a host that is not x86-64. FlattenExtendedUserdataPass emits them as x86-64
// code (common/x64_emit.c) on every host, so a pipeline cache holds the same walkers whatever
// machine wrote it; here they are decoded once (common/x64_decode.c) and run by a small interpreter
// of the few instructions the pass emits. A load from a bad guest pointer reads 0, as the x86-64
// walker's fault handler makes it.

#include "common/arch.h"
#include "common/combiner.h"
#include "common/run_once.h"

#if defined(__aarch64__) && defined(__linux__)

#include <array>
#include <cstring>
#include <mutex>
#include <shared_mutex>
#include <unordered_map>
#include <vector>
#include <ucontext.h>
#include "common/assert.h"
#include "common/logging/log.h"
#include "common/x64_decode.h"
#include "core/signals.h"
#include "shader_recompiler/ir/passes/srt.h"

// Loads that may fault on a guest pointer: the access violation handler below returns 0 from
// them in place of the fault
extern "C" u32 SrtSafeLoad32(u64 address);
extern "C" u64 SrtSafeLoad64(u64 address);
asm(R"(
    .text
    .p2align 2
    .globl SrtSafeLoad32
    .type SrtSafeLoad32, %function
SrtSafeLoad32:
    ldr w0, [x0]
    ret
    .size SrtSafeLoad32, .-SrtSafeLoad32
    .globl SrtSafeLoad64
    .type SrtSafeLoad64, %function
SrtSafeLoad64:
    ldr x0, [x0]
    ret
    .size SrtSafeLoad64, .-SrtSafeLoad64
)");

namespace Shader {

namespace {

// Vector: xmm0, the only one the walkers use
enum class OperandKind : u8 { None, Register, Vector, Memory, Immediate };

struct Operand {
    OperandKind kind{};
    u8 size{}; // bits
    s8 reg{-1};
    s8 base{-1};
    s8 index{-1};
    u8 scale{};
    s64 disp{};
    u64 imm{};
};

struct Op {
    u16 mnemonic{}; // X64_MN_
    u8 count{};
    std::array<Operand, 3> operands{};
};

using Program = std::vector<Op>;

constexpr s8 RegRdx = 2;
constexpr s8 RegRsp = 4;
constexpr s8 RegRsi = 6;
constexpr s8 RegRdi = 7;

s8 GprIndex(unsigned reg) {
    if (reg == X64_REG_NONE) {
        return -1;
    }
    const unsigned full = x64_register_largest(reg);
    ASSERT_MSG(full >= X64_REG_RAX && full <= X64_REG_R15,
               "SRT walker uses a register that is not a GPR");
    return static_cast<s8>(full - X64_REG_RAX);
}

Program Decode(const u8* code) {
    Program program;
    for (const u8* ip = code;;) {
        x64_insn_t instruction;
        x64_operand_t operands[X64_MAX_OPERANDS];
        const unsigned length = x64_decode(ip, 15, &instruction);
        ASSERT_MSG(length != 0, "SRT walker code could not be decoded");
        x64_operands(&instruction, operands);
        Op op{};
        op.mnemonic = instruction.mnemonic;
        op.count = instruction.operand_count_visible;
        ASSERT(op.count <= op.operands.size());
        for (u8 i = 0; i < op.count; ++i) {
            const auto& source = operands[i];
            auto& operand = op.operands[i];
            operand.size = static_cast<u8>(source.size);
            switch (source.type) {
            case X64_OPERAND_REGISTER:
                if (source.reg == X64_REG_XMM0) {
                    operand.kind = OperandKind::Vector;
                    break;
                }
                operand.kind = OperandKind::Register;
                operand.reg = GprIndex(source.reg);
                break;
            case X64_OPERAND_MEMORY:
                operand.kind = OperandKind::Memory;
                operand.base = GprIndex(source.mem.base);
                operand.index = GprIndex(source.mem.index);
                operand.scale = source.mem.scale;
                operand.disp = source.mem.disp;
                break;
            case X64_OPERAND_IMMEDIATE:
                operand.kind = OperandKind::Immediate;
                operand.imm = source.imm.value; // sign extended when signed
                break;
            default:
                UNREACHABLE_MSG("SRT walker operand type %d", static_cast<int>(source.type));
            }
        }
        program.push_back(op);
        if (instruction.mnemonic == X64_MN_RET) {
            return program;
        }
        ip += length;
    }
}

Common::Combiner programs_mutex;
std::unordered_map<const void*, Program> programs;

const Program& GetProgram(const void* code) {
    if (const Program* found = programs_mutex.Run([&]() -> const Program* {
            const auto it = programs.find(code);
            return it != programs.end() ? &it->second : nullptr;
        })) {
        return *found;
    }
    Program program = Decode(static_cast<const u8*>(code));
    return programs_mutex.Run([&]() -> const Program& {
        return programs.try_emplace(code, std::move(program)).first->second;
    });
}

bool SafeLoadFaultHandler(void* context, void*) {
    auto* uc = static_cast<ucontext_t*>(context);
    const auto pc = static_cast<u64>(uc->uc_mcontext.pc);
    if (pc != reinterpret_cast<u64>(&SrtSafeLoad32) &&
        pc != reinterpret_cast<u64>(&SrtSafeLoad64)) {
        return false;
    }
    uc->uc_mcontext.regs[0] = 0;
    uc->uc_mcontext.pc = uc->uc_mcontext.regs[30];
    return true;
}

struct Machine {
    std::array<u64, 16> gpr{};
    alignas(16) std::array<u64, 64> stack{};
    std::array<u64, 2> xmm0{};
    u64 cmp_left{};
    u64 cmp_right{};

    static u64 Mask(u64 value, u8 size) {
        return size >= 64 ? value : value & ((u64{1} << size) - 1);
    }

    u64 Address(const Operand& operand) const {
        u64 address = static_cast<u64>(operand.disp);
        if (operand.base >= 0) {
            address += gpr[operand.base];
        }
        if (operand.index >= 0) {
            address += gpr[operand.index] * operand.scale;
        }
        return address;
    }

    bool IsHostMemory(const Operand& operand) const {
        // The walker's own stack and the flattened buffer it writes are host memory; what it
        // reads through the user data is the guest's, and may be a bad pointer
        return operand.base == RegRsp || operand.base == RegRsi;
    }

    // size: the width of the operation, to which an immediate is sign-extended
    u64 Read(const Operand& operand, u8 size) const {
        switch (operand.kind) {
        case OperandKind::Register:
            return Mask(gpr[operand.reg], operand.size);
        case OperandKind::Immediate:
            return Mask(operand.imm, size);
        case OperandKind::Memory: {
            const u64 address = Address(operand);
            if (IsHostMemory(operand)) {
                if (operand.size == 64) {
                    u64 value;
                    std::memcpy(&value, reinterpret_cast<const void*>(address), sizeof(value));
                    return value;
                }
                u32 value;
                std::memcpy(&value, reinterpret_cast<const void*>(address), sizeof(value));
                return value;
            }
            return operand.size == 64 ? SrtSafeLoad64(address) : SrtSafeLoad32(address);
        }
        default:
            UNREACHABLE();
        }
    }

    void Write(const Operand& operand, u64 value) {
        switch (operand.kind) {
        case OperandKind::Register:
            // A 32-bit write clears the upper half, as on x86-64; the pass writes no narrower
            ASSERT(operand.size == 32 || operand.size == 64);
            gpr[operand.reg] = Mask(value, operand.size);
            return;
        case OperandKind::Memory: {
            const u64 address = Address(operand);
            if (operand.size == 64) {
                std::memcpy(reinterpret_cast<void*>(address), &value, sizeof(value));
            } else {
                const u32 value32 = static_cast<u32>(value);
                std::memcpy(reinterpret_cast<void*>(address), &value32, sizeof(value32));
            }
            return;
        }
        default:
            UNREACHABLE();
        }
    }

    void Run(const Program& program) {
        for (const Op& op : program) {
            const auto& a = op.operands[0];
            const auto& b = op.operands[1];
            const u8 size = a.size;
            switch (op.mnemonic) {
            case X64_MN_MOV:
                Write(a, Read(b, size));
                break;
            case X64_MN_VMOVUPS:
                // From a table, or to the flattened buffer
                if (a.kind == OperandKind::Vector) {
                    const u64 address = Address(b);
                    xmm0 = {SrtSafeLoad64(address), SrtSafeLoad64(address + 8)};
                } else {
                    std::memcpy(reinterpret_cast<void*>(Address(a)), xmm0.data(), sizeof(xmm0));
                }
                break;
            case X64_MN_ADD:
                Write(a, Read(a, size) + Read(b, size));
                break;
            case X64_MN_SUB:
                Write(a, Read(a, size) - Read(b, size));
                break;
            case X64_MN_AND:
                Write(a, Read(a, size) & Read(b, size));
                break;
            case X64_MN_OR:
                Write(a, Read(a, size) | Read(b, size));
                break;
            case X64_MN_XOR:
                Write(a, Read(a, size) ^ Read(b, size));
                break;
            case X64_MN_NEG:
                Write(a, u64{0} - Read(a, size));
                break;
            case X64_MN_NOT:
                Write(a, ~Read(a, size));
                break;
            case X64_MN_DEC:
                Write(a, Read(a, size) - 1);
                break;
            case X64_MN_IMUL:
                if (op.count == 3) {
                    Write(a, Read(b, size) * Read(op.operands[2], size));
                } else {
                    Write(a, Read(a, size) * Read(b, size));
                }
                break;
            case X64_MN_SHL:
                Write(a, Read(a, size) << (Read(b, size) & (size == 64 ? 63 : 31)));
                break;
            case X64_MN_SHR:
                Write(a, Read(a, size) >> (Read(b, size) & (size == 64 ? 63 : 31)));
                break;
            case X64_MN_CMP:
                cmp_left = Read(a, size);
                cmp_right = Read(b, size);
                break;
            case X64_MN_CMOVNBE:
                if (cmp_left > cmp_right) {
                    Write(a, Read(b, size));
                }
                break;
            case X64_MN_CMOVB:
                if (cmp_left < cmp_right) {
                    Write(a, Read(b, size));
                }
                break;
            case X64_MN_PUSH: {
                gpr[RegRsp] -= 8;
                const u64 value = Read(a, size);
                std::memcpy(reinterpret_cast<void*>(gpr[RegRsp]), &value, sizeof(value));
                break;
            }
            case X64_MN_POP: {
                u64 value;
                std::memcpy(&value, reinterpret_cast<const void*>(gpr[RegRsp]), sizeof(value));
                gpr[RegRsp] += 8;
                Write(a, value);
                break;
            }
            case X64_MN_RET:
                return;
            default:
                UNREACHABLE_MSG("SRT walker instruction %s not interpreted",
                                x64_mnemonic_name(op.mnemonic));
            }
        }
    }
};

} // namespace

void RunSrtWalker(PFN_SrtWalker walker, const u32* user_data, u32* flat_dst, const u32* zeroes) {
    static run_once_t handler_once = RUN_ONCE_INIT;
    run_once(
        &handler_once,
        [](void*) {
            // After the memory invalidation handler, as the x86-64 walker's own
            Core::Signals::Instance()->RegisterAccessViolationHandler(SafeLoadFaultHandler, 1);
        },
        nullptr);
    const Program& program = GetProgram(reinterpret_cast<const void*>(walker));
    Machine machine;
    machine.gpr[RegRdi] = reinterpret_cast<u64>(user_data);
    machine.gpr[RegRsi] = reinterpret_cast<u64>(flat_dst);
    machine.gpr[RegRdx] = reinterpret_cast<u64>(zeroes);
    machine.gpr[RegRsp] = reinterpret_cast<u64>(machine.stack.data() + machine.stack.size());
    machine.Run(program);
}

} // namespace Shader

#endif
