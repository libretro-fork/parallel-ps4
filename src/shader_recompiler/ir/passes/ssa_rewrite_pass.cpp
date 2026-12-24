// SPDX-FileCopyrightText: Copyright 2025 Philip Rebohle
// SPDX-License-Identifier: MIT

// This file implements the SSA rewriting algorithm proposed in
//
//      Simple and Efficient Construction of Static Single Assignment Form.
//      Braun M., Buchwald S., Hack S., Leiba R., Mallon C., Zwinkau A. (2013)
//      In: Jhala R., De Bosschere K. (eds)
//      Compiler Construction. CC 2013.
//      Lecture Notes in Computer Science, vol 7791.
//      Springer, Berlin, Heidelberg
//
//      https://link.springer.com/chapter/10.1007/978-3-642-37051-9_6
//

#include <vector>

#include "common/enum_names.h"
#include "common/u64_map.h"
#include "shader_recompiler/ir/basic_block.h"
#include "shader_recompiler/ir/opcodes.h"
#include "shader_recompiler/ir/program.h"
#include "shader_recompiler/ir/reg.h"
#include "shader_recompiler/ir/value.h"

namespace Shader::Optimization {
namespace {

using RegType = IR::RegType;

class DefTable {
public:
    DefTable() {
        ASSERT(u64_map_init(&variables, sizeof(u32), 32) &&
               u64_map_init(&defs, sizeof(IR::Value), 128));
    }
    ~DefTable() {
        u64_map_free(&variables);
        u64_map_free(&defs);
    }
    DefTable(const DefTable&) = delete;
    DefTable& operator=(const DefTable&) = delete;

    IR::Value Def(IR::Block* block, IR::RegTag tag) {
        if (tag.IsIntrusive()) {
            return block->ssa_state.Get(tag.Index());
        }
        const auto* const value =
            static_cast<const IR::Value*>(u64_map_find(&defs, Key(block, tag)));
        return value ? *value : IR::Value{};
    }
    void SetDef(IR::Block* block, IR::RegTag tag, const IR::Value& value) {
        if (tag.IsIntrusive()) {
            block->ssa_state.Set(tag.Index(), value);
            return;
        }
        void* const def = u64_map_insert(&defs, Key(block, tag), nullptr);
        ASSERT_MSG(def, "Out of memory for a shader's variables");
        *static_cast<IR::Value*>(def) = value;
    }

private:
    /// The variable, by a number of its own, in the block
    u64 Key(const IR::Block* block, IR::RegTag tag) {
        static constexpr u32 AddressBits = 48;
        u64 variable;
        switch (tag.type) {
        case RegType::GotoVariable:
            variable = tag.index | 1ull << 63;
            break;
        case RegType::VirtualReg:
            variable = tag.reg.Key();
            break;
        default:
            UNREACHABLE();
        }
        bool inserted;
        u32* const number = static_cast<u32*>(u64_map_insert(&variables, variable, &inserted));
        ASSERT_MSG(number, "Out of memory for a shader's variables");
        if (inserted) {
            *number = static_cast<u32>(variables.count - 1);
        }
        const u64 address = reinterpret_cast<uintptr_t>(block);
        ASSERT_MSG(*number < 1u << (64 - AddressBits) && address < 1ull << AddressBits,
                   "Too many variables in a shader");
        return static_cast<u64>(*number) << AddressBits | address;
    }

    u64_map_t variables;
    u64_map_t defs;
};
static_assert(alignof(IR::Value) <= 8 && std::is_trivially_copyable_v<IR::Value>);

constexpr IR::Type TypeOf(IR::RegTag tag) noexcept {
    switch (tag.type) {
    case RegType::ScalarReg:
    case RegType::VectorReg:
    case RegType::VccLo:
    case RegType::VccHi:
    case RegType::M0:
        return IR::Type::U32;
    case RegType::Scc:
    case RegType::Exec:
    case RegType::GotoVariable:
        return IR::Type::U1;
    case RegType::VirtualReg:
        return tag.reg.type;
    default:
        UNREACHABLE();
    }
}

constexpr IR::Opcode UndefOpcode(IR::RegTag tag) noexcept {
    switch (tag.type) {
    case RegType::ScalarReg:
    case RegType::VectorReg:
    case RegType::VccLo:
    case RegType::VccHi:
    case RegType::M0:
        return IR::Opcode::UndefU32;
    case RegType::Scc:
    case RegType::Exec:
    case RegType::GotoVariable:
        return IR::Opcode::UndefU1;
    case RegType::VirtualReg:
        switch (tag.reg.type) {
        case IR::Type::U64:
            return IR::Opcode::UndefU64;
        case IR::Type::U32:
            return IR::Opcode::UndefU32;
        case IR::Type::U32x2:
            return IR::Opcode::UndefU32x2;
        case IR::Type::U32x3:
            return IR::Opcode::UndefU32x3;
        case IR::Type::U32x4:
            return IR::Opcode::UndefU32x4;
        case IR::Type::F32:
            return IR::Opcode::UndefF32;
        case IR::Type::U1:
            return IR::Opcode::UndefU1;
        default:
            UNREACHABLE_MSG("Unknown virtual reg type %s",
                            Shader::IR::NameOf(tag.reg.type).c_str());
        }
    default:
        UNREACHABLE_MSG("Unknown reg type %s",
                        enum_name(&enum_names_Shader_IR_RegType, static_cast<s64>(tag.type)));
    }
}

/// A value for @tag where nothing was ever stored in it: any will do
IR::Value UndefValue(IR::Block* block, IR::Block::iterator insert_point, IR::RegTag tag) {
    if (tag.type == RegType::VirtualReg) {
        const IR::Value zero{0.f};
        switch (tag.reg.type) {
        case IR::Type::F32x2:
            return IR::Value{&*block->PrependNewInst(
                insert_point, IR::Opcode::CompositeConstructF32x2, {zero, zero})};
        case IR::Type::F32x3:
            return IR::Value{&*block->PrependNewInst(
                insert_point, IR::Opcode::CompositeConstructF32x3, {zero, zero, zero})};
        case IR::Type::F32x4:
            return IR::Value{&*block->PrependNewInst(
                insert_point, IR::Opcode::CompositeConstructF32x4, {zero, zero, zero, zero})};
        case IR::Type::F64:
            return IR::Value{0.0};
        default:
            break;
        }
    }
    return IR::Value{&*block->PrependNewInst(insert_point, UndefOpcode(tag))};
}

class Pass {
public:
    Pass() {
        m_pending_phis.reserve(256);
    }

    void WriteVariable(IR::RegTag tag, IR::Block* block, const IR::Value& value) {
        current_def.SetDef(block, tag, value);
    }

    IR::Value ReadVariable(IR::RegTag tag, IR::Block* block) {
        Common::SmallVector<IR::Block*, 16> chain;
        IR::Value result{};

        while (block) {
            if (const IR::Value def = current_def.Def(block, tag); !def.IsEmpty()) {
                result = def;
                break;
            }

            const std::span<Shader::IR::Block* const> preds = block->ImmPredecessors();
            if (preds.size() == 1) {
                // Optimize the common case of one predecessor: no phi needed
                chain.push_back(std::exchange(block, preds.front()));
                continue;
            } else if (preds.empty()) {
                result = UndefValue(block, block->begin(), tag);
                WriteVariable(tag, block, result);
                break;
            }

            // This is a join block which may require a phi.
            // That will act as the variables current definition to break potential cycles.
            IR::Inst* const phi{&*block->PrependNewInst(block->begin(), IR::Opcode::Phi)};
            phi->SetFlags(TypeOf(tag));
            phi->SetRegTag(tag);

            result = IR::Value{phi};
            WriteVariable(tag, block, result);
            m_pending_phis.push_back(phi);
            break;
        }

        for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
            WriteVariable(tag, *it, result);
        }

        return result;
    }

    void EvaluatePendingPhis() {
        for (size_t i = 0; i < m_pending_phis.size(); i++) {
            IR::Inst* phi = m_pending_phis[i];
            const std::span<IR::Block* const> preds = phi->GetParent()->ImmPredecessors();
            phi->ReservePhiOperands(preds.size());
            for (IR::Block* pred : preds) {
                phi->AddPhiOperand(pred, ReadVariable(phi->GetRegTag(), pred));
            }
        }
    }

    void ResolveTrivialPhis() {
        std::vector<Shader::IR::Inst*> worklist = std::move(m_pending_phis);
        while (!worklist.empty()) {
            IR::Inst* phi = worklist.back();
            worklist.pop_back();

            if (phi->GetOpcode() == IR::Opcode::Void) {
                continue;
            }

            IR::Value same;
            bool non_trivial = false;
            for (size_t i = 0; i < phi->NumArgs(); ++i) {
                const IR::Value op{phi->Arg(i)};
                if (op == same || op == IR::Value{phi}) {
                    // Unique value or self-reference
                    continue;
                }
                if (!same.IsEmpty()) {
                    // The phi merges at least two values: not trivial
                    non_trivial = true;
                    break;
                }
                same = op;
            }
            if (non_trivial) {
                continue;
            }

            IR::Block* block = phi->GetParent();
            if (same.IsEmpty()) {
                // All operands are self-references or phi has no operands
                Common::IntrusiveList<Shader::IR::Inst>& list = block->Instructions();
                auto reinsert_point = std::ranges::find_if_not(list, IR::IsPhi);
                same = UndefValue(block, reinsert_point, phi->GetRegTag());
            }

            // Add phi users to worklist since they may have become trivial
            for (const auto& [user, operand] : phi->Uses()) {
                if (user->GetOpcode() == IR::Opcode::Phi && user != phi) {
                    worklist.push_back(user);
                }
            }
            phi->ReplaceUsesWithAndRemove(same);
            auto it = IR::Block::InstructionList::s_iterator_to(*phi);
            block->Instructions().erase(it);
        }
    }

private:
    DefTable current_def;
    std::vector<IR::Inst*> m_pending_phis;
};

void VisitInst(Pass& pass, IR::Block* block, IR::Inst& inst) {
    const IR::Opcode opcode{inst.GetOpcode()};
    switch (opcode) {
    case IR::Opcode::SetScalarRegister:
        pass.WriteVariable(IR::RegTag{inst.Arg(0).ScalarReg()}, block, inst.Arg(1));
        break;
    case IR::Opcode::SetVectorRegister:
        pass.WriteVariable(IR::RegTag{inst.Arg(0).VectorReg()}, block, inst.Arg(1));
        break;
    case IR::Opcode::SetVirtualRegister:
        pass.WriteVariable(IR::RegTag{inst.Arg(0).VirtualReg()}, block, inst.Arg(1));
        break;
    case IR::Opcode::SetGotoVariable:
        pass.WriteVariable(IR::RegTag{RegType::GotoVariable, inst.Arg(0).U32()}, block,
                           inst.Arg(1));
        break;
    case IR::Opcode::SetExec:
        pass.WriteVariable(IR::RegTag{RegType::Exec}, block, inst.Arg(0));
        break;
    case IR::Opcode::SetScc:
        pass.WriteVariable(IR::RegTag{RegType::Scc}, block, inst.Arg(0));
        break;
    case IR::Opcode::SetVccLo:
        pass.WriteVariable(IR::RegTag{RegType::VccLo}, block, inst.Arg(0));
        break;
    case IR::Opcode::SetVccHi:
        pass.WriteVariable(IR::RegTag{RegType::VccHi}, block, inst.Arg(0));
        break;
    case IR::Opcode::SetM0:
        pass.WriteVariable(IR::RegTag{RegType::M0}, block, inst.Arg(0));
        break;
    case IR::Opcode::GetScalarRegister:
        inst.ReplaceUsesWithAndRemove(
            pass.ReadVariable(IR::RegTag{inst.Arg(0).ScalarReg()}, block));
        break;
    case IR::Opcode::GetVectorRegister:
        inst.ReplaceUsesWithAndRemove(
            pass.ReadVariable(IR::RegTag{inst.Arg(0).VectorReg()}, block));
        break;
    case IR::Opcode::GetVirtualRegister:
        inst.ReplaceUsesWithAndRemove(
            pass.ReadVariable(IR::RegTag{inst.Arg(0).VirtualReg()}, block));
        break;
    case IR::Opcode::GetGotoVariable:
        inst.ReplaceUsesWithAndRemove(
            pass.ReadVariable(IR::RegTag{RegType::GotoVariable, inst.Arg(0).U32()}, block));
        break;
    case IR::Opcode::GetExec:
        inst.ReplaceUsesWithAndRemove(pass.ReadVariable(IR::RegTag{RegType::Exec}, block));
        break;
    case IR::Opcode::GetScc:
        inst.ReplaceUsesWithAndRemove(pass.ReadVariable(IR::RegTag{RegType::Scc}, block));
        break;
    case IR::Opcode::GetVccLo:
        inst.ReplaceUsesWithAndRemove(pass.ReadVariable(IR::RegTag{RegType::VccLo}, block));
        break;
    case IR::Opcode::GetVccHi:
        inst.ReplaceUsesWithAndRemove(pass.ReadVariable(IR::RegTag{RegType::VccHi}, block));
        break;
    case IR::Opcode::GetM0:
        inst.ReplaceUsesWithAndRemove(pass.ReadVariable(IR::RegTag{RegType::M0}, block));
        break;
    default:
        break;
    }
}

} // Anonymous namespace

void SsaRewritePass(IR::Program& program) {
    Pass pass;
    const auto end = program.post_order_blocks.rend();
    for (auto it = program.post_order_blocks.rbegin(); it != end; ++it) {
        IR::Block* block{*it};
        for (IR::Inst& inst : block->Instructions()) {
            VisitInst(pass, block, inst);
        }
    }
    pass.EvaluatePendingPhis();
    pass.ResolveTrivialPhis();
}

} // namespace Shader::Optimization
