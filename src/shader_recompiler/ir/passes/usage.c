/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* ir_collect_usage: what the host has to be asked for, for a program */

#include "shader_recompiler/backend/dxil/dxil_ir.h"
#include "shader_recompiler/backend/dxil/dxil_ir_opcodes.h"
#include "shader_recompiler/ir/passes/resources.h"

/* IR_PATCH_*'s numbers: the levels of the outer edges, of the inside, and the generic ones */
#define PATCH_LAST_OUTER 3u
#define PATCH_LAST_INNER 5u
#define PATCH_COMPONENT_0 6u

static uint32_t generic_patch_bit(uint32_t patch) {
    return (uint32_t)1 << (patch - PATCH_COMPONENT_0) / 4;
}

/* The IR_USES_* of one instruction. What an operand decides goes to @usage. */
static uint32_t inst_usage(const ir_inst_t* inst, ir_usage_t* usage) {
    uint32_t number;

    switch (inst->op) {
    case DXIL_IR_OP_GetAttribute:
    case DXIL_IR_OP_GetAttributeU1:
    case DXIL_IR_OP_GetAttributeU32:
        usage->loads[inst->args[0].value_bits] |= (uint8_t)(1u << inst->args[1].value_bits);
        return 0;
    case DXIL_IR_OP_SetAttribute:
        usage->stores[inst->args[0].value_bits] |= (uint8_t)(1u << inst->args[2].value_bits);
        return 0;
    case DXIL_IR_OP_SetPatch:
        number = (uint32_t)inst->args[0].value_bits;
        if (number <= PATCH_LAST_INNER) {
            return number <= PATCH_LAST_OUTER ? IR_USES_TESS_LEVEL_OUTER : IR_USES_TESS_LEVEL_INNER;
        }
        usage->patches |= generic_patch_bit(number);
        return 0;
    case DXIL_IR_OP_GetPatch:
        number = (uint32_t)inst->args[0].value_bits;
        if (number >= PATCH_COMPONENT_0) {
            usage->patches |= generic_patch_bit(number);
        }
        return 0;
    case DXIL_IR_OP_GetUserData:
        return IR_USES_FLAT_BUFFER;
    case DXIL_IR_OP_ReadConst:
        return (uint32_t)inst->flags ? IR_USES_FLAT_BUFFER
                                     : IR_USES_FLAT_BUFFER | IR_USES_GAME_MEMORY;
    case DXIL_IR_OP_LoadSharedU16:
    case DXIL_IR_OP_WriteSharedU16:
        usage->shared_types |= IR_VALUE_U16;
        return 0;
    case DXIL_IR_OP_LoadSharedU32:
    case DXIL_IR_OP_WriteSharedU32:
    case DXIL_IR_OP_SharedAtomicIAdd32:
    case DXIL_IR_OP_SharedAtomicISub32:
    case DXIL_IR_OP_SharedAtomicSMin32:
    case DXIL_IR_OP_SharedAtomicUMin32:
    case DXIL_IR_OP_SharedAtomicSMax32:
    case DXIL_IR_OP_SharedAtomicUMax32:
    case DXIL_IR_OP_SharedAtomicInc32:
    case DXIL_IR_OP_SharedAtomicDec32:
    case DXIL_IR_OP_SharedAtomicAnd32:
    case DXIL_IR_OP_SharedAtomicOr32:
    case DXIL_IR_OP_SharedAtomicXor32:
    case DXIL_IR_OP_SharedAtomicCmpSwap32:
        usage->shared_types |= IR_VALUE_U32;
        return 0;
    case DXIL_IR_OP_LoadSharedU64:
    case DXIL_IR_OP_WriteSharedU64:
        usage->shared_types |= IR_VALUE_U64;
        return 0;
    case DXIL_IR_OP_SharedAtomicIAdd64:
    case DXIL_IR_OP_SharedAtomicISub64:
    case DXIL_IR_OP_SharedAtomicSMin64:
    case DXIL_IR_OP_SharedAtomicUMin64:
    case DXIL_IR_OP_SharedAtomicSMax64:
    case DXIL_IR_OP_SharedAtomicUMax64:
    case DXIL_IR_OP_SharedAtomicInc64:
    case DXIL_IR_OP_SharedAtomicDec64:
    case DXIL_IR_OP_SharedAtomicAnd64:
    case DXIL_IR_OP_SharedAtomicOr64:
    case DXIL_IR_OP_SharedAtomicXor64:
    case DXIL_IR_OP_SharedAtomicCmpSwap64:
        usage->shared_types |= IR_VALUE_U64;
        return IR_USES_SHARED_INT64_ATOMICS;
    case DXIL_IR_OP_ConvertF16F32:
    case DXIL_IR_OP_ConvertF32F16:
    case DXIL_IR_OP_BitCastU16F16:
    case DXIL_IR_OP_BitCastF16U16:
        return IR_USES_FP16;
    case DXIL_IR_OP_UnpackDouble2x32:
    case DXIL_IR_OP_FPAbs64:
    case DXIL_IR_OP_FPAdd64:
    case DXIL_IR_OP_FPFma64:
    case DXIL_IR_OP_FPMax64:
    case DXIL_IR_OP_FPMin64:
    case DXIL_IR_OP_FPMul64:
    case DXIL_IR_OP_FPDiv64:
    case DXIL_IR_OP_FPNeg64:
    case DXIL_IR_OP_FPRecip64:
    case DXIL_IR_OP_FPRecipSqrt64:
    case DXIL_IR_OP_FPSaturate64:
    case DXIL_IR_OP_FPClamp64:
    case DXIL_IR_OP_FPRoundEven64:
    case DXIL_IR_OP_FPFloor64:
    case DXIL_IR_OP_FPCeil64:
    case DXIL_IR_OP_FPTrunc64:
    case DXIL_IR_OP_FPFract64:
    case DXIL_IR_OP_FPFrexpSig64:
    case DXIL_IR_OP_FPFrexpExp64:
    case DXIL_IR_OP_FPOrdEqual64:
    case DXIL_IR_OP_FPUnordEqual64:
    case DXIL_IR_OP_FPOrdNotEqual64:
    case DXIL_IR_OP_FPUnordNotEqual64:
    case DXIL_IR_OP_FPOrdLessThan64:
    case DXIL_IR_OP_FPUnordLessThan64:
    case DXIL_IR_OP_FPOrdGreaterThan64:
    case DXIL_IR_OP_FPUnordGreaterThan64:
    case DXIL_IR_OP_FPOrdLessThanEqual64:
    case DXIL_IR_OP_FPUnordLessThanEqual64:
    case DXIL_IR_OP_FPOrdGreaterThanEqual64:
    case DXIL_IR_OP_FPUnordGreaterThanEqual64:
    case DXIL_IR_OP_FPIsNan64:
    case DXIL_IR_OP_FPIsInf64:
    case DXIL_IR_OP_ConvertS32F64:
    case DXIL_IR_OP_ConvertF32F64:
    case DXIL_IR_OP_ConvertF64F32:
    case DXIL_IR_OP_ConvertF64S32:
    case DXIL_IR_OP_ConvertF64U32:
        return IR_USES_FP64;
    case DXIL_IR_OP_ImageWrite:
        return IR_USES_STORAGE_IMAGES | IR_USES_TEXELS;
    case DXIL_IR_OP_QuadBroadcast:
        return IR_USES_QUAD;
    case DXIL_IR_OP_Shuffle:
    case DXIL_IR_OP_ShuffleXor:
        return IR_USES_SHUFFLE;
    case DXIL_IR_OP_ReadLane:
    case DXIL_IR_OP_ReadFirstLane:
        return IR_USES_BALLOT;
    case DXIL_IR_OP_DataAppend:
    case DXIL_IR_OP_DataConsume:
    case DXIL_IR_OP_Ballot:
    case DXIL_IR_OP_InverseBallot:
    case DXIL_IR_OP_BallotFindLsb:
        return IR_USES_BALLOT | IR_USES_LANE_ID;
    case DXIL_IR_OP_LaneId:
    case DXIL_IR_OP_WriteLane:
        return IR_USES_LANE_ID;
    case DXIL_IR_OP_Discard:
    case DXIL_IR_OP_DiscardCond:
        return IR_USES_DISCARD;
    case DXIL_IR_OP_BitwiseXor32:
        return IR_USES_XOR;
    case DXIL_IR_OP_ImageGather:
    case DXIL_IR_OP_ImageGatherDref:
        return IR_USES_GATHER;
    case DXIL_IR_OP_ImageQueryDimensions:
    case DXIL_IR_OP_ImageQueryLod:
        return IR_USES_IMAGE_QUERY;
    case DXIL_IR_OP_ImageRead:
    case DXIL_IR_OP_ImageAtomicIAdd32:
    case DXIL_IR_OP_ImageAtomicSMin32:
    case DXIL_IR_OP_ImageAtomicUMin32:
    case DXIL_IR_OP_ImageAtomicSMax32:
    case DXIL_IR_OP_ImageAtomicUMax32:
    case DXIL_IR_OP_ImageAtomicInc32:
    case DXIL_IR_OP_ImageAtomicDec32:
    case DXIL_IR_OP_ImageAtomicAnd32:
    case DXIL_IR_OP_ImageAtomicOr32:
    case DXIL_IR_OP_ImageAtomicXor32:
    case DXIL_IR_OP_ImageAtomicExchange32:
    case DXIL_IR_OP_ImageAtomicCmpSwap32:
        return IR_USES_TEXELS;
    case DXIL_IR_OP_ImageAtomicFMax32:
    case DXIL_IR_OP_ImageAtomicFMin32:
        return IR_USES_IMAGE_FLOAT_MIN_MAX | IR_USES_TEXELS;
    case DXIL_IR_OP_BufferAtomicFMax32:
    case DXIL_IR_OP_BufferAtomicFMin32:
        return IR_USES_BUFFER_FLOAT_MIN_MAX;
    case DXIL_IR_OP_BufferAtomicIAdd64:
    case DXIL_IR_OP_BufferAtomicSMax64:
    case DXIL_IR_OP_BufferAtomicSMin64:
    case DXIL_IR_OP_BufferAtomicUMax64:
    case DXIL_IR_OP_BufferAtomicUMin64:
        return IR_USES_BUFFER_INT64_ATOMICS;
    case DXIL_IR_OP_Memtime:
        return IR_USES_CLOCK;
    case DXIL_IR_OP_PackUfloat10_11_11:
        return IR_USES_PACK_10_11_11;
    case DXIL_IR_OP_UnpackUfloat10_11_11:
        return IR_USES_UNPACK_10_11_11;
    default:
        return 0;
    }
}

void ir_collect_usage(ir_block_t* const* blocks, uint32_t count, ir_usage_t* usage) {
    uint32_t bits = 0;
    uint32_t i;

    for (i = 0; i < count; i++) {
        const list_hook_t* const list = &blocks[i]->inst_list;
        list_hook_t* hook;

        for (hook = list->next; hook != list; hook = hook->next) {
            bits |= inst_usage(ir_inst_of(hook), usage);
        }
    }
    usage->bits |= bits;
}
