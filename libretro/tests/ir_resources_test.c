/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The recompiler's work on buffers, images and samplers (resources.h).
 *
 * Reads and writes of a buffer by every format, swizzle and way to address it are worked out by
 * this file's own interpreter and held against plain C that does what the console's GPU does.
 * What a shader does to a descriptor is made up the way the games' compiler writes it, and has
 * to be found. The operands of a sample are numbered, and each has to come out in its place. */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common/c_bridge.h"
#include "shader_recompiler/backend/dxil/dxil_ir.h"
#include "shader_recompiler/backend/dxil/dxil_ir_opcodes.h"
#include "shader_recompiler/ir/passes/resources.h"

#define MEMORY_BYTES 32768u
#define THREAD_ID 5u
#define NONE ir_value(IR_VALUE_NONE, 0)

static ir_inst_pool_t pool;
static ir_block_t block;
static ir_block_t* blocks[1];
static uint8_t memory[MEMORY_BYTES];
static uint8_t expected_memory[MEMORY_BYTES];
static uint32_t random_state = 0x2545F491u;
static int failures;

void c_unreachable(const char* file, int line, const char* func, const char* msg) {
    printf("ir_resources_test: %s:%d: %s: %s\n", file, line, func, msg);
    exit(1);
}

void c_log(enum c_log_class log_class, enum c_log_level level, const char* func, const char* fmt,
           ...) {
    (void)log_class;
    (void)level;
    (void)func;
    (void)fmt;
}

static uint32_t next_random(void) {
    random_state ^= random_state << 13;
    random_state ^= random_state >> 17;
    random_state ^= random_state << 5;
    return random_state >> 4;
}

static void check(int is_right, const char* what, unsigned long which) {
    if (!is_right && failures++ < 20) {
        printf("ir_resources_test: %s (%lu)\n", what, which);
    }
}

static uint32_t float_bits(float number) {
    uint32_t bits;

    memcpy(&bits, &number, 4);
    return bits;
}

static float bits_float(uint32_t bits) {
    float number;

    memcpy(&number, &bits, 4);
    return number;
}

static ir_value_t f32(float number) {
    return ir_value(IR_VALUE_F32, float_bits(number));
}

static ir_place_t at_end(void) {
    ir_place_t place;

    place.block = &block;
    place.before = &block.inst_list;
    return place;
}

static void begin(void) {
    ir_inst_pool_reset(&pool);
    ir_block_init(&block, &pool);
    blocks[0] = &block;
}

static ir_inst_t* make_n(uint32_t op, const ir_value_t* operands, uint32_t count, uint64_t flags) {
    ir_inst_t* const inst = ir_block_insert(&block, &block.inst_list, op, count);
    uint32_t i;

    for (i = 0; i < count; i++) {
        ir_arg_init(&inst->args[i], operands[i].value_type, operands[i].value_bits);
    }
    inst->flags = flags;
    return inst;
}

static ir_value_t vector4(uint32_t op, ir_value_t a, ir_value_t b, ir_value_t c, ir_value_t d) {
    return ir_make_4(at_end(), op, a, b, c, d);
}

/* --- Formats in plain C --- */

typedef struct packed_format {
    uint8_t format;
    uint8_t bytes;
    uint8_t count;
    uint8_t widths[4];
} packed_format_t;

static const packed_format_t packed_formats[] = {{IR_FORMAT_8, 1, 1, {8, 0, 0, 0}},
                                                 {IR_FORMAT_8_8, 2, 2, {8, 8, 0, 0}},
                                                 {IR_FORMAT_8_8_8_8, 4, 4, {8, 8, 8, 8}},
                                                 {IR_FORMAT_16, 2, 1, {16, 0, 0, 0}},
                                                 {IR_FORMAT_16_16, 4, 2, {16, 16, 0, 0}},
                                                 {IR_FORMAT_16_16_16_16, 8, 4, {16, 16, 16, 16}},
                                                 {IR_FORMAT_2_10_10_10, 4, 4, {10, 10, 10, 2}},
                                                 {IR_FORMAT_32, 4, 1, {32, 0, 0, 0}},
                                                 {IR_FORMAT_32_32, 8, 2, {32, 32, 0, 0}},
                                                 {IR_FORMAT_32_32_32, 12, 3, {32, 32, 32, 0}},
                                                 {IR_FORMAT_32_32_32_32, 16, 4, {32, 32, 32, 32}}};

static int32_t sign_extend(uint32_t bits, uint32_t width) {
    const uint32_t sign = (uint32_t)1 << (width - 1);

    return (int32_t)((bits ^ sign) - sign);
}

/* The bits a component of a shader's has for @bits of the format */
static uint32_t decode_number(uint32_t bits, uint32_t width, uint32_t number_format) {
    float most;
    float number;

    if (width == 32 || number_format == IR_NUMBER_UINT) {
        return bits;
    }
    most = (float)(((uint32_t)1 << (width - (number_format == IR_NUMBER_SNORM))) - 1);
    if (number_format == IR_NUMBER_SINT) {
        return (uint32_t)sign_extend(bits, width);
    }
    if (number_format == IR_NUMBER_UNORM) {
        return float_bits((float)bits / most);
    }
    number = (float)sign_extend(bits, width) / most;
    return float_bits(number < -1.0f ? -1.0f : number);
}

static uint32_t encode_number(uint32_t bits, uint32_t width, uint32_t number_format) {
    const uint32_t mask = width == 32 ? 0xFFFFFFFFu : ((uint32_t)1 << width) - 1;
    float number = bits_float(bits);

    if (width == 32 || number_format == IR_NUMBER_UINT || number_format == IR_NUMBER_SINT) {
        return bits & mask;
    }
    if (number_format == IR_NUMBER_UNORM) {
        number = number < 0.0f ? 0.0f : number > 1.0f ? 1.0f : number;
        return (uint32_t)floor(number * (float)mask + 0.5);
    }
    number = number < -1.0f ? -1.0f : number > 1.0f ? 1.0f : number;
    return (uint32_t)(int32_t)floor(number * (float)(mask >> 1) + 0.5) & mask;
}

static uint32_t convert_read(uint32_t bits, uint32_t conversion) {
    switch (conversion) {
    case IR_CONVERT_UINT_TO_USCALED:
        return float_bits((float)bits);
    case IR_CONVERT_SINT_TO_SSCALED:
        return float_bits((float)(int32_t)bits);
    case IR_CONVERT_UNORM_TO_UBNORM:
        return float_bits(bits_float(bits) * 2.0f - 1.0f);
    case IR_CONVERT_SINT8_TO_SNORM_NZ:
        return float_bits((float)(int32_t)(bits * 2 + 1) / 255.0f);
    case IR_CONVERT_SINT16_TO_SNORM_NZ:
        return float_bits((float)(int32_t)(bits * 2 + 1) / 65535.0f);
    case IR_CONVERT_UINT32_TO_UNORM:
        return float_bits((float)bits / 4294967296.0f);
    default:
        return bits;
    }
}

/* --- Working out what a program made --- */

typedef struct numbers {
    uint32_t n[4];
} numbers_t;

static uint32_t read_memory(uint32_t offset, uint32_t bytes) {
    uint32_t value = 0;
    uint32_t i;

    if (offset + bytes > MEMORY_BYTES) {
        c_unreachable(__FILE__, __LINE__, "read_memory", "past the end");
    }
    for (i = 0; i < bytes; i++) {
        value |= (uint32_t)memory[offset + i] << (8 * i);
    }
    return value;
}

static void write_memory(uint8_t* to, uint32_t offset, uint32_t bytes, uint32_t value) {
    uint32_t i;

    if (offset + bytes > MEMORY_BYTES) {
        c_unreachable(__FILE__, __LINE__, "write_memory", "past the end");
    }
    for (i = 0; i < bytes; i++) {
        to[offset + i] = (uint8_t)(value >> (8 * i));
    }
}

static numbers_t work_out(ir_value_t value);
static uint32_t number_of(ir_value_t value, uint32_t index);

static numbers_t unpack(uint32_t bits, uint32_t width, uint32_t count, uint32_t number_format) {
    numbers_t result;
    uint32_t i;

    memset(&result, 0, sizeof(result));
    for (i = 0; i < count; i++) {
        const uint32_t own = width == 10 && i == 3 ? 2 : width;

        result.n[i] =
            decode_number(bits >> (i * width) & (((uint32_t)1 << own) - 1), own, number_format);
    }
    return result;
}

static numbers_t pack(numbers_t from, uint32_t width, uint32_t count, uint32_t number_format) {
    numbers_t result;
    uint32_t i;

    memset(&result, 0, sizeof(result));
    for (i = 0; i < count; i++) {
        const uint32_t own = width == 10 && i == 3 ? 2 : width;

        result.n[0] |= encode_number(from.n[i], own, number_format) << (i * width);
    }
    return result;
}

#define PACKS(name, width, count)                                                                  \
    case DXIL_IR_OP_UnpackUnorm##name:                                                             \
        return unpack(a.n[0], width, count, IR_NUMBER_UNORM);                                      \
    case DXIL_IR_OP_UnpackSnorm##name:                                                             \
        return unpack(a.n[0], width, count, IR_NUMBER_SNORM);                                      \
    case DXIL_IR_OP_UnpackUint##name:                                                              \
        return unpack(a.n[0], width, count, IR_NUMBER_UINT);                                       \
    case DXIL_IR_OP_UnpackSint##name:                                                              \
        return unpack(a.n[0], width, count, IR_NUMBER_SINT);                                       \
    case DXIL_IR_OP_PackUnorm##name:                                                               \
        return pack(a, width, count, IR_NUMBER_UNORM);                                             \
    case DXIL_IR_OP_PackSnorm##name:                                                               \
        return pack(a, width, count, IR_NUMBER_SNORM);                                             \
    case DXIL_IR_OP_PackUint##name:                                                                \
        return pack(a, width, count, IR_NUMBER_UINT);                                              \
    case DXIL_IR_OP_PackSint##name:                                                                \
        return pack(a, width, count, IR_NUMBER_SINT)

static numbers_t work_out_inst(const ir_inst_t* inst) {
    numbers_t a;
    numbers_t b;
    numbers_t c;
    numbers_t r;
    uint32_t i;

    memset(&a, 0, sizeof(a));
    b = c = r = a;
    if (inst->num_args > 0) {
        a = work_out(ir_arg_value(inst, 0));
    }
    if (inst->num_args > 1) {
        b = work_out(ir_arg_value(inst, 1));
    }
    if (inst->num_args > 2) {
        c = work_out(ir_arg_value(inst, 2));
    }
    switch (inst->op) {
        PACKS(4x8, 8, 4);
        PACKS(2x16, 16, 2);
        PACKS(2_10_10_10, 10, 4);
    case DXIL_IR_OP_LaneId:
        r.n[0] = THREAD_ID;
        break;
    case DXIL_IR_OP_IAdd32:
        r.n[0] = a.n[0] + b.n[0];
        break;
    case DXIL_IR_OP_IMul32:
        r.n[0] = a.n[0] * b.n[0];
        break;
    case DXIL_IR_OP_UDiv32:
        r.n[0] = a.n[0] / b.n[0];
        break;
    case DXIL_IR_OP_UMod32:
        r.n[0] = a.n[0] % b.n[0];
        break;
    case DXIL_IR_OP_ShiftRightLogical32:
        r.n[0] = a.n[0] >> (b.n[0] & 31);
        break;
    case DXIL_IR_OP_BitCastU32F32:
    case DXIL_IR_OP_BitCastF32U32:
    case DXIL_IR_OP_ConvertU32U8:
    case DXIL_IR_OP_ConvertU32U16:
        return a;
    case DXIL_IR_OP_ConvertU8U32:
        r.n[0] = a.n[0] & 0xFF;
        break;
    case DXIL_IR_OP_ConvertU16U32:
        r.n[0] = a.n[0] & 0xFFFF;
        break;
    case DXIL_IR_OP_ConvertF32U32:
        r.n[0] = float_bits((float)a.n[0]);
        break;
    case DXIL_IR_OP_ConvertF32S32:
        r.n[0] = float_bits((float)(int32_t)a.n[0]);
        break;
    case DXIL_IR_OP_ConvertU32F32: {
        const float number = bits_float(a.n[0]);

        r.n[0] = number >= 4294967296.0f ? 0xFFFFFFFFu : number > 0.0f ? (uint32_t)number : 0;
        break;
    }
    case DXIL_IR_OP_ConvertS32F32:
        r.n[0] = (uint32_t)(int32_t)bits_float(a.n[0]);
        break;
    case DXIL_IR_OP_FPAdd32:
        r.n[0] = float_bits(bits_float(a.n[0]) + bits_float(b.n[0]));
        break;
    case DXIL_IR_OP_FPSub32:
        r.n[0] = float_bits(bits_float(a.n[0]) - bits_float(b.n[0]));
        break;
    case DXIL_IR_OP_FPMul32:
        r.n[0] = float_bits(bits_float(a.n[0]) * bits_float(b.n[0]));
        break;
    case DXIL_IR_OP_FPDiv32:
        r.n[0] = float_bits(bits_float(a.n[0]) / bits_float(b.n[0]));
        break;
    case DXIL_IR_OP_FPPow:
        r.n[0] = float_bits((float)pow(bits_float(a.n[0]), bits_float(b.n[0])));
        break;
    case DXIL_IR_OP_FPOrdGreaterThan32:
        r.n[0] = bits_float(a.n[0]) > bits_float(b.n[0]);
        break;
    case DXIL_IR_OP_SelectF32:
        r.n[0] = a.n[0] ? b.n[0] : c.n[0];
        break;
    case DXIL_IR_OP_FPClamp32: {
        const float number = bits_float(a.n[0]);

        r.n[0] = number < bits_float(b.n[0])   ? b.n[0]
                 : number > bits_float(c.n[0]) ? c.n[0]
                                               : a.n[0];
        break;
    }
    case DXIL_IR_OP_CompositeConstructU32x2:
    case DXIL_IR_OP_CompositeConstructF32x2:
    case DXIL_IR_OP_CompositeConstructU32x3:
    case DXIL_IR_OP_CompositeConstructF32x3:
    case DXIL_IR_OP_CompositeConstructU32x4:
    case DXIL_IR_OP_CompositeConstructF32x4:
        for (i = 0; i < inst->num_args; i++) {
            r.n[i] = number_of(ir_arg_value(inst, i), 0);
        }
        break;
    case DXIL_IR_OP_CompositeExtractU32x2:
    case DXIL_IR_OP_CompositeExtractF32x2:
    case DXIL_IR_OP_CompositeExtractF32x3:
    case DXIL_IR_OP_CompositeExtractU32x4:
    case DXIL_IR_OP_CompositeExtractF32x4:
        r.n[0] = a.n[b.n[0]];
        break;
    case DXIL_IR_OP_LoadBufferU8:
        r.n[0] = read_memory(b.n[0], 1);
        break;
    case DXIL_IR_OP_LoadBufferU16:
        r.n[0] = read_memory(b.n[0] * 2, 2);
        break;
    case DXIL_IR_OP_LoadBufferU32:
    case DXIL_IR_OP_LoadBufferF32:
    case DXIL_IR_OP_LoadBufferU32x2:
    case DXIL_IR_OP_LoadBufferF32x2:
    case DXIL_IR_OP_LoadBufferF32x3:
    case DXIL_IR_OP_LoadBufferF32x4: {
        const uint32_t count =
            inst->op == DXIL_IR_OP_LoadBufferF32x4                                             ? 4
            : inst->op == DXIL_IR_OP_LoadBufferF32x3                                           ? 3
            : inst->op == DXIL_IR_OP_LoadBufferF32x2 || inst->op == DXIL_IR_OP_LoadBufferU32x2 ? 2
                                                                                               : 1;

        for (i = 0; i < count; i++) {
            r.n[i] = read_memory((b.n[0] + i) * 4, 4);
        }
        break;
    }
    default:
        printf("ir_resources_test: operation %lu is not one it knows\n", (unsigned long)inst->op);
        exit(1);
    }
    return r;
}

static numbers_t work_out(ir_value_t value) {
    numbers_t result;

    if (value.value_type == IR_VALUE_INST) {
        return work_out_inst(ir_value_inst(value));
    }
    memset(&result, 0, sizeof(result));
    result.n[0] = (uint32_t)value.value_bits;
    return result;
}

static uint32_t number_of(ir_value_t value, uint32_t index) {
    const numbers_t numbers = work_out(value);

    return numbers.n[index];
}

/* Does the stores of the block */
static uint32_t run_stores(void) {
    uint32_t stores = 0;
    list_hook_t* hook;

    for (hook = block.inst_list.next; hook != &block.inst_list; hook = hook->next) {
        const ir_inst_t* const inst = ir_inst_of(hook);
        numbers_t data;
        uint32_t address;
        uint32_t count = 0;
        uint32_t bytes = 4;
        uint32_t i;

        switch (inst->op) {
        case DXIL_IR_OP_StoreBufferU8:
            count = bytes = 1;
            break;
        case DXIL_IR_OP_StoreBufferU16:
            count = 1;
            bytes = 2;
            break;
        case DXIL_IR_OP_StoreBufferU32:
        case DXIL_IR_OP_StoreBufferF32:
            count = 1;
            break;
        case DXIL_IR_OP_StoreBufferU32x2:
        case DXIL_IR_OP_StoreBufferF32x2:
            count = 2;
            break;
        case DXIL_IR_OP_StoreBufferF32x3:
            count = 3;
            break;
        case DXIL_IR_OP_StoreBufferF32x4:
            count = 4;
            break;
        default:
            continue;
        }
        stores++;
        address = number_of(ir_arg_value(inst, 1), 0);
        data = work_out(ir_arg_value(inst, 2));
        for (i = 0; i < count; i++) {
            write_memory(memory, (address + i) * bytes, bytes, data.n[i]);
        }
    }
    return stores;
}

/* --- Buffers --- */

static uint32_t select_number(const uint32_t* numbers, uint32_t selector) {
    return selector >= 4 ? numbers[selector - 4] : selector == 1 ? float_bits(1.0f) : 0;
}

/* An address operand whose numbers are constants or, with @is_known 0, results */
static ir_value_t number_operand(uint32_t number, int is_known) {
    return is_known ? ir_value_u32(number)
                    : ir_make_1(at_end(), DXIL_IR_OP_BitCastU32F32, ir_value(IR_VALUE_F32, number));
}

static void test_buffer(uint32_t round) {
    static const uint8_t swizzles[4][4] = {{4, 5, 6, 7}, {6, 5, 4, 7}, {4, 0, 1, 1}, {7, 6, 5, 4}};
    const packed_format_t* const packed =
        &packed_formats[round % (sizeof(packed_formats) / sizeof(packed_formats[0]))];
    const int is_store = (int)(next_random() & 1);
    const uint32_t unit = packed->bytes == 1 || packed->bytes == 2 ? packed->bytes : 4;
    ir_buffer_view_t view;
    ir_value_t operands[3];
    ir_value_t data[4];
    uint32_t shader_numbers[4];
    uint32_t file_numbers[4];
    uint32_t index = next_random() % 20;
    uint32_t register_offset = next_random() % 16 * unit;
    uint32_t scalar_offset = next_random() % 3 * 16;
    uint32_t inst_offset = next_random() % 32 * unit;
    uint64_t flags = (uint64_t)inst_offset << 2;
    uint32_t place;
    uint32_t offset = inst_offset + scalar_offset;
    uint32_t bit = 0;
    uint32_t i;
    ir_inst_t* inst;
    ir_inst_t* user;

    begin();
    memset(&view, 0, sizeof(view));
    view.format.data_format = packed->format;
    view.format.number_format = packed->widths[0] == 32
                                    ? IR_NUMBER_UINT + next_random() % 2
                                    : (next_random() % 2 ? IR_NUMBER_UINT : 0) + next_random() % 2;
    memcpy(view.format.selectors, swizzles[next_random() % 4], 4);
    if (view.format.number_format == IR_NUMBER_UINT) {
        view.format.conversion = next_random() % 2 ? IR_CONVERT_UINT_TO_USCALED : IR_CONVERT_NONE;
        if (packed->widths[0] == 32 && next_random() % 2) {
            view.format.conversion = IR_CONVERT_UINT32_TO_UNORM;
        }
    } else if (view.format.number_format == IR_NUMBER_SINT) {
        view.format.conversion = next_random() % 2 ? IR_CONVERT_SINT_TO_SSCALED : IR_CONVERT_NONE;
        if (packed->widths[0] == 8 || packed->widths[0] == 16) {
            view.format.conversion = packed->widths[0] == 8 ? IR_CONVERT_SINT8_TO_SNORM_NZ
                                                            : IR_CONVERT_SINT16_TO_SNORM_NZ;
        }
    } else if (view.format.number_format == IR_NUMBER_UNORM && next_random() % 2) {
        view.format.conversion = IR_CONVERT_UNORM_TO_UBNORM;
    }
    view.stride = next_random() % 40;
    view.is_swizzled = next_random() % 4 == 0;
    view.adds_thread_id = next_random() % 5 == 0;
    view.index_stride = 8u << next_random() % 3;
    view.element_size = 4u << next_random() % 3;
    if (view.is_swizzled) {
        view.stride = (next_random() % 3 + 1) * view.element_size;
    }
    if (next_random() % 4) {
        flags |= IR_BUFFER_INDEX;
    } else {
        index = 0;
    }
    if (next_random() % 2) {
        flags |= IR_BUFFER_OFFSET;
        offset += register_offset;
    }
    /* What the console works out */
    place = index + (view.adds_thread_id ? THREAD_ID : 0);
    if (view.is_swizzled) {
        place = (place / view.index_stride * view.stride +
                 offset / view.element_size * view.element_size) *
                    view.index_stride +
                place % view.index_stride * view.element_size + offset % view.element_size;
    } else {
        place = place * view.stride + offset;
    }
    place = place / unit * unit;

    for (i = 0; i < 4; i++) {
        shader_numbers[i] =
            view.format.conversion == IR_CONVERT_NONE && view.format.number_format >= IR_NUMBER_UINT
                ? next_random()
                : float_bits((float)(int32_t)(next_random() % 512) / 256.0f - 1.0f);
        data[i] = ir_make_1(at_end(), DXIL_IR_OP_BitCastF32U32, ir_value_u32(shader_numbers[i]));
    }
    operands[0] = ir_value_u32(77);
    operands[1] = ir_make_3(at_end(), DXIL_IR_OP_CompositeConstructU32x3, number_operand(index, 0),
                            number_operand(register_offset, 0),
                            number_operand(scalar_offset, (int)(next_random() & 1)));
    operands[2] = vector4(DXIL_IR_OP_CompositeConstructF32x4, data[0], data[1], data[2], data[3]);
    inst = make_n(is_store ? DXIL_IR_OP_StoreBufferFormatF32 : DXIL_IR_OP_LoadBufferFormatF32,
                  operands, is_store ? 3 : 2, flags);
    user = make_n(DXIL_IR_OP_CompositeConstructF32x4, data, 4, 0);
    for (i = 0; i < 4 && !is_store; i++) {
        const ir_value_t component =
            ir_make_2(ir_place_before(user), DXIL_IR_OP_CompositeExtractF32x4, ir_value_of(inst),
                      ir_value_u32(i));

        ir_inst_set_arg(user, i, component.value_type, component.value_bits);
    }
    check(ir_patch_buffer(inst, 3, &view), "a format it has to know", round);

    for (i = 0; i < MEMORY_BYTES; i++) {
        memory[i] = (uint8_t)next_random();
    }
    if (!is_store) {
        const numbers_t got = work_out(ir_value_of(user));

        memset(file_numbers, 0, sizeof(file_numbers));
        for (i = 0; i < packed->count; i++) {
            const uint32_t width = packed->widths[i];
            const uint32_t bytes = width == 32 ? 4 : packed->bytes < 4 ? packed->bytes : 4;
            const uint32_t word = read_memory(place + bit / 32 * 4, bytes);
            const uint32_t bits =
                width == 32 ? word : word >> bit % 32 & (((uint32_t)1 << width) - 1);

            file_numbers[i] = convert_read(decode_number(bits, width, view.format.number_format),
                                           view.format.conversion);
            bit += width;
        }
        for (i = 0; i < 4; i++) {
            check(got.n[i] == select_number(file_numbers, view.format.selectors[i]),
                  "a component read from a buffer", round * 10ul + i);
        }
        return;
    }
    memcpy(expected_memory, memory, sizeof(memory));
    check(run_stores() == 1, "one store for one", round);
    /* What is written reads back as what the shader had, as far as the format goes */
    for (i = 0; i < packed->count; i++) {
        const uint32_t width = packed->widths[i];
        const uint32_t bytes = width == 32 ? 4 : packed->bytes < 4 ? packed->bytes : 4;
        const uint32_t at = place + bit / 32 * 4;
        const uint32_t mask = (width == 32 ? 0xFFFFFFFFu : ((uint32_t)1 << width) - 1) << bit % 32;
        const uint32_t word = read_memory(at, bytes);
        const uint32_t bits = (word & mask) >> bit % 32;
        const uint32_t selector = ir_inverse_selector(view.format.selectors, i);
        const uint32_t number = selector ? shader_numbers[selector - 4] : 0;
        const uint32_t back = convert_read(decode_number(bits, width, view.format.number_format),
                                           view.format.conversion);

        if (view.format.conversion == IR_CONVERT_NONE &&
            view.format.number_format >= IR_NUMBER_UINT) {
            check(bits == encode_number(number, width, view.format.number_format),
                  "a whole number written", round * 10ul + i);
        } else if (width != 2) {
            float wanted = bits_float(number);
            float room = 2.1f / 255.0f;

            if (view.format.number_format == IR_NUMBER_UNORM && !view.format.conversion) {
                wanted = wanted < 0.0f ? 0.0f : wanted;
            }
            if (view.format.conversion == IR_CONVERT_UINT_TO_USCALED ||
                view.format.conversion == IR_CONVERT_SINT_TO_SSCALED) {
                room = 1.0f;
                wanted = view.format.conversion == IR_CONVERT_UINT_TO_USCALED && wanted < 0.0f
                             ? 0.0f
                             : wanted;
            } else if (view.format.conversion == IR_CONVERT_UINT32_TO_UNORM) {
                wanted = wanted < 0.0f ? 0.0f : wanted;
            }
            check(fabs(bits_float(back) - wanted) <= room, "a number written", round * 10ul + i);
        }
        /* and nothing else is touched */
        write_memory(expected_memory, at, bytes, word);
        bit += width;
    }
    check(memcmp(memory, expected_memory, sizeof(memory)) == 0, "a store past its place", round);
}

static void test_buffer_odds(void) {
    ir_buffer_view_t view;
    ir_value_t operands[2];
    ir_inst_t* inst;
    ir_inst_t* user;

    /* A buffer that is not there gives zeroes */
    begin();
    memset(&view, 0, sizeof(view));
    operands[0] = ir_value_u32(0);
    operands[1] = ir_make_3(at_end(), DXIL_IR_OP_CompositeConstructU32x3, ir_value_u32(1),
                            ir_value_u32(2), ir_value_u32(3));
    inst = make_n(DXIL_IR_OP_LoadBufferFormatF32, operands, 2, IR_BUFFER_INDEX);
    operands[0] = ir_value_of(inst);
    operands[1] = ir_value_u32(2);
    user = make_n(DXIL_IR_OP_CompositeExtractF32x4, operands, 2, 0);
    check(ir_patch_buffer(inst, 1, &view) && number_of(ir_value_of(user), 0) == 0,
          "a buffer that is not there", 0);
    /* A constant buffer keeps its address, in words */
    operands[0] = ir_value_u32(0);
    operands[1] = ir_value_u32(9);
    inst = make_n(DXIL_IR_OP_ReadConstBuffer, operands, 2, 0);
    check(ir_patch_buffer(inst, 6, &view) && inst->args[0].value_bits == 6 &&
              inst->args[1].value_bits == 9,
          "a constant buffer", 0);
}

/* --- Descriptors --- */

static ir_value_t user_data(uint32_t reg) {
    return ir_make_1(at_end(), DXIL_IR_OP_GetUserData, ir_value(IR_VALUE_SCALAR_REG, reg));
}

static ir_value_t pair(uint32_t op, ir_value_t a, ir_value_t b) {
    return next_random() & 1 ? ir_make_2(at_end(), op, a, b) : ir_make_2(at_end(), op, b, a);
}

static ir_value_t sharp_4(uint32_t reg) {
    return vector4(DXIL_IR_OP_CompositeConstructU32x4, user_data(reg), user_data(reg + 1),
                   user_data(reg + 2), user_data(reg + 3));
}

static ir_inst_t* use_buffer(ir_value_t sharp) {
    ir_value_t operands[2];

    operands[0] = sharp;
    operands[1] = ir_value_u32(0);
    return make_n(DXIL_IR_OP_ReadConstBuffer, operands, 2, 0);
}

static void replace_word(ir_value_t sharp, uint32_t index, ir_value_t word) {
    ir_inst_set_arg(ir_value_inst(sharp), index, word.value_type, word.value_bits);
}

static void test_buffer_sharps(void) {
    ir_inst_t* through;
    ir_resource_t* found;
    ir_sharp_fetch_t fetch;
    ir_value_t sharp;
    ir_value_t word;

    begin();
    use_buffer(sharp_4(4));
    /* A stride put into word 1, through a read of the first lane */
    sharp = sharp_4(8);
    word = pair(DXIL_IR_OP_BitwiseOr32, user_data(9), ir_value_u32(0x400000));
    replace_word(sharp, 1, ir_make_1(at_end(), DXIL_IR_OP_ReadFirstLane, word));
    use_buffer(sharp);
    /* Records made bytes */
    sharp = sharp_4(8);
    replace_word(sharp, 1, pair(DXIL_IR_OP_BitwiseAnd32, user_data(9), ir_value_u32(0xFFFF)));
    replace_word(
        sharp, 2,
        ir_make_2(at_end(), DXIL_IR_OP_ShiftLeftLogical32, user_data(10), ir_value_u32(4)));
    use_buffer(sharp);
    /* One behind the program */
    sharp = vector4(DXIL_IR_OP_CompositeConstructU32x4, ir_value_u32(0), ir_value_u32(0),
                    ir_value_u32(64), ir_value_u32(0x1234));
    word = ir_make_1(at_end(), DXIL_IR_OP_GetPcLo, ir_value_u32(100));
    replace_word(sharp, 0, pair(DXIL_IR_OP_IAdd32, word, ir_value_u32(20)));
    replace_word(sharp, 1, ir_make_1(at_end(), DXIL_IR_OP_BitCastU32F32, f32(1.0f)));
    use_buffer(sharp);
    /* A constant before words 1 to 3 of the user data: they look like one run from word 0 */
    sharp = sharp_4(0);
    replace_word(sharp, 0, ir_value_u32(0x5000));
    use_buffer(sharp);
    /* One nobody can read ahead */
    sharp = sharp_4(0);
    replace_word(sharp, 3, ir_make_1(at_end(), DXIL_IR_OP_BitCastU32F32, f32(1.0f)));
    use_buffer(sharp);

    /* One of which a word is read through a constant buffer, and has no place yet */
    word = ir_make_2(at_end(), DXIL_IR_OP_ReadConst, user_data(0), ir_value_u32(0));
    sharp = sharp_4(0);
    replace_word(sharp, 2, word);
    use_buffer(sharp);
    sharp = sharp_4(0);
    through = use_buffer(sharp_4(0));
    replace_word(sharp, 2, ir_value_of(through));
    use_buffer(sharp);

    found = ir_discover_resources(blocks, 1);
    ir_sharp_find(&found->sharps[0], &fetch);
    check(found->access == IR_ACCESS_BUFFER && fetch.summary == IR_FETCH_SINGLE_LOAD &&
              fetch.offsets[0] == 4 && fetch.load_mask == 15,
          "four words in a row", 0);
    found = found->next;
    ir_sharp_find(&found->sharps[0], &fetch);
    check(found->sharps[0].fixup == IR_FIXUP_OR_WORD_1 &&
              found->sharps[0].fixup_number == 0x400000 && fetch.summary == IR_FETCH_SINGLE_LOAD,
          "a stride put in", 0);
    found = found->next;
    ir_sharp_find(&found->sharps[0], &fetch);
    check(found->sharps[0].fixup == IR_FIXUP_SHIFT_RECORDS && found->sharps[0].fixup_number == 4 &&
              fetch.summary == IR_FETCH_SINGLE_LOAD,
          "records made bytes", 0);
    found = found->next;
    ir_sharp_find(&found->sharps[0], &fetch);
    check(found->sharps[0].fixup == IR_FIXUP_PROGRAM_BASE && fetch.summary == IR_FETCH_MULTI_LOAD &&
              fetch.load_mask == 0 && fetch.immediates[0] == 120 && fetch.immediates[1] == 0 &&
              fetch.immediates[3] == 0x1234,
          "a buffer behind the program", 0);
    found = found->next;
    ir_sharp_find(&found->sharps[0], &fetch);
    check(fetch.summary == IR_FETCH_MULTI_LOAD && fetch.load_mask == 14 &&
              fetch.immediates[0] == 0x5000 && fetch.offsets[3] == 3,
          "a constant before a run", 0);
    found = found->next;
    ir_sharp_find(&found->sharps[0], &fetch);
    check(fetch.summary == IR_FETCH_INVALID && found->sharps[0].unknown_mask == 8,
          "a word nobody can read ahead", 0);
    found = found->next;
    ir_sharp_find(&found->sharps[0], &fetch);
    check(fetch.summary == IR_FETCH_INVALID, "a word without a place", 0);
    found = found->next->next;
    check((through->flags & IR_BUFFER_SHARP_SOURCE) && found->sharps[0].sources[2] == through &&
              !found->next,
          "a word through a constant buffer", 0);
}

static ir_inst_t* use_sample(ir_value_t low, ir_value_t high, ir_value_t sampler, uint64_t flags) {
    ir_value_t operands[6];
    uint32_t i;

    operands[0] = ir_make_2(at_end(), DXIL_IR_OP_ImageHandle, low, high);
    operands[1] = sampler;
    for (i = 0; i < 3; i++) {
        operands[2 + i] = vector4(DXIL_IR_OP_CompositeConstructF32x4, f32(100.0f + (float)(i * 4)),
                                  f32(101.0f + (float)(i * 4)), f32(102.0f + (float)(i * 4)),
                                  f32(103.0f + (float)(i * 4)));
    }
    operands[5] = f32(112.0f);
    return make_n(DXIL_IR_OP_ImageSampleRaw, operands, 6, flags);
}

static void test_image_sharps(void) {
    ir_resource_t* found;
    ir_sharp_fetch_t fetch;
    ir_value_t low;
    ir_value_t high;
    ir_value_t sampler;
    ir_value_t word;
    ir_inst_t* levels;

    begin();
    /* A cube map as an array, with a sampler made to wrap */
    low = sharp_4(16);
    high = sharp_4(20);
    word = pair(DXIL_IR_OP_BitwiseAnd32, user_data(19), ir_value_u32(0x0FFFFFFF));
    replace_word(low, 3, pair(DXIL_IR_OP_BitwiseOr32, word, ir_value_u32(0xD0000000u)));
    word = pair(DXIL_IR_OP_BitwiseAnd32, user_data(20), ir_value_u32(0xFFFFE000u));
    replace_word(high, 0,
                 pair(DXIL_IR_OP_BitwiseOr32, word,
                      pair(DXIL_IR_OP_BitwiseAnd32, user_data(20), ir_value_u32(0x1FFF))));
    sampler = sharp_4(24);
    replace_word(sampler, 0,
                 pair(DXIL_IR_OP_BitwiseAnd32, user_data(24), ir_value_u32(0xFFFFFE00u)));
    use_sample(low, high, sampler, 0);
    /* The last texel, and an image of four words */
    sampler = sharp_4(24);
    word = pair(DXIL_IR_OP_BitwiseAnd32, user_data(24), ir_value_u32(0xFFFFFE00u));
    replace_word(sampler, 0, pair(DXIL_IR_OP_BitwiseOr32, word, ir_value_u32(0x12)));
    use_sample(sharp_4(16), NONE, sampler, 0);
    /* No anisotropy */
    sampler = sharp_4(24);
    replace_word(sampler, 0,
                 pair(DXIL_IR_OP_BitwiseAnd32, user_data(24), ir_value_u32(0xFFF8F1FFu)));
    use_sample(sharp_4(16), sharp_4(20), sampler, 0);
    /* None where there is one level, whose word is read through a constant buffer */
    levels = use_buffer(sharp_4(0));
    levels->flags = (uint64_t)33 << 48;
    word = ir_make_3(at_end(), DXIL_IR_OP_BitFieldUExtract, ir_value_of(levels), ir_value_u32(12),
                     ir_value_u32(8));
    sampler = sharp_4(24);
    replace_word(sampler, 0,
                 ir_make_3(at_end(), DXIL_IR_OP_SelectU32,
                           ir_make_2(at_end(), DXIL_IR_OP_IEqual32, word, ir_value_u32(0)),
                           pair(DXIL_IR_OP_BitwiseAnd32, user_data(24), ir_value_u32(0xFFFFF1FFu)),
                           user_data(24)));
    use_sample(sharp_4(16), sharp_4(20), sampler, 0);

    found = ir_discover_resources(blocks, 1);
    ir_sharp_find(&found->sharps[0], &fetch);
    check(found->sharp_count == 2 && found->sharps[0].fixup == IR_FIXUP_CUBE_TO_ARRAY &&
              fetch.summary == IR_FETCH_SINGLE_LOAD && fetch.load_mask == 0xFF,
          "a cube map made an array", 0);
    ir_sharp_find(&found->sharps[1], &fetch);
    check(found->sharps[1].fixup == IR_FIXUP_WRAP && fetch.summary == IR_FETCH_SINGLE_LOAD,
          "a sampler made to wrap", 0);
    found = found->next;
    ir_sharp_find(&found->sharps[0], &fetch);
    check(fetch.summary == IR_FETCH_SINGLE_LOAD && fetch.load_mask == 0xF, "an image of four words",
          0);
    check(found->sharps[1].fixup == IR_FIXUP_LAST_TEXEL, "a sampler to the last texel", 0);
    found = found->next;
    check(found->sharps[1].fixup == IR_FIXUP_NO_ANISO, "a sampler without anisotropy", 0);
    found = found->next->next; /* the constant buffer is one too */
    check(found->sharps[1].fixup == IR_FIXUP_NO_ANISO_ONE_LEVEL &&
              found->sharps[1].lod_source == levels && ir_flat_offset(levels) == 33 &&
              (levels->flags & IR_BUFFER_SHARP_SOURCE),
          "no anisotropy for one level", 0);
}

/* --- Images --- */

/* Whether the vector or number @value is the address registers from @first on */
static int is_registers(ir_value_t value, uint32_t first, uint32_t count) {
    const numbers_t numbers = work_out(value);
    uint32_t i;

    for (i = 0; i < count; i++) {
        if (numbers.n[i] != float_bits(100.0f + (float)(first + i))) {
            return 0;
        }
    }
    return 1;
}

static ir_inst_t* last_of(uint32_t op) {
    list_hook_t* hook;

    for (hook = block.inst_list.prev; hook != &block.inst_list; hook = hook->prev) {
        if (ir_inst_of(hook)->op == op) {
            return ir_inst_of(hook);
        }
    }
    return NULL;
}

/* Patches a sample, and gives what it became */
static ir_inst_t* sampled(uint32_t view_type, uint32_t flags, int is_unnormalized, uint32_t op) {
    ir_image_view_t view;
    ir_inst_t* inst;
    ir_inst_t* made;

    begin();
    memset(&view, 0, sizeof(view));
    view.view_type = view_type;
    view.is_unnormalized = is_unnormalized;
    inst = use_sample(sharp_4(0), sharp_4(4), sharp_4(8), flags);
    ir_inst_set_arg(inst, 0, IR_VALUE_U32, 2 | 1 << 16);
    check(ir_patch_image(inst, &view), "a sample it has to know", flags);
    made = last_of(op);
    check(made != NULL && made->flags == flags && made->args[0].value_bits == (2 | 1 << 16),
          "what a sample becomes", flags);
    return made ? made : inst;
}

static void test_samples(void) {
    static const uint8_t coord_counts[8] = {1, 2, 3, 3, 2, 3, 2, 3};
    static const uint8_t gradient_counts[8] = {1, 2, 3, 2, 1, 2, 2, 2};
    const ir_inst_t* made;
    const ir_inst_t* number;
    uint32_t i;

    for (i = 0; i < 6; i++) {
        const uint32_t coords = coord_counts[i];
        const uint32_t gradients = gradient_counts[i];

        made = sampled(IR_IMAGE_1D + i, IR_TEXTURE_HAS_BIAS, 0, DXIL_IR_OP_ImageSampleImplicitLod);
        check(is_registers(ir_arg_value(made, 1), 1, coords) &&
                  is_registers(ir_arg_value(made, 2), 0, 1) &&
                  made->args[3].value_type == IR_VALUE_NONE,
              "a sample with a bias", i);
        made = sampled(IR_IMAGE_1D + i, IR_TEXTURE_HAS_LOD | IR_TEXTURE_IS_DEPTH, 0,
                       DXIL_IR_OP_ImageSampleDrefExplicitLod);
        check(is_registers(ir_arg_value(made, 1), 1, coords) &&
                  is_registers(ir_arg_value(made, 2), 0, 1) &&
                  is_registers(ir_arg_value(made, 3), 1 + coords, 1),
              "a comparison at a level", i);
        made = sampled(IR_IMAGE_1D + i, IR_TEXTURE_HAS_DERIVATIVES | IR_TEXTURE_HAS_LOD_CLAMP, 0,
                       DXIL_IR_OP_ImageGradient);
        check(is_registers(ir_arg_value(made, 2), 0, gradients) &&
                  is_registers(ir_arg_value(made, 3), gradients, gradients) &&
                  is_registers(ir_arg_value(made, 1), 2 * gradients, coords) &&
                  is_registers(ir_arg_value(made, 5), 2 * gradients + coords, 1),
              "a sample with derivatives", i);
        made = sampled(IR_IMAGE_1D + i, IR_TEXTURE_FORCE_LEVEL_0, 0,
                       DXIL_IR_OP_ImageSampleExplicitLod);
        check(made->args[2].value_type == IR_VALUE_F32 && made->args[2].value_bits == 0,
              "a sample of level 0", i);
        made = sampled(IR_IMAGE_1D + i, IR_TEXTURE_IS_LEVEL_QUERY, 0, DXIL_IR_OP_ImageQueryLod);
        check(made->num_args == 2 && is_registers(ir_arg_value(made, 1), 0, coords),
              "a query of the level", i);
    }
    /* Texels are made parts of the size, an array's layer is not */
    made = sampled(IR_IMAGE_2D_ARRAY, 0, 1, DXIL_IR_OP_ImageSampleImplicitLod);
    number = ir_arg_inst(&made->args[1]);
    check(ir_arg_inst(&number->args[0])->op == DXIL_IR_OP_FPDiv32 &&
              ir_arg_inst(&number->args[1])->op == DXIL_IR_OP_FPDiv32 &&
              is_registers(ir_arg_value(number, 2), 2, 1),
          "a layer beside texels", 0);
    made = sampled(IR_IMAGE_CUBE, 0, 1, DXIL_IR_OP_ImageSampleImplicitLod);
    check(is_registers(ir_arg_value(ir_arg_inst(&made->args[1]), 2), 2, 1), "a face beside texels",
          0);
    made = sampled(IR_IMAGE_3D, 0, 1, DXIL_IR_OP_ImageSampleImplicitLod);
    number = ir_arg_inst(&made->args[1]);
    check(ir_arg_inst(&number->args[2])->op == DXIL_IR_OP_FPDiv32, "a depth in texels", 0);
    /* An image of several samples is read, by whole texels */
    made = sampled(IR_IMAGE_2D_MSAA, 0, 1, DXIL_IR_OP_ImageRead);
    check(number_of(ir_arg_value(made, 1), 1) == 101 && made->args[2].value_type == IR_VALUE_NONE &&
              made->args[3].value_bits == 0,
          "a sample of an image of several", 0);
}

static void test_offsets(void) {
    ir_image_view_t view;
    ir_value_t address;
    ir_inst_t* inst;
    ir_inst_t* made;

    memset(&view, 0, sizeof(view));
    view.view_type = IR_IMAGE_2D;
    /* -1 and 7, as constants */
    begin();
    inst = use_sample(sharp_4(0), sharp_4(4), sharp_4(8), IR_TEXTURE_HAS_OFFSET);
    ir_inst_set_arg(ir_arg_inst(&inst->args[2]), 0, IR_VALUE_F32, 0x0000073Fu);
    check(ir_patch_image(inst, &view), "a sample with an offset", 0);
    made = ir_arg_inst(&last_of(DXIL_IR_OP_ImageSampleImplicitLod)->args[3]);
    check(made->args[0].value_bits == 0xFFFFFFFFu && made->args[1].value_bits == 7,
          "a constant offset", 0);
    /* One a float operation gave, which is taken by its bits */
    begin();
    inst = use_sample(sharp_4(0), sharp_4(4), sharp_4(8), IR_TEXTURE_HAS_OFFSET);
    address = ir_make_2(at_end(), DXIL_IR_OP_FPAdd32, f32(1.0f), f32(2.0f));
    ir_inst_set_arg(ir_arg_inst(&inst->args[2]), 0, address.value_type, address.value_bits);
    check(ir_patch_image(inst, &view), "a sample with an offset", 1);
    made = ir_arg_inst(&last_of(DXIL_IR_OP_ImageSampleImplicitLod)->args[3]);
    made = ir_arg_inst(&made->args[1]);
    check(made->op == DXIL_IR_OP_BitFieldSExtract && made->args[1].value_bits == 8 &&
              made->args[2].value_bits == 6 &&
              ir_arg_inst(&made->args[0])->op == DXIL_IR_OP_BitCastU32F32,
          "an offset out of a float", 0);
}

static ir_inst_t* use_texel(uint32_t op, uint64_t flags, ir_value_t texel) {
    ir_value_t operands[5];

    operands[0] = ir_value_u32(3);
    operands[1] = vector4(DXIL_IR_OP_CompositeConstructU32x4, ir_value_u32(10), ir_value_u32(11),
                          ir_value_u32(0), ir_value_u32(13));
    operands[2] = operands[3] = NONE;
    operands[4] = texel;
    return make_n(op, operands, op == DXIL_IR_OP_ImageRead ? 4 : 5, flags);
}

static void test_texels(void) {
    ir_image_view_t view;
    ir_inst_t* inst;
    ir_inst_t* made;
    ir_inst_t* user;
    ir_value_t operands[4];
    uint32_t level = 9;
    uint32_t i;

    memset(&view, 0, sizeof(view));
    view.view_type = IR_IMAGE_2D;
    view.is_storage = 1;
    view.format.conversion = IR_CONVERT_UNORM_TO_UBNORM;
    view.format.selectors[0] = 6;
    view.format.selectors[1] = 1;
    view.format.selectors[2] = 4;
    view.format.selectors[3] = 0;
    /* A write goes back the way a read comes, and a 1 a read is given is not converted */
    begin();
    inst = use_texel(
        DXIL_IR_OP_ImageWrite, IR_TEXTURE_HAS_LOD,
        vector4(DXIL_IR_OP_CompositeConstructF32x4, f32(1.0f), f32(0.5f), f32(-1.0f), f32(0.25f)));
    check(ir_image_constant_level(inst, IR_IMAGE_2D, &level) && level == 0, "a constant level", 0);
    check(!ir_image_constant_level(inst, 0, &level), "a level of no image", 0);
    check(ir_patch_image(inst, &view), "a write", 0);
    check(number_of(ir_arg_value(inst, 1), 1) == 11 && inst->args[2].value_type == IR_VALUE_U32,
          "a write's place", 0);
    check(number_of(ir_arg_value(inst, 4), 2) == float_bits(1.0f) &&
              number_of(ir_arg_value(inst, 4), 0) == float_bits(0.0f),
          "a write's components", 0);
    view.is_one_level = 1;
    inst = use_texel(DXIL_IR_OP_ImageRead, IR_TEXTURE_HAS_LOD, NONE);
    for (i = 0; i < 4; i++) {
        operands[i] = ir_make_2(at_end(), DXIL_IR_OP_CompositeExtractF32x4, ir_value_of(inst),
                                ir_value_u32(i));
    }
    user = make_n(DXIL_IR_OP_CompositeConstructF32x4, operands, 4, 0);
    check(ir_patch_image(inst, &view), "a read", 0);
    made = last_of(DXIL_IR_OP_ImageRead);
    check(made != inst && made->args[2].value_type == IR_VALUE_NONE, "a read of the one level", 0);
    ir_inst_replace_with_value(made, vector4(DXIL_IR_OP_CompositeConstructF32x4, f32(1.0f),
                                             f32(0.5f), f32(0.25f), f32(0.75f)));
    check(number_of(ir_value_of(user), 0) == float_bits(-0.5f) &&
              number_of(ir_value_of(user), 1) == float_bits(1.0f) &&
              number_of(ir_value_of(user), 2) == float_bits(1.0f) &&
              number_of(ir_value_of(user), 3) == 0,
          "a read's components", 0);
    /* An image of several samples: a level 0 before the sample is passed over, another is not */
    begin();
    memset(&view, 0, sizeof(view));
    view.view_type = IR_IMAGE_2D_MSAA;
    inst = use_texel(DXIL_IR_OP_ImageRead, IR_TEXTURE_HAS_LOD, NONE);
    check(ir_patch_image(inst, &view), "a read of a sample", 0);
    made = last_of(DXIL_IR_OP_ImageRead);
    check(made->args[3].value_bits == 13 && !(made->flags & IR_TEXTURE_HAS_LOD),
          "the sample behind the level", 0);
    inst = use_texel(DXIL_IR_OP_ImageRead, IR_TEXTURE_HAS_LOD, NONE);
    ir_inst_set_arg(ir_arg_inst(&inst->args[1]), 2, IR_VALUE_U32, 1);
    check(!ir_patch_image(inst, &view), "level 1 of an image of several samples", 0);
}

/* --- The memory all of the GPU shares --- */

static ir_value_t lanes_below(ir_value_t exec, int is_upper, ir_value_t base) {
    const ir_value_t lanes = ir_make_1(at_end(), DXIL_IR_OP_Ballot, exec);
    const ir_value_t halves = ir_make_1(at_end(), DXIL_IR_OP_UnpackUint2x32, lanes);
    const ir_value_t half = ir_make_2(at_end(), DXIL_IR_OP_CompositeExtractU32x2, halves,
                                      ir_value_u32((uint32_t)is_upper));

    return ir_make_3(at_end(), DXIL_IR_OP_MaskedBitCount32, half, base,
                     ir_value(IR_VALUE_U1, (uint64_t)is_upper));
}

static void test_global_share(void) {
    const ir_value_t exec = ir_value(IR_VALUE_U1, 1);
    ir_value_t append;
    ir_value_t count;
    ir_value_t sum;
    ir_value_t other;
    ir_value_t operands[3];
    ir_inst_t* inst;
    ir_inst_t* user;

    begin();
    /* Added to an append, before it or after */
    append = ir_make_2(at_end(), DXIL_IR_OP_DataAppend, ir_value_u32(7), exec);
    count = lanes_below(exec, 0, lanes_below(exec, 1, ir_value_u32(0)));
    sum = pair(DXIL_IR_OP_IAdd32, append, count);
    other = ir_make_2(at_end(), DXIL_IR_OP_IAdd32, append,
                      ir_make_1(at_end(), DXIL_IR_OP_BitCastU32F32, f32(3.0f)));
    inst = ir_value_inst(append);
    check(ir_patch_global_share(inst, 4) == IR_VALUE_U32 &&
              inst->op == DXIL_IR_OP_BufferAtomicIAdd32 && inst->args[0].value_bits == 4 &&
              inst->args[1].value_bits == 7 && inst->args[2].value_bits == 1,
          "an append", 0);
    check(ir_value_inst(sum)->args[0].value_type != ir_value_inst(sum)->args[1].value_type,
          "a lane count added to an append", 0);
    check(ir_arg_inst(&ir_value_inst(other)->args[1]) != NULL, "another number added to it", 0);
    /* Counted on from an append */
    append = ir_make_2(at_end(), DXIL_IR_OP_DataAppend, ir_value_u32(7), exec);
    count = lanes_below(exec, 0, lanes_below(exec, 1, append));
    operands[0] = count;
    operands[1] = ir_value_u32(2);
    user = make_n(DXIL_IR_OP_IMul32, operands, 2, 0);
    ir_patch_global_share(ir_value_inst(append), 4);
    check(ir_arg_inst(&user->args[0]) == ir_value_inst(append), "lanes counted on from it", 0);
    /* Taken off a consume, 1 before them */
    append = ir_make_2(at_end(), DXIL_IR_OP_DataConsume, ir_value_u32(7), exec);
    count = lanes_below(exec, 0, lanes_below(exec, 1, ir_value_u32(0)));
    sum = ir_make_2(at_end(), DXIL_IR_OP_IAdd32, append, ir_value_u32(0xFFFFFFFFu));
    sum = ir_make_2(at_end(), DXIL_IR_OP_ISub32, sum, count);
    ir_patch_global_share(ir_value_inst(append), 4);
    check(ir_value_inst(append)->op == DXIL_IR_OP_BufferAtomicISub32 &&
              ir_value_inst(sum)->args[1].value_type == IR_VALUE_U32 &&
              ir_value_inst(sum)->args[1].value_bits == 0,
          "lanes taken off a consume", 0);
    /* The rest keep their operands, and count in the unit of their type */
    operands[0] = ir_value_u32(48);
    operands[1] = ir_value_u64(5);
    inst = make_n(DXIL_IR_OP_SharedAtomicIAdd64, operands, 2, 1);
    check(ir_inst_access(inst) == IR_ACCESS_GLOBAL_SHARE &&
              ir_patch_global_share(inst, 4) == IR_VALUE_U64 &&
              inst->op == DXIL_IR_OP_BufferAtomicIAdd64 &&
              number_of(ir_arg_value(inst, 1), 0) == 6 && inst->args[2].value_bits == 5 &&
              inst->flags == 0,
          "an atomic of 64 bits", 0);
    operands[1] = ir_value_u32(1);
    operands[2] = ir_value_u32(2);
    inst = make_n(DXIL_IR_OP_SharedAtomicCmpSwap32, operands, 3, 1);
    check(ir_patch_global_share(inst, 4) == IR_VALUE_U32 && inst->num_args == 4 &&
              number_of(ir_arg_value(inst, 1), 0) == 12 && inst->args[2].value_bits == 1 &&
              inst->args[3].value_bits == 2,
          "a compare and swap", 0);
    inst = make_n(DXIL_IR_OP_LoadSharedU16, operands, 1, 1);
    check(ir_patch_global_share(inst, 4) == IR_VALUE_U16 &&
              number_of(ir_arg_value(inst, 1), 0) == 24,
          "a load of 16 bits", 0);
    inst = make_n(DXIL_IR_OP_LoadSharedU32, operands, 1, 0);
    check(ir_inst_access(inst) == 0, "a workgroup's own memory", 0);
}

/* --- What a program uses --- */

static void test_usage(void) {
    static uint8_t loads[256];
    static uint8_t stores[256];
    ir_usage_t usage;
    ir_value_t operands[3];

    begin();
    memset(&usage, 0, sizeof(usage));
    usage.loads = loads;
    usage.stores = stores;
    operands[0] = ir_value(IR_VALUE_ATTRIBUTE, 40);
    operands[1] = ir_value_u32(2);
    operands[2] = ir_value_u32(0);
    make_n(DXIL_IR_OP_GetAttribute, operands, 3, 0);
    operands[1] = f32(0.0f);
    operands[2] = ir_value_u32(3);
    make_n(DXIL_IR_OP_SetAttribute, operands, 3, 0);
    operands[0] = ir_value(1 << 5, 4);
    make_n(DXIL_IR_OP_SetPatch, operands, 2, 0);
    operands[0] = ir_value(1 << 5, 6 + 9);
    make_n(DXIL_IR_OP_GetPatch, operands, 1, 0);
    operands[0] = ir_value_u32(0);
    make_n(DXIL_IR_OP_LoadSharedU16, operands, 1, 0);
    operands[1] = ir_value_u64(0);
    make_n(DXIL_IR_OP_SharedAtomicOr64, operands, 2, 0);
    make_n(DXIL_IR_OP_ReadConst, operands, 2, 0);
    ir_collect_usage(blocks, 1, &usage);
    check(loads[40] == 4 && stores[40] == 8, "attributes", 0);
    check(usage.patches == 4 && usage.shared_types == (IR_VALUE_U16 | IR_VALUE_U64),
          "patches and shared memory", 0);
    check(usage.bits == (IR_USES_TESS_LEVEL_INNER | IR_USES_SHARED_INT64_ATOMICS |
                         IR_USES_FLAT_BUFFER | IR_USES_GAME_MEMORY),
          "what the host is asked for", usage.bits);
}

int main(void) {
    uint32_t i;

    memset(&pool, 0, sizeof(pool));
    for (i = 0; i < 20000; i++) {
        test_buffer(i);
    }
    test_buffer_odds();
    for (i = 0; i < 64; i++) {
        test_buffer_sharps();
        test_image_sharps();
        test_global_share();
    }
    test_samples();
    test_offsets();
    test_texels();
    test_usage();
    ir_inst_pool_free(&pool);
    if (failures) {
        printf("ir_resources_test: %d failures\n", failures);
        return 1;
    }
    printf("ir_resources_test: ok\n");
    return 0;
}
