/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "shader_recompiler/frontend/gcn_fetch.h"

#include <string.h>

#include "shader_recompiler/frontend/gcn_decode.h"

/* The opcodes, as each encoding numbers them */
#define SOP1_S_SETPC_B64 32u
#define SOPP_S_WAITCNT 12u
#define SMRD_S_LOAD_DWORDX4 2u
#define VOP1_V_MOV_B32 1u
#define VOP2_V_ADD_I32 37u
#define OPERAND_ONE 242u /* 1.0 */

/* A V# loaded into registers: from where */
typedef struct fetch_load {
    uint8_t sgpr_base;
    uint8_t dword_offset;
} fetch_load_t;

static const char* add_attribute(gcn_fetch_t* fetch, uint32_t word0, uint32_t word1, int is_typed,
                                 const fetch_load_t* loads) {
    const uint32_t op = is_typed ? word0 >> 16 & 7u : word0 >> 18 & 0x7Fu;
    const fetch_load_t* const load = &loads[(word1 >> 16 & 0x1Fu) * 4];
    gcn_fetch_attribute_t* attribute;

    if (op > 3) {
        return "A fetch shader accesses a buffer other than by a formatted load";
    }
    if (fetch->num_attributes == GCN_FETCH_ATTRIBUTES_MAX) {
        return "A fetch shader has too many attributes";
    }
    attribute = &fetch->attributes[fetch->num_attributes++];
    attribute->inst_offset = (uint16_t)(word0 & 0xFFFu);
    attribute->dest_vgpr = (uint8_t)(word1 >> 8);
    attribute->num_elements = (uint8_t)(op + 1);
    attribute->sgpr_base = load->sgpr_base;
    attribute->dword_offset = load->dword_offset;
    attribute->instance_data = (uint8_t)word1;
    attribute->data_format = is_typed ? (uint8_t)(word0 >> 19 & 0xFu) : 0;
    attribute->num_format = is_typed ? (uint8_t)(word0 >> 23 & 7u) : 0;
    attribute->unused_byte = 0;
    return NULL;
}

const char* gcn_fetch_parse(gcn_fetch_t* fetch, const uint32_t* code, size_t max_words) {
    fetch_load_t loads[128];
    size_t at = 0;

    memset(loads, 0, sizeof(loads));
    fetch->size = 0;
    fetch->num_attributes = 0;
    fetch->num_ones = 0;
    fetch->vertex_offset_sgpr = -1;
    fetch->instance_offset_sgpr = -1;
    while (at < max_words) {
        const uint32_t word = code[at++];
        const uint32_t vdst = word >> 17 & 0xFFu;
        const uint32_t src0 = word & 0x1FFu;
        const unsigned encoding = gcn_encoding_of(word);
        const char* wrong;

        switch (encoding) {
        case GCN_ENC_SOP1:
            if ((word >> 8 & 0xFFu) != SOP1_S_SETPC_B64) {
                return "A fetch shader does scalar arithmetic";
            }
            fetch->size = (uint32_t)(at * sizeof(*code));
            return NULL;
        case GCN_ENC_SOPP:
            if ((word >> 16 & 0x7Fu) != SOPP_S_WAITCNT) {
                return "A fetch shader branches";
            }
            break;
        case GCN_ENC_SMRD:
            if ((word >> 22 & 0x1Fu) != SMRD_S_LOAD_DWORDX4) {
                return "A fetch shader loads other than a V#";
            }
            /* The address is in a pair of registers */
            loads[word >> 15 & 0x7Fu].sgpr_base = (uint8_t)((word >> 9 & 0x3Fu) * 2);
            loads[word >> 15 & 0x7Fu].dword_offset = (uint8_t)word;
            break;
        case GCN_ENC_VOP2:
            /* v0 is the vertex's index, v3 the instance's */
            if ((word >> 25 & 0x3Fu) != VOP2_V_ADD_I32 || src0 >= 16 ||
                (word >> 9 & 0xFFu) != vdst || (vdst != 0 && vdst != 3)) {
                return "A fetch shader does arithmetic other than on an index";
            }
            if (vdst == 0) {
                fetch->vertex_offset_sgpr = (int8_t)src0;
            } else {
                fetch->instance_offset_sgpr = (int8_t)src0;
            }
            break;
        case GCN_ENC_VOP1:
            if ((word >> 9 & 0xFFu) != VOP1_V_MOV_B32 || src0 != OPERAND_ONE) {
                return "A fetch shader sets a register to other than 1.0";
            }
            if (fetch->num_ones == GCN_FETCH_ATTRIBUTES_MAX) {
                return "A fetch shader sets too many registers";
            }
            /* A load writes its own elements only, so the constant has to be set as well (as
             * Pink-shadPS4 and Shadow of the Colossus's PC port do) */
            fetch->ones[fetch->num_ones].vgpr = (uint8_t)vdst;
            fetch->ones[fetch->num_ones++].attributes = (uint8_t)fetch->num_attributes;
            break;
        case GCN_ENC_MUBUF:
        case GCN_ENC_MTBUF:
            if (at == max_words) {
                return "A fetch shader does not end";
            }
            wrong = add_attribute(fetch, word, code[at++], encoding == GCN_ENC_MTBUF, loads);
            if (wrong) {
                return wrong;
            }
            break;
        default:
            return "A fetch shader has an instruction of another kind";
        }
    }
    return "A fetch shader does not end";
}

int gcn_fetch_is_code(const uint32_t* kept, size_t count, const uint32_t* code) {
    size_t i;

    for (i = 0; i < count; i++) {
        if (kept[i] != code[i]) {
            return 0;
        }
    }
    return 1;
}

int gcn_fetch_is_equal(const gcn_fetch_t* fetch, const gcn_fetch_t* other) {
    return fetch->num_attributes == other->num_attributes && fetch->num_ones == other->num_ones &&
           fetch->vertex_offset_sgpr == other->vertex_offset_sgpr &&
           fetch->instance_offset_sgpr == other->instance_offset_sgpr &&
           memcmp(fetch->attributes, other->attributes,
                  fetch->num_attributes * sizeof(fetch->attributes[0])) == 0 &&
           memcmp(fetch->ones, other->ones, fetch->num_ones * sizeof(fetch->ones[0])) == 0;
}
