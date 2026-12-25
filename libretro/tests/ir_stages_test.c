/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* What the recompiler makes of the memory the stages of the console's pipeline hand their
 * outputs on through (stages.h).
 *
 * Accesses of a tessellation's memory are made up with every way to get to its parts, and the
 * control point, attribute and component they become are held against those the address was
 * made for. Copy shaders are put together, read, and taken for what a geometry shader writes. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common/c_bridge.h"
#include "shader_recompiler/backend/dxil/dxil_ir.h"
#include "shader_recompiler/backend/dxil/dxil_ir_opcodes.h"
#include "shader_recompiler/ir/passes/fold_constants.h"
#include "shader_recompiler/ir/passes/resources.h"
#include "shader_recompiler/ir/passes/stages.h"

#define PATCHES 9u
#define POINTS 3u
#define CONSTANTS_REGISTER 4u
#define THREAD 2u

static ir_inst_pool_t pool;
static ir_block_t block;
static ir_block_t* blocks[1];
static uint32_t random_state = 0x1234567u;
static int failures;

void c_unreachable(const char* file, int line, const char* func, const char* msg) {
    printf("ir_stages_test: %s:%d: %s: %s\n", file, line, func, msg);
    exit(1);
}

void c_assert_fail(const char* file, int line, const char* func, const char* msg) {
    c_unreachable(file, line, func, msg);
}

void c_log(enum c_log_class log_class, enum c_log_level level, const char* func, const char* fmt,
           ...) {
    (void)log_class;
    (void)level;
    (void)func;
    (void)fmt;
}

static uint32_t next_random(uint32_t below) {
    random_state ^= random_state << 13;
    random_state ^= random_state >> 17;
    random_state ^= random_state << 5;
    return (random_state >> 4) % below;
}

static void check(int is_right, const char* what, unsigned long which) {
    if (!is_right && failures++ < 20) {
        printf("ir_stages_test: %s (%lu)\n", what, which);
    }
}

static ir_place_t at_end(void) {
    ir_place_t place;

    place.block = &block;
    place.before = &block.inst_list;
    return place;
}

static ir_value_t one(uint32_t op, ir_value_t a) {
    return ir_make_1(at_end(), op, a);
}

static ir_value_t two(uint32_t op, ir_value_t a, ir_value_t b) {
    return ir_make_2(at_end(), op, a, b);
}

static ir_value_t add(ir_value_t a, ir_value_t b) {
    return next_random(2) ? two(DXIL_IR_OP_IAdd32, a, b) : two(DXIL_IR_OP_IAdd32, b, a);
}

static ir_value_t attribute(uint32_t which) {
    return ir_make_attribute_u32(at_end(), which, 0);
}

static void begin(void) {
    ir_inst_pool_reset(&pool);
    ir_block_init(&block, &pool);
    blocks[0] = &block;
    ir_make_0(at_end(), DXIL_IR_OP_Prologue);
    one(DXIL_IR_OP_SetExec, ir_value(IR_VALUE_U1, 1));
}

/* The last instruction that is a @op, or the one before it with @skip 1 */
static ir_inst_t* last_of(uint32_t op, uint32_t skip) {
    list_hook_t* hook;

    for (hook = block.inst_list.prev; hook != &block.inst_list; hook = hook->prev) {
        if (ir_inst_of(hook)->op == op && skip-- == 0) {
            return ir_inst_of(hook);
        }
    }
    return NULL;
}

static uint32_t count_of(uint32_t op) {
    uint32_t count = 0;

    while (last_of(op, count)) {
        count++;
    }
    return count;
}

/* A whole number a program works out. What only runs know: thread 2, and patch 5 of those the
 * console has at a time, which a host's shader is not to ask for. */
static uint32_t work_out(ir_value_t value) {
    const ir_inst_t* const inst = ir_value_inst(value);
    uint32_t a;
    uint32_t b;

    if (!inst) {
        return (uint32_t)value.value_bits;
    }
    if (inst->op == DXIL_IR_OP_GetAttributeU32) {
        if (inst->args[0].value_bits == IR_ATTRIBUTE_INVOCATION_ID) {
            return THREAD;
        }
        check(inst->args[0].value_bits == IR_ATTRIBUTE_BASE_VERTEX, "a number the host has not",
              (unsigned long)inst->args[0].value_bits);
        return 1; /* stands for an index the shader works out */
    }
    a = work_out(ir_arg_value(inst, 0));
    b = inst->num_args > 1 ? work_out(ir_arg_value(inst, 1)) : 0;
    switch (inst->op) {
    case DXIL_IR_OP_IAdd32:
        return a + b;
    case DXIL_IR_OP_IMul32:
        return a * b;
    case DXIL_IR_OP_UDiv32:
        return a / b;
    case DXIL_IR_OP_UMod32:
        return a % b;
    case DXIL_IR_OP_BitwiseAnd32:
        return a & b;
    case DXIL_IR_OP_ShiftRightLogical32:
        return a >> (b & 31);
    case DXIL_IR_OP_BitFieldUExtract:
        return a >> b & (((uint32_t)1 << inst->args[2].value_bits) - 1);
    default:
        printf("ir_stages_test: operation %lu is not one it knows\n", (unsigned long)inst->op);
        exit(1);
    }
}

/* --- Tessellation --- */

typedef struct tess_case {
    ir_tess_info_t info;
    uint32_t patch_bytes; /* that the hull shader writes for the patch */
    int is_through_table;
} tess_case_t;

static ir_value_t tess_constant(const tess_case_t* tess, uint32_t which) {
    ir_value_t first;
    ir_value_t sharp;

    if (tess->is_through_table) {
        first =
            two(DXIL_IR_OP_CompositeConstructU32x2,
                one(DXIL_IR_OP_GetUserData, ir_value(IR_VALUE_SCALAR_REG, CONSTANTS_REGISTER)),
                one(DXIL_IR_OP_GetUserData, ir_value(IR_VALUE_SCALAR_REG, CONSTANTS_REGISTER + 1)));
        first = two(DXIL_IR_OP_ReadConst, first, ir_value_u32(20));
    } else {
        first = one(DXIL_IR_OP_GetUserData, ir_value(IR_VALUE_SCALAR_REG, CONSTANTS_REGISTER));
    }
    sharp = ir_make_4(at_end(), DXIL_IR_OP_CompositeConstructU32x4, first, ir_value_u32(0),
                      ir_value_u32(0), ir_value_u32(0));
    return two(DXIL_IR_OP_ReadConstBuffer, sharp, ir_value_u32(which));
}

/* A product with 24 bits of each, or all of them, one a constant */
static ir_value_t product(ir_value_t a, uint32_t factor) {
    ir_value_t other = ir_value_u32(factor);

    if (next_random(2)) {
        a = ir_make_3(at_end(), DXIL_IR_OP_BitFieldUExtract, a, ir_value_u32(0), ir_value_u32(24));
        other = ir_make_3(at_end(), DXIL_IR_OP_BitFieldUExtract, other, ir_value_u32(0),
                          ir_value_u32(24));
    }
    return next_random(2) ? two(DXIL_IR_OP_IMul32, a, other) : two(DXIL_IR_OP_IMul32, other, a);
}

static ir_value_t hull_register(uint32_t first, uint32_t width) {
    return ir_make_3(at_end(), DXIL_IR_OP_BitFieldUExtract,
                     attribute(IR_ATTRIBUTE_PACKED_HULL_INVOCATION), ir_value_u32(first),
                     ir_value_u32(width));
}

/* The address of a word of part @region (0: read, 1: written, 2: for the patch), of point
 * @point, as a compiler might work it out */
static ir_value_t tess_address(const tess_case_t* tess, uint32_t region, ir_value_t point,
                               uint32_t offset) {
    const uint32_t input_bytes = tess->info.input_stride * POINTS;
    const uint32_t output_bytes = tess->info.output_stride * POINTS;
    const ir_value_t patch = tess->info.is_hull ? hull_register(0, 8) : ir_value_u32(0);
    ir_value_t address = ir_value_u32(offset);

    if (region == 0) {
        address = add(address, product(patch, input_bytes));
        address =
            add(address, next_random(2) ? two(DXIL_IR_OP_IMul32, point, tess_constant(tess, 0))
                                        : product(point, tess->info.input_stride));
    } else if (region == 1) {
        address = add(address, next_random(2) ? tess_constant(tess, 3)
                                              : product(tess_constant(tess, 2), input_bytes));
        address = add(address, product(patch, output_bytes));
        address =
            add(address, next_random(2) ? two(DXIL_IR_OP_IMul32, point, tess_constant(tess, 1))
                                        : product(point, tess->info.output_stride));
    } else {
        if (tess->info.is_passthrough) {
            address = add(address, product(tess_constant(tess, 2), input_bytes));
        } else if (next_random(2)) {
            address = add(address, tess_constant(tess, 5));
        } else {
            /* One read of how many patches there are, for both parts */
            const ir_value_t patches = tess_constant(tess, 2);

            address = add(address, product(patches, input_bytes));
            address = add(address, product(patches, output_bytes));
        }
        address = add(address, product(patch, tess->patch_bytes));
    }
    return address;
}

static const char* lower(const tess_case_t* tess) {
    ir_tess_sharp_t sharp;
    const char* wrong = ir_find_tess_constants(blocks, 1, &sharp);

    if (!wrong) {
        check(sharp.pointer_register ==
                      (tess->is_through_table ? CONSTANTS_REGISTER : IR_TESS_NO_POINTER) &&
                  sharp.word_offset == (tess->is_through_table ? 20u : CONSTANTS_REGISTER),
              "where the constants are", sharp.word_offset);
        wrong = ir_resolve_tess_constants(blocks, 1, &sharp, &tess->info);
    }
    if (!wrong) {
        ir_fold_constants(&block.inst_list);
        wrong = ir_lower_tessellation(blocks, 1, &tess->info);
    }
    return wrong;
}

static void test_tessellation(uint32_t round) {
    tess_case_t tess;
    const uint32_t region = next_random(3);
    const uint32_t word_count = 1 + next_random(2);
    const int is_known_point = (int)next_random(2);
    const ir_inst_t* made;
    ir_value_t point;
    ir_value_t address;
    uint32_t stride;
    uint32_t offset;
    uint32_t wanted_point;
    uint32_t i;
    int is_store;
    const char* wrong;

    memset(&tess, 0, sizeof(tess));
    tess.info.is_hull = (int)next_random(2);
    tess.info.input_stride = 16 * (1 + next_random(4));
    tess.info.output_stride = 16 * (1 + next_random(4));
    tess.info.is_passthrough = tess.info.is_hull && region != 1 && next_random(3) == 0;
    if (tess.info.is_passthrough) {
        tess.info.output_stride = tess.info.input_stride;
    }
    tess.info.outer_count = 4;
    tess.info.inner_count = 2;
    tess.patch_bytes = 16 * (1 + next_random(3));
    tess.info.patch_words = tess.patch_bytes / 4;
    tess.is_through_table = (int)next_random(2);
    if (region == 0 && !tess.info.is_hull) {
        return;
    }
    is_store = tess.info.is_hull && (region == 2 || (region == 1 && next_random(2)));
    stride = region == 0   ? tess.info.input_stride
             : region == 1 ? tess.info.output_stride
                           : tess.patch_bytes;
    offset = next_random(stride / 4 / word_count) * word_count * 4;

    begin();
    tess_constant(&tess, 6); /* one that stays where it is */
    point = is_known_point ? ir_value_u32(1) : attribute(IR_ATTRIBUTE_BASE_VERTEX);
    wanted_point = 1;
    if (is_store || (tess.info.is_hull && next_random(3) == 0)) {
        point = hull_register(8, 5);
        wanted_point = tess.info.is_passthrough ? 0 : THREAD;
    }
    address = tess_address(&tess, region, point, offset);
    if (region != 2 && offset + 16 < stride && next_random(2)) {
        /* An attribute by an index: the next one */
        address = add(address, product(attribute(IR_ATTRIBUTE_BASE_VERTEX), 16));
        offset += 16;
    }
    if (region == 0 && !ir_value_inst(address)) {
        return;
    }
    if (region == 0) {
        /* The constants have to be found: another access is for that */
        two(DXIL_IR_OP_WriteSharedU32,
            add(ir_value_u32(0), tess_constant(&tess, tess.info.is_passthrough ? 2 : 5)),
            ir_value_u32(0));
    }
    if (is_store) {
        two(word_count == 2 ? DXIL_IR_OP_WriteSharedU64 : DXIL_IR_OP_WriteSharedU32, address,
            word_count == 2 ? ir_value_u64(0x0000006500000064u) : ir_value_u32(100));
    } else {
        const ir_value_t read =
            one(word_count == 2 ? DXIL_IR_OP_LoadSharedU64 : DXIL_IR_OP_LoadSharedU32, address);

        one(word_count == 2 ? DXIL_IR_OP_UnpackUint2x32 : DXIL_IR_OP_BitCastF32U32, read);
    }
    wrong = lower(&tess);
    if (wrong) {
        printf("ir_stages_test: %s\n", wrong);
        check(0, "a program it has to know", round);
        return;
    }
    check(count_of(DXIL_IR_OP_LoadSharedU32) + count_of(DXIL_IR_OP_LoadSharedU64) +
                  count_of(DXIL_IR_OP_WriteSharedU32) + count_of(DXIL_IR_OP_WriteSharedU64) ==
              0,
          "an access left", round);
    for (i = 0; i < word_count; i++) {
        const uint32_t word = offset / 4 + i;

        if (region == 2) {
            made =
                last_of(is_store ? DXIL_IR_OP_SetPatch : DXIL_IR_OP_GetPatch, word_count - 1 - i);
            check(made && made->args[0].value_type == IR_VALUE_PATCH &&
                      made->args[0].value_bits == IR_PATCH_COMPONENT_0 + word,
                  "a number for the patch", round);
            continue;
        }
        made = last_of(is_store                           ? DXIL_IR_OP_SetTcsGenericAttribute
                       : region == 1 && tess.info.is_hull ? DXIL_IR_OP_ReadTcsGenericOuputAttribute
                                                          : DXIL_IR_OP_GetTessGenericAttribute,
                       word_count - 1 - i);
        if (!made) {
            check(0, "what an access becomes", round);
            continue;
        }
        check(work_out(ir_arg_value(made, 1)) == word / 4, "an access's attribute", round);
        check(work_out(ir_arg_value(made, 2)) == word % 4, "an access's component", round);
        if (!is_store) {
            check(work_out(ir_arg_value(made, 0)) == wanted_point, "an access's point", round);
        }
    }
    if (tess.info.is_passthrough) {
        check(count_of(DXIL_IR_OP_SetTcsGenericAttribute) == tess.info.input_stride / 4,
              "control points given on", round);
    }
}

static ir_inst_t* store_factors(uint32_t word_count, uint32_t first) {
    ir_value_t numbers[4];
    ir_value_t data;
    ir_value_t address;
    ir_inst_t* store;
    uint32_t i;

    for (i = 0; i < 4; i++) {
        numbers[i] = ir_value_u32(200 + i);
    }
    data = word_count == 1   ? numbers[0]
           : word_count == 2 ? two(DXIL_IR_OP_CompositeConstructU32x2, numbers[0], numbers[1])
           : word_count == 3 ? ir_make_3(at_end(), DXIL_IR_OP_CompositeConstructU32x3, numbers[0],
                                         numbers[1], numbers[2])
                             : ir_make_4(at_end(), DXIL_IR_OP_CompositeConstructU32x4, numbers[0],
                                         numbers[1], numbers[2], numbers[3]);
    address = ir_make_3(at_end(), DXIL_IR_OP_CompositeConstructU32x3, ir_value_u32(0),
                        ir_value_u32(4), attribute(IR_ATTRIBUTE_TESS_FACTORS_BASE));
    store = ir_value_inst(ir_make_3(at_end(), DXIL_IR_OP_StoreBufferU32 + word_count - 1,
                                    ir_value_u32(0), address, data));
    store->flags = IR_BUFFER_OFFSET | (uint64_t)(first * 4 - 4) << 2;
    return store;
}

static void test_factors(void) {
    static const uint8_t wanted[3][6] = {
        {0, 1, 9, 9, 9, 9}, {0, 1, 2, 4, 9, 9}, {0, 1, 2, 3, 4, 5}};
    static const uint8_t outer[3] = {2, 3, 4};
    static const uint8_t inner[3] = {0, 1, 2};
    ir_tess_info_t info;
    uint32_t domain;
    uint32_t word_count;
    uint32_t first;
    uint32_t i;

    memset(&info, 0, sizeof(info));
    info.is_hull = 1;
    for (domain = 0; domain < 3; domain++) {
        info.outer_count = outer[domain];
        info.inner_count = inner[domain];
        for (word_count = 1; word_count <= 4; word_count++) {
            for (first = 1; first < 7; first++) {
                const char* wrong;

                begin();
                store_factors(word_count, first);
                wrong = ir_lower_tessellation(blocks, 1, &info);
                if (first + word_count > (uint32_t)outer[domain] + inner[domain]) {
                    check(wrong != NULL, "a factor too many", first);
                    continue;
                }
                check(!wrong && count_of(DXIL_IR_OP_SetPatch) == word_count, "factors", first);
                for (i = 0; !wrong && i < word_count; i++) {
                    const ir_inst_t* const made = last_of(DXIL_IR_OP_SetPatch, word_count - 1 - i);

                    check(made->args[0].value_bits == wanted[domain][first + i] &&
                              ir_arg_inst(&made->args[1])->args[0].value_bits == 200 + i,
                          "a factor's place", first + i);
                }
            }
        }
    }
}

static void test_tessellation_odds(void) {
    tess_case_t tess;
    ir_value_t address;
    ir_value_t phi;
    ir_inst_t* read;

    memset(&tess, 0, sizeof(tess));
    tess.info.input_stride = tess.info.output_stride = 32;
    tess.info.patch_words = 8;
    tess.patch_bytes = 32;
    /* A number of the patch's that the shader works out which: each there is is a candidate */
    begin();
    address = add(tess_constant(&tess, 5), product(attribute(IR_ATTRIBUTE_BASE_VERTEX), 4));
    read = ir_value_inst(one(DXIL_IR_OP_LoadSharedU32, address));
    one(DXIL_IR_OP_BitCastF32U32, ir_value_of(read));
    check(!lower(&tess) && count_of(DXIL_IR_OP_GetPatch) == 8 &&
              count_of(DXIL_IR_OP_SelectF32) == 8,
          "a number of the patch's by its index", 0);
    /* An address in one part or in another */
    begin();
    phi = ir_make_0(at_end(), DXIL_IR_OP_Phi);
    ir_value_inst(phi)->flags = IR_VALUE_U32;
    address = tess_constant(&tess, 3);
    ir_inst_add_phi_arg(ir_value_inst(phi), &block, address.value_type, address.value_bits);
    address = tess_constant(&tess, 2);
    ir_inst_add_phi_arg(ir_value_inst(phi), &block, address.value_type, address.value_bits);
    one(DXIL_IR_OP_LoadSharedU32, phi);
    check(lower(&tess) != NULL, "an access in one part or another", 0);
    /* None that is worked out with the constants */
    begin();
    one(DXIL_IR_OP_LoadSharedU32, attribute(IR_ATTRIBUTE_BASE_VERTEX));
    check(lower(&tess) != NULL, "no constants", 0);
}

/* --- Rings --- */

static uint32_t s_op2(uint32_t op, uint32_t to, uint32_t a, uint32_t b) {
    return 0x80000000u | op << 23 | to << 16 | b << 8 | a;
}

/* A copy shader for @word_count words of @vertex_count vertices each, and what it means */
static uint32_t make_copy_shader(uint32_t* code, uint32_t vertex_count, uint32_t word_count) {
    uint32_t count = 0;
    uint32_t i;

    code[count++] = 0xBEEB03FFu;
    code[count++] = 16;
    for (i = 0; i < word_count; i++) {
        const uint32_t offset = i * vertex_count * 64;
        const uint32_t high = offset & ~0xFFFu;
        /* A register, VCC or M0 */
        static const uint8_t registers[4] = {2, 106, 107, 124};
        const uint32_t to = registers[next_random(4)];
        uint32_t scalar = 128;

        if (high) {
            scalar = to;
            switch (next_random(5)) {
            case 0: /* s_movk_i32, and s_addk_i32 */
                code[count++] = 0xB0000000u | to << 16 | (high >> 1);
                code[count++] = 0xB0000000u | 15u << 23 | to << 16 | (high >> 1);
                break;
            case 1: /* s_mov_b32 of a literal */
                code[count++] = 0xBE800000u | to << 16 | 3u << 8 | 255;
                code[count++] = high;
                break;
            case 2: /* s_mov_b32 and s_lshl_b32 of constants */
                code[count++] = 0xBE800000u | 3u << 16 | 3u << 8 | (128 + (high >> 12));
                code[count++] = s_op2(30, to, 3, 128 + 12);
                break;
            case 3: /* two added, one of them there before */
                code[count++] = 0xBE800000u | to << 16 | 3u << 8 | 255;
                code[count++] = high - 64;
                code[count++] = s_op2(next_random(2) ? 0 : 2, to, to, 128 + 64);
                break;
            default: /* s_lshl_b32 of constants */
                code[count++] = s_op2(30, to, 128 + (high >> 12), 128 + 12);
            }
        }
        code[count++] = 0xE0000000u | 12u << 18 | 1u << 12 | (offset & 0xFFF);
        code[count++] = scalar << 24 | (i % 200 + 1) << 8;
    }
    for (i = 0; i < word_count; i += 4) {
        const uint32_t left = word_count - i < 4 ? word_count - i : 4;

        code[count++] =
            0xF8000000u | (i ? 31 + i / 4 : IR_ATTRIBUTE_POSITION_0) << 4 | ((1u << left) - 1);
        code[count++] = (i + 1) | (i + 2) << 8 | (i + 3) << 16 | (i + 4) << 24;
    }
    code[count++] = 0xBF810000u;
    return count;
}

static void test_copy_shader(void) {
    static uint32_t code[1024];
    gcn_copy_shader_t shader;
    uint32_t round;

    for (round = 0; round < 200; round++) {
        const uint32_t vertex_count = 1 + next_random(6);
        const uint32_t word_count = 2 + next_random(60);
        const uint32_t count = make_copy_shader(code, vertex_count, word_count);
        uint32_t i;

        check(gcn_copy_shader_parse(&shader, code, count), "a copy shader", round);
        check(shader.vertex_count == vertex_count && shader.load_count == word_count &&
                  shader.word_count == word_count && shader.parameter_count == (word_count - 1) / 4,
              "a copy shader's counts", round);
        for (i = 0; i < word_count; i++) {
            const gcn_copy_word_t* const word =
                gcn_copy_shader_find(&shader, i * vertex_count * 64);

            check(word && word->component == i % 4 &&
                      word->attribute ==
                          (i < 4 ? IR_ATTRIBUTE_POSITION_0 : IR_ATTRIBUTE_PARAMETER_0 + i / 4 - 1),
                  "a copy shader's word", i);
        }
        check(!gcn_copy_shader_find(&shader, 4), "a word that is not there", round);
    }
    /* A load from an offset that comes from elsewhere is left out, the rest is read */
    code[0] = 0xBEEB03FFu;
    code[1] = 16;
    code[2] = 0xE0000000u | 12u << 18 | 1u << 12;
    code[3] = 128u << 24 | 1u << 8;
    code[4] = 0xE0000000u | 12u << 18 | 1u << 12;
    code[5] = 9u << 24 | 2u << 8;
    code[6] = 0xF8000000u | IR_ATTRIBUTE_POSITION_0 << 4 | 3u;
    code[7] = 1u | 2u << 8;
    code[8] = 0xBF810000u;
    check(gcn_copy_shader_parse(&shader, code, 9) && shader.unknown_count == 1 &&
              shader.unknown_code == code[5] && shader.word_count == 1 &&
              gcn_copy_shader_find(&shader, 0),
          "a load from nobody knows where", 0);
    code[0] = 0;
    check(!gcn_copy_shader_parse(&shader, code, 1), "no copy shader", 0);
}

static ir_inst_t* store_ring(uint32_t offset, uint32_t number, uint64_t flags) {
    ir_inst_t* const store =
        ir_value_inst(ir_make_3(at_end(), DXIL_IR_OP_StoreBufferU32, ir_value_u32(0),
                                ir_value_u32(0), ir_value_u32(number)));

    store->flags = flags | (uint64_t)offset << 2;
    return store;
}

#define RING (IR_BUFFER_SYSTEM_COHERENT | IR_BUFFER_GLOBALLY_COHERENT)

static int is_set(const ir_inst_t* inst, uint32_t which, uint32_t component, uint32_t number) {
    return inst && inst->op == DXIL_IR_OP_SetAttribute && inst->args[0].value_bits == which &&
           inst->args[2].value_bits == component &&
           ir_arg_inst(&inst->args[1])->args[0].value_bits == number;
}

static void test_rings(void) {
    static uint32_t code[256];
    static const uint8_t outputs[12] = {IR_OUTPUT_NONE, IR_OUTPUT_POINT_SIZE,
                                        IR_OUTPUT_CLIP_DISTANCE_0 + 5, IR_OUTPUT_EDGE_FLAG};
    gcn_copy_shader_t copy;
    ir_geometry_info_t geometry;
    ir_inst_t* inst;
    ir_inst_t* other;
    ir_value_t address;
    uint32_t vertex;
    uint32_t word;

    /* A vertex shader's outputs, for a hull shader and for a geometry shader */
    begin();
    two(DXIL_IR_OP_WriteSharedU64, ir_value_u32(40), ir_value_u64(0x0000000200000001u));
    check(!ir_lower_local_outputs(blocks, 1) && count_of(DXIL_IR_OP_SetAttribute) == 2,
          "outputs for a hull shader", 0);
    inst = last_of(DXIL_IR_OP_SetAttribute, 0);
    check(inst->args[0].value_bits == IR_ATTRIBUTE_PARAMETER_0 + 2 && inst->args[2].value_bits == 3,
          "the second of two outputs", 0);
    begin();
    two(DXIL_IR_OP_WriteSharedU32, ir_value_u32(32 * 16), ir_value_u32(1));
    check(ir_lower_local_outputs(blocks, 1) != NULL, "an output past the last", 0);
    begin();
    inst = store_ring(8, 7, RING);
    other = store_ring(16 + 16 + 4, 8, RING);
    check(!ir_lower_export_ring(blocks, 1, 16) && is_set(inst, IR_ATTRIBUTE_POSITION_0, 2, 7) &&
              is_set(other, IR_ATTRIBUTE_PARAMETER_0 + 1, 1, 8),
          "outputs for a geometry shader", 0);
    inst = store_ring(64, 7, RING);
    other = store_ring(0, 7, IR_BUFFER_SYSTEM_COHERENT);
    check(ir_lower_export_ring(blocks, 1, 16) != NULL && other->op == DXIL_IR_OP_StoreBufferU32,
          "an output past its vertex, and a store of the shader's own", 0);
    /* A geometry shader's */
    check(gcn_copy_shader_parse(&copy, code, make_copy_shader(code, 3, 10)), "a copy shader", 0);
    memset(&geometry, 0, sizeof(geometry));
    geometry.copy = &copy;
    geometry.outputs = outputs;
    geometry.vertex_count = 3;
    geometry.vertex_words = 10;
    begin();
    address = ir_make_3(at_end(), DXIL_IR_OP_CompositeConstructU32x3, ir_value_u32(0),
                        ir_value_u32(8), ir_value_u32(9 * 256));
    inst = ir_value_inst(two(DXIL_IR_OP_LoadBufferU32, ir_value_u32(0), address));
    inst->flags = RING | IR_BUFFER_OFFSET;
    check(!ir_lower_geometry_rings(blocks, 1, &geometry) && inst->op == DXIL_IR_OP_BitCastU32F32,
          "a geometry shader's input", 0);
    inst = ir_arg_inst(&inst->args[0]);
    check(inst->op == DXIL_IR_OP_GetAttribute &&
              inst->args[0].value_bits == IR_ATTRIBUTE_PARAMETER_0 + 1 &&
              inst->args[1].value_bits == 1 && inst->args[2].value_bits == 2,
          "which input of which vertex", 0);
    for (word = 0; word < 10; word++) {
        for (vertex = 0; vertex < 3; vertex++) {
            begin();
            store_ring((word * 3 + vertex) * 4, 50 + word, RING);
            check(!ir_lower_geometry_rings(blocks, 1, &geometry) &&
                      is_set(last_of(DXIL_IR_OP_SetAttribute, 0),
                             word < 4 ? IR_ATTRIBUTE_POSITION_0
                                      : IR_ATTRIBUTE_PARAMETER_0 + word / 4 - 1,
                             word % 4, 50 + word),
                  "a geometry shader's output", word * 10 + vertex);
        }
    }
    /* An output nobody reads from the ring is let go of */
    begin();
    store_ring(20 * 4 * 3, 50, RING);
    geometry.vertex_words = 40;
    check(!ir_lower_geometry_rings(blocks, 1, &geometry) &&
              count_of(DXIL_IR_OP_SetAttribute) == 0 && count_of(DXIL_IR_OP_StoreBufferU32) == 0,
          "an output the copy shader has not", 0);
    geometry.vertex_words = 10;
    /* The components of the second position */
    begin();
    check(ir_export_position(at_end(), IR_ATTRIBUTE_POSITION_0 + 1, 0, ir_value_u32(0), outputs) &&
              count_of(DXIL_IR_OP_SetAttribute) == 0,
          "a component nothing takes", 0);
    check(ir_export_position(at_end(), IR_ATTRIBUTE_POSITION_0 + 1, 1, ir_value_u32(0), outputs) &&
              last_of(DXIL_IR_OP_SetAttribute, 0)->args[0].value_bits == IR_ATTRIBUTE_POINT_SIZE,
          "a point's size", 0);
    check(ir_export_position(at_end(), IR_ATTRIBUTE_POSITION_0 + 1, 2, ir_value_u32(0), outputs) &&
              last_of(DXIL_IR_OP_SetAttribute, 0)->args[0].value_bits ==
                  IR_ATTRIBUTE_CLIP_DISTANCE &&
              last_of(DXIL_IR_OP_SetAttribute, 0)->args[2].value_bits == 5,
          "a clip distance", 0);
    check(!ir_export_position(at_end(), IR_ATTRIBUTE_POSITION_0 + 1, 3, ir_value_u32(0), outputs),
          "an edge's flag, which the host has not", 0);
}

/* --- Clipping --- */

static void test_clipping(void) {
    ir_inst_t* inst;
    ir_inst_t* user;
    uint32_t i;

    begin();
    for (i = 0; i < 4; i++) {
        ir_make_3(at_end(), DXIL_IR_OP_SetAttribute,
                  ir_value(IR_VALUE_ATTRIBUTE, IR_ATTRIBUTE_POSITION_0),
                  ir_value(IR_VALUE_F32, 10 + i), ir_value_u32(i));
        if (i == 2) {
            ir_lower_clip_planes(blocks, 1, 0x3F, 8);
            check(count_of(DXIL_IR_OP_SetAttribute) == 3, "planes for half a position", 0);
        }
    }
    ir_lower_clip_planes(blocks, 1, 0x21, 8);
    inst = last_of(DXIL_IR_OP_SetAttribute, 0);
    check(count_of(DXIL_IR_OP_SetAttribute) == 6 &&
              inst->args[0].value_bits == IR_ATTRIBUTE_CLIP_DISTANCE &&
              inst->args[2].value_bits == 5 &&
              last_of(DXIL_IR_OP_SetAttribute, 1)->args[2].value_bits == 0,
          "the distances to two planes", 0);
    inst = ir_arg_inst(&inst->args[1]);
    check(inst->op == DXIL_IR_OP_FPFma32 && inst->args[0].value_bits == 13 &&
              last_of(DXIL_IR_OP_LoadBufferF32x4, 0)->args[1].value_bits == 20 &&
              last_of(DXIL_IR_OP_LoadBufferF32x4, 0)->args[0].value_bits == 8,
          "how one is worked out", 0);
    /* A draw's first vertex and instance out of a buffer */
    begin();
    check(!ir_lower_draw_start(blocks, 1, 3), "a shader that asks for neither", 0);
    user = ir_value_inst(one(DXIL_IR_OP_BitCastF32U32, attribute(IR_ATTRIBUTE_BASE_INSTANCE)));
    check(ir_lower_draw_start(blocks, 1, 3) &&
              ir_arg_inst(&user->args[0])->op == DXIL_IR_OP_LoadBufferU32 &&
              ir_arg_inst(&user->args[0])->args[0].value_bits == 3 &&
              ir_arg_inst(&user->args[0])->args[1].value_bits == 1 &&
              ir_arg_inst(&user->args[0])->args[1].value_type == IR_VALUE_U32,
          "a draw's first instance", 0);
    /* Pixels dropped, before the shader's own code */
    begin();
    inst = ir_value_inst(ir_make_0(at_end(), DXIL_IR_OP_Discard));
    ir_discard_by_distances(&block, 40, 4);
    check(count_of(DXIL_IR_OP_DiscardCond) == 4 &&
              ir_inst_of(inst->hook.prev)->op == DXIL_IR_OP_DiscardCond &&
              last_of(DXIL_IR_OP_GetAttribute, 0)->args[1].value_bits == 3,
          "pixels dropped by distances", 0);
}

int main(void) {
    uint32_t i;

    memset(&pool, 0, sizeof(pool));
    for (i = 0; i < 20000; i++) {
        test_tessellation(i);
    }
    test_factors();
    test_tessellation_odds();
    test_copy_shader();
    test_rings();
    test_clipping();
    ir_inst_pool_free(&pool);
    if (failures) {
        printf("ir_stages_test: %d failures\n", failures);
        return 1;
    }
    printf("ir_stages_test: ok\n");
    return 0;
}
