/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* A shader's IR as the core dumps it in text (the Dump Shaders option: <stage>_<hash>.
 * irprogram.txt and .asl.txt), read back into the flat view and given to the IR to DXIL
 * translator: for running the translator over the shaders of a real game without the game.
 *
 *   dxil_ir_text <vs|es|gs|fs|cs> <file.irprogram.txt> <file.asl.txt> [container to write]
 *   dxil_ir_text flat <file.irflat.bin> [container to write]
 *
 * The second form reads the program itself, which the same option writes beside the text
 * (<stage>_<hash>.irflat.bin, dxil_ir_file.h): every number exact and every image's kind as
 * the game has it, so that is the one to compare results with.
 *
 * It prints one line: "ok <bytes>", or "refused <opcode>" for a program with an instruction
 * that is not translated yet, or "refused input attribute <number>" (or output) for one the
 * stage cannot read or write yet (exit 3), or what it could not read (exit 2).
 *
 * The text is not the whole program: a float is printed to six digits, a value in a phi
 * carries no type (taken from the phi's other values, or from how it is written), the flags
 * of most instructions are not printed, and nothing says what kind an image is (each is taken
 * for a 2D texture of floats). Good for finding what is not translated and
 * for giving the validator real shapes; not for comparing results. A checking tool, no part
 * of the core.
 *
 *   D=src/shader_recompiler/backend/dxil
 *   cc -O1 -Isrc -Ilibretro/libretro-common/include tools/dxil_ir_text.c $D/dxil_emit.c \
 *      $D/dxil_hull.c $D/dxil_ir_file.c $D/dxil_shader.c $D/dxil_parts.c $D/dxil_module.c \
 *      $D/dxil_container.c $D/dxil_bitstream.c -o dxil_ir_text */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "shader_recompiler/backend/dxil/dxil_emit.h"
#include "shader_recompiler/backend/dxil/dxil_ir_file.h"
#include "shader_recompiler/backend/dxil/dxil_shader.h"

/* The opcodes' names, results and operands, from the generated list */
#define TEXT_Void DXIL_IR_TYPE_VOID
#define TEXT_Opaque DXIL_IR_TYPE_OPAQUE
#define TEXT_ScalarReg (1u << 1)
#define TEXT_VectorReg (1u << 2)
#define TEXT_VirtualReg (1u << 3)
#define TEXT_Attribute DXIL_IR_TYPE_ATTRIBUTE
#define TEXT_Patch (1u << 5)
#define TEXT_U1 DXIL_IR_TYPE_U1
#define TEXT_U8 DXIL_IR_TYPE_U8
#define TEXT_U16 DXIL_IR_TYPE_U16
#define TEXT_U32 DXIL_IR_TYPE_U32
#define TEXT_U64 DXIL_IR_TYPE_U64
#define TEXT_F16 DXIL_IR_TYPE_F16
#define TEXT_F32 DXIL_IR_TYPE_F32
#define TEXT_F64 DXIL_IR_TYPE_F64
#define TEXT_U32x2 DXIL_IR_TYPE_U32X2
#define TEXT_U32x3 DXIL_IR_TYPE_U32X3
#define TEXT_U32x4 DXIL_IR_TYPE_U32X4
#define TEXT_F16x2 DXIL_IR_TYPE_F16X2
#define TEXT_F16x3 DXIL_IR_TYPE_F16X3
#define TEXT_F16x4 DXIL_IR_TYPE_F16X4
#define TEXT_F32x2 DXIL_IR_TYPE_F32X2
#define TEXT_F32x3 DXIL_IR_TYPE_F32X3
#define TEXT_F32x4 DXIL_IR_TYPE_F32X4
#define TEXT_F64x2 DXIL_IR_TYPE_F64X2
#define TEXT_F64x3 DXIL_IR_TYPE_F64X3
#define TEXT_F64x4 DXIL_IR_TYPE_F64X4
#define TEXT_StringLiteral (1u << 26)

typedef struct text_opcode {
    const char* name;
    uint32_t result;
    uint32_t operand_count;
    uint32_t operands[6];
} text_opcode_t;

static const char* const text_names[DXIL_IR_OP_COUNT] = {
#define TEXT_NAME(name, type) #name,
    DXIL_IR_OPCODES(TEXT_NAME)
#undef TEXT_NAME
};

static const uint32_t text_results[DXIL_IR_OP_COUNT] = {
#define TEXT_RESULT(name, type) TEXT_##type,
    DXIL_IR_OPCODES(TEXT_RESULT)
#undef TEXT_RESULT
};

static const uint32_t text_operands[DXIL_IR_OP_COUNT][6] = {
#define TEXT_OPERANDS(name, count, a, b, c, d, e, f)                                           \
    {TEXT_##a, TEXT_##b, TEXT_##c, TEXT_##d, TEXT_##e, TEXT_##f},
    DXIL_IR_OPCODE_OPERANDS(TEXT_OPERANDS)
#undef TEXT_OPERANDS
};

/* IR::Attribute's names, each at its number */
static const struct {
    const char* name;
    unsigned first;
    unsigned count; /* more than one: the name is followed by a number */
} text_attributes[] = {
    {"RenderTarget", 0, 8},
    {"Depth", 8, 1},
    {"Null", 9, 1},
    {"Position", 12, 4},
    {"Param", 32, 32},
    {"ClipDistance", 64, 1},
    {"CullDistance", 65, 1},
    {"RenderTargetIndex", 66, 1},
    {"ViewportIndex", 67, 1},
    {"VertexId", 68, 1},
    {"PrimitiveId", 69, 1},
    {"InstanceId", 70, 1},
    {"IsFrontFace", 71, 1},
    {"SampleIndex", 72, 1},
    {"GlobalInvocationId", 73, 1},
    {"WorkgroupId", 74, 1},
    {"WorkgroupIndex", 75, 1},
    {"LocalInvocationId", 76, 1},
    {"LocalInvocationIndex", 77, 1},
    {"FragCoord", 78, 1},
    {"BaryCoordNoPersp", 79, 1},
    {"BaryCoordNoPerspCentroid", 80, 1},
    {"BaryCoordNoPerspSample", 81, 1},
    {"BaryCoordSmooth", 82, 1},
    {"BaryCoordSmoothCentroid", 83, 1},
    {"BaryCoordSmoothSample", 84, 1},
    {"BaryCoordPullModel", 85, 1},
    {"InvocationId", 86, 1},
    {"PatchVertices", 87, 1},
    {"TessellationEvaluationPointU", 88, 1},
    {"TessellationEvaluationPointV", 89, 1},
    {"PackedHullInvocationInfo", 90, 1},
    {"OffChipLdsBase", 91, 1},
    {"TessFactorsBufferBase", 92, 1},
    {"PointSize", 93, 1},
    {"StencilRef", 94, 1},
    {"SampleMask", 95, 1},
    {"PackedAncillary", 96, 1},
    {"SubgroupLtMask", 97, 1},
    {"BaseVertex", 98, 1},
    {"BaseInstance", 99, 1},
    {"IsHelperInvocation", 100, 1}};

static void fail(const char* what, const char* detail) {
    printf("unreadable: %s%s%s\n", what, detail ? ": " : "", detail ? detail : "");
    exit(2);
}

static char* read_text(const char* path) {
    FILE* const file = fopen(path, "rb");
    char* text;
    long size = 0;
    if (!file || fseek(file, 0, SEEK_END) != 0 || (size = ftell(file)) < 0 ||
        fseek(file, 0, SEEK_SET) != 0) {
        fail("cannot open", path);
    }
    text = (char*)malloc((size_t)size + 1);
    if (!text || fread(text, 1, (size_t)size, file) != (size_t)size) {
        fail("cannot read", path);
    }
    text[size] = '\0';
    fclose(file);
    return text;
}

/* The program being read */
static dxil_ir_value_t* text_args;
static dxil_ir_inst_t* text_insts;
static dxil_ir_block_t* text_blocks;
static dxil_ir_node_t* text_nodes;
static uint32_t* text_number_of; /* a printed %number's instruction, ~0u: none */
static uint32_t text_numbers;
static dxil_ir_program_t text_program;
static dxil_ir_image_t text_images[DXIL_EMIT_IMAGES_MAX];
/* A phi's operand that was a value of its own: typed once the phi's type is known */
static unsigned char* text_untyped;

static int starts(const char* at, const char* word) {
    return strncmp(at, word, strlen(word)) == 0;
}

static int name_char(int c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
}

static uint32_t float_bits(double value) {
    const float single = (float)value;
    uint32_t bits;
    memcpy(&bits, &single, sizeof(bits));
    return bits;
}

/* A number as %g prints one: also inf and nan */
static double number_of(const char* at, char** end) {
    const char* p = at;
    int negative = 0;
    if (*p == '-') {
        negative = 1;
        p++;
    }
    if (starts(p, "inf")) {
        *end = (char*)p + 3;
        return negative ? -1e300 * 1e300 : 1e300 * 1e300;
    }
    if (starts(p, "nan")) {
        double zero = 0.0;
        *end = (char*)p + 3;
        while (**end == '(' || name_char(**end) || **end == ')') {
            (*end)++;
        }
        return zero / zero;
    }
    return strtod(at, end);
}

/* Whether a number is written as a float is: with a point, an exponent, inf or nan */
static int looks_float(const char* at, const char* end) {
    for (; at < end; at++) {
        if (*at == '.' || *at == 'e' || *at == 'n' || *at == 'i') {
            return 1;
        }
    }
    return 0;
}

static int attribute_of(const char* at, const char** end, unsigned* attribute) {
    const char* p = at;
    size_t length;
    unsigned i;
    while (name_char(*p)) {
        p++;
    }
    length = (size_t)(p - at);
    for (i = 0; i < sizeof(text_attributes) / sizeof(text_attributes[0]); i++) {
        const size_t name = strlen(text_attributes[i].name);
        if (text_attributes[i].count == 1) {
            if (length == name && strncmp(at, text_attributes[i].name, name) == 0) {
                *attribute = text_attributes[i].first;
                *end = p;
                return 1;
            }
        } else if (length > name && strncmp(at, text_attributes[i].name, name) == 0 &&
                   at[name] >= '0' && at[name] <= '9') {
            const unsigned number = (unsigned)strtoul(at + name, NULL, 10);
            if (number < text_attributes[i].count) {
                *attribute = text_attributes[i].first + number;
                *end = p;
                return 1;
            }
        }
    }
    return 0;
}

/* One operand at @at, expected to be of @expected; where it ends into @end. An instruction's
 * result is left as its printed number, to be made its place once all are known. */
static dxil_ir_value_t operand_of(const char* at, const char** end, uint32_t expected,
                                  int* untyped) {
    dxil_ir_value_t value;
    char* stop;
    value.type = DXIL_IR_TYPE_VOID;
    value.reserved = 0;
    value.payload = 0;
    *untyped = 0;
    if (*at == '%') {
        value.type = DXIL_IR_TYPE_OPAQUE;
        value.payload = strtoul(at + 1, &stop, 10);
        *end = stop;
        return value;
    }
    if (*at == '#') {
        at++;
        if (starts(at, "true") || starts(at, "false")) {
            value.type = DXIL_IR_TYPE_U1;
            value.payload = *at == 't';
            *end = at + (*at == 't' ? 4 : 5);
            return value;
        }
        {
            const double number = number_of(at, &stop);
            if (stop == at) {
                fail("a number", at);
            }
            *end = stop;
            switch (expected) {
            case DXIL_IR_TYPE_F32:
                value.type = DXIL_IR_TYPE_F32;
                value.payload = float_bits(number);
                break;
            case DXIL_IR_TYPE_U64:
                value.type = DXIL_IR_TYPE_U64;
                value.payload = strtoul(at, NULL, 10);
                break;
            case DXIL_IR_TYPE_U1:
            case DXIL_IR_TYPE_U8:
            case DXIL_IR_TYPE_U16:
            case DXIL_IR_TYPE_U32:
                value.type = expected;
                value.payload = strtoul(at, NULL, 10);
                break;
            default:
                /* Any type would do there: by how it is written */
                if (looks_float(at, stop)) {
                    value.type = DXIL_IR_TYPE_F32;
                    value.payload = float_bits(number);
                } else {
                    value.type = DXIL_IR_TYPE_U32;
                    value.payload = strtoul(at, NULL, 10);
                    *untyped = 1;
                }
                break;
            }
            return value;
        }
    }
    {
        unsigned attribute;
        if (attribute_of(at, end, &attribute)) {
            value.type = DXIL_IR_TYPE_ATTRIBUTE;
            value.payload = attribute;
            return value;
        }
    }
    /* One of the console's user data registers, by its number */
    if (starts(at, "SGPR")) {
        value.type = DXIL_IR_TYPE_SCALAR_REG;
        value.payload = strtoul(at + 4, &stop, 10);
        *end = stop;
        return value;
    }
    /* A register, a patch, a string, <null>: nothing the translator takes. Kept as a value of
     * no type, which it refuses. */
    while (*at && *at != ',' && *at != '\n' && !(at[0] == ' ' && at[1] == '(')) {
        at++;
    }
    *end = at;
    return value;
}

static unsigned opcode_of(const char* at, const char** end) {
    const char* p = at;
    unsigned i;
    while (name_char(*p)) {
        p++;
    }
    for (i = 0; i < DXIL_IR_OP_COUNT; i++) {
        if (strlen(text_names[i]) == (size_t)(p - at) &&
            strncmp(at, text_names[i], (size_t)(p - at)) == 0) {
            *end = p;
            return i;
        }
    }
    fail("an opcode", at);
    return 0;
}

static void read_program(char* text) {
    size_t lines = 1;
    char* p;
    char* line;
    uint32_t i;
    for (p = text; *p; p++) {
        lines += *p == '\n';
    }
    text_insts = (dxil_ir_inst_t*)calloc(lines, sizeof(*text_insts));
    text_blocks = (dxil_ir_block_t*)calloc(lines, sizeof(*text_blocks));
    text_args = (dxil_ir_value_t*)calloc(lines * 16, sizeof(*text_args));
    text_untyped = (unsigned char*)calloc(lines * 16, 1);
    text_numbers = (uint32_t)lines * 4 + 16;
    text_number_of = (uint32_t*)malloc(text_numbers * sizeof(uint32_t));
    if (!text_insts || !text_blocks || !text_args || !text_untyped || !text_number_of) {
        fail("no memory", NULL);
    }
    memset(text_number_of, 0xff, text_numbers * sizeof(uint32_t));
    text_program.insts = text_insts;
    text_program.blocks = text_blocks;
    text_program.args = text_args;

    for (line = text; *line; line = p) {
        const char* at = line;
        const char* end;
        dxil_ir_inst_t* inst;
        unsigned opcode;
        unsigned operand = 0;
        p = strchr(line, '\n');
        p = p ? p + 1 : line + strlen(line);
        if (starts(at, "Block")) {
            text_blocks[text_program.block_count].first_inst = text_program.inst_count;
            text_program.block_count++;
            continue;
        }
        if (*at != '[') {
            continue;
        }
        if (text_program.block_count == 0) {
            fail("an instruction before any block", NULL);
        }
        at = strchr(at, ']');
        if (!at) {
            fail("an instruction's line", line);
        }
        at++;
        while (*at == ' ') {
            at++;
        }
        inst = &text_insts[text_program.inst_count];
        if (*at == '%') {
            char* stop;
            const unsigned long number = strtoul(at + 1, &stop, 10);
            if (number >= text_numbers) {
                fail("an instruction's number", line);
            }
            text_number_of[number] = text_program.inst_count;
            at = stop;
            while (*at == ' ' || *at == '=') {
                at++;
            }
        }
        opcode = opcode_of(at, &end);
        at = end;
        inst->opcode = (uint16_t)opcode;
        inst->type = text_results[opcode];
        inst->first_arg = text_program.arg_count;
        /* The flags some have printed before their operands: skipped */
        if (starts(at, " (") && !starts(at, " (uses:")) {
            at = strchr(at, ')');
            if (!at) {
                fail("an instruction's flags", line);
            }
            at++;
        }
        while (*at == ' ') {
            at++;
        }
        while (*at && *at != '\n' && *at != '\r' && *at != '(') {
            int untyped;
            if (opcode == DXIL_IR_OP_Phi) {
                /* [ value, {Block $n} ]: the block first in the flat view */
                dxil_ir_value_t value;
                const char* block;
                if (*at != '[') {
                    fail("a phi's operand", line);
                }
                at++;
                while (*at == ' ') {
                    at++;
                }
                value = operand_of(at, &end, DXIL_IR_TYPE_OPAQUE, &untyped);
                block = strchr(end, '$');
                if (!block) {
                    fail("a phi's block", line);
                }
                text_args[text_program.arg_count].type = DXIL_IR_TYPE_VOID;
                text_args[text_program.arg_count].payload = strtoul(block + 1, NULL, 10);
                text_program.arg_count++;
                text_untyped[text_program.arg_count] = (unsigned char)(value.type != 1u);
                text_args[text_program.arg_count++] = value;
                at = strchr(block, ']');
                if (!at) {
                    fail("a phi's operand", line);
                }
                at++;
                inst->arg_count = (uint16_t)(inst->arg_count + 2);
            } else {
                text_args[text_program.arg_count++] =
                    operand_of(at, &end, operand < 6 ? text_operands[opcode][operand] : 0,
                               &untyped);
                at = end;
                inst->arg_count++;
                operand++;
                if (*at == '<') {
                    at = strchr(at, '>');
                    if (!at) {
                        fail("a type error's end", line);
                    }
                    at++;
                }
            }
            /* " (uses" and what follows it end the operands */
            while ((*at == ',' || *at == ' ') && !(at[0] == ' ' && at[1] == '(')) {
                at++;
            }
            if (at[0] == ' ' && at[1] == '(') {
                break;
            }
        }
        text_blocks[text_program.block_count - 1].inst_count++;
        text_program.inst_count++;
    }

    /* Printed numbers to places */
    for (i = 0; i < text_program.arg_count; i++) {
        if (text_args[i].type == DXIL_IR_TYPE_OPAQUE) {
            if (text_args[i].payload >= text_numbers ||
                text_number_of[text_args[i].payload] == 0xffffffffu) {
                fail("a value that no instruction gives", NULL);
            }
            text_args[i].payload = text_number_of[text_args[i].payload];
        }
    }
}

/* The phis' types: from what goes into them, round and round until nothing changes; then a
 * phi's own values, which the text gives no type, take the phi's */
static void type_phis(void) {
    int changed = 1;
    uint32_t i;
    unsigned a;
    while (changed) {
        changed = 0;
        for (i = 0; i < text_program.inst_count; i++) {
            dxil_ir_inst_t* const inst = &text_insts[i];
            if (inst->opcode != DXIL_IR_OP_Phi || inst->type != DXIL_IR_TYPE_OPAQUE) {
                continue;
            }
            for (a = 1; a < inst->arg_count; a += 2) {
                const dxil_ir_value_t* const value = &text_args[inst->first_arg + a];
                const uint32_t type = value->type == DXIL_IR_TYPE_OPAQUE
                                          ? text_insts[value->payload].type
                                          : DXIL_IR_TYPE_OPAQUE;
                if (type != DXIL_IR_TYPE_OPAQUE && type != DXIL_IR_TYPE_VOID) {
                    inst->type = type;
                    changed = 1;
                    break;
                }
            }
        }
    }
    for (i = 0; i < text_program.inst_count; i++) {
        dxil_ir_inst_t* const inst = &text_insts[i];
        if (inst->opcode != DXIL_IR_OP_Phi) {
            continue;
        }
        if (inst->type == DXIL_IR_TYPE_OPAQUE) {
            /* Only values of its own go in: what the first is written as */
            inst->type = text_args[inst->first_arg + 1].type;
        }
        for (a = 1; a < inst->arg_count; a += 2) {
            dxil_ir_value_t* const value = &text_args[inst->first_arg + a];
            if (value->type == DXIL_IR_TYPE_U32 && inst->type == DXIL_IR_TYPE_F32) {
                value->type = DXIL_IR_TYPE_F32;
                value->payload = float_bits((double)value->payload);
            } else if (value->type == DXIL_IR_TYPE_U32 && inst->type == DXIL_IR_TYPE_U64) {
                value->type = DXIL_IR_TYPE_U64;
            }
        }
    }
}

static uint32_t block_after(const char* line, const char* key) {
    const char* at = strstr(line, key);
    const char* stop = strchr(line, '\n');
    if (!at || (stop && at > stop)) {
        fail("a node's block", key);
    }
    at = strchr(at, '$');
    if (!at) {
        fail("a node's block", key);
    }
    return (uint32_t)strtoul(at + 1, NULL, 10);
}

static dxil_ir_value_t condition_of(const char* line) {
    const char* at = strstr(line, "cond = ");
    const char* end;
    dxil_ir_value_t value;
    int untyped;
    if (!at) {
        fail("a node's condition", line);
    }
    value = operand_of(at + 7, &end, DXIL_IR_TYPE_U1, &untyped);
    if (value.type == DXIL_IR_TYPE_OPAQUE) {
        if (value.payload >= text_numbers || text_number_of[value.payload] == 0xffffffffu) {
            fail("a condition that no instruction gives", NULL);
        }
        value.payload = text_number_of[value.payload];
    }
    return value;
}

static void read_structure(char* text) {
    size_t lines = 1;
    char* p;
    char* line;
    for (p = text; *p; p++) {
        lines += *p == '\n';
    }
    text_nodes = (dxil_ir_node_t*)calloc(lines, sizeof(*text_nodes));
    if (!text_nodes) {
        fail("no memory", NULL);
    }
    text_program.nodes = text_nodes;
    for (line = text; *line; line = p) {
        dxil_ir_node_t* const node = &text_nodes[text_program.node_count];
        p = strchr(line, '\n');
        p = p ? p + 1 : line + strlen(line);
        if (starts(line, "Block:")) {
            node->type = DXIL_IR_NODE_BLOCK;
            node->block = block_after(line, "Block:");
        } else if (starts(line, "If:")) {
            node->type = DXIL_IR_NODE_IF;
            node->condition = condition_of(line);
            node->block = block_after(line, "body =");
            node->merge = block_after(line, "merge =");
        } else if (starts(line, "EndIf:")) {
            node->type = DXIL_IR_NODE_END_IF;
            node->merge = block_after(line, "merge =");
        } else if (starts(line, "Loop:")) {
            node->type = DXIL_IR_NODE_LOOP;
            node->block = block_after(line, "body =");
            node->other = block_after(line, "continue =");
            node->merge = block_after(line, "merge =");
        } else if (starts(line, "Repeat:")) {
            node->type = DXIL_IR_NODE_REPEAT;
            node->condition = condition_of(line);
            node->block = block_after(line, "header =");
            node->merge = block_after(line, "merge =");
        } else if (starts(line, "Break:")) {
            node->type = DXIL_IR_NODE_BREAK;
            node->condition = condition_of(line);
            node->merge = block_after(line, "merge =");
            node->other = block_after(line, "skip =");
        } else if (starts(line, "Return")) {
            node->type = DXIL_IR_NODE_RETURN;
        } else if (starts(line, "Unreachable")) {
            node->type = DXIL_IR_NODE_UNREACHABLE;
        } else {
            continue;
        }
        text_program.node_count++;
    }
}

/* Beside the container, what the translator said of the shader, as text: its stage, the
 * resources it binds and its two signatures. What a pipeline of it is made from
 * (tools/dxil_d3d12_corpus.c reads it), with no need to take the container apart. */
static void write_element(FILE* file, const char* what, const dxil_signature_element_t* element) {
    fprintf(file, "%s %s %u %u %u %u %u %u %u %u %u\n", what, element->name,
            (unsigned)element->index, (unsigned)element->semantic, (unsigned)element->type,
            (unsigned)element->interpolation, (unsigned)element->row,
            (unsigned)element->first_column, (unsigned)element->columns,
            (unsigned)element->used, (unsigned)element->no_register);
}

static void write_description(const char* container, const dxil_emit_result_t* result) {
    char* const path = (char*)malloc(strlen(container) + 5);
    FILE* file;
    unsigned i;
    if (!path) {
        fail("no memory", NULL);
    }
    strcpy(path, container);
    strcat(path, ".txt");
    file = fopen(path, "w");
    if (!file) {
        fail("cannot write", path);
    }
    fprintf(file, "stage %u\n", (unsigned)result->shader.kind);
    for (i = 0; i < result->shader.resource_count; i++) {
        const dxil_resource_binding_t* const resource = &result->resources[i];
        fprintf(file, "resource %u %u %u %u %u\n", (unsigned)resource->type,
                (unsigned)resource->space, (unsigned)resource->lower, (unsigned)resource->upper,
                (unsigned)resource->kind);
    }
    for (i = 0; i < result->shader.input_count; i++) {
        write_element(file, "input", &result->inputs[i]);
    }
    for (i = 0; i < result->shader.output_count; i++) {
        write_element(file, "output", &result->outputs[i]);
    }
    fclose(file);
    free(path);
}

int main(int argc, char** argv) {
    static dxil_emit_result_t result;
    dxil_limits_t limits;
    dxil_module_t* module;
    void* storage;
    void* scratch;
    unsigned char* out;
    size_t storage_size;
    size_t capacity;
    size_t size;
    const int flat = argc >= 3 && strcmp(argv[1], "flat") == 0;
    if (!flat && (argc < 4 || (strcmp(argv[1], "vs") != 0 && strcmp(argv[1], "fs") != 0 &&
                               strcmp(argv[1], "cs") != 0 && strcmp(argv[1], "gs") != 0 &&
                               strcmp(argv[1], "es") != 0))) {
        printf("usage: dxil_ir_text <vs|es|gs|fs|cs> <file.irprogram.txt> <file.asl.txt> "
               "[container]\n"
               "       dxil_ir_text flat <file.irflat.bin> [container]\n");
        return 2;
    }
    if (flat) {
        /* The program itself, as the core wrote it: nothing to work out. malloc's memory is
         * at a multiple of 8, where the file's arrays have to be */
        FILE* const file = fopen(argv[2], "rb");
        long length = 0;
        void* bytes;
        if (!file || fseek(file, 0, SEEK_END) != 0 || (length = ftell(file)) < 0 ||
            fseek(file, 0, SEEK_SET) != 0) {
            fail("cannot read", argv[2]);
        }
        bytes = malloc((size_t)length + 1);
        if (!bytes || fread(bytes, 1, (size_t)length, file) != (size_t)length) {
            fail("cannot read", argv[2]);
        }
        fclose(file);
        if (!dxil_ir_file_read(bytes, (size_t)length, &text_program)) {
            printf("refused NotAProgram\n");
            return 3;
        }
    } else {
        /* The console's export stage is the vertex shader in front of a geometry shader */
        text_program.stage = argv[1][0] == 'v' || argv[1][0] == 'e' ? DXIL_SHADER_VERTEX
                             : argv[1][0] == 'c'                    ? DXIL_SHADER_COMPUTE
                             : argv[1][0] == 'g'                    ? DXIL_SHADER_GEOMETRY
                                                                    : DXIL_SHADER_PIXEL;
        /* Nor which buffer has the user data (taken for the last a program can have), nor a
         * geometry shader's primitives (triangles in, a strip of them out, 64 vertices) */
        text_program.user_data_buffer = DXIL_EMIT_BUFFERS_MAX - 1u;
        text_program.geometry_input = DXIL_IR_GEOMETRY_INPUT_TRIANGLE;
        text_program.geometry_output = DXIL_IR_GEOMETRY_OUTPUT_TRIANGLE_STRIP;
        text_program.geometry_max_vertices = 64;
        text_program.geometry_instances = 1;
        /* Nor does the text say how big a compute shader's group is: one thread */
        text_program.group_size[0] = 1;
        text_program.group_size[1] = 1;
        text_program.group_size[2] = 1;
        /* Nor how much memory it shares: all Direct3D has */
        text_program.shared_memory_size = 32768;
    }
    /* The text does not say what an image is: every one is taken for a 2D texture of floats,
     * which is the commonest and enough to see what else stops a shader */
    if (!flat) {
        unsigned i;
        for (i = 0; i < DXIL_EMIT_IMAGES_MAX; i++) {
            text_images[i].kind = DXIL_RESOURCE_KIND_TEXTURE_2D;
            text_images[i].component = DXIL_SIGNATURE_FLOAT32;
        }
        text_program.images = text_images;
        text_program.image_count = DXIL_EMIT_IMAGES_MAX;
    }
    if (!flat) {
        uint32_t n;
        read_program(read_text(argv[2]));
        type_phis();
        read_structure(read_text(argv[3]));
        /* What the text does say of an image: one a write names is written */
        for (n = 0; n < text_program.inst_count; n++) {
            const dxil_ir_inst_t* const inst = &text_program.insts[n];
            const dxil_ir_value_t* const first = &text_program.args[inst->first_arg];
            if (inst->opcode == DXIL_IR_OP_ImageWrite && inst->arg_count != 0 &&
                first->type == DXIL_IR_TYPE_U32 &&
                (first->payload & 0xffffu) < DXIL_EMIT_IMAGES_MAX) {
                text_images[first->payload & 0xffffu].written = 1;
            }
        }
    }

    /* Room by the program's size */
    dxil_emit_limits(&text_program, &limits);
    storage_size = dxil_module_storage(&limits);
    storage = malloc(storage_size);
    scratch = malloc(dxil_emit_scratch_size(&text_program) + 1);
    capacity = dxil_emit_container_room(&text_program);
    out = (unsigned char*)malloc(capacity);
    module = storage ? dxil_module_init(storage, storage_size, &limits) : NULL;
    if (!module || !scratch || !out) {
        fail("no memory", NULL);
    }
    if (!dxil_emit(&text_program, module, scratch, dxil_emit_scratch_size(&text_program),
                   &result)) {
        if (result.refused_opcode < DXIL_IR_OP_COUNT) {
            printf("refused %s\n", text_names[result.refused_opcode]);
        } else if (result.refused_attribute != DXIL_EMIT_NO_ATTRIBUTE) {
            printf("refused %s attribute %u\n",
                   result.refused_attribute_output ? "output" : "input",
                   (unsigned)result.refused_attribute);
        } else if (!dxil_module_ok(module)) {
            printf("refused NoRoomInModule\n");
        } else {
            printf("refused Structure\n");
        }
        return 3;
    }
    size = dxil_shader_write(out, capacity, &result.shader, module);
    if (size == 0) {
        printf("refused Container\n");
        return 3;
    }
    if (argc > (flat ? 3 : 4)) {
        const char* const container = argv[flat ? 3 : 4];
        FILE* const file = fopen(container, "wb");
        if (!file || fwrite(out, 1, size, file) != size) {
            fail("cannot write", container);
        }
        fclose(file);
        write_description(container, &result);
    }
    printf("ok %lu\n", (unsigned long)size);
    return 0;
}
