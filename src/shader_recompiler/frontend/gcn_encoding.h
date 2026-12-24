/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef SHADPS4_SHADER_RECOMPILER_FRONTEND_GCN_ENCODING_H
#define SHADPS4_SHADER_RECOMPILER_FRONTEND_GCN_ENCODING_H

/* The numbers the decoder of the console's shader code (gcn_decode.c) and its control flow
 * graph (gcn_cfg.c) share with the C++ enums of opcodes.h, which take theirs from here or
 * are checked against these. */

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
    GCN_FIELD_EXEC_LO = 126,
    GCN_FIELD_INT_POS = 129,
    GCN_FIELD_INT_POS_LAST = 192,
    GCN_FIELD_INT_NEG = 193,
    GCN_FIELD_INT_NEG_LAST = 208,
    GCN_FIELD_SDWA = 249,
    GCN_FIELD_DPP = 250,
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

/* The opcodes the decoder and the control flow graph look for */
#define GCN_NAMED_OPCODES(X)                                                                       \
    X(S_SUB_U32, GCN_OP_MAP_SOP2 + 1)                                                              \
    X(S_ADD_U32, GCN_OP_MAP_SOP2 + 0)                                                              \
    X(S_ANDN2_B64, GCN_OP_MAP_SOP2 + 21)                                                           \
    X(S_CBRANCH_G_FORK, GCN_OP_MAP_SOP2 + 43)                                                      \
    X(S_CBRANCH_I_FORK, GCN_OP_MAP_SOPK + 17)                                                      \
    X(S_SETREG_IMM32_B32, GCN_OP_MAP_SOPK + 21)                                                    \
    X(S_MOV_B64, GCN_OP_MAP_SOP1 + 4)                                                              \
    X(S_GETPC_B64, GCN_OP_MAP_SOP1 + 31)                                                           \
    X(S_SETPC_B64, GCN_OP_MAP_SOP1 + 32)                                                           \
    X(S_AND_SAVEEXEC_B64, GCN_OP_MAP_SOP1 + 36)                                                    \
    X(S_CBRANCH_JOIN, GCN_OP_MAP_SOP1 + 50)                                                        \
    X(S_ENDPGM, GCN_OP_MAP_SOPP + 1)                                                               \
    X(S_BRANCH, GCN_OP_MAP_SOPP + 2)                                                               \
    X(S_CBRANCH_SCC0, GCN_OP_MAP_SOPP + 4)                                                         \
    X(S_CBRANCH_SCC1, GCN_OP_MAP_SOPP + 5)                                                         \
    X(S_CBRANCH_VCCZ, GCN_OP_MAP_SOPP + 6)                                                         \
    X(S_CBRANCH_VCCNZ, GCN_OP_MAP_SOPP + 7)                                                        \
    X(S_CBRANCH_EXECZ, GCN_OP_MAP_SOPP + 8)                                                        \
    X(S_CBRANCH_EXECNZ, GCN_OP_MAP_SOPP + 9)                                                       \
    X(S_CBRANCH_CDBGSYS, GCN_OP_MAP_SOPP + 23)                                                     \
    X(S_CBRANCH_CDBGSYS_AND_USER, GCN_OP_MAP_SOPP + 26)                                            \
    X(V_CMPX_F_F32, GCN_OP_MAP_VOPC + 16)                                                          \
    X(V_CMPX_T_F32, GCN_OP_MAP_VOPC + 31)                                                          \
    X(V_CMPX_F_F64, GCN_OP_MAP_VOPC + 48)                                                          \
    X(V_CMPX_T_F64, GCN_OP_MAP_VOPC + 63)                                                          \
    X(V_CMPSX_F_F32, GCN_OP_MAP_VOPC + 80)                                                         \
    X(V_CMPSX_T_F32, GCN_OP_MAP_VOPC + 95)                                                         \
    X(V_CMPSX_F_F64, GCN_OP_MAP_VOPC + 112)                                                        \
    X(V_CMPSX_T_F64, GCN_OP_MAP_VOPC + 127)                                                        \
    X(V_CMPX_F_I32, GCN_OP_MAP_VOPC + 144)                                                         \
    X(V_CMPX_CLASS_F32, GCN_OP_MAP_VOPC + 152)                                                     \
    X(V_CMPX_F_I64, GCN_OP_MAP_VOPC + 176)                                                         \
    X(V_CMPX_CLASS_F64, GCN_OP_MAP_VOPC + 184)                                                     \
    X(V_CMPX_F_U32, GCN_OP_MAP_VOPC + 208)                                                         \
    X(V_CMPX_T_U32, GCN_OP_MAP_VOPC + 215)                                                         \
    X(V_CMPX_F_U64, GCN_OP_MAP_VOPC + 240)                                                         \
    X(V_CMPX_T_U64, GCN_OP_MAP_VOPC + 247)                                                         \
    X(V_READLANE_B32, GCN_OP_MAP_VOP2 + 1)                                                         \
    X(V_WRITELANE_B32, GCN_OP_MAP_VOP2 + 2)                                                        \
    X(V_MADMK_F32, GCN_OP_MAP_VOP2 + 32)                                                           \
    X(V_MADAK_F32, GCN_OP_MAP_VOP2 + 33)                                                           \
    X(V_ADD_I32, GCN_OP_MAP_VOP2 + 37)                                                             \
    X(V_SUBBREV_U32, GCN_OP_MAP_VOP2 + 42)                                                         \
    X(V_READFIRSTLANE_B32, GCN_OP_MAP_VOP1 + 2)                                                    \
    X(V_DIV_SCALE_F32, GCN_OP_MAP_VOP3 + 365)                                                      \
    X(V_DIV_SCALE_F64, GCN_OP_MAP_VOP3 + 366)                                                      \
    X(V_MAD_U64_U32, GCN_OP_MAP_VOP3 + 374)                                                        \
    X(V_MAD_I64_I32, GCN_OP_MAP_VOP3 + 375)

#define GCN_NAMED_OPCODE(name, value) GCN_##name = value,
enum { GCN_NAMED_OPCODES(GCN_NAMED_OPCODE) GCN_OPCODE_COUNT = GCN_OP_MAP_VOP3P + 35 };
#undef GCN_NAMED_OPCODE

#endif /* SHADPS4_SHADER_RECOMPILER_FRONTEND_GCN_ENCODING_H */
