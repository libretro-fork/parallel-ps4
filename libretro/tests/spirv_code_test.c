/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The recompiler's instructions as SPIR-V (spirv_inst.c, spirv_code.c). Those that take more
 * than one instruction there, and all that goes to buffers and shared memory (spirv_memory.c),
 * are written for random operands, and what was written is run by a small interpreter next to
 * plain C. Then every instruction by itself in one module, and a
 * program with an if, loops and phis, and every access of images (spirv_image.c) on each kind of
 * them, all looked at by spirv-val where it is installed. */

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common/c_bridge.h"
#include "shader_recompiler/backend/spirv/spirv_writer.h"
#include "shader_recompiler/ir/ir_make.h"
#include "shader_recompiler/ir/ir_names.h"
#include "shader_recompiler/ir/passes/resources.h"

#define IDS_MAX 4096
#define LANE 37u

typedef struct value {
    uint64_t v[4];
} value_t;

static spv_module_t module;
static spirv_writer_t writer;
static ir_inst_pool_t pool;
static ir_block_t* block;
static ir_place_t place;
static value_t values[IDS_MAX];
static uint32_t type_of[IDS_MAX];
static uint32_t counts[IDS_MAX]; /* how many elements each value has, or 0 for one */
static uint32_t types[IDS_MAX];  /* where in the types' words each is made */
static uint32_t random_state = 99;
static int failures;

/* Buffers' memory and shared memory */
#define MEMORY_BYTES 128
static unsigned char memories[2][MEMORY_BYTES];

void c_unreachable(const char* file, int line, const char* func, const char* msg) {
    printf("spirv_code_test: %s:%d: %s: %s\n", file, line, func, msg);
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

static uint32_t next_random(void) {
    random_state ^= random_state << 13;
    random_state ^= random_state >> 17;
    random_state ^= random_state << 5;
    return random_state * 0x9E3779B1u ^ random_state >> 15;
}

static uint32_t interesting(void) {
    const uint32_t word = next_random();

    switch (next_random() % 8) {
    case 0:
        return 0;
    case 1:
        return 0xFFFFFFFFu;
    case 2:
        return 1u << (word & 31);
    case 3:
        return word & 63;
    case 4:
        return 0x7FFFFFFFu + (word & 3);
    default:
        return word;
    }
}

static float float_of(uint64_t bits) {
    const uint32_t word = (uint32_t)bits;
    float number;

    memcpy(&number, &word, 4);
    return number;
}

static uint32_t bits_of(float number) {
    uint32_t bits;

    memcpy(&bits, &number, 4);
    return number == number ? bits : 0x7FC00000u;
}

static float random_float(void) {
    static const float numbers[8] = {0.0f, 1.0f, -1.0f, 0.5f, 2.0f, -3.25f, 0.1f, 1e10f};

    return next_random() % 9 == 0 ? float_of(0x7FC00000u)
           : next_random() & 1    ? numbers[next_random() & 7]
                                  : (float)(int32_t)next_random() / 1.6e9f;
}

/* --- What was written, run --- */

static const uint32_t* type_at(uint32_t id) {
    return module.sec[SPV_SEC_TYPES].v + types[id];
}

/* How wide the elements of a type are, and how many it has */
static uint32_t width_of(uint32_t type) {
    const uint32_t* const words = type_at(type);

    switch (words[0] & 0xFFFF) {
    case SpvOpTypeBool:
        return 1;
    case SpvOpTypeVector:
        return width_of(words[2]);
    case SpvOpTypeStruct:
        return 32;
    default:
        return words[2];
    }
}

static uint32_t count_of(uint32_t type) {
    const uint32_t* const words = type_at(type);

    return (words[0] & 0xFFFF) == SpvOpTypeVector ? words[3] : 1;
}

static void read_types(void) {
    const uint32_t* const words = module.sec[SPV_SEC_TYPES].v;
    uint32_t at;
    uint32_t i;

    for (at = 0; at < module.sec[SPV_SEC_TYPES].n; at += words[at] >> 16) {
        const uint32_t* const inst = &words[at];

        switch (inst[0] & 0xFFFF) {
        case SpvOpConstant:
            type_of[inst[2]] = inst[1];
            values[inst[2]].v[0] = inst[3] | ((inst[0] >> 16) > 4 ? (uint64_t)inst[4] << 32 : 0);
            break;
        case SpvOpConstantTrue:
        case SpvOpConstantFalse:
            values[inst[2]].v[0] = (inst[0] & 0xFFFF) == SpvOpConstantTrue;
            break;
        case SpvOpConstantComposite:
            for (i = 3; i < inst[0] >> 16; i++) {
                values[inst[2]].v[i - 3] = values[inst[i]].v[0];
            }
            break;
        case SpvOpVariable:
        case SpvOpUndef:
            break;
        default:
            types[inst[1]] = at;
            break;
        }
    }
}

static int highest_bit(uint32_t value) {
    int at = 31;

    while (at >= 0 && !(value >> at & 1)) {
        at--;
    }
    return at;
}

static int lowest_bit(uint32_t value) {
    int at = 0;

    while (at < 32 && !(value >> at & 1)) {
        at++;
    }
    return at < 32 ? at : -1;
}

static float round_even(float number) {
    const float down = (float)floor(number);

    return number - down < 0.5f   ? down
           : number - down > 0.5f ? down + 1
                                  : (float)(2 * floor((down + 1) / 2));
}

static uint64_t field_of(uint32_t value, uint32_t first, uint32_t width, int is_signed) {
    const uint32_t field = width == 32 ? value : value >> first & ((1u << width) - 1);

    return is_signed && field >> (width - 1) & 1 ? field | ~((1u << width) - 1) : field;
}

static uint64_t run_glsl(uint32_t which, uint64_t a, uint64_t b, uint64_t c) {
    const float fa = float_of(a);
    const float fb = float_of(b);
    const uint32_t ua = (uint32_t)a;
    const uint32_t ub = (uint32_t)b;

    switch (which) {
    case GLSLstd450UMin:
        return ua < ub ? ua : ub;
    case GLSLstd450UMax:
        return ua > ub ? ua : ub;
    case GLSLstd450SMin:
        return (int32_t)ua < (int32_t)ub ? ua : ub;
    case GLSLstd450SMax:
        return (int32_t)ua > (int32_t)ub ? ua : ub;
    case GLSLstd450UClamp:
        return run_glsl(GLSLstd450UMin, run_glsl(GLSLstd450UMax, a, b, 0), c, 0);
    case GLSLstd450SClamp:
        return run_glsl(GLSLstd450SMin, run_glsl(GLSLstd450SMax, a, b, 0), c, 0);
    case GLSLstd450FindUMsb:
        return (uint32_t)highest_bit(ua);
    case GLSLstd450FindILsb:
        return (uint32_t)lowest_bit(ua);
    case GLSLstd450NMin:
    case GLSLstd450FMin:
        return bits_of(fa != fa ? fb : fb != fb ? fa : fa < fb ? fa : fb);
    case GLSLstd450NMax:
    case GLSLstd450FMax:
        return bits_of(fa != fa ? fb : fb != fb ? fa : fa > fb ? fa : fb);
    case GLSLstd450NClamp:
    case GLSLstd450FClamp:
        return run_glsl(GLSLstd450NMin, run_glsl(GLSLstd450NMax, a, b, 0), c, 0);
    case GLSLstd450RoundEven:
        return bits_of(round_even(fa));
    case GLSLstd450FAbs:
        return ua & 0x7FFFFFFFu;
    case GLSLstd450Sin:
        return bits_of((float)sin(fa));
    case GLSLstd450Cos:
        return bits_of((float)cos(fa));
    default:
        printf("spirv_code_test: %u of GLSL.std.450 was written\n", which);
        exit(1);
    }
}

/* One element of an instruction that goes by elements */
static uint64_t run_element(uint32_t op, uint64_t a, uint64_t b, uint64_t c, uint64_t d) {
    switch (op) {
    case SpvOpIAdd:
        return a + b;
    case SpvOpISub:
        return a - b;
    case SpvOpBitwiseAnd:
        return a & b;
    case SpvOpBitwiseOr:
        return a | b;
    case SpvOpNot:
        return ~a;
    case SpvOpShiftLeftLogical:
        return a << b;
    case SpvOpShiftRightLogical:
        return a >> b;
    case SpvOpLogicalAnd:
        return a & b;
    case SpvOpFNegate:
        return a ^ 0x80000000u;
    case SpvOpFOrdLessThan:
        return float_of(a) < float_of(b);
    case SpvOpFOrdGreaterThanEqual:
        return float_of(a) >= float_of(b);
    case SpvOpLogicalOr:
        return a | b;
    case SpvOpIEqual:
        return a == b;
    case SpvOpINotEqual:
        return a != b;
    case SpvOpULessThan:
        return (uint32_t)a < (uint32_t)b;
    case SpvOpUGreaterThan:
        return (uint32_t)a > (uint32_t)b;
    case SpvOpSLessThan:
        return (int32_t)(uint32_t)a < (int32_t)(uint32_t)b;
    case SpvOpIsNan:
        return float_of(a) != float_of(a);
    case SpvOpSelect:
        return a ? b : c;
    case SpvOpBitCount: {
        uint32_t count = 0;

        for (; a; a &= a - 1) {
            count++;
        }
        return count;
    }
    case SpvOpBitFieldSExtract:
    case SpvOpBitFieldUExtract:
        return field_of((uint32_t)a, (uint32_t)b, (uint32_t)c, op == SpvOpBitFieldSExtract);
    case SpvOpBitFieldInsert: {
        const uint64_t mask = (((uint64_t)1 << d) - 1) << c;

        return (a & ~mask) | (b << c & mask);
    }
    case SpvOpFMul:
        return bits_of(float_of(a) * float_of(b));
    case SpvOpFDiv:
        return bits_of(float_of(a) / float_of(b));
    case SpvOpConvertFToU: /* (what is none of them gives anything) */
        return float_of(a) > -1 && float_of(a) < 4294967296.0f ? (uint32_t)float_of(a) : 0xBADu;
    case SpvOpConvertFToS:
        return (uint32_t)(int32_t)float_of(a);
    case SpvOpConvertUToF:
        return bits_of((float)(uint32_t)a);
    case SpvOpConvertSToF:
        return bits_of((float)(int32_t)(uint32_t)a);
    default:
        printf("spirv_code_test: opcode %u was written\n", op);
        exit(1);
    }
}

static void bitcast(value_t* out, uint32_t type, const value_t* from, uint32_t from_count) {
    if (width_of(type) == 64) {
        out->v[0] = (uint32_t)from->v[0] | from->v[1] << 32;
    } else if (count_of(type) == 2 && from_count == 1) {
        out->v[0] = (uint32_t)from->v[0];
        out->v[1] = from->v[0] >> 32;
    } else {
        *out = *from;
    }
}

/* What an atomic leaves where @old was */
static uint64_t after_atomic(uint32_t op, uint64_t old, uint64_t a, uint64_t b, int is_wide) {
    const uint64_t turn = is_wide ? (uint64_t)1 << 63 : 0x80000000u;

    switch (op) {
    case SpvOpAtomicIAdd:
        return old + a;
    case SpvOpAtomicISub:
        return old - a;
    case SpvOpAtomicIIncrement:
        return old + 1;
    case SpvOpAtomicIDecrement:
        return old - 1;
    case SpvOpAtomicUMin:
        return old < a ? old : a;
    case SpvOpAtomicUMax:
        return old > a ? old : a;
    case SpvOpAtomicSMin:
        return (old ^ turn) < (a ^ turn) ? old : a;
    case SpvOpAtomicSMax:
        return (old ^ turn) > (a ^ turn) ? old : a;
    case SpvOpAtomicAnd:
        return old & a;
    case SpvOpAtomicOr:
        return old | a;
    case SpvOpAtomicXor:
        return old ^ a;
    case SpvOpAtomicExchange:
        return a;
    case SpvOpAtomicCompareExchange: /* (the value, what it is compared with) */
        return old == b ? a : old;
    case SpvOpAtomicFMinEXT:
        return float_of(old) < float_of(a) ? old : a;
    case SpvOpAtomicFMaxEXT:
        return float_of(old) > float_of(a) ? old : a;
    default:
        return ~(uint64_t)0; /* no atomic */
    }
}

/* The bytes a pointer leads to: which memory, and where in it */
static unsigned char* bytes_at(uint32_t pointer, uint32_t type) {
    const uint64_t at = values[pointer].v[0];
    const uint32_t size = width_of(type) / 8;

    if (type_at(type_of[pointer])[3] != type) {
        printf("spirv_code_test: a pointer to another type\n");
        exit(1);
    }

    if (values[pointer].v[1] > 1 || at + size > MEMORY_BYTES) {
        printf("spirv_code_test: byte %u of memory %u\n", (unsigned)at,
               (unsigned)values[pointer].v[1]);
        exit(1);
    }
    return &memories[values[pointer].v[1]][at];
}

static uint32_t place_of_label(uint32_t label) {
    const uint32_t* const words = module.sec[SPV_SEC_CODE].v;
    uint32_t at = module.gap;

    while ((words[at] & 0xFFFF) != SpvOpLabel || words[at + 1] != label) {
        at += words[at] >> 16;
    }
    return at;
}

/* What functions are given, and what each of them gives, in their order */
static uint32_t function_input;
static uint32_t function_results[8];
static uint32_t function_count;

/* Runs the code there is to its end */
static void run(void) {
    const uint32_t* const words = module.sec[SPV_SEC_CODE].v;
    uint32_t in_block = 0;
    uint32_t from_block = 0;
    uint32_t at;
    uint32_t next;
    uint32_t i;
    uint32_t k;

    read_types();
    for (at = module.gap; at < module.sec[SPV_SEC_CODE].n; at = next) {
        const uint32_t* const inst = &words[at];
        const uint32_t length = inst[0] >> 16;
        const uint32_t op = inst[0] & 0xFFFF;
        const uint32_t* const x = &inst[3];
        value_t out;

        next = at + length;
        switch (op) {
        case SpvOpLabel:
            from_block = in_block;
            in_block = inst[1];
            continue;
        case SpvOpSelectionMerge:
        case SpvOpFunction:
        case SpvOpFunctionEnd:
            continue;
        case SpvOpFunctionParameter:
            memset(&values[inst[2]], 0, sizeof(value_t));
            values[inst[2]].v[0] = function_input;
            type_of[inst[2]] = inst[1];
            counts[inst[2]] = 1;
            continue;
        case SpvOpReturnValue:
            function_results[function_count++] = (uint32_t)values[inst[1]].v[0];
            continue;
        case SpvOpBranch:
            next = place_of_label(inst[1]);
            continue;
        case SpvOpBranchConditional:
            next = place_of_label(values[inst[1]].v[0] ? inst[2] : inst[3]);
            continue;
        case SpvOpStore: {
            const uint32_t size = width_of(type_of[inst[2]]) / 8;

            memcpy(bytes_at(inst[1], type_of[inst[2]]), &values[inst[2]].v[0], size);
            continue;
        }
        default:
            break;
        }

        memset(&out, 0, sizeof(out));
        switch (op) {
        case SpvOpCompositeExtract:
            out.v[0] = values[x[0]].v[x[1]];
            break;
        case SpvOpCompositeConstruct:
            for (i = 3, k = 0; i < length; i++) {
                uint32_t n;

                for (n = 0; n < (counts[inst[i]] ? counts[inst[i]] : 1); n++) {
                    out.v[k++] = values[inst[i]].v[n];
                }
            }
            break;
        case SpvOpBitcast:
            bitcast(&out, inst[1], &values[x[0]], counts[x[0]] ? counts[x[0]] : 1);
            break;
        case SpvOpLoad:
            if (x[0] == writer.lane_variable) {
                out.v[0] = LANE;
            } else {
                memcpy(&out.v[0], bytes_at(x[0], inst[1]), width_of(inst[1]) / 8);
            }
            break;
        case SpvOpAccessChain:
            /* (a buffer's words are in a struct) */
            out.v[0] = values[inst[length - 1]].v[0] * (width_of(type_at(inst[1])[3]) / 8);
            out.v[1] = x[0] == writer.shared_variables[0] || x[0] == writer.shared_variables[1] ||
                       x[0] == writer.shared_variables[2];
            break;
        case SpvOpPhi:
            for (i = 3; i < length; i += 2) {
                if (inst[i + 1] == from_block) {
                    out = values[inst[i]];
                }
            }
            break;
        case SpvOpUMulExtended: {
            const uint64_t product = values[x[0]].v[0] * values[x[1]].v[0];

            out.v[0] = (uint32_t)product;
            out.v[1] = product >> 32;
            break;
        }
        case SpvOpSMulExtended: {
            const int64_t product =
                (int64_t)(int32_t)values[x[0]].v[0] * (int32_t)values[x[1]].v[0];

            out.v[0] = (uint32_t)product;
            out.v[1] = (uint32_t)((uint64_t)product >> 32);
            break;
        }
        default:
            if (op >= SpvOpAtomicExchange && op <= SpvOpAtomicXor) {
                goto is_atomic;
            }
            if (op == SpvOpAtomicFMinEXT || op == SpvOpAtomicFMaxEXT) {
            is_atomic: {
                const uint32_t size = width_of(inst[1]) / 8;
                unsigned char* const bytes = bytes_at(x[0], inst[1]);
                const int is_compare = op == SpvOpAtomicCompareExchange;
                uint64_t after;

                for (i = 6; i < length; i++) {
                    if (is_compare && i == 6) {
                        continue; /* the other semantics */
                    }
                    if (type_of[inst[i]] != inst[1]) {
                        printf("spirv_code_test: an atomic with another type's value\n");
                        exit(1);
                    }
                }
                if ((op == SpvOpAtomicFMinEXT || op == SpvOpAtomicFMaxEXT) &&
                    !writer.has_buffer_float_extremes) {
                    printf("spirv_code_test: an atomic the host has not\n");
                    exit(1);
                }
                memcpy(&out.v[0], bytes, size);
                after =
                    after_atomic(op, out.v[0], length > 6 ? values[x[is_compare ? 4 : 3]].v[0] : 0,
                                 is_compare ? values[x[5]].v[0] : 0, size == 8);
                memcpy(bytes, &after, size);
                break;
            }
            }
            for (k = 0; k < count_of(inst[1]); k++) {
                uint64_t part[4] = {0, 0, 0, 0};
                const uint32_t first = op == SpvOpExtInst ? 5 : 3;

                for (i = first; i < length && i < first + 4; i++) {
                    part[i - first] = values[inst[i]].v[k];
                }
                out.v[k] = op == SpvOpExtInst ? run_glsl(x[1], part[0], part[1], part[2])
                                              : run_element(op, part[0], part[1], part[2], part[3]);
            }
            break;
        }
        if (op != SpvOpAccessChain && width_of(inst[1]) == 32) {
            for (k = 0; k < 4; k++) {
                out.v[k] &= 0xFFFFFFFFu;
            }
        }
        counts[inst[2]] = op == SpvOpAccessChain ? 1 : count_of(inst[1]);
        type_of[inst[2]] = inst[1];
        values[inst[2]] = out;
    }
}

static void start(void) {
    if (!spv_module_reset(&module, 256)) {
        exit(1);
    }
    ir_inst_pool_reset(&pool);
    block = ir_block_new(&pool);
    place.block = block;
    place.before = &block->inst_list;
    memset(&writer, 0, sizeof(writer));
    memset(counts, 0, sizeof(counts));
    writer.spv = &module;
    spirv_define_types(&writer, 1, 1);
    writer.lane_variable = spv_AddGlobalVariable(
        &module, spv_TypePointer(&module, SpvStorageClassInput, writer.type_ids[SPIRV_TYPE_U32]),
        SpvStorageClassInput, 0);
}

static uint32_t given_place(uint32_t type) {
    uint32_t place_of = 0;

    while (type >> place_of != 1) {
        place_of++;
    }
    return place_of;
}

/* An operand that is no constant: a value the interpreter is given */
static ir_value_t given(uint32_t type, const uint64_t* bits, uint32_t count) {
    const ir_value_t value = ir_make_0(place, type);
    ir_inst_t* const inst = ir_value_inst(value);
    uint32_t i;

    inst->definition = spv_module_id(&module);
    type_of[inst->definition] = writer.type_ids[given_place(ir_op_result_type(type))];
    counts[inst->definition] = count;
    for (i = 0; i < count; i++) {
        values[inst->definition].v[i] = bits[i];
    }
    return value;
}

/* --- Instructions of more than one --- */

static uint64_t plain(uint32_t op, const uint64_t* x, uint64_t* out) {
    static const uint8_t widths[3][4] = {{16, 16, 0, 0}, {8, 8, 8, 8}, {10, 10, 10, 2}};
    const uint32_t a = (uint32_t)x[0];
    const uint32_t b = (uint32_t)x[1];
    const uint32_t c = (uint32_t)x[2];
    const float fa = float_of(a);
    const float fb = float_of(b);
    const float fc = float_of(c);
    const uint8_t* fields = widths[2];
    uint32_t word = 0;
    uint32_t at = 0;
    uint32_t i;

    switch (op) {
    case DXIL_IR_OP_SelectU32:
        return a ? b : c;
    case DXIL_IR_OP_SMinTri32:
        return run_glsl(GLSLstd450SMin, run_glsl(GLSLstd450SMin, a, b, 0), c, 0);
    case DXIL_IR_OP_UMaxTri32:
        return run_glsl(GLSLstd450UMax, run_glsl(GLSLstd450UMax, a, b, 0), c, 0);
    case DXIL_IR_OP_UMedTri32:
        return a > b ? (b > c ? b : a > c ? c : a) : (a > c ? a : b > c ? c : b);
    case DXIL_IR_OP_SMedTri32: {
        const int32_t ia = (int32_t)a;
        const int32_t ib = (int32_t)b;
        const int32_t ic = (int32_t)c;

        return ia > ib ? (ib > ic ? b : ia > ic ? c : a) : (ia > ic ? a : ib > ic ? c : b);
    }
    case DXIL_IR_OP_FPMedTri32:
        if (fa != fa || fb != fb || fc != fc) {
            return run_glsl(GLSLstd450NMin, run_glsl(GLSLstd450NMin, a, b, 0), c, 0);
        }
        return bits_of(fa > fb ? (fb > fc   ? fb
                                  : fa > fc ? fc
                                            : fa)
                               : (fa > fc   ? fa
                                  : fb > fc ? fc
                                            : fb));
    case DXIL_IR_OP_FPMinTri32:
        return run_glsl(GLSLstd450NMin, run_glsl(GLSLstd450NMin, a, b, 0), c, 0);
    case DXIL_IR_OP_SClamp32: /* (the bounds are in order) */
        return (int32_t)a<(int32_t)b ? b : (int32_t)a>(int32_t) c ? c : a;
    case DXIL_IR_OP_UClamp32:
        return a < b ? b : a > c ? c : a;
    case DXIL_IR_OP_FPSaturate32:
        return bits_of(fa > 0 ? fa < 1 ? fa : 1.0f : 0.0f);
    case DXIL_IR_OP_FPClamp32:
        return bits_of(fa > fb ? fa < fc ? fa : fc : fb);
    case DXIL_IR_OP_FPRecip32:
        return bits_of(1 / fa);
    case DXIL_IR_OP_UMulHi:
        return (uint64_t)a * b >> 32;
    case DXIL_IR_OP_SMulHi:
        return (uint32_t)((uint64_t)((int64_t)(int32_t)a * (int32_t)b) >> 32);
    case DXIL_IR_OP_BitCount64:
        for (i = 0; i < 64; i++) {
            word += (uint32_t)(x[0] >> i) & 1;
        }
        return word;
    case DXIL_IR_OP_FindUMsb64:
        for (i = 64; i-- && !(x[0] >> i & 1);) {
        }
        return i;
    case DXIL_IR_OP_FindILsb64:
        for (i = 0; i < 64 && !(x[0] >> i & 1); i++) {
        }
        return i < 64 ? i : 0xFFFFFFFFu;
    case DXIL_IR_OP_BitFieldInsert64:
        for (i = 0; i < 64; i++) {
            const int is_put = i >= x[2] && i < x[2] + x[3];

            out[0] |= ((is_put ? x[1] >> (i - x[2]) : x[0] >> i) & 1) << i;
        }
        return out[0];
    case DXIL_IR_OP_WriteLane:
        return c == LANE ? b : a;
    case DXIL_IR_OP_PackUint2x16:
    case DXIL_IR_OP_PackUint4x8:
    case DXIL_IR_OP_PackSint2_10_10_10:
        fields = widths[op == DXIL_IR_OP_PackUint2x16 ? 0 : op == DXIL_IR_OP_PackUint4x8 ? 1 : 2];
        for (i = 0; i < 4 && fields[i]; at += fields[i++]) {
            word |= ((uint32_t)x[i] & ((1u << fields[i]) - 1)) << at;
        }
        return word;
    case DXIL_IR_OP_UnpackSint2x16:
    case DXIL_IR_OP_UnpackUint4x8:
    case DXIL_IR_OP_UnpackSint2_10_10_10:
        fields = widths[op == DXIL_IR_OP_UnpackSint2x16  ? 0
                        : op == DXIL_IR_OP_UnpackUint4x8 ? 1
                                                         : 2];
        for (i = 0; i < 4 && fields[i]; at += fields[i++]) {
            out[i] = field_of(a, at, fields[i], op != DXIL_IR_OP_UnpackUint4x8);
        }
        return out[0];
    case DXIL_IR_OP_PackUnorm2_10_10_10:
    case DXIL_IR_OP_PackSnorm2_10_10_10:
        for (i = 0; i < 4; at += fields[i++]) {
            const int is_signed = op == DXIL_IR_OP_PackSnorm2_10_10_10;
            const float most = (float)((1 << (fields[i] - is_signed)) - 1);
            const float number = float_of(x[i]);
            const float cut = number > (is_signed ? -1.0f : 0.0f) ? number < 1 ? number : 1.0f
                              : is_signed                         ? -1.0f
                                                                  : 0.0f;

            word |= ((uint32_t)(int32_t)round_even(cut * most) & ((1u << fields[i]) - 1)) << at;
        }
        return word;
    default: /* UnpackUnorm2_10_10_10, UnpackSnorm2_10_10_10 */
        for (i = 0; i < 4; at += fields[i++]) {
            const int is_signed = op == DXIL_IR_OP_UnpackSnorm2_10_10_10;
            const float most = (float)((1 << (fields[i] - is_signed)) - 1);
            const uint32_t field = (uint32_t)field_of(a, at, fields[i], is_signed);

            out[i] = bits_of((is_signed ? (float)(int32_t)field : (float)field) / most);
        }
        return out[0];
    }
}

/* Which instruction gives a value of this type, for its result's type alone */
static uint32_t giver_of(uint32_t type) {
    switch (type) {
    case IR_VALUE_U1:
        return DXIL_IR_OP_UndefU1;
    case IR_VALUE_U64:
        return DXIL_IR_OP_UndefU64;
    case IR_VALUE_F32:
        return DXIL_IR_OP_UndefF32;
    case IR_VALUE_F32X2:
        return DXIL_IR_OP_UnpackHalf2x16;
    case IR_VALUE_F32X4:
        return DXIL_IR_OP_UnpackUnorm4x8;
    default:
        return DXIL_IR_OP_UndefU32;
    }
}

static void test_values(void) {
    static const uint16_t ops[] = {DXIL_IR_OP_SelectU32,
                                   DXIL_IR_OP_SMinTri32,
                                   DXIL_IR_OP_UMaxTri32,
                                   DXIL_IR_OP_UMedTri32,
                                   DXIL_IR_OP_SMedTri32,
                                   DXIL_IR_OP_FPMedTri32,
                                   DXIL_IR_OP_FPMinTri32,
                                   DXIL_IR_OP_SClamp32,
                                   DXIL_IR_OP_UClamp32,
                                   DXIL_IR_OP_FPSaturate32,
                                   DXIL_IR_OP_FPClamp32,
                                   DXIL_IR_OP_FPRecip32,
                                   DXIL_IR_OP_UMulHi,
                                   DXIL_IR_OP_SMulHi,
                                   DXIL_IR_OP_BitCount64,
                                   DXIL_IR_OP_FindUMsb64,
                                   DXIL_IR_OP_FindILsb64,
                                   DXIL_IR_OP_BitFieldInsert64,
                                   DXIL_IR_OP_WriteLane,
                                   DXIL_IR_OP_PackUint2x16,
                                   DXIL_IR_OP_PackUint4x8,
                                   DXIL_IR_OP_PackSint2_10_10_10,
                                   DXIL_IR_OP_UnpackSint2x16,
                                   DXIL_IR_OP_UnpackUint4x8,
                                   DXIL_IR_OP_UnpackSint2_10_10_10,
                                   DXIL_IR_OP_PackUnorm2_10_10_10,
                                   DXIL_IR_OP_PackSnorm2_10_10_10,
                                   DXIL_IR_OP_UnpackUnorm2_10_10_10,
                                   DXIL_IR_OP_UnpackSnorm2_10_10_10};
    const uint32_t op_count = sizeof(ops) / sizeof(ops[0]);
    uint32_t round;
    uint32_t i;
    uint32_t k;

    for (round = 0; round < op_count * 400; round++) {
        const uint32_t op = ops[round % op_count];
        const uint32_t arg_count = ir_op_operand_count(op);
        ir_value_t args[4];
        uint64_t x[4] = {0, 0, 0, 0};
        uint64_t want[4] = {0, 0, 0, 0};
        ir_inst_t* inst;

        start();
        writer.has_broken_clamp = next_random() & 1;
        for (i = 0; i < 4; i++) {
            const uint32_t type = ir_op_operand_type(op, i < arg_count ? i : 0);

            x[i] = type & (IR_VALUE_F32 | IR_VALUE_F32X4) ? bits_of(random_float())
                   : type == IR_VALUE_U64 ? interesting() | (uint64_t)interesting() << 32
                                          : interesting() & (type == IR_VALUE_U1 ? 1 : 0xFFFFFFFFu);
        }
        if (op == DXIL_IR_OP_PackSint2_10_10_10) {
            for (i = 0; i < 4; i++) {
                x[i] = interesting();
            }
        } else if (op == DXIL_IR_OP_SClamp32 || op == DXIL_IR_OP_UClamp32) {
            const uint32_t least = op == DXIL_IR_OP_SClamp32 ? GLSLstd450SMin : GLSLstd450UMin;
            const uint64_t low = run_glsl(least, x[1], x[2], 0);

            x[2] = low == x[1] ? x[2] : x[1];
            x[1] = low;
        } else if (op == DXIL_IR_OP_FPClamp32) {
            x[1] = bits_of(-0.5f);
            x[2] = bits_of(1.5f);
        } else if (op == DXIL_IR_OP_BitFieldInsert64) {
            x[3] = next_random() % 40;
            x[2] = next_random() % (64 - x[3]);
        } else if (op == DXIL_IR_OP_WriteLane && next_random() & 1) {
            x[2] = LANE;
        }
        for (i = 0; i < arg_count; i++) {
            const uint32_t type = ir_op_operand_type(op, i);
            const int is_vector = (type & (IR_VALUE_F32X2 | IR_VALUE_F32X4)) != 0;

            args[i] = is_vector || next_random() & 1
                          ? given(giver_of(type), &x[i], is_vector ? 4 : 1)
                          : ir_value(type, x[i]);
        }
        inst = ir_value_inst(ir_make(place, op, 0, args, arg_count));
        if (!spirv_write_inst(&writer, inst)) {
            printf("spirv_code_test: %s was not written\n", ir_op_name(op));
            failures++;
            continue;
        }
        run();
        want[0] = plain(op, x, want);
        for (k = 0; k < 4; k++) {
            if (values[inst->definition].v[k] != want[k]) {
                if (failures++ < 12) {
                    printf("spirv_code_test: %s of %08x%08x %08x %08x: element %u is %08x, not "
                           "%08x\n",
                           ir_op_name(op), (unsigned)(x[0] >> 32), (unsigned)x[0], (unsigned)x[1],
                           (unsigned)x[2], k, (unsigned)values[inst->definition].v[k],
                           (unsigned)want[k]);
                }
                break;
            }
        }
    }
}

/* --- Memory --- */

static int is_elsewhere(uint32_t op);
static spirv_buffer_t buffer;

/* A buffer used as every kind of word, @offset bytes behind where it is bound, and shared memory
 * of every width */
static void define_memory(uint32_t offset) {
    static const uint8_t places[SPIRV_WORD_KINDS] = {SPIRV_TYPE_U8, SPIRV_TYPE_U16, SPIRV_TYPE_U32,
                                                     SPIRV_TYPE_F32, SPIRV_TYPE_U64};
    static const uint8_t widths[SPIRV_WORD_KINDS] = {1, 2, 4, 4, 8};
    uint32_t i;

    memset(&buffer, 0, sizeof(buffer));
    for (i = 0; i < SPIRV_WORD_KINDS; i++) {
        buffer.variables[i] = spv_module_id(&module);
        buffer.pointer_types[i] =
            spv_TypePointer(&module, SpvStorageClassStorageBuffer, writer.type_ids[places[i]]);
        buffer.offsets[i] = offset ? spirv_constant_u32(&writer, offset / widths[i]) : 0;
    }
    for (i = 0; i < SPIRV_SHARED_WIDTHS; i++) {
        writer.shared_variables[i] = spv_module_id(&module);
        writer.shared_pointers[i] =
            spv_TypePointer(&module, SpvStorageClassWorkgroup, writer.type_ids[SPIRV_TYPE_U16 + i]);
    }
    writer.buffers = &buffer;
}

static int has_word(const char* name, const char* word) {
    return strstr(name, word) != NULL;
}

/* What the instruction does to the @count words of @size bytes at @bytes, by its name. Gives the
 * first it has read, or 0 for a store. */
static void plain_access(uint32_t op, unsigned char* bytes, uint32_t size, uint32_t count,
                         const uint64_t* x, uint64_t* out) {
    const char* const name = ir_op_name(op);
    const int is_wide = size == 8;
    uint64_t old = 0;
    uint64_t now;
    uint32_t i;

    if (!has_word(name, "Atomic")) {
        for (i = 0; i < count; i++) {
            if (has_word(name, "Store") || has_word(name, "Write")) {
                memcpy(bytes + i * size, &x[i], size);
            } else {
                memcpy(&out[i], bytes + i * size, size);
            }
        }
        return;
    }
    memcpy(&old, bytes, size);
    now = after_atomic(has_word(name, "FCmpSwap")  ? SpvOpAtomicCompareExchange
                       : has_word(name, "CmpSwap") ? SpvOpAtomicCompareExchange
                       : has_word(name, "FMin")    ? SpvOpAtomicFMinEXT
                       : has_word(name, "FMax")    ? SpvOpAtomicFMaxEXT
                       : has_word(name, "UMin")    ? SpvOpAtomicUMin
                       : has_word(name, "UMax")    ? SpvOpAtomicUMax
                       : has_word(name, "SMin")    ? SpvOpAtomicSMin
                       : has_word(name, "SMax")    ? SpvOpAtomicSMax
                       : has_word(name, "IAdd")    ? SpvOpAtomicIAdd
                       : has_word(name, "ISub")    ? SpvOpAtomicISub
                       : has_word(name, "Inc")     ? SpvOpAtomicIIncrement
                       : has_word(name, "Dec")     ? SpvOpAtomicIDecrement
                       : has_word(name, "Swap")    ? SpvOpAtomicExchange
                       : has_word(name, "And")     ? SpvOpAtomicAnd
                       : has_word(name, "Xor")     ? SpvOpAtomicXor
                                                   : SpvOpAtomicOr,
                       old, x[0], x[1], is_wide);
    memcpy(bytes, &now, size);
    out[0] = old;
}

static void test_memory(void) {
    uint32_t round;
    uint32_t op;
    uint32_t i;

    for (op = DXIL_IR_OP_ReadConstBuffer; op <= DXIL_IR_OP_BufferAtomicFCmpSwap32; op++) {
        const char* const name = ir_op_name(op);
        const int is_shared = has_word(name, "Shared");
        const uint32_t arg_count = ir_op_operand_count(op);
        const uint32_t first = !is_shared; /* the buffer */
        const uint32_t size = has_word(name, "64")    ? 8
                              : has_word(name, "U16") ? 2
                              : has_word(name, "U8")  ? 1
                                                      : 4;
        const uint32_t count = has_word(name, "32x2")   ? 2
                               : has_word(name, "32x3") ? 3
                               : has_word(name, "32x4") ? 4
                                                        : 1;

        if (is_elsewhere(op) ||
            (!is_shared && !has_word(name, "Buffer") && op != DXIL_IR_OP_ReadConstBuffer) ||
            has_word(name, "Barrier")) {
            continue;
        }
        for (round = 0; round < 300; round++) {
            const uint32_t offset = !is_shared && next_random() & 1 ? next_random() % 4 * 8 : 0;
            const uint64_t address = next_random() % ((MEMORY_BYTES - 32) / size - 4);
            const uint64_t operand = is_shared ? address * size : address;
            unsigned char wanted[2][MEMORY_BYTES];
            ir_value_t args[6];
            uint64_t x[4] = {0, 0, 0, 0};
            uint64_t want[4] = {0, 0, 0, 0};
            uint64_t* found;
            ir_inst_t* inst;

            start();
            define_memory(offset);
            writer.is_shared_aliased = next_random() & 1;
            writer.has_buffer_float_extremes = next_random() & 1;
            for (i = 0; i < MEMORY_BYTES * 2 / 4; i++) {
                const uint32_t word =
                    has_word(name, "F32") ? bits_of(random_float() / 1.0f) : interesting();

                memcpy(&memories[0][0] + i * 4, &word, 4);
            }
            for (i = 0; i < 4; i++) {
                x[i] = has_word(name, "F32") ? bits_of(random_float())
                       : size == 8           ? interesting() | (uint64_t)interesting() << 32
                                             : interesting() >> (32 - size * 8);
                while (float_of(x[i]) != float_of(x[i]) && has_word(name, "F32")) {
                    x[i] = bits_of(random_float());
                }
            }
            if (has_word(name, "FMin") || has_word(name, "FMax")) {
                /* No numbers there are left alone by neither, and two zeroes are one */
                uint32_t word = bits_of(1.5f + (float)(next_random() % 7) - 4);

                memcpy(&memories[0][address * 4 + offset], &word, 4);
                word = bits_of(1.25f + (float)(next_random() % 7) - 4);
                x[0] = word;
            }
            if (has_word(name, "CmpSwap") && next_random() & 1) {
                memcpy(&x[1], &memories[is_shared][address * size + offset], size);
            }
            memcpy(wanted, memories, sizeof(wanted));
            plain_access(op, &wanted[is_shared][address * size + offset], size, count, x, want);
            args[0] = ir_value_u32(0);
            args[first] = next_random() & 1 ? given(DXIL_IR_OP_UndefU32, &operand, 1)
                                            : ir_value_u32((uint32_t)operand);
            for (i = first + 1; i < arg_count; i++) {
                const uint32_t type = ir_op_operand_type(op, i);

                if (count > 1) {
                    args[i] =
                        given(count == 2   ? has_word(name, "F32") ? DXIL_IR_OP_UnpackHalf2x16
                                                                   : DXIL_IR_OP_UndefU32x2
                              : count == 3 ? has_word(name, "F32") ? DXIL_IR_OP_UnpackUfloat10_11_11
                                                                   : DXIL_IR_OP_UndefU32x3
                              : has_word(name, "F32") ? DXIL_IR_OP_UnpackUnorm4x8
                                                      : DXIL_IR_OP_UndefU32x4,
                              x, count);
                } else {
                    args[i] = ir_value(type, x[i - first - 1]);
                }
            }
            inst = ir_value_inst(ir_make(place, op, 0, args, arg_count));
            if (!spirv_write_inst(&writer, inst)) {
                printf("spirv_code_test: %s was not written\n", name);
                failures++;
                break;
            }
            run();
            found = values[inst->definition].v;
            if (memcmp(memories, wanted, sizeof(wanted)) ||
                (ir_op_result_type(op) != IR_VALUE_NONE && memcmp(found, want, sizeof(want)))) {
                if (failures++ < 12) {
                    printf("spirv_code_test: %s at %u + %u: %08x, not %08x\n", name,
                           (unsigned)address, offset, (unsigned)found[0], (unsigned)want[0]);
                }
                break;
            }
        }
    }
}

/* The console's cube instructions, by the axis that is furthest */
static void test_cubes(void) {
    uint32_t round;
    uint32_t i;

    for (round = 0; round < 4000; round++) {
        const uint32_t op = DXIL_IR_OP_CubeFaceIndex + round % 4;
        ir_value_t args[3];
        uint64_t x[3];
        float axis[3];
        float size[3];
        float want;
        uint32_t major;
        ir_inst_t* inst;

        start();
        for (i = 0; i < 3; i++) {
            axis[i] = (float)(int32_t)next_random() / 1e9f;
            size[i] = (float)fabs(axis[i]);
            x[i] = bits_of(axis[i]);
            args[i] = given(DXIL_IR_OP_UndefF32, &x[i], 1);
        }
        major = size[2] >= size[0] && size[2] >= size[1] ? 2 : size[1] >= size[0] ? 1 : 0;
        switch (op) {
        case DXIL_IR_OP_CubeFaceIndex:
            want = (float)(major * 2 + (axis[major] < 0));
            break;
        case DXIL_IR_OP_CubeFaceCoordS:
            want = major == 0    ? axis[0] < 0 ? axis[2] : -axis[2]
                      : major == 1 ? axis[0]
                   : axis[2] < 0 ? -axis[0]
                                 : axis[0];
            break;
        case DXIL_IR_OP_CubeFaceCoordT:
            want = major != 1 ? -axis[1] : axis[1] < 0 ? -axis[2] : axis[2];
            break;
        default:
            want = axis[major] * 2;
            break;
        }
        inst = ir_value_inst(ir_make(place, op, 0, args, 3));
        if (!spirv_write_inst(&writer, inst)) {
            failures++;
            return;
        }
        run();
        if (values[inst->definition].v[0] != bits_of(want)) {
            printf("spirv_code_test: %s: %08x, not %08x\n", ir_op_name(op),
                   (unsigned)values[inst->definition].v[0], (unsigned)bits_of(want));
            failures++;
            return;
        }
    }
}

/* --- Small floats --- */

static float unpacked(uint32_t code, uint32_t bits) {
    const uint32_t mantissa = code & ((1u << bits) - 1);
    const uint32_t exponent = code >> bits & 31;

    return exponent == 31 ? float_of(0x7F800000u | mantissa << (23 - bits))
           : exponent     ? (float)ldexp(1.0 + (double)mantissa / (1 << bits), (int)exponent - 15)
                          : (float)ldexp((double)mantissa, -14 - (int)bits);
}

/* The nearest of all there are, and of two as near the even one */
static uint32_t packed(float number, uint32_t bits) {
    uint32_t low = 0;
    uint32_t high = (31u << bits) - 1; /* the most there is */

    if (number != number) {
        return 31u << bits | 1;
    }
    if (number <= 0 || number >= unpacked(high, bits)) {
        return number <= 0 ? 0 : bits_of(number) == 0x7F800000u ? 31u << bits : high;
    }
    while (high - low > 1) {
        const uint32_t middle = (low + high) / 2;

        *(unpacked(middle, bits) <= number ? &low : &high) = middle;
    }
    {
        const double below = (double)number - unpacked(low, bits);
        const double above = (double)unpacked(high, bits) - number;

        return below < above || (below == above && !(low & 1)) ? low : high;
    }
}

/* Every one of them read, and every place between two of them written, exactly half way and a bit
 * to each side */
static void test_small_floats(void) {
    static const uint32_t others[] = {0x80000000u, 0xBF800000u, 0x7F800000u, 0xFF800000u,
                                      0x7FC00000u, 0xFFC00000u, 0x7F800001u, 0x7F7FFFFFu,
                                      0x47800000u, 0x477FFFFFu, 0x00000001u, 0x3F800000u};
    static spirv_shader_t shader;
    const uint32_t count = 6 * (1u << 11) + sizeof(others) / sizeof(others[0]);
    uint32_t i;
    uint32_t k;

    start();
    shader.usage_bits = IR_USES_PACK_10_11_11 | IR_USES_UNPACK_10_11_11;
    writer.shader = &shader;
    spirv_define_functions(&writer);
    for (i = 0; i < count; i++) {
        const uint32_t code = i / 6;
        uint32_t want[4];

        if (code < 1u << 11) {
            const uint32_t bits = i % 6 < 3 ? 6 : 5;
            const float middle = (unpacked(code, bits) + unpacked(code + 1, bits)) / 2;

            function_input = i % 6 == 5 ? code | 0xFFFFF800u : bits_of(middle) + i % 3 - 1;
            if (i % 6 == 2) {
                function_input = code;
            }
        } else {
            function_input = others[i - 6 * (1u << 11)];
        }
        for (k = 0; k < 4; k++) {
            const uint32_t bits = k & 1 ? 5 : 6;

            want[k] = k < 2 ? packed(float_of(function_input), bits)
                            : bits_of(unpacked(function_input & ((32u << bits) - 1), bits));
        }
        function_count = 0;
        run();
        for (k = 0; k < 4; k++) {
            if (function_count != 4 || function_results[k] != want[k]) {
                if (k >= 2 && float_of(want[k]) != float_of(want[k]) &&
                    float_of(function_results[k]) != float_of(function_results[k])) {
                    continue; /* any no number */
                }
                printf("spirv_code_test: small floats %u of %08x: %08x, not %08x\n", k,
                       (unsigned)function_input, (unsigned)function_results[k], (unsigned)want[k]);
                failures++;
                return;
            }
        }
    }
}

/* --- Whole modules --- */

static void save(const char* folder, const char* name, const uint32_t* interfaces, uint32_t count,
                 uint32_t main_function) {
    char text[512];
    size_t length;
    const uint32_t* words;
    FILE* file;

    if (writer.is_pixel) {
        spv_AddExecutionMode0(&module, main_function, SpvExecutionModeOriginUpperLeft);
        spv_Decorate0(&module, writer.lane_variable, SpvDecorationFlat);
    } else {
        spv_AddExecutionMode3(&module, main_function, SpvExecutionModeLocalSize, 1, 1, 1);
    }
    spv_AddEntryPoint(&module,
                      writer.is_pixel ? SpvExecutionModelFragment : SpvExecutionModelGLCompute,
                      main_function, "main", interfaces, count);
    words = spv_module_finish(&module, 0x00010300, 0, &length);
    sprintf(text, "%.200s/%s.spv", folder, name);
    file = fopen(text, "wb");
    if (!file || !words || fwrite(words, 4, length, file) != length) {
        printf("spirv_code_test: %s could not be written\n", text);
        exit(1);
    }
    fclose(file);
    sprintf(text,
            "! command -v spirv-val >/dev/null || spirv-val --target-env vulkan1.1 %.200s/%s.spv",
            folder, name);
    if (system(text)) {
        printf("spirv_code_test: %s is not valid\n", name);
        failures++;
    }
}

static uint32_t begin_module(void) {
    static const uint32_t caps[] = {SpvCapabilityShader,
                                    SpvCapabilityInt8,
                                    SpvCapabilityInt16,
                                    SpvCapabilityInt64,
                                    SpvCapabilityFloat16,
                                    SpvCapabilityFloat64,
                                    SpvCapabilityGroupNonUniform,
                                    SpvCapabilityGroupNonUniformBallot,
                                    SpvCapabilityGroupNonUniformQuad,
                                    SpvCapabilityGroupNonUniformShuffle,
                                    SpvCapabilityGroupNonUniformVote,
                                    SpvCapabilityShaderClockKHR,
                                    SpvCapabilityDemoteToHelperInvocation};
    uint32_t i;

    start();
    for (i = 0; i < sizeof(caps) / sizeof(caps[0]); i++) {
        spv_AddCapability(&module, caps[i]);
    }
    spv_AddExtension(&module, "SPV_KHR_shader_clock");
    spv_AddExtension(&module, "SPV_EXT_demote_to_helper_invocation");
    spv_SetMemoryModel(&module, SpvAddressingModelLogical, SpvMemoryModelGLSL450);
    spv_Decorate1(&module, writer.lane_variable, SpvDecorationBuiltIn,
                  SpvBuiltInSubgroupLocalInvocationId);
    writer.has_clock = 1;
    return spv_OpFunction(&module, writer.type_ids[SPIRV_TYPE_VOID], 0,
                          spv_TypeFunction0(&module, writer.type_ids[SPIRV_TYPE_VOID]));
}

static ir_value_t operand_of(uint32_t type, uint32_t number) {
    switch (type) {
    case IR_VALUE_U1:
    case IR_VALUE_U8:
    case IR_VALUE_U16:
    case IR_VALUE_U32:
    case IR_VALUE_U64:
        return ir_value(type, number & 1);
    case IR_VALUE_F16:
        return ir_value(type, 0x3C00);
    case IR_VALUE_F32:
        return ir_value(type, 0x3F800000u);
    case IR_VALUE_F64:
        return ir_value(type, (uint64_t)0x3FF00000u << 32);
    case IR_VALUE_U32X2:
        return ir_make_0(place, DXIL_IR_OP_UndefU32x2);
    case IR_VALUE_U32X3:
        return ir_make_0(place, DXIL_IR_OP_UndefU32x3);
    case IR_VALUE_U32X4:
        return ir_make_0(place, DXIL_IR_OP_UndefU32x4);
    case IR_VALUE_F32X2:
        return ir_make_1(place, DXIL_IR_OP_UnpackHalf2x16, ir_value_u32(1));
    case IR_VALUE_F32X4:
        return ir_make_1(place, DXIL_IR_OP_UnpackUnorm4x8, ir_value_u32(1));
    default: {
        const ir_value_t one = ir_value(IR_VALUE_F32, 0x3F800000u);

        return ir_make_3(place, DXIL_IR_OP_CompositeConstructF32x3, one, one, one);
    }
    }
}

/* Those that need a stage (test_shaders has them), or that a pass before leaves none of */
static int is_elsewhere(uint32_t op) {
    switch (op) {
    case DXIL_IR_OP_Phi:
    case DXIL_IR_OP_Prologue:
    case DXIL_IR_OP_Epilogue:
    case DXIL_IR_OP_DataAppend:
    case DXIL_IR_OP_DataConsume:
    case DXIL_IR_OP_FPCmpClass32:
    case DXIL_IR_OP_MaskedBitCount32:
    case DXIL_IR_OP_WarpId:
        return 1;
    default:
        return (op >= DXIL_IR_OP_GetScalarRegister && op <= DXIL_IR_OP_SetM0 &&
                op != DXIL_IR_OP_GetPcLo) ||
               op == DXIL_IR_OP_LoadBufferFormatF32 || op == DXIL_IR_OP_StoreBufferFormatF32 ||
               op == DXIL_IR_OP_ImageHandle || op == DXIL_IR_OP_ImageSampleRaw;
    }
}

/* Those a compute shader cannot have, those that need buffers and images (test_memory and
 * test_images have them), and small floats and texts, which take the caller's functions and
 * strings */
static int is_left_out(uint32_t op) {
    const char* const name = ir_op_name(op);

    return !strncmp(name, "LoadBuffer", 10) || !strncmp(name, "StoreBuffer", 11) ||
           !strncmp(name, "BufferAtomic", 12) || !strncmp(name, "Image", 5) ||
           !strncmp(name, "SharedAtomic", 12) || !strncmp(name, "ReadConst", 9) ||
           op == DXIL_IR_OP_GetUserData || op == DXIL_IR_OP_Discard ||
           op == DXIL_IR_OP_DiscardCond || op == DXIL_IR_OP_EmitVertex ||
           op == DXIL_IR_OP_EmitPrimitive ||
           (op >= DXIL_IR_OP_LoadSharedU16 && op <= DXIL_IR_OP_WriteSharedU64) ||
           op == DXIL_IR_OP_PackUfloat10_11_11 || op == DXIL_IR_OP_UnpackUfloat10_11_11 ||
           op == DXIL_IR_OP_DebugPrint;
}

static void test_all(const char* folder) {
#define COUNT(name, result) +1
    const uint32_t op_count = 0 DXIL_IR_OPCODES(COUNT);
#undef COUNT
    const uint32_t main_function = begin_module();
    static ir_syntax_node_t nodes[2];
    uint32_t op;
    uint32_t i;

    for (op = 0; op < op_count; op++) {
        const uint32_t arg_count = ir_op_operand_count(op);
        ir_value_t args[6];

        if (is_elsewhere(op) || is_left_out(op)) {
            continue;
        }
        for (i = 0; i < arg_count; i++) {
            args[i] = operand_of(ir_op_operand_type(op, i), i);
        }
        ir_make(place, op, 0, args, arg_count);
    }
    nodes[0].type = DXIL_IR_NODE_BLOCK;
    nodes[0].data.block = block;
    nodes[1].type = DXIL_IR_NODE_RETURN;
    spirv_write_code(&writer, nodes, 2, &block, 1);
    spv_OpFunctionEnd(&module);
    save(folder, "all_instructions", &writer.lane_variable, 1, main_function);
}

/* i = 0; do { if (i & 1) {} i++ } while (i < limit), and the limit is a constant, or comes from
 * memory: only then the passes are counted */
static void test_loop(const char* folder, int from_memory) {
    enum { ENTRY, HEADER, BODY, THEN, AFTER, CONTINUE, EXIT, BLOCKS };
    static ir_syntax_node_t nodes[14];
    const uint32_t main_function = begin_module();
    ir_block_t* blocks[BLOCKS];
    uint32_t interfaces[2];
    ir_value_t limit = ir_value_u32(8);
    ir_value_t next;
    ir_value_t is_odd;
    ir_value_t goes_on;
    ir_inst_t* index;
    ir_inst_t* sum;
    uint32_t n = 0;
    uint32_t i;

    blocks[0] = block;
    for (i = 1; i < BLOCKS; i++) {
        blocks[i] = ir_block_new(&pool);
    }
    if (from_memory) {
        limit = ir_make_1(place, DXIL_IR_OP_LoadSharedU32, ir_value_u32(0));
        writer.shared_pointers[1] =
            spv_TypePointer(&module, SpvStorageClassWorkgroup, writer.type_ids[SPIRV_TYPE_U32]);
        writer.shared_variables[1] = spv_AddGlobalVariable(
            &module,
            spv_TypePointer(&module, SpvStorageClassWorkgroup,
                            spv_TypeArray(&module, writer.type_ids[SPIRV_TYPE_U32],
                                          spirv_constant_u32(&writer, 4))),
            SpvStorageClassWorkgroup, 0);
        /* By way of something else */
        limit = ir_make_2(place, DXIL_IR_OP_IAdd32, limit, ir_value_u32(1));
    }
    place.block = blocks[HEADER];
    place.before = &blocks[HEADER]->inst_list;
    index = ir_block_insert(blocks[HEADER], place.before, DXIL_IR_OP_Phi, 0);
    index->flags = IR_VALUE_U32;
    place.block = blocks[BODY];
    place.before = &blocks[BODY]->inst_list;
    is_odd =
        ir_make_2(place, DXIL_IR_OP_INotEqual32,
                  ir_make_2(place, DXIL_IR_OP_BitwiseAnd32, ir_value_of(index), ir_value_u32(1)),
                  ir_value_u32(0));
    is_odd = ir_make_1(place, DXIL_IR_OP_ConditionRef, is_odd);
    place.block = blocks[AFTER];
    place.before = &blocks[AFTER]->inst_list;
    sum = ir_block_insert(blocks[AFTER], place.before, DXIL_IR_OP_Phi, 0);
    sum->flags = IR_VALUE_U32;
    ir_inst_add_phi_arg(sum, blocks[BODY], IR_VALUE_U32, 3);
    ir_inst_add_phi_arg(sum, blocks[THEN], IR_VALUE_INST, (uint64_t)(uintptr_t)index);
    next = ir_make_2(place, DXIL_IR_OP_IAdd32, ir_value_of(index), ir_value_u32(1));
    goes_on = ir_make_2(place, DXIL_IR_OP_ULessThan32, next, limit);
    goes_on = ir_make_1(place, DXIL_IR_OP_ConditionRef, goes_on);
    ir_inst_add_phi_arg(index, blocks[ENTRY], IR_VALUE_U32, 0);
    ir_inst_add_phi_arg(index, blocks[CONTINUE], next.value_type, next.value_bits);

    memset(nodes, 0, sizeof(nodes));
    nodes[n].type = DXIL_IR_NODE_BLOCK;
    nodes[n++].data.block = blocks[ENTRY];
    nodes[n].type = DXIL_IR_NODE_BLOCK;
    nodes[n++].data.block = blocks[HEADER];
    nodes[n].type = DXIL_IR_NODE_LOOP;
    nodes[n].data.loop.body = blocks[BODY];
    nodes[n].data.loop.continue_block = blocks[CONTINUE];
    nodes[n++].data.loop.merge = blocks[EXIT];
    nodes[n].type = DXIL_IR_NODE_BLOCK;
    nodes[n++].data.block = blocks[BODY];
    nodes[n].type = DXIL_IR_NODE_IF;
    nodes[n].data.if_node.cond = is_odd;
    nodes[n].data.if_node.body = blocks[THEN];
    nodes[n++].data.if_node.merge = blocks[AFTER];
    nodes[n].type = DXIL_IR_NODE_BLOCK;
    nodes[n++].data.block = blocks[THEN];
    nodes[n].type = DXIL_IR_NODE_END_IF;
    nodes[n++].data.end_if.merge = blocks[AFTER];
    nodes[n].type = DXIL_IR_NODE_BLOCK;
    nodes[n++].data.block = blocks[AFTER];
    nodes[n].type = DXIL_IR_NODE_BLOCK;
    nodes[n++].data.block = blocks[CONTINUE];
    nodes[n].type = DXIL_IR_NODE_REPEAT;
    nodes[n].data.repeat.cond = goes_on;
    nodes[n].data.repeat.loop_header = blocks[HEADER];
    nodes[n++].data.repeat.merge = blocks[EXIT];
    nodes[n].type = DXIL_IR_NODE_BLOCK;
    nodes[n++].data.block = blocks[EXIT];
    nodes[n++].type = DXIL_IR_NODE_RETURN;
    spirv_write_code(&writer, nodes, n, blocks, BLOCKS);
    spv_OpFunctionEnd(&module);
    if ((writer.loop_counter != 0) != from_memory) {
        printf("spirv_code_test: a loop %s memory has %s counter\n", from_memory ? "on" : "without",
               from_memory ? "no" : "a");
        failures++;
    }
    if (blocks[HEADER]->block_last_label != blocks[HEADER]->block_definition ||
        !index->definition || !sum->definition) {
        printf("spirv_code_test: a block's last label, or a phi's id\n");
        failures++;
    }
    interfaces[0] = writer.lane_variable;
    interfaces[1] = writer.loop_counter;
    save(folder, from_memory ? "loop_on_memory" : "loop", interfaces, 1, main_function);
}

/* --- Images --- */

static ir_value_t coords_of(uint32_t view, int is_float) {
    const uint32_t count =
        view == IR_IMAGE_1D                                                            ? 1
        : view == IR_IMAGE_1D_ARRAY || view == IR_IMAGE_2D || view == IR_IMAGE_2D_MSAA ? 2
                                                                                       : 3;

    return operand_of(is_float     ? count == 1   ? IR_VALUE_F32
                                     : count == 2 ? IR_VALUE_F32X2
                                                  : IR_VALUE_F32X3
                      : count == 1 ? IR_VALUE_U32
                      : count == 2 ? IR_VALUE_U32X2
                                   : IR_VALUE_U32X3,
                      0);
}

/* Each access on each kind of image, of floats, of whole numbers and of raw floats: in a pixel
 * shader, or a compute shader, which has no automatic levels */
static void test_images(const char* folder, int is_pixel) {
    static const uint8_t views[7] = {IR_IMAGE_1D,     IR_IMAGE_2D,       IR_IMAGE_3D,
                                     IR_IMAGE_CUBE,   IR_IMAGE_1D_ARRAY, IR_IMAGE_2D_ARRAY,
                                     IR_IMAGE_2D_MSAA};
    static const uint8_t places[4] = {SPIRV_TYPE_F32, SPIRV_TYPE_U32, SPIRV_TYPE_S32,
                                      SPIRV_TYPE_U32};
    static spirv_image_t images[7 * 4 * 3];
    static ir_syntax_node_t nodes[2];
    const uint32_t main_function = begin_module();
    const ir_value_t none = ir_value(IR_VALUE_NONE, 0);
    const uint32_t two = spirv_constant_u32(&writer, 2);
    uint32_t sampler;
    uint32_t alphas = 0;
    uint32_t gathers = 0;
    uint32_t count = 0;
    uint32_t i;

    spv_AddCapability(&module, SpvCapabilityStorageImageMultisample);
    spv_AddCapability(&module, SpvCapabilityStorageImageReadWithoutFormat);
    spv_AddCapability(&module, SpvCapabilityStorageImageWriteWithoutFormat);
    spv_AddCapability(&module, SpvCapabilityImageGatherExtended);
    spv_AddCapability(&module, SpvCapabilityImageQuery);
    spv_AddCapability(&module, SpvCapabilityAtomicFloat32MinMaxEXT);
    spv_AddExtension(&module, "SPV_EXT_shader_atomic_float_min_max");
    writer.is_pixel = is_pixel;
    writer.has_image_float_extremes = 1;
    writer.sampler_type = spv_TypeSampler(&module);
    writer.texel_u32_pointer =
        spv_TypePointer(&module, SpvStorageClassImage, writer.type_ids[SPIRV_TYPE_U32]);
    writer.texel_f32_pointer =
        spv_TypePointer(&module, SpvStorageClassImage, writer.type_ids[SPIRV_TYPE_F32]);
    sampler = spv_AddGlobalVariable(
        &module, spv_TypePointer(&module, SpvStorageClassUniformConstant, writer.sampler_type),
        SpvStorageClassUniformConstant, 0);
    spv_Decorate1(&module, sampler, SpvDecorationDescriptorSet, 0);
    spv_Decorate1(&module, sampler, SpvDecorationBinding, 1000);
    writer.samplers = &sampler;
    writer.images = images;
    /* Sampled, storage, and storage with a format for atomics */
    for (i = 0; i < 7 * 4 * 3; i++) {
        spirv_image_t* const image = &images[i];
        const uint32_t kind = i / 7 % 4;
        const uint32_t use = i / 28;
        const uint32_t texel = writer.type_ids[places[kind]];

        memset(image, 0, sizeof(*image));
        image->view_type = views[i % 7];
        image->texel_place = places[kind];
        image->is_storage = use != 0;
        image->is_raw = kind == 3;
        image->image_type = spv_TypeImage(
            &module, texel, image->view_type == IR_IMAGE_3D ? SpvDim3D : SpvDim2D, 0,
            image->view_type == IR_IMAGE_CUBE || image->view_type == IR_IMAGE_1D_ARRAY ||
                image->view_type == IR_IMAGE_2D_ARRAY,
            image->view_type == IR_IMAGE_2D_MSAA, use ? 2 : 1,
            use < 2     ? SpvImageFormatUnknown
            : kind == 0 ? SpvImageFormatR32f
            : kind == 2 ? SpvImageFormatR32i
                        : SpvImageFormatR32ui,
            ~0u);
        image->sampled_type = use ? 0 : spv_TypeSampledImage(&module, image->image_type);
        image->variable = spv_AddGlobalVariable(
            &module, spv_TypePointer(&module, SpvStorageClassUniformConstant, image->image_type),
            SpvStorageClassUniformConstant, 0);
        spv_Decorate1(&module, image->variable, SpvDecorationDescriptorSet, 0);
        spv_Decorate1(&module, image->variable, SpvDecorationBinding, i);
    }
    for (i = 0; i < 7 * 4 * 3; i++) {
        const uint32_t view = images[i].view_type;
        const uint32_t kind = i / 7 % 4;
        const uint32_t use = i / 28;
        const int is_ms = view == IR_IMAGE_2D_MSAA;
        const int is_flat = view != IR_IMAGE_3D;
        const ir_value_t handle = ir_value_u32(i);
        const ir_value_t one = ir_value(IR_VALUE_F32, 0x3F800000u);
        const ir_value_t offset = view == IR_IMAGE_1D || view == IR_IMAGE_1D_ARRAY
                                      ? ir_value_u32(3)
                                      : ir_make_2(place, DXIL_IR_OP_CompositeConstructU32x2,
                                                  ir_value_u32(1), ir_value_u32(2));
        const ir_value_t at = coords_of(view, 0);
        const ir_value_t near = coords_of(view, 1);
        const ir_value_t slope =
            view == IR_IMAGE_1D || view == IR_IMAGE_1D_ARRAY ? one : operand_of(IR_VALUE_F32X2, 0);
        ir_value_t args[6];
        uint32_t op;

        if (kind == 3 && use != 2) {
            continue; /* only for atomics */
        }
        args[0] = handle;
        args[1] = ir_value_u32(0);
        args[2] = ir_value(IR_VALUE_U1, !use && !is_ms);
        ir_make(place, DXIL_IR_OP_ImageQueryDimensions, 0, args, 3);
        args[1] = at;
        args[2] = use || is_ms ? none : ir_value_u32(0);
        args[3] = is_ms ? operand_of(IR_VALUE_U32, 0) : none;
        ir_make(place, DXIL_IR_OP_ImageRead, 0, args, 4);
        if (use) {
            args[4] = operand_of(IR_VALUE_F32X4, 0);
            ir_make(place, DXIL_IR_OP_ImageWrite, 0, args, 5);
        }
        if (use == 2 && !is_ms) {
            /* Whole numbers' atomics are of those alone, and raw floats have all */
            for (op = DXIL_IR_OP_ImageAtomicIAdd32; op <= DXIL_IR_OP_ImageAtomicCmpSwap32; op++) {
                const int is_extreme =
                    op == DXIL_IR_OP_ImageAtomicFMin32 || op == DXIL_IR_OP_ImageAtomicFMax32;

                if (kind == 2 || (kind == 0 && !is_extreme)) {
                    continue;
                }
                args[2] = is_extreme ? one : ir_make_0(place, DXIL_IR_OP_UndefU32);
                args[3] = ir_value_u32(1);
                ir_make(place, op, 0, args, ir_op_operand_count(op));
            }
        }
        if (use || is_ms) {
            continue;
        }
        args[1] = near;
        args[2] = one;
        args[3] = is_flat ? offset : none;
        ir_make(place, DXIL_IR_OP_ImageSampleImplicitLod, 0, args, 4);
        ir_make(place, DXIL_IR_OP_ImageSampleExplicitLod, 0, args, 4);
        args[2] = none;
        ir_make(place, DXIL_IR_OP_ImageSampleImplicitLod, 0, args, 4);
        ir_make(place, DXIL_IR_OP_ImageQueryLod, 0, args, 2);
        if (is_flat) {
            args[2] = args[3] = slope;
            args[4] = offset;
            args[5] = none;
            ir_make(place, DXIL_IR_OP_ImageGradient, 0, args, 6);
            args[2] = offset;
            args[3] = one;
            ir_make(place, DXIL_IR_OP_ImageGather, 2u << IR_TEXTURE_GATHER_COMPONENT, args, 3);
            ir_make(place, DXIL_IR_OP_ImageGatherDref, 0, args, 4);
            args[2] = view == IR_IMAGE_1D || view == IR_IMAGE_1D_ARRAY
                          ? ir_make_0(place, DXIL_IR_OP_UndefU32)
                          : ir_make_0(place, DXIL_IR_OP_UndefU32x2);
            ir_make(place, DXIL_IR_OP_ImageGather, 0, args, 3);
            if (kind == 0) {
                args[2] = one;
                args[3] = one;
                args[4] = offset;
                ir_make(place, DXIL_IR_OP_ImageSampleDrefImplicitLod, 0, args, 5);
                ir_make(place, DXIL_IR_OP_ImageSampleDrefExplicitLod, 0, args, 5);
            }
        }
        count++;
    }
    nodes[0].type = DXIL_IR_NODE_BLOCK;
    nodes[0].data.block = block;
    nodes[1].type = DXIL_IR_NODE_RETURN;
    spirv_write_code(&writer, nodes, 2, &block, 1);
    spv_OpFunctionEnd(&module);
    for (i = module.gap; i < module.sec[SPV_SEC_CODE].n; i += module.sec[SPV_SEC_CODE].v[i] >> 16) {
        const uint32_t* const inst = &module.sec[SPV_SEC_CODE].v[i];

        alphas += (inst[0] & 0xFFFF) == SpvOpCompositeInsert;
        gathers += (inst[0] & 0xFFFF) == SpvOpImageGather && inst[5] == two;
    }
    /* One for each kind of raw image, and five or so of each kind of texel */
    if (alphas != 7 || gathers != 15) {
        printf("spirv_code_test: %u alphas of raw images, %u gathers of blue\n", alphas, gathers);
        failures++;
    }
    if (count != 18) {
        printf("spirv_code_test: %u images were tried\n", count);
        failures++;
    }
    save(folder, is_pixel ? "images_of_pixels" : "images", &writer.lane_variable, 1, main_function);
}

int main(int argc, char** argv) {
    const char* const folder = argc > 1 ? argv[1] : ".";

    spv_module_init(&module, spv_module_heap_grow, NULL);
    test_values();
    test_memory();
    test_cubes();
    test_small_floats();
    test_all(folder);
    test_loop(folder, 0);
    test_loop(folder, 1);
    test_images(folder, 0);
    test_images(folder, 1);
    spv_module_free(&module);
    ir_inst_pool_free(&pool);
    if (failures) {
        printf("spirv_code_test: %d failed\n", failures);
        return 1;
    }
    printf("spirv_code_test: ok\n");
    return 0;
}
