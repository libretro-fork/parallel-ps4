/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "shader_recompiler/frontend/translate/gcn_translate.h"

#include <stdio.h>

#include "common/c_bridge.h"

/* The fields of an instruction */
#define DS_OFFSET_0(inst) ((uint32_t)(inst)->control & 0xFFu)
#define DS_OFFSET_1(inst) ((uint32_t)((inst)->control >> 8) & 0xFFu)
#define DS_OFFSET(inst) ((uint32_t)(inst)->control & 0xFFFFu)
#define DS_IS_GLOBAL(inst) ((inst)->control >> 17 & 1u)

static ir_value_t bits_of(ir_place_t place, uint32_t op, ir_value_t value, uint32_t mask) {
    return ir_make_2(place, op, value, ir_value_u32(mask));
}

static ir_value_t plus(ir_place_t place, ir_value_t value, uint32_t number) {
    return number ? bits_of(place, DXIL_IR_OP_IAdd32, value, number) : value;
}

/* --- Atomics --- */

/* The opcodes from DS_ADD_U32 on: each has its like at 32 for what gives back what was there,
 * and at 64 for 64 bits. 0: there is no such instruction for the host. */
static const uint16_t atomic_ops[17][2] = {
    {DXIL_IR_OP_SharedAtomicIAdd32, DXIL_IR_OP_SharedAtomicIAdd64},
    {DXIL_IR_OP_SharedAtomicISub32, DXIL_IR_OP_SharedAtomicISub64},
    {0, 0}, /* RSUB */
    {DXIL_IR_OP_SharedAtomicInc32, DXIL_IR_OP_SharedAtomicInc64},
    {DXIL_IR_OP_SharedAtomicDec32, DXIL_IR_OP_SharedAtomicDec64},
    {DXIL_IR_OP_SharedAtomicSMin32, DXIL_IR_OP_SharedAtomicSMin64},
    {DXIL_IR_OP_SharedAtomicSMax32, DXIL_IR_OP_SharedAtomicSMax64},
    {DXIL_IR_OP_SharedAtomicUMin32, DXIL_IR_OP_SharedAtomicUMin64},
    {DXIL_IR_OP_SharedAtomicUMax32, DXIL_IR_OP_SharedAtomicUMax64},
    {DXIL_IR_OP_SharedAtomicAnd32, DXIL_IR_OP_SharedAtomicAnd64},
    {DXIL_IR_OP_SharedAtomicOr32, DXIL_IR_OP_SharedAtomicOr64},
    {DXIL_IR_OP_SharedAtomicXor32, DXIL_IR_OP_SharedAtomicXor64},
    {0, 0}, /* MSKOR */
    {0, 0}, /* The three are writes */
    {0, 0},
    {0, 0},
    {DXIL_IR_OP_SharedAtomicCmpSwap32, DXIL_IR_OP_SharedAtomicCmpSwap64}};

static int atomic(const gcn_translator_t* translator, const gcn_inst_t* inst, uint32_t number) {
    const ir_place_t place = translator->place;
    const uint32_t which = number & 31u;
    const int is_wide = (number & 64u) != 0;
    const uint32_t type = is_wide ? IR_VALUE_U64 : IR_VALUE_U32;
    ir_value_t operands[3];
    ir_value_t before;
    uint32_t count = 1;
    uint32_t op;

    if (number >= 128 || which >= 17 || !atomic_ops[which][is_wide]) {
        return 0;
    }
    op = atomic_ops[which][is_wide];
    operands[0] = gcn_source(translator, &inst->src[0], IR_VALUE_U32);
    if (which == 16) {
        /* What it is compared to comes first on the console, and last here */
        operands[2] = gcn_source(translator, &inst->src[1], type);
        operands[1] = gcn_source(translator, &inst->src[2], type);
        count = 3;
    } else if (ir_op_operand_count(op) == 2) {
        operands[1] = gcn_source(translator, &inst->src[1], type);
        count = 2;
    }
    operands[0] = plus(place, operands[0], DS_OFFSET(inst));
    before = ir_make(place, op, DS_IS_GLOBAL(inst), operands, count);
    if (number & 32u) {
        gcn_store(translator, &inst->dst[0], before);
    }
    return 1;
}

/* --- Reads and writes --- */

/* The register the console's pixel shader has put @offset of its local memory's in, which it has
 * for no more than registers that do not fit */
static uint32_t spilled_register(const gcn_translator_t* translator, uint32_t offset) {
    gcn_spilled_t* const spilled = translator->spilled;

    if (offset % 256) {
        c_unreachable(__FILE__, __LINE__, "spilled_register",
                      "a pixel shader's local memory is not whole registers");
    }
    if (!spilled->registers[offset / 256]) {
        if (spilled->next_register >= 256) {
            c_unreachable(__FILE__, __LINE__, "spilled_register", "out of vector registers");
        }
        spilled->registers[offset / 256] = (uint8_t)spilled->next_register++;
    }
    return spilled->registers[offset / 256];
}

/* Where the parts of an access are: one, two, or one word after another */
typedef struct shared_access {
    uint32_t part_words; /* 1, or 2 for 64 bits */
    uint32_t part_count;
    uint32_t offsets[4];
} shared_access_t;

/* @words of one part each as wide, or with two offsets counted in @step parts */
static void find_parts(shared_access_t* access, const gcn_inst_t* inst, uint32_t part_words,
                       uint32_t part_count, uint32_t step) {
    uint32_t i;

    access->part_words = part_words;
    access->part_count = part_count;
    if (step) {
        access->offsets[0] = DS_OFFSET_0(inst) * step * part_words * 4;
        access->offsets[1] = DS_OFFSET_1(inst) * step * part_words * 4;
        return;
    }
    for (i = 0; i < part_count; i++) {
        access->offsets[i] = DS_OFFSET(inst) + i * 4;
    }
}

static void write_shared(const gcn_translator_t* translator, const gcn_inst_t* inst,
                         const shared_access_t* access, int is_pair) {
    const ir_place_t place = translator->place;
    const int is_wide = access->part_words == 2;
    ir_value_t operands[2];
    ir_value_t address;
    uint32_t i;

    if (translator->pixel) {
        if (access->part_count != 1 || is_wide) {
            c_unreachable(__FILE__, __LINE__, "write_shared", "more than a register is spilled");
        }
        gcn_set_vector_register(translator, spilled_register(translator, access->offsets[0]),
                                gcn_vector_register(translator, inst->src[1].code));
        return;
    }
    address = gcn_vector_register(translator, inst->src[0].code);
    for (i = 0; i < access->part_count; i++) {
        const uint32_t from = is_pair ? inst->src[1 + i].code : inst->src[1].code + i;
        ir_value_t halves[2];

        operands[0] = plus(place, address, access->offsets[i]);
        operands[1] = gcn_vector_register(translator, from);
        if (is_wide) {
            halves[0] = operands[1];
            halves[1] = gcn_vector_register(translator, from + 1);
            operands[1] =
                ir_make_1(place, DXIL_IR_OP_PackUint2x32, ir_make_vector(place, halves, 2));
        }
        ir_make(place, is_wide ? DXIL_IR_OP_WriteSharedU64 : DXIL_IR_OP_WriteSharedU32,
                DS_IS_GLOBAL(inst), operands, 2);
    }
}

static void read_shared(const gcn_translator_t* translator, const gcn_inst_t* inst,
                        const shared_access_t* access) {
    const ir_place_t place = translator->place;
    const int is_wide = access->part_words == 2;
    uint32_t to = inst->dst[0].code;
    ir_value_t address;
    uint32_t i;

    if (translator->pixel) {
        if (access->part_count != 1 || is_wide) {
            c_unreachable(__FILE__, __LINE__, "read_shared", "more than a register is spilled");
        }
        gcn_set_vector_register(
            translator, to,
            gcn_vector_register(translator, spilled_register(translator, access->offsets[0])));
        return;
    }
    address = gcn_vector_register(translator, inst->src[0].code);
    for (i = 0; i < access->part_count; i++) {
        const ir_value_t at = plus(place, address, access->offsets[i]);
        ir_value_t value =
            ir_make(place, is_wide ? DXIL_IR_OP_LoadSharedU64 : DXIL_IR_OP_LoadSharedU32,
                    DS_IS_GLOBAL(inst), &at, 1);

        if (!is_wide) {
            gcn_set_vector_register(translator, to++, value);
            continue;
        }
        value = ir_make_1(place, DXIL_IR_OP_UnpackUint2x32, value);
        gcn_set_vector_register(translator, to++, ir_make_extract(place, value, 0));
        gcn_set_vector_register(translator, to++, ir_make_extract(place, value, 1));
    }
}

static void refuse_small(const gcn_translator_t* translator) {
    if (translator->pixel) {
        c_unreachable(__FILE__, __LINE__, "refuse_small", "less than a register is spilled");
    }
}

static void write_shared_16(const gcn_translator_t* translator, const gcn_inst_t* inst) {
    const ir_place_t place = translator->place;
    ir_value_t operands[2];

    refuse_small(translator);
    operands[0] = plus(place, gcn_vector_register(translator, inst->src[0].code), DS_OFFSET(inst));
    operands[1] =
        ir_make_int_resized(place, 16, 0, gcn_vector_register(translator, inst->src[1].code));
    ir_make(place, DXIL_IR_OP_WriteSharedU16, DS_IS_GLOBAL(inst), operands, 2);
}

/* 16 bits, or the 8 of them the address is of */
static void read_shared_small(const gcn_translator_t* translator, const gcn_inst_t* inst,
                              int is_byte, int is_signed) {
    const ir_place_t place = translator->place;
    ir_value_t address;
    ir_value_t value;

    refuse_small(translator);
    address = plus(place, gcn_vector_register(translator, inst->src[0].code), DS_OFFSET(inst));
    value = ir_make(place, DXIL_IR_OP_LoadSharedU16, DS_IS_GLOBAL(inst), &address, 1);
    value = ir_make_int_resized(place, 32, is_signed && !is_byte, value);
    if (is_byte) {
        const ir_value_t first = bits_of(place, DXIL_IR_OP_ShiftLeftLogical32,
                                         bits_of(place, DXIL_IR_OP_BitwiseAnd32, address, 1), 3);

        value =
            ir_make_3(place, is_signed ? DXIL_IR_OP_BitFieldSExtract : DXIL_IR_OP_BitFieldUExtract,
                      value, first, ir_value_u32(8));
    }
    gcn_set_vector_register(translator, inst->dst[0].code, value);
}

/* A counter all of the GPU shares, at M0's upper half: it goes up or down by how many lanes
 * there are, and gives what it was */
static void count_lanes(const gcn_translator_t* translator, const gcn_inst_t* inst, uint32_t op) {
    const ir_place_t place = translator->place;
    ir_value_t at =
        ir_make_3(place, DXIL_IR_OP_BitFieldUExtract, ir_make_0(place, DXIL_IR_OP_GetM0),
                  ir_value_u32(16), ir_value_u32(16));

    at = bits_of(place, DXIL_IR_OP_ShiftRightLogical32, plus(place, at, DS_OFFSET(inst)), 2);
    gcn_store(translator, &inst->dst[0],
              ir_make_2(place, op, at, ir_make_0(place, DXIL_IR_OP_GetExec)));
}

/* --- Lanes --- */

/* What another lane has: in the same four, any of them for each, or in the same 32, the lane
 * whose number is this one's with bits taken out, put in and turned over */
static void swizzle(const gcn_translator_t* translator, const gcn_inst_t* inst) {
    const ir_place_t place = translator->place;
    const uint32_t low = DS_OFFSET_0(inst);
    const uint32_t high = DS_OFFSET_1(inst);
    const ir_value_t value = gcn_source(translator, &inst->src[0], IR_VALUE_U32);
    ir_value_t lane;
    ir_value_t result;

    if (high & 0x80u) {
        if (low == (low & 3u) * 0x55u) {
            result = bits_of(place, DXIL_IR_OP_QuadBroadcast, value, low & 3u);
        } else {
            const ir_value_t self = ir_make_0(place, DXIL_IR_OP_LaneId);

            lane = bits_of(place, DXIL_IR_OP_BitwiseAnd32, self, 3);
            lane = bits_of(place, DXIL_IR_OP_ShiftLeftLogical32, lane, 1);
            lane = ir_make_3(place, DXIL_IR_OP_BitFieldUExtract, ir_value_u32(low), lane,
                             ir_value_u32(2));
            lane = ir_make_2(place, DXIL_IR_OP_BitwiseOr32,
                             bits_of(place, DXIL_IR_OP_BitwiseAnd32, self, ~3u), lane);
            result = ir_make_2(place, DXIL_IR_OP_Shuffle, value, lane);
        }
    } else {
        const uint32_t kept = low & 31u;
        const uint32_t set = low >> 5 | (high & 3u) << 3;
        const uint32_t turned = high >> 2 & 31u;

        if (kept == 31 && !set) {
            result = bits_of(place, DXIL_IR_OP_ShuffleXor, value, turned);
        } else {
            /* The number's bits above the five stay */
            lane = bits_of(place, DXIL_IR_OP_BitwiseAnd32, ir_make_0(place, DXIL_IR_OP_LaneId),
                           (kept & ~set) | ~31u);
            if (set ^ turned) {
                lane = bits_of(place, DXIL_IR_OP_BitwiseXor32, lane, set ^ turned);
            }
            result = ir_make_2(place, DXIL_IR_OP_Shuffle, value, lane);
        }
    }
    gcn_store(translator, &inst->dst[0], result);
}

int gcn_translate_lane(const gcn_translator_t* translator, const gcn_inst_t* inst) {
    const ir_place_t place = translator->place;
    ir_value_t value;
    ir_value_t lane;

    if (inst->opcode != GCN_V_READFIRSTLANE_B32 && inst->opcode != GCN_V_READLANE_B32 &&
        inst->opcode != GCN_V_WRITELANE_B32) {
        return 0;
    }
    value = gcn_source(translator, &inst->src[0], IR_VALUE_U32);
    if (inst->opcode == GCN_V_READFIRSTLANE_B32) {
        gcn_store(translator, &inst->dst[0], ir_make_1(place, DXIL_IR_OP_ReadFirstLane, value));
        return 1;
    }
    lane = gcn_source(translator, &inst->src[1], IR_VALUE_U32);
    if (inst->opcode == GCN_V_READLANE_B32) {
        gcn_store(translator, &inst->dst[0], ir_make_2(place, DXIL_IR_OP_ReadLane, value, lane));
    } else {
        gcn_store(translator, &inst->dst[0],
                  ir_make_3(place, DXIL_IR_OP_WriteLane,
                            gcn_source(translator, &inst->dst[0], IR_VALUE_U32), value, lane));
    }
    return 1;
}

int gcn_translate_data_share(const gcn_translator_t* translator, const gcn_inst_t* inst) {
    const uint32_t opcode = inst->opcode;
    shared_access_t access;

    switch (opcode) {
    case GCN_DS_WRITE_B32:
    case GCN_DS_WRITE_B64:
        find_parts(&access, inst, opcode == GCN_DS_WRITE_B64 ? 2 : 1, 1, 0);
        write_shared(translator, inst, &access, 0);
        return 1;
    case GCN_DS_WRITE_B96:
    case GCN_DS_WRITE_B128:
        find_parts(&access, inst, 1, opcode == GCN_DS_WRITE_B128 ? 4 : 3, 0);
        write_shared(translator, inst, &access, 0);
        return 1;
    case GCN_DS_WRITE2_B32:
    case GCN_DS_WRITE2_B64:
        find_parts(&access, inst, opcode == GCN_DS_WRITE2_B64 ? 2 : 1, 2, 1);
        write_shared(translator, inst, &access, 1);
        return 1;
    case GCN_DS_WRITE2ST64_B32:
    case GCN_DS_WRITE2ST64_B64:
        find_parts(&access, inst, opcode == GCN_DS_WRITE2ST64_B64 ? 2 : 1, 2, 64);
        write_shared(translator, inst, &access, 1);
        return 1;
    case GCN_DS_WRITE_B16:
        write_shared_16(translator, inst);
        return 1;
    case GCN_DS_READ_B32:
    case GCN_DS_READ_B64:
        find_parts(&access, inst, opcode == GCN_DS_READ_B64 ? 2 : 1, 1, 0);
        read_shared(translator, inst, &access);
        return 1;
    case GCN_DS_READ_B96:
    case GCN_DS_READ_B128:
        find_parts(&access, inst, 1, opcode == GCN_DS_READ_B128 ? 4 : 3, 0);
        read_shared(translator, inst, &access);
        return 1;
    case GCN_DS_READ2_B32:
    case GCN_DS_READ2_B64:
        find_parts(&access, inst, opcode == GCN_DS_READ2_B64 ? 2 : 1, 2, 1);
        read_shared(translator, inst, &access);
        return 1;
    case GCN_DS_READ2ST64_B32:
    case GCN_DS_READ2ST64_B64:
        find_parts(&access, inst, opcode == GCN_DS_READ2ST64_B64 ? 2 : 1, 2, 64);
        read_shared(translator, inst, &access);
        return 1;
    case GCN_DS_READ_I8:
    case GCN_DS_READ_U8:
        read_shared_small(translator, inst, 1, opcode == GCN_DS_READ_I8);
        return 1;
    case GCN_DS_READ_I16:
    case GCN_DS_READ_U16:
        read_shared_small(translator, inst, 0, opcode == GCN_DS_READ_I16);
        return 1;
    case GCN_DS_SWIZZLE_B32:
        swizzle(translator, inst);
        return 1;
    case GCN_DS_APPEND:
        count_lanes(translator, inst, DXIL_IR_OP_DataAppend);
        return 1;
    case GCN_DS_CONSUME:
        count_lanes(translator, inst, DXIL_IR_OP_DataConsume);
        return 1;
    default:
        return atomic(translator, inst, opcode - GCN_OP_MAP_DS);
    }
}
