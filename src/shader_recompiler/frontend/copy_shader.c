/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "shader_recompiler/frontend/copy_shader.h"

#include <string.h>

#include "shader_recompiler/frontend/gcn_decode.h"

#define FIRST_WORD 0xBEEB03FFu /* s_mov_b32 vcc_hi, <literal> */

#define REGISTERS 256u
#define UNKNOWN 0xFFFFFFFFu
#define ATTRIBUTE_PARAMETER_0 32u

/* What an operand is, of the constants and scalar registers that are known */
static uint32_t operand_value(const gcn_operand_t* operand, const uint32_t* scalars) {
    switch (operand->field) {
    case GCN_FIELD_SGPR:
    case GCN_FIELD_VCC_LO:
    case GCN_FIELD_VCC_HI:
    case GCN_FIELD_M0:
        return operand->code < REGISTERS ? scalars[operand->code] : UNKNOWN;
    case GCN_FIELD_ZERO:
        return 0;
    case GCN_FIELD_INT_POS:
        return operand->code - GCN_FIELD_INT_POS + 1;
    case GCN_FIELD_LITERAL:
        return operand->code;
    default:
        return UNKNOWN;
    }
}

static void set_scalar(uint32_t* scalars, const gcn_operand_t* operand, uint32_t value) {
    if (operand->code < REGISTERS) {
        scalars[operand->code] = value;
    }
}

/* Puts a word in its place by its offset. The last to be exported of an offset counts. */
static int add_word(gcn_copy_shader_t* shader, uint32_t ring_offset, uint32_t attribute,
                    uint32_t component) {
    uint32_t at = shader->word_count;

    while (at > 0 && shader->words[at - 1].ring_offset >= ring_offset) {
        at--;
    }
    if (at == shader->word_count || shader->words[at].ring_offset != ring_offset) {
        if (shader->word_count == GCN_COPY_WORDS_MAX) {
            return 0;
        }
        memmove(&shader->words[at + 1], &shader->words[at],
                (shader->word_count - at) * sizeof(shader->words[0]));
        shader->word_count++;
    }
    shader->words[at].ring_offset = ring_offset;
    shader->words[at].attribute = (uint8_t)attribute;
    shader->words[at].component = (uint8_t)component;
    return 1;
}

int gcn_copy_shader_parse(gcn_copy_shader_t* shader, const uint32_t* code, size_t word_count) {
    const uint32_t* const end = code + word_count;
    uint32_t scalars[REGISTERS];
    uint32_t offsets[REGISTERS]; /* where in the ring each vector register is from */
    uint32_t last_attribute = 0;
    gcn_inst_t inst;

    memset(shader, 0, sizeof(*shader));
    memset(scalars, 0xFF, sizeof(scalars));
    memset(offsets, 0xFF, sizeof(offsets));
    if (word_count == 0 || code[0] != FIRST_WORD) {
        return 0;
    }
    while (code != end) {
        const uint32_t word = code[0];
        uint32_t a;
        uint32_t b;
        uint32_t i;

        code = gcn_decode(code, end, &inst);
        switch (inst.opcode) {
        case GCN_S_LSHL_B32:
        case GCN_S_BFM_B32:
            a = operand_value(&inst.src[0], scalars);
            b = operand_value(&inst.src[1], scalars);
            if (a == UNKNOWN || b == UNKNOWN) {
                a = UNKNOWN;
            } else if (inst.opcode == GCN_S_BFM_B32) {
                a = (((uint32_t)1 << (a & 31)) - 1) << (b & 31);
            } else {
                a <<= b & 31;
            }
            set_scalar(scalars, &inst.dst[0], a);
            break;
        case GCN_S_ADD_U32:
        case GCN_S_ADD_I32:
        case GCN_S_OR_B32:
            a = operand_value(&inst.src[0], scalars);
            b = operand_value(&inst.src[1], scalars);
            if (a == UNKNOWN || b == UNKNOWN) {
                a = UNKNOWN;
            } else {
                a = inst.opcode == GCN_S_OR_B32 ? a | b : a + b;
            }
            set_scalar(scalars, &inst.dst[0], a);
            break;
        case GCN_S_MOVK_I32:
            set_scalar(scalars, &inst.dst[0], (uint32_t)(int32_t)(int16_t)(word & 0xFFFF));
            break;
        case GCN_S_ADDK_I32:
            a = inst.dst[0].code < REGISTERS ? scalars[inst.dst[0].code] : UNKNOWN;
            if (a != UNKNOWN) {
                scalars[inst.dst[0].code] = a + (uint32_t)(int32_t)(int16_t)(word & 0xFFFF);
            }
            break;
        case GCN_S_MOV_B32:
            set_scalar(scalars, &inst.dst[0], operand_value(&inst.src[0], scalars));
            break;
        case GCN_BUFFER_LOAD_DWORD:
            a = operand_value(&inst.src[3], scalars);
            if (inst.src[1].code >= REGISTERS) {
                break;
            }
            if (a == UNKNOWN && shader->unknown_count++ == 0) {
                shader->unknown_code = code[-1];
            }
            offsets[inst.src[1].code] = a == UNKNOWN ? UNKNOWN : a + (word & 0xFFF);
            shader->load_count++;
            break;
        case GCN_EXP:
            a = word >> 4 & 0x3F;
            for (i = 0; i < inst.src_count; i++) {
                if (!(word >> i & 1) || inst.src[i].code >= REGISTERS ||
                    offsets[inst.src[i].code] == UNKNOWN) {
                    continue;
                }
                if (!add_word(shader, offsets[inst.src[i].code], a, i)) {
                    return 0;
                }
                if (a > last_attribute) {
                    last_attribute = a;
                }
            }
            break;
        default:
            break;
        }
    }
    if (last_attribute >= ATTRIBUTE_PARAMETER_0) {
        shader->parameter_count = last_attribute - ATTRIBUTE_PARAMETER_0 + 1;
    }
    if (shader->word_count > 1) {
        /* Each word of a vertex is there for all of the vertices, of 16 invocations together */
        shader->vertex_count = (shader->words[1].ring_offset - shader->words[0].ring_offset) / 64;
    }
    return 1;
}

const gcn_copy_word_t* gcn_copy_shader_find(const gcn_copy_shader_t* shader, uint32_t ring_offset) {
    uint32_t low = 0;
    uint32_t high = shader->word_count;

    while (low < high) {
        const uint32_t middle = (low + high) / 2;

        if (shader->words[middle].ring_offset < ring_offset) {
            low = middle + 1;
        } else {
            high = middle;
        }
    }
    return low < shader->word_count && shader->words[low].ring_offset == ring_offset
               ? &shader->words[low]
               : NULL;
}
