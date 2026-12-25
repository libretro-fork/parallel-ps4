/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Instructions made by what they are given (ir_make.c): of every one there is for a size, a
 * vector, a format or a conversion, the right one, with its operands in their places, and none
 * where there is none. A program written out (ir_text.c) as tools/dxil_ir_text.c reads it. And
 * programs laid flat (dxil_flatten.c), whose numbers have to lead back to where they came from,
 * and translated in memory that was used before. */

#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common/c_bridge.h"
#include "shader_recompiler/backend/dxil/dxil_flatten.h"
#include "shader_recompiler/backend/dxil/dxil_ir_opcodes.h"
#include "shader_recompiler/frontend/gcn_cfg.h"
#include "shader_recompiler/ir/ir_make.h"
#include "shader_recompiler/ir/ir_names.h"
#include "shader_recompiler/ir/ir_text.h"

static ir_inst_pool_t pool;
static ir_block_t* block;
static uint32_t random_state = 9;
static int failures;
static int is_refusing; /* c_unreachable goes back to refused */
static jmp_buf refused;

void c_unreachable(const char* file, int line, const char* func, const char* msg) {
    if (is_refusing) {
        longjmp(refused, 1);
    }
    printf("ir_make_test: %s:%d: %s: %s\n", file, line, func, msg);
    exit(1);
}

static uint32_t next_random(void) {
    random_state ^= random_state << 13;
    random_state ^= random_state >> 17;
    random_state ^= random_state << 5;
    return random_state >> 4;
}

static void check(int ok, const char* what, uint32_t which) {
    if (!ok && failures++ < 10) {
        printf("ir_make_test: %s (%s)\n", what, which < DXIL_IR_OP_COUNT ? ir_op_name(which) : "");
    }
}

static ir_place_t at_end(void) {
    ir_place_t place;

    place.block = block;
    place.before = &block->inst_list;
    return place;
}

/* A result of the type, or a constant of it where there are some */
static ir_value_t value_of_type(uint32_t type) {
    static const uint32_t constants = IR_VALUE_U1 | IR_VALUE_U8 | IR_VALUE_U16 | IR_VALUE_U32 |
                                      IR_VALUE_U64 | IR_VALUE_F16 | IR_VALUE_F32 | IR_VALUE_F64;
    ir_value_t reg;

    if ((type & constants) && next_random() % 2) {
        return ir_value(type, 1 + next_random() % 200);
    }
    reg = ir_value(IR_VALUE_VIRTUAL_REG, (uint64_t)type << 32 | next_random() % 100);
    return ir_make_1(at_end(), DXIL_IR_OP_GetVirtualRegister, reg);
}

static int is_same(ir_value_t a, ir_value_t b) {
    return a.value_type == b.value_type && a.value_bits == b.value_bits;
}

/* Whether @made is a new last instruction @op of these operands */
static int is_made(ir_value_t made, uint32_t op, const ir_value_t* operands, uint32_t count) {
    const ir_inst_t* const inst = ir_value_inst(made);
    uint32_t i;

    if (!inst || &inst->hook != block->inst_list.prev || inst->parent != block || inst->op != op ||
        inst->num_args != count) {
        return 0;
    }
    for (i = 0; i < count; i++) {
        if (!is_same(ir_arg_value(inst, i), operands[i])) {
            return 0;
        }
    }
    return 1;
}

/* An opcode's name without its size, and that */
static uint32_t base_name(const char* name, char* base) {
    const size_t length = strlen(name);

    strcpy(base, name);
    if (length > 2 && (!strcmp(name + length - 2, "32") || !strcmp(name + length - 2, "64"))) {
        base[length - 2] = 0;
        return name[length - 2] == '3' ? 32 : 64;
    }
    return 0;
}

static void test_sized(void) {
    uint32_t pairs = 0;
    uint32_t op;
    uint32_t wide;

    for (op = 0; op < DXIL_IR_OP_COUNT; op++) {
        char base[64];
        char other[64];
        const uint32_t count = ir_op_operand_count(op);

        if (base_name(ir_op_name(op), base) != 32 || !count || strstr(base, "BitCast") ||
            strstr(base, "Convert")) {
            continue;
        }
        for (wide = 0; wide < DXIL_IR_OP_COUNT; wide++) {
            if (base_name(ir_op_name(wide), other) == 64 && !strcmp(base, other)) {
                break;
            }
        }
        if (wide < DXIL_IR_OP_COUNT) {
            uint32_t differing = 0;
            int round;

            while (differing < count &&
                   ir_op_operand_type(op, differing) == ir_op_operand_type(wide, differing)) {
                differing++;
            }
            if (differing == count) {
                continue;
            }
            pairs++;
            for (round = 0; round < 8; round++) {
                const uint32_t chosen = round % 2 ? wide : op;
                volatile int was_refused = 0;
                ir_value_t operands[6];
                ir_value_t made;
                uint32_t i;

                for (i = 0; i < count; i++) {
                    const uint32_t type = ir_op_operand_type(chosen, i);
                    operands[i] = value_of_type(type == IR_VALUE_INST ? IR_VALUE_U32X4 : type);
                }
                made = ir_make_sized(at_end(), op, wide, 0x123456789ull + (uint32_t)round, operands,
                                     count);
                check(is_made(made, chosen, operands, count) &&
                          ir_value_inst(made)->flags == 0x123456789ull + (uint32_t)round,
                      "not the size of the operands", op);
                /* Another type altogether, and two sizes at once */
                operands[differing] = value_of_type(IR_VALUE_U32X3);
                is_refusing = 1;
                if (setjmp(refused)) {
                    was_refused = 1;
                } else {
                    ir_make_sized(at_end(), op, wide, 0, operands, count);
                }
                check(was_refused, "a size there is not", op);
                if (differing + 1 < count && ir_op_operand_type(chosen, differing) ==
                                                 ir_op_operand_type(chosen, differing + 1)) {
                    was_refused = 0;
                    operands[differing] = value_of_type(ir_op_operand_type(op, differing));
                    operands[differing + 1] = value_of_type(ir_op_operand_type(wide, differing));
                    if (setjmp(refused)) {
                        was_refused = 1;
                    } else {
                        ir_make_sized(at_end(), op, wide, 0, operands, count);
                    }
                    check(was_refused, "two sizes at once", op);
                }
                is_refusing = 0;
            }
        }
    }
    check(pairs > 60, "hardly any opcodes of two sizes", IR_OP_NONE);
}

#define REFUSED(expression)                                                                        \
    do {                                                                                           \
        is_refusing = 1;                                                                           \
        if (!setjmp(refused)) {                                                                    \
            expression;                                                                            \
            check(0, "what there is not is made: " #expression, IR_OP_NONE);                       \
        }                                                                                          \
        is_refusing = 0;                                                                           \
    } while (0)

/* The opcode called @prefix, @type and, over 1, "x" and the number */
static uint32_t op_called(const char* prefix, const char* type, uint32_t number) {
    char name[80];
    uint32_t op;

    sprintf(name, number > 1 ? "%s%sx%u" : "%s%s", prefix, type, (unsigned)number);
    for (op = 0; op < DXIL_IR_OP_COUNT && strcmp(ir_op_name(op), name); op++) {
    }
    check(op < DXIL_IR_OP_COUNT, name, IR_OP_NONE);
    return op;
}

static void test_vectors(void) {
    static const uint32_t elements[2] = {IR_VALUE_U32, IR_VALUE_F32};
    static const uint32_t vectors[2][3] = {{IR_VALUE_U32X2, IR_VALUE_U32X3, IR_VALUE_U32X4},
                                           {IR_VALUE_F32X2, IR_VALUE_F32X3, IR_VALUE_F32X4}};
    static const char* const names[2] = {"U32", "F32"};
    uint32_t kind;
    uint32_t count;
    uint32_t i;

    for (kind = 0; kind < 2; kind++) {
        ir_value_t values[4];

        for (count = 2; count <= 4; count++) {
            ir_value_t vector;

            for (i = 0; i < 4; i++) {
                values[i] = value_of_type(elements[kind]);
            }
            vector = ir_make_vector(at_end(), values, count);
            check(is_made(vector, op_called("CompositeConstruct", names[kind], count), values,
                          count) &&
                      ir_value_type_of(vector) == vectors[kind][count - 2],
                  "a vector", IR_OP_NONE);
            for (i = 0; i < count; i++) {
                ir_value_t operands[2];
                ir_value_t element = ir_make_extract(at_end(), vector, i);
                operands[0] = vector;
                operands[1] = ir_value_u32(i);
                check(is_made(element, op_called("CompositeExtract", names[kind], count), operands,
                              2),
                      "an element", IR_OP_NONE);
            }
            REFUSED(ir_make_extract(at_end(), vector, count));
            values[count - 1] = value_of_type(elements[!kind]);
            REFUSED(ir_make_vector(at_end(), values, count));
        }
        values[0] = value_of_type(vectors[kind][0]);
        values[1] = value_of_type(vectors[kind][0]);
        check(is_made(ir_make_vector(at_end(), values, 2),
                      op_called("CompositeConstruct", kind ? "F32x2x2" : "U32x2x2", 1), values, 2),
              "a vector of pairs", IR_OP_NONE);
        values[2] = values[0];
        REFUSED(ir_make_vector(at_end(), values, 3));
        REFUSED(ir_make_vector(at_end(), values, 1));
    }
    REFUSED(ir_make_extract(at_end(), ir_value_u32(1), 0));

    for (i = 1; i <= 4; i++) {
        ir_value_t operands[3];
        operands[0] = ir_value_u32(3);
        operands[1] = ir_value_u32(4);
        operands[2] = value_of_type(i == 1 ? IR_VALUE_U32 : vectors[0][i - 2]);
        check(is_made(ir_make_row(at_end(), DXIL_IR_OP_LoadBufferU32, i, 7, operands, 2),
                      op_called("LoadBuffer", "U32", i), operands, 2),
              "a load of several", IR_OP_NONE);
        check(is_made(ir_make_row(at_end(), DXIL_IR_OP_StoreBufferU32, i, 7, operands, 3),
                      op_called("StoreBuffer", "U32", i), operands, 3),
              "a store of several", IR_OP_NONE);
    }
    REFUSED(ir_make_row(at_end(), DXIL_IR_OP_LoadBufferU32, 0, 0, NULL, 2));
    REFUSED(ir_make_row(at_end(), DXIL_IR_OP_LoadBufferU32, 5, 0, NULL, 2));
}

typedef struct one_case {
    uint32_t from;
    uint32_t to_bits; /* or the number format */
    int is_signed;
    const char* name;
} one_case_t;

static void test_numbers(void) {
    static const one_case_t selects[] = {{IR_VALUE_U1, 0, 0, "SelectU1"},
                                         {IR_VALUE_U32, 0, 0, "SelectU32"},
                                         {IR_VALUE_U64, 0, 0, "SelectU64"},
                                         {IR_VALUE_F32, 0, 0, "SelectF32"}};
    static const one_case_t packs[] = {{0, 0, 0, "Unorm2x16"},
                                       {0, 1, 0, "Snorm2x16"},
                                       {0, 4, 0, "Uint2x16"},
                                       {0, 5, 0, "Sint2x16"},
                                       {0, 7, 0, "Half2x16"}};
    /* A name says to, then from: unsigned, signed, float */
    static const one_case_t resized[] = {
        {IR_VALUE_U32, 8, 0, "U8U32"},   {IR_VALUE_U32, 16, 0, "U16U32"},
        {IR_VALUE_U8, 32, 0, "U32U8"},   {IR_VALUE_U16, 32, 0, "U32U16"},
        {IR_VALUE_U32, 64, 0, "U64U32"}, {IR_VALUE_U8, 32, 1, "S32S8"},
        {IR_VALUE_U16, 32, 1, "S32S16"}};
    static const one_case_t floats[] = {{IR_VALUE_F32, 16, 0, "F16F32"},
                                        {IR_VALUE_F16, 32, 0, "F32F16"},
                                        {IR_VALUE_F64, 32, 0, "F32F64"},
                                        {IR_VALUE_F32, 64, 0, "F64F32"}};
    static const one_case_t to_ints[] = {{IR_VALUE_F32, 32, 1, "S32F32"},
                                         {IR_VALUE_F64, 32, 1, "S32F64"},
                                         {IR_VALUE_F32, 32, 0, "U32F32"}};
    static const one_case_t to_floats[] = {{16, 32, 0, "F32U16"},
                                           {32, 32, 0, "F32U32"},
                                           {32, 32, 1, "F32S32"},
                                           {32, 64, 0, "F64U32"},
                                           {32, 64, 1, "F64S32"}};
    ir_value_t values[3];
    uint32_t i;

#define EACH(cases) for (i = 0; i < sizeof(cases) / sizeof((cases)[0]); i++)
    EACH(selects) {
        values[0] = value_of_type(IR_VALUE_U1);
        values[1] = value_of_type(selects[i].from);
        values[2] = value_of_type(selects[i].from);
        check(is_made(ir_make_select(at_end(), values[0], values[1], values[2]),
                      op_called("", selects[i].name, 1), values, 3),
              "a select", IR_OP_NONE);
        values[2] = value_of_type(selects[i].from == IR_VALUE_U32 ? IR_VALUE_F32 : IR_VALUE_U32);
        REFUSED(ir_make_select(at_end(), values[0], values[1], values[2]));
    }
    REFUSED(
        ir_make_select(at_end(), values[0], ir_value(IR_VALUE_U8, 1), ir_value(IR_VALUE_U8, 1)));
    EACH(packs) {
        values[0] = value_of_type(IR_VALUE_F32X2);
        check(is_made(ir_make_pack_16_16(at_end(), packs[i].to_bits, values[0]),
                      op_called("Pack", packs[i].name, 1), values, 1) &&
                  is_made(ir_make_unpack_16_16(at_end(), packs[i].to_bits, values[0]),
                          op_called("Unpack", packs[i].name, 1), values, 1),
              "two halves", IR_OP_NONE);
    }
    REFUSED(ir_make_pack_16_16(at_end(), 2, values[0]));
    REFUSED(ir_make_pack_16_16(at_end(), 6, values[0]));
    REFUSED(ir_make_unpack_16_16(at_end(), 8, values[0]));
    EACH(resized) {
        values[0] = value_of_type(resized[i].from);
        check(is_made(ir_make_int_resized(at_end(), resized[i].to_bits, resized[i].is_signed,
                                          values[0]),
                      op_called("Convert", resized[i].name, 1), values, 1),
              "a whole number of another size", IR_OP_NONE);
    }
    REFUSED(ir_make_int_resized(at_end(), 32, 0, ir_value_u32(1)));
    REFUSED(ir_make_int_resized(at_end(), 64, 1, ir_value_u32(1)));
    REFUSED(ir_make_int_resized(at_end(), 8, 0, ir_value(IR_VALUE_U8, 1)));
    EACH(floats) {
        values[0] = value_of_type(floats[i].from);
        check(is_made(ir_make_float_resized(at_end(), floats[i].to_bits, values[0]),
                      op_called("Convert", floats[i].name, 1), values, 1),
              "a float of another size", IR_OP_NONE);
    }
    REFUSED(ir_make_float_resized(at_end(), 64, ir_value(IR_VALUE_F16, 1)));
    EACH(to_ints) {
        values[0] = value_of_type(to_ints[i].from);
        check(is_made(ir_make_float_to_int(at_end(), 32, to_ints[i].is_signed, values[0]),
                      op_called("Convert", to_ints[i].name, 1), values, 1),
              "a float made a whole number", IR_OP_NONE);
    }
    REFUSED(ir_make_float_to_int(at_end(), 32, 0, ir_value(IR_VALUE_F64, 1)));
    REFUSED(ir_make_float_to_int(at_end(), 64, 1, ir_value(IR_VALUE_F32, 1)));
    EACH(to_floats) {
        values[0] = value_of_type(to_floats[i].from == 16 ? IR_VALUE_U16 : IR_VALUE_U32);
        check(is_made(ir_make_int_to_float(at_end(), to_floats[i].to_bits, to_floats[i].from,
                                           to_floats[i].is_signed, values[0]),
                      op_called("Convert", to_floats[i].name, 1), values, 1),
              "a whole number made a float", IR_OP_NONE);
    }
    REFUSED(ir_make_int_to_float(at_end(), 32, 16, 1, ir_value(IR_VALUE_U16, 1)));
    REFUSED(ir_make_int_to_float(at_end(), 64, 16, 0, ir_value(IR_VALUE_U16, 1)));

    /* What is not made at all */
    values[0] = value_of_type(IR_VALUE_U64);
    values[1] = ir_value_u32(0);
    check(is_same(values[0], ir_make_shift(at_end(), DXIL_IR_OP_ShiftLeftLogical32,
                                           DXIL_IR_OP_ShiftLeftLogical64, values[0], values[1])),
          "a shift by nothing", IR_OP_NONE);
    values[1] = ir_value_u32(3);
    check(is_made(ir_make_shift(at_end(), DXIL_IR_OP_ShiftLeftLogical32,
                                DXIL_IR_OP_ShiftLeftLogical64, values[0], values[1]),
                  DXIL_IR_OP_ShiftLeftLogical64, values, 2),
          "a shift", IR_OP_NONE);
    values[0] = value_of_type(IR_VALUE_U32);
    check(is_same(values[0], ir_make_bits(at_end(), values[0])), "a word's bits", IR_OP_NONE);
    values[0] = value_of_type(IR_VALUE_F32);
    check(is_made(ir_make_bits(at_end(), values[0]), DXIL_IR_OP_BitCastU32F32, values, 1),
          "a float's bits", IR_OP_NONE);
    REFUSED(ir_make(at_end(), DXIL_IR_OP_IAdd32, 0, values, 1));
    check(is_made(ir_make(at_end(), DXIL_IR_OP_GetScc, 0, values, 0), DXIL_IR_OP_GetScc, values, 0),
          "an instruction of no operands", IR_OP_NONE);
}

static void test_branches(void) {
    static const uint32_t asked[] = {DXIL_IR_OP_GetScc, DXIL_IR_OP_InverseBallot,
                                     DXIL_IR_OP_GetExec};
    uint32_t cond;

    check(is_same(ir_make_branch_taken(at_end(), GCN_COND_FALSE), ir_value(IR_VALUE_U1, 0)) &&
              is_same(ir_make_branch_taken(at_end(), GCN_COND_TRUE), ir_value(IR_VALUE_U1, 1)),
          "a branch that asks nothing", IR_OP_NONE);
    for (cond = GCN_COND_SCC0; cond <= GCN_COND_EXECNZ; cond++) {
        const ir_inst_t* inst = ir_value_inst(ir_make_branch_taken(at_end(), cond));

        if (cond % 2 == 0) { /* the opposite of the one after it */
            check(inst->op == DXIL_IR_OP_LogicalNot, "a branch of the opposite", IR_OP_NONE);
            inst = ir_arg_inst(&inst->args[0]);
        }
        check(inst->op == asked[cond / 2 - 1], "what a branch asks", inst->op);
        if (inst->op == DXIL_IR_OP_InverseBallot) {
            const ir_inst_t* const pair = ir_arg_inst(&ir_arg_inst(&inst->args[0])->args[0]);
            check(ir_arg_inst(&pair->args[0])->op == DXIL_IR_OP_GetVccLo &&
                      ir_arg_inst(&pair->args[1])->op == DXIL_IR_OP_GetVccHi,
                  "vcc's halves", IR_OP_NONE);
        }
    }
    REFUSED(ir_make_branch_taken(at_end(), 8));
}

static void test_names(void) {
    char name[IR_NAME_ROOM];

    check(!strcmp(ir_type_name(0, name, sizeof(name)), "Void") &&
              !strcmp(ir_type_name(IR_VALUE_F32X4, name, sizeof(name)), "F32x4") &&
              !strcmp(ir_type_name(IR_VALUE_U32 | IR_VALUE_F64, name, sizeof(name)), "U32|F64") &&
              !strcmp(ir_type_name(1u << 26, name, sizeof(name)), "StringLiteral"),
          "types' names", IR_OP_NONE);
    check(strlen(ir_type_name(~0u, name, sizeof(name))) < sizeof(name) - 1 &&
              strstr(name, "|StringLiteral"),
          "all types' names", IR_OP_NONE);
    check(!strcmp(ir_attribute_name(3, name, sizeof(name)), "RenderTarget3") &&
              !strcmp(ir_attribute_name(8, name, sizeof(name)), "Depth") &&
              !strcmp(ir_attribute_name(15, name, sizeof(name)), "Position3") &&
              !strcmp(ir_attribute_name(63, name, sizeof(name)), "Param31") &&
              !strcmp(ir_attribute_name(64, name, sizeof(name)), "ClipDistance") &&
              !strcmp(ir_attribute_name(100, name, sizeof(name)), "IsHelperInvocation") &&
              !strcmp(ir_attribute_name(20, name, sizeof(name)), "<reserved attribute 20>"),
          "attributes' names", IR_OP_NONE);
    check(!strcmp(ir_patch_name(5, name, sizeof(name)), "TessellationLodInteriorV") &&
              !strcmp(ir_patch_name(125, name, sizeof(name)), "Component119"),
          "patches' names", IR_OP_NONE);
}

/* --- Programs --- */

static ir_value_t float_value(float number) {
    uint32_t bits;
    memcpy(&bits, &number, sizeof(bits));
    return ir_value(IR_VALUE_F32, bits);
}

/* libretro/tests/dxil_ir_text_sample.irprogram.txt's program, a little more in it. Without the
 * addresses each line of an instruction begins with. */
static const char* const sample_lines[] = {
    "Block $0 predecessors []\n",
    "         Prologue\n",
    "%4     = GetAttribute Param1, #0, #0 (uses: 3)\n",
    "%5     = GetAttribute FragCoord, #1, #0 (uses: 1)\n",
    "%6     = FPMul32 %4, #0.015625 (uses: 2)\n",
    "%7     = FPOrdLessThan32 %6, %5 (uses: 1)\n",
    "%8     = ConditionRef %7 (uses: 1)\n",
    "\n",
    "Block $1 predecessors [$0]\n",
    "%9     = ConvertU32F32 %6 (uses: 1)\n",
    "%10    = ShiftLeftLogical32 %9, #4294967295 (uses: 1)\n",
    "%11    = ConvertF32U32 %10 (uses: 1)\n",
    "%12    = ReadConstBuffer (sharp_source=true, flatbuf_off_dw=0x12)  #3, #9 (uses: 0)\n",
    "\n",
    "Block $2 predecessors [$0, $1]\n",
    "%13    = Phi [ %11, {Block $1} ], [ #2, {Block $0} ] (uses: 1) (tag: VGPR3) (scc6)\n",
    "         SetAttribute RenderTarget0, %13, #0\n",
    "         SetAttribute RenderTarget0, %4, #1\n",
    "%14    = GetVirtualRegister REG7_U64 (uses: 0) (tag: REG7_U64)\n",
    "%15    = IAdd64 #18446744073709551615, #0.5<type error: F32 != U64> (uses: 0)\n",
    "         SetScalarRegister SGPR12, %16\n",
    "         Epilogue\n",
    "\n"};
static const char sample_structure[] = "Block: $0\n"
                                       "If: cond = %8, body = $1, merge = $2\n"
                                       "Block: $1\n"
                                       "EndIf: merge = $2\n"
                                       "Block: $2\n"
                                       "Return\n";

static void test_text(void) {
    ir_block_t* blocks[3];
    ir_syntax_node_t nodes[6];
    ir_text_t text;
    ir_text_t structure;
    ir_value_t values[8];
    ir_value_t outside;
    ir_inst_t* phi;
    const char* from;
    char* plain;
    char* to;
    int i;

    for (i = 0; i < 3; i++) {
        blocks[i] = ir_block_new(&pool);
    }
    block = blocks[0];
    outside = ir_make_1(at_end(), DXIL_IR_OP_GetPcLo, ir_value_u32(1));
    block = blocks[0] = ir_block_new(&pool);
    ir_block_add_next(blocks[0], blocks[1]);
    ir_block_add_next(blocks[0], blocks[2]);
    ir_block_add_next(blocks[1], blocks[2]);
    ir_make_0(at_end(), DXIL_IR_OP_Prologue);
    values[0] = ir_make_3(at_end(), DXIL_IR_OP_GetAttribute, ir_value(IR_VALUE_ATTRIBUTE, 33),
                          ir_value_u32(0), ir_value_u32(0));
    values[1] = ir_make_3(at_end(), DXIL_IR_OP_GetAttribute, ir_value(IR_VALUE_ATTRIBUTE, 78),
                          ir_value_u32(1), ir_value_u32(0));
    values[2] = ir_make_2(at_end(), DXIL_IR_OP_FPMul32, values[0], float_value(0.015625f));
    values[3] = ir_make_2(at_end(), DXIL_IR_OP_FPOrdLessThan32, values[2], values[1]);
    values[3] = ir_make_1(at_end(), DXIL_IR_OP_ConditionRef, values[3]);
    ir_value_inst(values[3])->num_uses++; /* the if's */
    ir_value_inst(values[0])->num_uses++;
    block = blocks[1];
    values[4] = ir_make_1(at_end(), DXIL_IR_OP_ConvertU32F32, values[2]);
    values[4] =
        ir_make_2(at_end(), DXIL_IR_OP_ShiftLeftLogical32, values[4], ir_value_u32(0xFFFFFFFFu));
    values[4] = ir_make_1(at_end(), DXIL_IR_OP_ConvertF32U32, values[4]);
    values[5] = ir_make_2(at_end(), DXIL_IR_OP_ReadConstBuffer, ir_value_u32(3), ir_value_u32(9));
    ir_value_inst(values[5])->flags = (uint64_t)0x12 << 48 | (uint64_t)1 << 24;
    block = blocks[2];
    phi = ir_block_insert(block, &block->inst_list, DXIL_IR_OP_Phi, 0);
    phi->flags = IR_VALUE_F32;
    phi->reg_tag[0] = IR_REG_VECTOR;
    phi->reg_tag[1] = 3;
    phi->scc_index = 6;
    ir_inst_add_phi_arg(phi, blocks[1], values[4].value_type, values[4].value_bits);
    ir_inst_add_phi_arg(phi, blocks[0], IR_VALUE_F32, float_value(2.0f).value_bits);
    ir_make_3(at_end(), DXIL_IR_OP_SetAttribute, ir_value(IR_VALUE_ATTRIBUTE, 0), ir_value_of(phi),
              ir_value_u32(0));
    ir_make_3(at_end(), DXIL_IR_OP_SetAttribute, ir_value(IR_VALUE_ATTRIBUTE, 0), values[0],
              ir_value_u32(1));
    values[6] = ir_make_1(at_end(), DXIL_IR_OP_GetVirtualRegister,
                          ir_value(IR_VALUE_VIRTUAL_REG, (uint64_t)IR_VALUE_U64 << 32 | 7));
    ir_value_inst(values[6])->reg_tag[0] = IR_REG_VIRTUAL;
    ir_value_inst(values[6])->reg_tag[1] = 7;
    ir_value_inst(values[6])->reg_tag[2] = IR_VALUE_U64;
    ir_make_2(at_end(), DXIL_IR_OP_IAdd64, ir_value_u64(~(uint64_t)0), float_value(0.5f));
    ir_make_2(at_end(), DXIL_IR_OP_SetScalarRegister, ir_value(IR_VALUE_SCALAR_REG, 12), outside);
    ir_make_0(at_end(), DXIL_IR_OP_Epilogue);

    memset(nodes, 0, sizeof(nodes));
    nodes[0].type = nodes[2].type = nodes[4].type = DXIL_IR_NODE_BLOCK;
    nodes[0].data.block = blocks[0];
    nodes[1].type = DXIL_IR_NODE_IF;
    nodes[1].data.if_node.cond = values[3];
    nodes[1].data.if_node.body = blocks[1];
    nodes[1].data.if_node.merge = blocks[2];
    nodes[2].data.block = blocks[1];
    nodes[3].type = DXIL_IR_NODE_END_IF;
    nodes[3].data.end_if.merge = blocks[2];
    nodes[4].data.block = blocks[2];
    nodes[5].type = DXIL_IR_NODE_RETURN;

    memset(&text, 0, sizeof(text));
    memset(&structure, 0, sizeof(structure));
    text.pool = structure.pool = &pool;
    ir_write_program(&text, &structure, blocks, 3, nodes, 6);
    plain = (char*)malloc(text.text_size + 1);
    for (from = text.characters, to = plain; *from;) {
        if (*from == '[' && from[17] == ']' && (from == text.characters || from[-1] == '\n')) {
            from += 19;
        }
        do {
            *to++ = *from;
        } while (*from++ != '\n');
    }
    *to = 0;
    for (from = plain, i = 0; i < (int)(sizeof(sample_lines) / sizeof(sample_lines[0])); i++) {
        const size_t length = strlen(sample_lines[i]);

        if (strncmp(from, sample_lines[i], length) != 0) {
            check(0, sample_lines[i], IR_OP_NONE);
            printf("%.120s\n", from);
            break;
        }
        from += length;
    }
    check(!*from, "more than a program's text", IR_OP_NONE);
    if (strcmp(structure.characters, sample_structure) != 0) {
        check(0, "a structure's text", IR_OP_NONE);
        printf("%s", structure.characters);
    }
    check(strlen(text.characters) == text.text_size, "the text's length", IR_OP_NONE);
    free(plain);

    /* Many times over: the text's room grows, and nothing is lost in that */
    {
        ir_block_t* many[90];
        size_t lines = 0;

        for (i = 0; i < 90; i++) {
            many[i] = blocks[i % 3];
        }
        memset(ir_scratch_take(&pool, 200000), 0, 200000);
        text.characters = NULL;
        text.text_size = text.text_capacity = 0;
        ir_write_program(&text, &structure, many, 90, nodes, 0);
        for (from = text.characters; *from; from++) {
            lines += *from == '\n';
        }
        check(text.text_size > 20000 && (size_t)(from - text.characters) == text.text_size &&
                  lines == 30 * (sizeof(sample_lines) / sizeof(sample_lines[0])),
              "a long text", IR_OP_NONE);
    }
    ir_scratch_reset(&pool);
}

#define BLOCKS_MAX 12

static void check_flat_value(const dxil_ir_program_t* flat, ir_inst_t* const* insts,
                             dxil_ir_value_t value, ir_value_t wanted, const ir_inst_t* outside) {
    if (wanted.value_type != IR_VALUE_INST) {
        check(value.type == wanted.value_type && value.payload == wanted.value_bits,
              "a constant laid flat", IR_OP_NONE);
    } else if (ir_value_inst(wanted) == outside) {
        check(value.type == DXIL_IR_TYPE_OPAQUE && value.payload == 0xFFFFFFFFu,
              "a value from outside has a number", IR_OP_NONE);
    } else {
        check(value.type == DXIL_IR_TYPE_OPAQUE && value.payload < flat->inst_count &&
                  insts[value.payload] == ir_value_inst(wanted),
              "a value laid flat", IR_OP_NONE);
    }
}

static void test_flat(void) {
    int round;

    for (round = 0; round < 300 && failures < 10; round++) {
        const uint32_t count = 1 + next_random() % BLOCKS_MAX;
        ir_block_t* blocks[BLOCKS_MAX];
        ir_inst_t* insts[BLOCKS_MAX * 20];
        ir_syntax_node_t nodes[6];
        ir_value_t outside;
        dxil_ir_program_t flat;
        uint32_t total = 0;
        uint32_t at = 0;
        uint32_t i;
        uint32_t k;

        ir_inst_pool_reset(&pool);
        memset(ir_scratch_take(&pool, 200000), 0xA5, 200000);
        ir_scratch_reset(&pool);
        block = ir_block_new(&pool);
        outside = ir_make_1(at_end(), DXIL_IR_OP_GetPcLo, ir_value_u32(1));
        for (i = 0; i < count; i++) {
            blocks[i] = ir_block_new(&pool);
        }
        for (i = 0; i < count; i++) {
            const uint32_t length = next_random() % 20;

            block = blocks[i];
            for (k = 0; k < length; k++) {
                ir_value_t a = total && next_random() % 2
                                   ? ir_value_of(insts[next_random() % total])
                                   : ir_value_u32(next_random());
                if (next_random() % 5 == 0) {
                    ir_inst_t* const phi =
                        ir_block_insert(block, &block->inst_list, DXIL_IR_OP_Phi, 0);
                    phi->flags = IR_VALUE_U32;
                    ir_inst_add_phi_arg(phi, blocks[next_random() % count], a.value_type,
                                        a.value_bits);
                    /* Its own, which comes no sooner than it does */
                    ir_inst_add_phi_arg(phi, blocks[next_random() % count], IR_VALUE_INST,
                                        (uint64_t)(uintptr_t)phi);
                    insts[total++] = phi;
                } else {
                    a = ir_make_2(at_end(), DXIL_IR_OP_IAdd32, a,
                                  next_random() % 30 ? ir_value_u32(k) : outside);
                    ir_value_inst(a)->flags = (uint64_t)k << 32 | total;
                    insts[total++] = ir_value_inst(a);
                }
            }
        }
        memset(nodes, 0, sizeof(nodes));
        nodes[0].type = DXIL_IR_NODE_BLOCK;
        nodes[0].data.block = blocks[0];
        nodes[1].type = DXIL_IR_NODE_IF;
        nodes[1].data.if_node.cond = total ? ir_value_of(insts[total - 1]) : outside;
        nodes[1].data.if_node.body = blocks[count / 2];
        nodes[1].data.if_node.merge = blocks[count - 1];
        nodes[2].type = DXIL_IR_NODE_LOOP;
        nodes[2].data.loop.body = blocks[0];
        nodes[2].data.loop.continue_block = blocks[count / 3];
        nodes[2].data.loop.merge = blocks[count - 1];
        nodes[3].type = DXIL_IR_NODE_REPEAT;
        nodes[3].data.repeat.cond = outside;
        nodes[3].data.repeat.loop_header = blocks[count / 2];
        nodes[3].data.repeat.merge = blocks[count - 1];
        nodes[4].type = DXIL_IR_NODE_BREAK;
        nodes[4].data.break_node.cond = ir_value(IR_VALUE_U1, 1);
        nodes[4].data.break_node.merge = blocks[count - 1];
        nodes[4].data.break_node.skip = blocks[count / 2];
        nodes[5].type = DXIL_IR_NODE_END_IF;
        nodes[5].data.end_if.merge = ir_block_new(&pool); /* one the program has not */

        memset(&flat, 0, sizeof(flat));
        dxil_flatten(&flat, blocks, count, nodes, 6);
        check(flat.block_count == count && flat.inst_count == total && flat.node_count == 6,
              "how much is laid flat", IR_OP_NONE);
        for (i = 0; i < count; i++) {
            check(flat.blocks[i].first_inst == at, "a block's first instruction", IR_OP_NONE);
            at += flat.blocks[i].inst_count;
        }
        check(at == total, "the blocks' instructions", IR_OP_NONE);
        check((const char*)ir_scratch_take(&pool, 8) >= (const char*)(flat.args + flat.arg_count),
              "the operands' room", IR_OP_NONE);
        check(!total || insts[total - 1]->mark <= pool.last_mark, "a number that is given again",
              IR_OP_NONE);
        at = 0;
        for (i = 0; i < total; i++) {
            const dxil_ir_inst_t* const inst = &flat.insts[i];
            const int is_phi = insts[i]->op == DXIL_IR_OP_Phi;

            check(inst->opcode == insts[i]->op && inst->first_arg == at &&
                      inst->arg_count == (is_phi ? 4 : 2) && inst->type == IR_VALUE_U32 &&
                      inst->flags == (is_phi ? 0 : i),
                  "an instruction laid flat", IR_OP_NONE);
            for (k = 0; k < insts[i]->num_args; k++) {
                if (is_phi) {
                    check(flat.args[at].type == DXIL_IR_TYPE_VOID &&
                              flat.args[at].payload < count &&
                              blocks[flat.args[at].payload] == ir_inst_phi_blocks(insts[i])[k],
                          "where a phi's value comes from", IR_OP_NONE);
                    at++;
                }
                check_flat_value(&flat, insts, flat.args[at++], ir_arg_value(insts[i], k),
                                 ir_value_inst(outside));
            }
        }
        check(flat.arg_count == at, "the operands laid flat", IR_OP_NONE);
        check(flat.nodes[0].block == 0 && flat.nodes[1].block == count / 2 &&
                  flat.nodes[1].merge == count - 1 && flat.nodes[2].block == 0 &&
                  flat.nodes[2].other == count / 3 && flat.nodes[2].merge == count - 1 &&
                  flat.nodes[3].block == count / 2 && flat.nodes[3].merge == count - 1 &&
                  flat.nodes[4].merge == count - 1 && flat.nodes[4].other == count / 2 &&
                  flat.nodes[5].merge == 0xFFFFFFFFu,
              "the nodes' blocks", IR_OP_NONE);
        check_flat_value(&flat, insts, flat.nodes[1].condition, nodes[1].data.if_node.cond,
                         ir_value_inst(outside));
        check_flat_value(&flat, insts, flat.nodes[3].condition, outside, ir_value_inst(outside));
        check_flat_value(&flat, insts, flat.nodes[4].condition, nodes[4].data.break_node.cond,
                         ir_value_inst(outside));
        ir_scratch_reset(&pool);
    }
}

/* A compute shader of nothing: a container, the same in memory used before; and refusals */
static void test_translate(void) {
    ir_syntax_node_t nodes[2];
    dxil_ir_program_t flat;
    dxil_translation_t translation;
    char reason[DXIL_REASON_ROOM];
    uint8_t* first = NULL;
    size_t first_size = 0;
    int round;

    for (round = 0; round < 3; round++) {
        ir_inst_pool_reset(&pool);
        memset(ir_scratch_take(&pool, 250000), round * 0x55, 250000);
        ir_scratch_reset(&pool);
        block = ir_block_new(&pool);
        ir_make_0(at_end(), DXIL_IR_OP_Prologue);
        ir_make_0(at_end(), DXIL_IR_OP_Epilogue);
        memset(nodes, 0, sizeof(nodes));
        nodes[0].type = DXIL_IR_NODE_BLOCK;
        nodes[0].data.block = block;
        nodes[1].type = DXIL_IR_NODE_RETURN;
        memset(&flat, 0, sizeof(flat));
        dxil_flatten(&flat, &block, 1, nodes, 2);
        flat.stage = DXIL_SHADER_COMPUTE;
        flat.user_data_buffer = DXIL_IR_NO_BUFFER;
        flat.group_size[0] = flat.group_size[1] = flat.group_size[2] = 1;
        if (!dxil_translate(&translation, &flat, &pool)) {
            dxil_translation_refusal(&translation, &flat, reason);
            check(0, reason, IR_OP_NONE);
            return;
        }
        if (!first) {
            first_size = translation.container_size;
            first = (uint8_t*)malloc(first_size);
            memcpy(first, translation.container, first_size);
        }
        check(translation.container_size == first_size &&
                  memcmp(first, translation.container, first_size) == 0,
              "what was in the memory before is in the container", IR_OP_NONE);
        ir_scratch_reset(&pool);
        flat.group_size[1] = 4096;
        dxil_flatten(&flat, &block, 1, nodes, 2);
        check(!dxil_translate(&translation, &flat, &pool) && !translation.container,
              "a group of 4096 threads is taken", IR_OP_NONE);
        dxil_translation_refusal(&translation, &flat, reason);
        check(!strcmp(reason, "refused GroupSize 1 4096 1"), reason, IR_OP_NONE);
        flat.group_size[1] = 1;
        ir_make_1(at_end(), DXIL_IR_OP_GetPcLo, ir_value_u32(1));
        dxil_flatten(&flat, &block, 1, nodes, 2);
        check(!dxil_translate(&translation, &flat, &pool), "an instruction there is not",
              IR_OP_NONE);
        dxil_translation_refusal(&translation, &flat, reason);
        check(!strcmp(reason, "refused GetPcLo at instruction 2"), reason, IR_OP_NONE);
    }
    free(first);
}

int main(void) {
    int round;

    for (round = 0; round < 20 && !failures; round++) {
        ir_inst_pool_reset(&pool);
        block = ir_block_new(&pool);
        test_sized();
        test_vectors();
        test_numbers();
        test_branches();
        test_text();
    }
    test_names();
    test_flat();
    test_translate();
    ir_inst_pool_free(&pool);
    if (failures) {
        return 1;
    }
    printf("ir_make_test: ok\n");
    return 0;
}
