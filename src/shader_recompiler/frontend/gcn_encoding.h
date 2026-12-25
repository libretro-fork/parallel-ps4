/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef SHADPS4_SHADER_RECOMPILER_FRONTEND_GCN_ENCODING_H
#define SHADPS4_SHADER_RECOMPILER_FRONTEND_GCN_ENCODING_H

/* The numbers the C code that reads the console's shader code shares with the C++ enums of
 * opcodes.h, which take theirs from here. The opcodes are in gcn_opcodes.h. */

/* How an instruction is laid out */
enum {
    GCN_ENC_SOP1 = 0,
    GCN_ENC_SOPC,
    GCN_ENC_SOPP,
    GCN_ENC_SOPK,
    GCN_ENC_SOP2,
    GCN_ENC_VOP1,
    GCN_ENC_VOPC,
    GCN_ENC_VOP2,
    GCN_ENC_SMRD,
    GCN_ENC_VINTRP,
    /* Two words long from here on */
    GCN_ENC_VOP3,
    GCN_ENC_VOP3P,
    GCN_ENC_MUBUF,
    GCN_ENC_MTBUF,
    GCN_ENC_MIMG,
    GCN_ENC_DS,
    GCN_ENC_EXP,
    GCN_ENC_COUNT,
    GCN_ENC_ILLEGAL = GCN_ENC_COUNT
};

/* What an instruction works on */
enum {
    GCN_CATEGORY_UNDEFINED = 0,
    GCN_CATEGORY_SCALAR_ALU,
    GCN_CATEGORY_SCALAR_MEMORY,
    GCN_CATEGORY_VECTOR_ALU,
    GCN_CATEGORY_VECTOR_MEMORY,
    GCN_CATEGORY_FLOW_CONTROL,
    GCN_CATEGORY_DATA_SHARE,
    GCN_CATEGORY_VECTOR_INTERPOLATION,
    GCN_CATEGORY_EXPORT,
    GCN_CATEGORY_DEBUG_PROFILE
};

/* What an operand's code stands for: the code itself, but for the ranges, whose first one
 * stands for all of them */
enum {
    GCN_FIELD_SGPR = 0,
    GCN_FIELD_SGPR_LAST = 103,
    GCN_FIELD_VCC_LO = 106,
    GCN_FIELD_VCC_HI = 107,
    GCN_FIELD_M0 = 124,
    GCN_FIELD_EXEC_LO = 126,
    GCN_FIELD_EXEC_HI = 127,
    GCN_FIELD_ZERO = 128,
    GCN_FIELD_INT_POS = 129,
    GCN_FIELD_INT_POS_LAST = 192,
    GCN_FIELD_INT_NEG = 193,
    GCN_FIELD_INT_NEG_LAST = 208,
    GCN_FIELD_FLOAT = 240, /* 0.5, -0.5, 1, -1, 2, -2, 4, -4 and 1 / (2 pi) */
    GCN_FIELD_FLOAT_LAST = 248,
    GCN_FIELD_SDWA = 249,
    GCN_FIELD_DPP = 250,
    GCN_FIELD_SCC = 253,
    GCN_FIELD_LITERAL = 255,
    GCN_FIELD_VGPR = 256,
    GCN_FIELD_VGPR_LAST = 511,
    GCN_FIELD_NONE = 0xFFFF
};

/* Where each encoding's opcodes begin among all of them */
enum {
    GCN_OP_MAP_SOP2 = 0,
    GCN_OP_MAP_SOPK = 45,
    GCN_OP_MAP_SOP1 = 67,
    GCN_OP_MAP_SOPC = 121,
    GCN_OP_MAP_SOPP = 138,
    GCN_OP_MAP_VOPC = 165,
    GCN_OP_MAP_VOP2 = 413,
    GCN_OP_MAP_VOP1 = 473,
    GCN_OP_MAP_VOP3 = 559,
    GCN_OP_MAP_VINTRP = 1583,
    GCN_OP_MAP_SMRD = 1586,
    GCN_OP_MAP_DS = 1618,
    GCN_OP_MAP_MUBUF = 1874,
    GCN_OP_MAP_MTBUF = 1988,
    GCN_OP_MAP_MIMG = 1996,
    GCN_OP_MAP_EXP = 2108,
    GCN_OP_MAP_VOP3P = 2109
};

#endif /* SHADPS4_SHADER_RECOMPILER_FRONTEND_GCN_ENCODING_H */
