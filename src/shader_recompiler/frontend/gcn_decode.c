/* SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "shader_recompiler/frontend/gcn_decode.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common/c_bridge.h"
#include "common/enum_names.h"

/* Bits @first to @last of @word */
#define GCN_BITS(word, last, first) (((word) >> (first)) & ((2u << ((last) - (first))) - 1u))

const float gcn_omod_scale[4] = {0.0f, 2.0f, 4.0f, 0.5f};

/* What of an image instruction's name its opcode stands for, as MimgModifier flags: Lod 1,
 * LodBias 2, LodClamp 4, Derivative 8, CoarseDerivative 0x10, Level0 0x20, Pcf 0x40,
 * Offset 0x80. From opcode 32 on; those before (loads, stores, atomics) have none */
static const uint8_t gcn_mimg_modifiers[80] = {
    /* IMAGE_SAMPLE: -, CL, D, D_CL, L, B, B_CL, LZ; with C; with O; with C and O */
    0x00, 0x04, 0x08, 0x0c, 0x01, 0x02, 0x06, 0x20, 0x40, 0x44, 0x48, 0x4c, 0x41, 0x42, 0x46, 0x60,
    0x80, 0x84, 0x88, 0x8c, 0x81, 0x82, 0x86, 0xa0, 0xc0, 0xc4, 0xc8, 0xcc, 0xc1, 0xc2, 0xc6, 0xe0,
    /* IMAGE_GATHER4: the same without D */
    0x00, 0x04, 0x00, 0x00, 0x01, 0x02, 0x06, 0x20, 0x40, 0x44, 0x00, 0x00, 0x41, 0x42, 0x46, 0x60,
    0x80, 0x84, 0x00, 0x00, 0x81, 0x82, 0x86, 0xa0, 0xc0, 0xc4, 0x00, 0x00, 0xc1, 0xc2, 0xc6, 0xe0,
    /* IMAGE_SAMPLE_CD: -, CL; with C; with O; with C and O */
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x14, 0x50, 0x54, 0x90, 0x94, 0xd0, 0xd4};

gcn_encoding_t gcn_encoding_of(uint32_t word) {
    if ((word >> 31) == 0) {
        switch (word >> 25) {
        case 0x3F:
            return GCN_ENC_VOP1;
        case 0x3E:
            return GCN_ENC_VOPC;
        default:
            return GCN_ENC_VOP2;
        }
    }
    if ((word >> 30) == 2) {
        if ((word >> 28) != 0xB) {
            return GCN_ENC_SOP2;
        }
        switch (word >> 23) {
        case 0x17D:
            return GCN_ENC_SOP1;
        case 0x17E:
            return GCN_ENC_SOPC;
        case 0x17F:
            return GCN_ENC_SOPP;
        default:
            return GCN_ENC_SOPK;
        }
    }
    switch (word >> 26) {
    case 0x30:
    case 0x31:
        return GCN_ENC_SMRD;
    case 0x32:
        return GCN_ENC_VINTRP;
    case 0x33:
        return GCN_ENC_VOP3P;
    case 0x34:
        return GCN_ENC_VOP3;
    case 0x36:
        return GCN_ENC_DS;
    case 0x38:
        return GCN_ENC_MUBUF;
    case 0x3A:
        return GCN_ENC_MTBUF;
    case 0x3C:
        return GCN_ENC_MIMG;
    case 0x3E:
        return GCN_ENC_EXP;
    default:
        return GCN_ENC_ILLEGAL;
    }
}

static gcn_field_t gcn_field_of(uint32_t code) {
    if (code >= GCN_FIELD_VGPR) {
        return code <= GCN_FIELD_VGPR_LAST ? GCN_FIELD_VGPR : GCN_FIELD_NONE;
    }
    if (code <= GCN_FIELD_SGPR_LAST) {
        return GCN_FIELD_SGPR;
    }
    if (code >= GCN_FIELD_INT_POS && code <= GCN_FIELD_INT_NEG_LAST) {
        return code <= GCN_FIELD_INT_POS_LAST ? GCN_FIELD_INT_POS : GCN_FIELD_INT_NEG;
    }
    return (gcn_field_t)code;
}

static void gcn_set_operand(gcn_operand_t* operand, gcn_field_t field, uint32_t code) {
    operand->field = field;
    operand->code = code;
}

/* A scalar operand's code, 8 bits */
static void gcn_set_scalar(gcn_operand_t* operand, uint32_t code) {
    gcn_set_operand(operand, gcn_field_of(code), code);
}

/* An operand of a vector instruction, 9 bits: from 256 on, the vector registers */
static void gcn_set_any(gcn_operand_t* operand, uint32_t code) {
    gcn_set_operand(operand, gcn_field_of(code),
                    code >= GCN_FIELD_VGPR ? code - GCN_FIELD_VGPR : code);
}

static void gcn_set_vector(gcn_operand_t* operand, uint32_t code) {
    gcn_set_operand(operand, GCN_FIELD_VGPR, code);
}

/* Whether the instruction, in its long form, has a second, scalar result where others have
 * their abs and clamp bits */
static int gcn_has_scalar_result(unsigned opcode) {
    return (opcode >= GCN_V_ADD_I32 && opcode <= GCN_V_SUBBREV_U32) ||
           opcode == GCN_V_DIV_SCALE_F32 || opcode == GCN_V_DIV_SCALE_F64 ||
           opcode == GCN_V_MAD_U64_U32 || opcode == GCN_V_MAD_I64_I32;
}

/* The opcode of a VOP3 instruction: the long forms of VOPC, VOP2 and VOP1 are theirs */
static unsigned gcn_vop3_opcode(unsigned op) {
    if (op < 248) {
        return GCN_OP_MAP_VOPC + op;
    }
    if (op >= 256 && op < 316) {
        return GCN_OP_MAP_VOP2 + op - 256;
    }
    if (op >= 384 && op < 470) {
        return GCN_OP_MAP_VOP1 + op - 384;
    }
    return GCN_OP_MAP_VOP3 + op;
}

static void gcn_decode_vop3(gcn_inst_t* out, unsigned op, uint32_t word, uint32_t second) {
    const uint32_t vdst = GCN_BITS(word, 7, 0);
    const uint32_t op_sel = GCN_BITS(word, 15, 12);
    const uint32_t neg = GCN_BITS(second, 31, 29);
    const int scalar_result = gcn_has_scalar_result(out->opcode);
    const uint32_t abs_bits = scalar_result ? 0 : GCN_BITS(word, 10, 8);
    unsigned i;

    gcn_set_any(&out->src[0], GCN_BITS(second, 8, 0));
    gcn_set_any(&out->src[1], GCN_BITS(second, 17, 9));
    gcn_set_any(&out->src[2], GCN_BITS(second, 26, 18));
    gcn_set_vector(&out->dst[0], vdst);
    if (scalar_result) {
        gcn_set_scalar(&out->dst[1], GCN_BITS(word, 14, 8));
    } else if (op < 248) {
        /* A compare's result */
        gcn_set_scalar(&out->dst[1], vdst);
    } else if (out->opcode == GCN_V_READLANE_B32 || out->opcode == GCN_V_READFIRSTLANE_B32) {
        gcn_set_scalar(&out->dst[0], vdst);
    }
    /* From V_ADD_I32 to V_DIV_SCALE_F64 */
    out->dst_count = op >= 293 && op <= 366 ? 2 : 1;

    for (i = 0; i < 3; i++) {
        out->src[i].flags = (uint8_t)(((neg >> i) & 1u) * GCN_OPERAND_NEG |
                                      ((abs_bits >> i) & 1u) * GCN_OPERAND_ABS |
                                      ((op_sel >> i) & 1u) * GCN_OPERAND_OP_SEL);
    }
    out->dst[0].flags =
        (uint8_t)((op_sel >> 3) * GCN_OPERAND_OP_SEL |
                  (scalar_result ? 0u : GCN_BITS(word, 11, 11)) * GCN_OPERAND_CLAMP);
    out->dst[0].omod = (uint8_t)GCN_BITS(second, 28, 27);
}

static void gcn_decode_vop3p(gcn_inst_t* out, uint32_t word, uint32_t second) {
    const uint32_t neg = GCN_BITS(second, 31, 29);
    const uint32_t neg_hi = GCN_BITS(word, 10, 8);
    const uint32_t op_sel = GCN_BITS(word, 13, 11);
    const uint32_t op_sel_hi = GCN_BITS(second, 28, 27) | GCN_BITS(word, 14, 14) << 2;
    unsigned i;

    gcn_set_any(&out->src[0], GCN_BITS(second, 8, 0));
    gcn_set_any(&out->src[1], GCN_BITS(second, 17, 9));
    gcn_set_any(&out->src[2], GCN_BITS(second, 26, 18));
    gcn_set_vector(&out->dst[0], GCN_BITS(word, 7, 0));
    for (i = 0; i < 3; i++) {
        out->src[i].flags = (uint8_t)(((neg >> i) & 1u) * GCN_OPERAND_NEG |
                                      ((neg_hi >> i) & 1u) * GCN_OPERAND_NEG_HI |
                                      ((op_sel >> i) & 1u) * GCN_OPERAND_OP_SEL |
                                      ((op_sel_hi >> i) & 1u) * GCN_OPERAND_OP_SEL_HI);
    }
    out->dst[0].flags = (uint8_t)(GCN_BITS(word, 15, 15) * GCN_OPERAND_CLAMP);
}

/* The word after an instruction whose first operand is the SDWA code: its operands, with
 * what they are taken with. Which bytes of a register they are is not looked at. */
static void gcn_decode_sdwa(gcn_inst_t* out, uint32_t sdwa) {
    gcn_operand_t* src0 = &out->src[0];
    gcn_operand_t* src1 = &out->src[1];

    if (out->encoding != GCN_ENC_VOPC && out->encoding != GCN_ENC_VOP1 &&
        out->encoding != GCN_ENC_VOP2) {
        src0->code = sdwa;
        c_log(C_LOG_RENDER_RECOMPILER, C_LOG_LEVEL_WARNING, "gcn_decode",
              "illegal instruction: SDWA used outside VOP1/VOP2/VOPC");
        return;
    }
    src0->code = GCN_BITS(sdwa, 7, 0);
    src0->field = GCN_BITS(sdwa, 23, 23) ? gcn_field_of(src0->code) : GCN_FIELD_VGPR;
    src0->flags = (uint8_t)(GCN_BITS(sdwa, 20, 20) * GCN_OPERAND_NEG |
                            GCN_BITS(sdwa, 21, 21) * GCN_OPERAND_ABS);
    src1->field = GCN_BITS(sdwa, 31, 31) ? gcn_field_of(src1->code) : GCN_FIELD_VGPR;
    src1->flags = (uint8_t)(GCN_BITS(sdwa, 28, 28) * GCN_OPERAND_NEG |
                            GCN_BITS(sdwa, 29, 29) * GCN_OPERAND_ABS);
    if (out->encoding == GCN_ENC_VOPC) {
        gcn_set_operand(&out->dst[0], GCN_BITS(sdwa, 15, 15) ? GCN_FIELD_SGPR : GCN_FIELD_VCC_LO,
                        GCN_BITS(sdwa, 14, 8));
    } else {
        out->dst[0].flags = (uint8_t)(GCN_BITS(sdwa, 13, 13) * GCN_OPERAND_CLAMP);
        out->dst[0].omod = (uint8_t)GCN_BITS(sdwa, 15, 14);
    }
}

/* The word after an instruction whose first operand is the DPP code */
static void gcn_decode_dpp(gcn_inst_t* out, uint32_t dpp) {
    gcn_set_vector(&out->src[0], GCN_BITS(dpp, 7, 0));
    out->src[0].flags |= (uint8_t)(GCN_BITS(dpp, 20, 20) * GCN_OPERAND_NEG |
                                   GCN_BITS(dpp, 21, 21) * GCN_OPERAND_ABS);
    out->src[1].flags |= (uint8_t)(GCN_BITS(dpp, 22, 22) * GCN_OPERAND_NEG |
                                   GCN_BITS(dpp, 23, 23) * GCN_OPERAND_ABS);
    c_log(C_LOG_RENDER_RECOMPILER, C_LOG_LEVEL_ERROR, "gcn_decode",
          "unhandled DPP operation: 0x%x, bc %u, row_mask 0x%x, bank_mask 0x%x",
          GCN_BITS(dpp, 16, 8), GCN_BITS(dpp, 19, 19), dpp >> 28, GCN_BITS(dpp, 27, 24));
}

static void gcn_no_such_instruction(const gcn_inst_t* inst, uint32_t word) {
    char message[160];

    if (inst->encoding == GCN_ENC_ILLEGAL) {
        sprintf(message, "illegal encoding: 0x%x", (unsigned)word);
    } else {
        sprintf(message, "no instruction format for opcode %.80s (%u, word 0x%x)",
                enum_name(&enum_names_Shader_Gcn_Opcode, inst->opcode), (unsigned)inst->opcode,
                (unsigned)word);
    }
    c_assert_fail(__FILE__, __LINE__, "gcn_decode", message);
}

const uint32_t* gcn_decode(const uint32_t* code, const uint32_t* end, gcn_inst_t* out) {
    static const gcn_operand_t none = {0xFFFFFFFFu, GCN_FIELD_NONE, 0, 0};
    const uint32_t word = code[0];
    const unsigned encoding = gcn_encoding_of(word);
    const gcn_encoding_formats_t* formats;
    const uint32_t* next = code + 1;
    uint32_t second = 0;
    unsigned format;
    unsigned op;

    out->src[0] = none;
    out->src[1] = none;
    out->src[2] = none;
    out->src[3] = none;
    out->dst[0] = none;
    out->dst[1] = none;
    out->dst_count = 0;
    out->encoding = (gcn_encoding_t)encoding;
    if (encoding == GCN_ENC_ILLEGAL) {
        out->control = word;
        out->opcode = 0;
        out->category = GCN_CATEGORY_UNDEFINED;
        out->length = 4;
        out->src_count = 0;
        gcn_no_such_instruction(out, word);
        return next;
    }
    formats = &gcn_encoding_formats[encoding];
    if (encoding >= GCN_ENC_VOP3 && next != end) {
        second = *next++;
    }
    out->control = word | (uint64_t)second << 32;

    switch (encoding) {
    case GCN_ENC_SOP1:
        op = GCN_BITS(word, 15, 8);
        gcn_set_scalar(&out->src[0], GCN_BITS(word, 7, 0));
        gcn_set_scalar(&out->dst[0], GCN_BITS(word, 22, 16));
        out->dst_count = 1;
        break;
    case GCN_ENC_SOPP:
        op = GCN_BITS(word, 22, 16);
        break;
    case GCN_ENC_SOPC:
        op = GCN_BITS(word, 22, 16);
        gcn_set_scalar(&out->src[0], GCN_BITS(word, 7, 0));
        gcn_set_scalar(&out->src[1], GCN_BITS(word, 15, 8));
        break;
    case GCN_ENC_SOPK:
        op = GCN_BITS(word, 27, 23);
        gcn_set_scalar(&out->dst[0], GCN_BITS(word, 22, 16));
        out->dst_count = 1;
        break;
    case GCN_ENC_SOP2:
        op = GCN_BITS(word, 29, 23);
        gcn_set_scalar(&out->src[0], GCN_BITS(word, 7, 0));
        gcn_set_scalar(&out->src[1], GCN_BITS(word, 15, 8));
        gcn_set_scalar(&out->dst[0], GCN_BITS(word, 22, 16));
        out->dst_count = 1;
        break;
    case GCN_ENC_VOP1:
        op = GCN_BITS(word, 16, 9);
        gcn_set_any(&out->src[0], GCN_BITS(word, 8, 0));
        if (op == GCN_V_READFIRSTLANE_B32 - GCN_OP_MAP_VOP1) {
            gcn_set_scalar(&out->dst[0], GCN_BITS(word, 24, 17));
        } else {
            gcn_set_vector(&out->dst[0], GCN_BITS(word, 24, 17));
        }
        out->dst_count = 1;
        break;
    case GCN_ENC_VOPC:
        op = GCN_BITS(word, 24, 17);
        gcn_set_any(&out->src[0], GCN_BITS(word, 8, 0));
        gcn_set_vector(&out->src[1], GCN_BITS(word, 16, 9));
        /* The result is always VCC: in dst[1], where the long form has it */
        gcn_set_operand(&out->dst[1], GCN_FIELD_VCC_LO, GCN_FIELD_VCC_LO);
        break;
    case GCN_ENC_VOP2:
        op = GCN_BITS(word, 30, 25);
        gcn_set_any(&out->src[0], GCN_BITS(word, 8, 0));
        gcn_set_vector(&out->src[1], GCN_BITS(word, 16, 9));
        gcn_set_vector(&out->dst[0], GCN_BITS(word, 24, 17));
        out->dst_count = 1;
        if (op == GCN_V_READLANE_B32 - GCN_OP_MAP_VOP2) {
            /* The lane is a scalar, and so is the result */
            gcn_set_scalar(&out->src[1], GCN_BITS(word, 16, 9));
            gcn_set_scalar(&out->dst[0], GCN_BITS(word, 24, 17));
        } else if (op == GCN_V_WRITELANE_B32 - GCN_OP_MAP_VOP2) {
            gcn_set_scalar(&out->src[1], GCN_BITS(word, 16, 9));
        } else if (gcn_has_scalar_result(GCN_OP_MAP_VOP2 + op)) {
            gcn_set_operand(&out->dst[1], GCN_FIELD_VCC_LO, GCN_FIELD_VCC_LO);
        }
        break;
    case GCN_ENC_SMRD:
        op = GCN_BITS(word, 26, 22);
        gcn_set_operand(&out->src[0], GCN_FIELD_SGPR, GCN_BITS(word, 14, 9));
        gcn_set_operand(&out->dst[0], GCN_FIELD_SGPR, GCN_BITS(word, 21, 15));
        out->dst_count = 1;
        if (!GCN_BITS(word, 8, 8)) {
            /* The offset is not a constant */
            gcn_set_scalar(&out->src[1], GCN_BITS(word, 7, 0));
        }
        break;
    case GCN_ENC_VINTRP:
        op = GCN_BITS(word, 17, 16);
        gcn_set_vector(&out->src[0], GCN_BITS(word, 7, 0));
        gcn_set_vector(&out->dst[0], GCN_BITS(word, 25, 18));
        out->dst_count = 1;
        break;
    case GCN_ENC_VOP3:
        op = GCN_BITS(word, 25, 17) | GCN_BITS(word, 16, 16) << 9;
        out->opcode = (gcn_opcode_t)gcn_vop3_opcode(op);
        gcn_decode_vop3(out, op, word, second);
        break;
    case GCN_ENC_VOP3P:
        op = GCN_BITS(word, 22, 16);
        gcn_decode_vop3p(out, word, second);
        break;
    case GCN_ENC_MUBUF:
    case GCN_ENC_MTBUF:
        op = encoding == GCN_ENC_MUBUF ? GCN_BITS(word, 24, 18) : GCN_BITS(word, 18, 16);
        gcn_set_vector(&out->src[0], GCN_BITS(second, 7, 0));
        gcn_set_vector(&out->src[1], GCN_BITS(second, 15, 8));
        gcn_set_operand(&out->src[2], GCN_FIELD_SGPR, GCN_BITS(second, 20, 16));
        gcn_set_scalar(&out->src[3], GCN_BITS(second, 31, 24));
        break;
    case GCN_ENC_MIMG:
        op = GCN_BITS(word, 24, 18);
        gcn_set_vector(&out->src[0], GCN_BITS(second, 7, 0));
        gcn_set_operand(&out->src[2], GCN_FIELD_SGPR, GCN_BITS(second, 20, 16));
        gcn_set_operand(&out->src[3], GCN_FIELD_SGPR, GCN_BITS(second, 25, 21));
        gcn_set_vector(&out->dst[0], GCN_BITS(second, 15, 8));
        /* InstControlMIMG::mod, over bits that are of no more use */
        out->control = (word & 0x03FFFFFFu) |
                       (uint64_t)(op >= 32 && op < 112 ? gcn_mimg_modifiers[op - 32] : 0) << 26;
        break;
    case GCN_ENC_DS:
        op = GCN_BITS(word, 25, 18);
        gcn_set_vector(&out->src[0], GCN_BITS(second, 7, 0));
        gcn_set_vector(&out->src[1], GCN_BITS(second, 15, 8));
        gcn_set_vector(&out->src[2], GCN_BITS(second, 23, 16));
        gcn_set_vector(&out->dst[0], GCN_BITS(second, 31, 24));
        out->dst_count = 1;
        break;
    default: /* GCN_ENC_EXP */
        op = 0;
        gcn_set_vector(&out->src[0], GCN_BITS(second, 7, 0));
        gcn_set_vector(&out->src[1], GCN_BITS(second, 15, 8));
        gcn_set_vector(&out->src[2], GCN_BITS(second, 23, 16));
        gcn_set_vector(&out->src[3], GCN_BITS(second, 31, 24));
        break;
    }

    if (encoding != GCN_ENC_VOP3) {
        out->opcode = (gcn_opcode_t)(formats->map + op);
    }
    format = op < formats->count ? formats->formats[op] : 0;
    out->category = (gcn_category_t)(format & 15u);
    out->src_count = (uint8_t)((format >> 4) & 7u);
    if (!(format & GCN_FORMAT_VALID)) {
        gcn_no_such_instruction(out, word);
    }

    /* The word more that only short instructions can have */
    if (encoding < GCN_ENC_VOP3) {
        if (out->opcode == GCN_S_SETREG_IMM32_B32 || out->opcode == GCN_V_MADMK_F32 ||
            out->opcode == GCN_V_MADAK_F32) {
            /* A constant of the instruction's own, beside its operands */
            gcn_operand_t* constant = &out->src[out->src_count++];
            gcn_set_operand(constant, GCN_FIELD_LITERAL, next != end ? *next++ : 0);
            if (encoding == GCN_ENC_VOP2 && out->src[0].field == GCN_FIELD_LITERAL) {
                out->src[0].code = constant->code;
            }
        } else if (out->src[0].field == GCN_FIELD_LITERAL ||
                   out->src[1].field == GCN_FIELD_LITERAL) {
            /* There is one at most: operands that are both the literal are the same one */
            const uint32_t literal = next != end ? *next++ : 0;
            if (out->src[0].field == GCN_FIELD_LITERAL) {
                out->src[0].code = literal;
            }
            if (out->src[1].field == GCN_FIELD_LITERAL) {
                out->src[1].code = literal;
            }
        }
        if (out->src[0].field == GCN_FIELD_SDWA) {
            gcn_decode_sdwa(out, next != end ? *next++ : 0);
        } else if (out->src[0].field == GCN_FIELD_DPP) {
            gcn_decode_dpp(out, next != end ? *next++ : 0);
        }
    }
    out->length = (uint8_t)((next - code) * 4);
    return next;
}

unsigned gcn_inst_words(uint32_t word) {
    uint32_t first = 0; /* the first operand's code, and */
    uint32_t other = 0; /* another's that can be the literal */
    uint32_t op;

    switch (gcn_encoding_of(word)) {
    case GCN_ENC_SOP1:
        first = GCN_BITS(word, 7, 0);
        break;
    case GCN_ENC_SOPC:
    case GCN_ENC_SOP2:
        first = GCN_BITS(word, 7, 0);
        other = GCN_BITS(word, 15, 8);
        break;
    case GCN_ENC_SOPK:
        return GCN_BITS(word, 27, 23) == GCN_S_SETREG_IMM32_B32 - GCN_OP_MAP_SOPK ? 2 : 1;
    case GCN_ENC_VOP1:
    case GCN_ENC_VOPC:
        first = GCN_BITS(word, 8, 0);
        break;
    case GCN_ENC_VOP2:
        first = GCN_BITS(word, 8, 0);
        op = GCN_BITS(word, 30, 25) + GCN_OP_MAP_VOP2;
        if (op == GCN_V_MADMK_F32 || op == GCN_V_MADAK_F32) {
            other = GCN_FIELD_LITERAL;
        } else if (op == GCN_V_READLANE_B32 || op == GCN_V_WRITELANE_B32) {
            other = GCN_BITS(word, 16, 9);
        }
        break;
    case GCN_ENC_SMRD:
        return (word & 0x1FFu) == GCN_FIELD_LITERAL ? 2 : 1;
    case GCN_ENC_SOPP:
    case GCN_ENC_VINTRP:
    case GCN_ENC_ILLEGAL:
        return 1;
    default:
        return 2;
    }
    return 1u + (first == GCN_FIELD_LITERAL || other == GCN_FIELD_LITERAL) +
           (first == GCN_FIELD_SDWA || first == GCN_FIELD_DPP);
}

int gcn_code_writes_memory(const uint32_t* code, size_t num_words) {
    size_t at = 0;

    while (at < num_words) {
        const uint32_t word = code[at];
        uint32_t op;

        switch (word >> 26) {
        case 0x38: /* MUBUF */
            op = GCN_BITS(word, 24, 18);
            if ((op >= 4 && op <= 7) || (op >= 24 && op <= 96)) {
                return 1;
            }
            break;
        case 0x3A: /* MTBUF */
            if (GCN_BITS(word, 18, 16) >= 4) {
                return 1;
            }
            break;
        case 0x3C: /* MIMG */
            op = GCN_BITS(word, 24, 18);
            if ((op >= 8 && op <= 11) || (op >= 15 && op <= 31)) {
                return 1;
            }
            break;
        default:
            break;
        }
        at += gcn_inst_words(word);
    }
    return 0;
}

int gcn_inst_list_decode(gcn_inst_list_t* list, const uint32_t* code, size_t num_words) {
    const uint32_t* const end = code + num_words;
    gcn_inst_t* out;

    list->count = 0;
    if (num_words > list->capacity) {
        /* An instruction is a word at least. What the list held is not wanted: no realloc */
        size_t capacity = num_words + num_words / 2;
        if (capacity < 1024) {
            capacity = 1024;
        }
        free(list->insts);
        list->insts = (gcn_inst_t*)malloc(capacity * sizeof(*list->insts));
        list->capacity = list->insts ? capacity : 0;
        if (!list->insts) {
            return 0;
        }
    }
    out = list->insts;
    while (code != end) {
        code = gcn_decode(code, end, out++);
    }
    list->count = (size_t)(out - list->insts);
    return 1;
}

void gcn_inst_list_free(gcn_inst_list_t* list) {
    free(list->insts);
    memset(list, 0, sizeof(*list));
}
