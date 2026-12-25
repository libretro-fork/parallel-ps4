/* SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "shader_recompiler/frontend/gcn_decode.h"

/* What an opcode is: its category, how many operands it reads, and that there is such an
 * opcode at all */
#define SALU GCN_CATEGORY_SCALAR_ALU
#define SMEM GCN_CATEGORY_SCALAR_MEMORY
#define VALU GCN_CATEGORY_VECTOR_ALU
#define VMEM GCN_CATEGORY_VECTOR_MEMORY
#define FLOW GCN_CATEGORY_FLOW_CONTROL
#define SHARE GCN_CATEGORY_DATA_SHARE
#define INTERP GCN_CATEGORY_VECTOR_INTERPOLATION
#define EXPORT GCN_CATEGORY_EXPORT
#define PROFILE GCN_CATEGORY_DEBUG_PROFILE
#define OTHER GCN_CATEGORY_UNDEFINED
#define F(category, sources) (uint8_t)(GCN_FORMAT_VALID | ((sources) << 4) | (category))
#define NONE 0

static const uint8_t gcn_sop1_formats[] = {
    /*   0 */ NONE,        NONE, NONE,
    /*   3 */ F(SALU, 1),  /* S_MOV_B32 */
    /*   4 */ F(SALU, 1),  /* S_MOV_B64 */
    /*   5 */ F(SALU, 1),  /* S_CMOV_B32 */
    /*   6 */ F(SALU, 1),  /* S_CMOV_B64 */
    /*   7 */ F(SALU, 1),  /* S_NOT_B32 */
    /*   8 */ F(SALU, 1),  /* S_NOT_B64 */
    /*   9 */ F(SALU, 1),  /* S_WQM_B32 */
    /*  10 */ F(SALU, 1),  /* S_WQM_B64 */
    /*  11 */ F(SALU, 1),  /* S_BREV_B32 */
    /*  12 */ F(SALU, 1),  /* S_BREV_B64 */
    /*  13 */ F(SALU, 1),  /* S_BCNT0_I32_B32 */
    /*  14 */ F(SALU, 1),  /* S_BCNT0_I32_B64 */
    /*  15 */ F(SALU, 1),  /* S_BCNT1_I32_B32 */
    /*  16 */ F(SALU, 1),  /* S_BCNT1_I32_B64 */
    /*  17 */ F(SALU, 1),  /* S_FF0_I32_B32 */
    /*  18 */ F(SALU, 1),  /* S_FF0_I32_B64 */
    /*  19 */ F(SALU, 1),  /* S_FF1_I32_B32 */
    /*  20 */ F(SALU, 1),  /* S_FF1_I32_B64 */
    /*  21 */ F(SALU, 1),  /* S_FLBIT_I32_B32 */
    /*  22 */ F(SALU, 1),  /* S_FLBIT_I32_B64 */
    /*  23 */ F(SALU, 1),  /* S_FLBIT_I32 */
    /*  24 */ F(SALU, 1),  /* S_FLBIT_I32_I64 */
    /*  25 */ F(SALU, 1),  /* S_SEXT_I32_I8 */
    /*  26 */ F(SALU, 1),  /* S_SEXT_I32_I16 */
    /*  27 */ F(SALU, 1),  /* S_BITSET0_B32 */
    /*  28 */ F(SALU, 1),  /* S_BITSET0_B64 */
    /*  29 */ F(SALU, 1),  /* S_BITSET1_B32 */
    /*  30 */ F(SALU, 1),  /* S_BITSET1_B64 */
    /*  31 */ F(FLOW, 0),  /* S_GETPC_B64 */
    /*  32 */ F(FLOW, 1),  /* S_SETPC_B64 */
    /*  33 */ F(FLOW, 1),  /* S_SWAPPC_B64 */
    /*  34 */ F(OTHER, 1), /* S_RFE_B64 */
    /*  35 */ NONE,
    /*  36 */ F(SALU, 1), /* S_AND_SAVEEXEC_B64 */
    /*  37 */ F(SALU, 1), /* S_OR_SAVEEXEC_B64 */
    /*  38 */ F(SALU, 1), /* S_XOR_SAVEEXEC_B64 */
    /*  39 */ F(SALU, 1), /* S_ANDN2_SAVEEXEC_B64 */
    /*  40 */ F(SALU, 1), /* S_ORN2_SAVEEXEC_B64 */
    /*  41 */ F(SALU, 1), /* S_NAND_SAVEEXEC_B64 */
    /*  42 */ F(SALU, 1), /* S_NOR_SAVEEXEC_B64 */
    /*  43 */ F(SALU, 1), /* S_XNOR_SAVEEXEC_B64 */
    /*  44 */ F(SALU, 1), /* S_QUADMASK_B32 */
    /*  45 */ F(SALU, 1), /* S_QUADMASK_B64 */
    /*  46 */ F(SALU, 1), /* S_MOVRELS_B32 */
    /*  47 */ F(SALU, 1), /* S_MOVRELS_B64 */
    /*  48 */ F(SALU, 1), /* S_MOVRELD_B32 */
    /*  49 */ F(SALU, 1), /* S_MOVRELD_B64 */
    /*  50 */ NONE,       /* S_CBRANCH_JOIN */
    /*  51 */ NONE,
    /*  52 */ F(SALU, 1),  /* S_ABS_I32 */
    /*  53 */ F(OTHER, 1), /* S_MOV_FED_B32 */
};

static const uint8_t gcn_sopc_formats[] = {
    /*   0 */ F(SALU, 2), /* S_CMP_EQ_I32 */
    /*   1 */ F(SALU, 2), /* S_CMP_LI32 */
    /*   2 */ F(SALU, 2), /* S_CMP_GT_I32 */
    /*   3 */ F(SALU, 2), /* S_CMP_GE_I32 */
    /*   4 */ F(SALU, 2), /* S_CMP_LT_I32 */
    /*   5 */ F(SALU, 2), /* S_CMP_LE_I32 */
    /*   6 */ F(SALU, 2), /* S_CMP_EQ_U32 */
    /*   7 */ F(SALU, 2), /* S_CMP_LG_U32 */
    /*   8 */ F(SALU, 2), /* S_CMP_GT_U32 */
    /*   9 */ F(SALU, 2), /* S_CMP_GE_U32 */
    /*  10 */ F(SALU, 2), /* S_CMP_LT_U32 */
    /*  11 */ F(SALU, 2), /* S_CMP_LE_U32 */
    /*  12 */ F(SALU, 2), /* S_BITCMP0_B32 */
    /*  13 */ F(SALU, 2), /* S_BITCMP1_B32 */
    /*  14 */ F(SALU, 2), /* S_BITCMP0_B64 */
    /*  15 */ F(SALU, 2), /* S_BITCMP1_B64 */
    /*  16 */ NONE,       /* S_SETVSKIP */
};

static const uint8_t gcn_sopp_formats[] = {
    /*   0 */ F(FLOW, 0), /* S_NOP */
    /*   1 */ F(FLOW, 0), /* S_ENDPGM */
    /*   2 */ F(FLOW, 0), /* S_BRANCH */
    /*   3 */ NONE,
    /*   4 */ F(FLOW, 0), /* S_CBRANCH_SCC0 */
    /*   5 */ F(FLOW, 0), /* S_CBRANCH_SCC1 */
    /*   6 */ F(FLOW, 0), /* S_CBRANCH_VCCZ */
    /*   7 */ F(FLOW, 0), /* S_CBRANCH_VCCNZ */
    /*   8 */ F(FLOW, 0), /* S_CBRANCH_EXECZ */
    /*   9 */ F(FLOW, 0), /* S_CBRANCH_EXECNZ */
    /*  10 */ F(FLOW, 0), /* S_BARRIER */
    /*  11 */ NONE,
    /*  12 */ F(FLOW, 0),    /* S_WAITCNT */
    /*  13 */ F(OTHER, 0),   /* S_SETHALT */
    /*  14 */ F(FLOW, 0),    /* S_SLEEP */
    /*  15 */ F(FLOW, 0),    /* S_SETPRIO */
    /*  16 */ F(FLOW, 0),    /* S_SENDMSG */
    /*  17 */ F(FLOW, 0),    /* S_SENDMSGHALT */
    /*  18 */ F(FLOW, 0),    /* S_TRAP */
    /*  19 */ F(FLOW, 0),    /* S_ICACHE_INV */
    /*  20 */ F(PROFILE, 0), /* S_INCPERFLEVEL */
    /*  21 */ F(PROFILE, 0), /* S_DECPERFLEVEL */
    /*  22 */ F(PROFILE, 0), /* S_TTRACEDATA */
    /*  23 */ F(OTHER, 0),   /* S_CBRANCH_CDBGSYS */
    /*  24 */ F(OTHER, 0),   /* S_CBRANCH_CDBGUSER */
    /*  25 */ F(OTHER, 0),   /* S_CBRANCH_CDBGSYS_OR_USER */
    /*  26 */ F(OTHER, 0),   /* S_CBRANCH_CDBGSYS_AND_USER */
};

static const uint8_t gcn_sopk_formats[] = {
    /*   0 */ F(SALU, 0), /* S_MOVK_I32 */
    /*   1 */ NONE,
    /*   2 */ F(SALU, 0), /* S_CMOVK_I32 */
    /*   3 */ F(SALU, 0), /* S_CMPK_EQ_I32 */
    /*   4 */ F(SALU, 0), /* S_CMPK_LI32 */
    /*   5 */ F(SALU, 0), /* S_CMPK_GT_I32 */
    /*   6 */ F(SALU, 0), /* S_CMPK_GE_I32 */
    /*   7 */ F(SALU, 0), /* S_CMPK_LT_I32 */
    /*   8 */ F(SALU, 0), /* S_CMPK_LE_I32 */
    /*   9 */ F(SALU, 0), /* S_CMPK_EQ_U32 */
    /*  10 */ F(SALU, 0), /* S_CMPK_LG_U32 */
    /*  11 */ F(SALU, 0), /* S_CMPK_GT_U32 */
    /*  12 */ F(SALU, 0), /* S_CMPK_GE_U32 */
    /*  13 */ F(SALU, 0), /* S_CMPK_LT_U32 */
    /*  14 */ F(SALU, 0), /* S_CMPK_LE_U32 */
    /*  15 */ F(SALU, 0), /* S_ADDK_I32 */
    /*  16 */ F(SALU, 0), /* S_MULK_I32 */
    /*  17 */ NONE,       /* S_CBRANCH_I_FORK */
    /*  18 */ F(FLOW, 0), /* S_GETREG_B32 */
    /*  19 */ F(FLOW, 0), /* S_SETREG_B32 */
    /*  20 */ NONE,
    /*  21 */ F(FLOW, 0), /* S_SETREIMM32_B32 */
};

static const uint8_t gcn_sop2_formats[] = {
    /*   0 */ F(SALU, 2), /* S_ADD_U32 */
    /*   1 */ F(SALU, 2), /* S_SUB_U32 */
    /*   2 */ F(SALU, 2), /* S_ADD_I32 */
    /*   3 */ F(SALU, 2), /* S_SUB_I32 */
    /*   4 */ F(SALU, 2), /* S_ADDC_U32 */
    /*   5 */ F(SALU, 2), /* S_SUBB_U32 */
    /*   6 */ F(SALU, 2), /* S_MIN_I32 */
    /*   7 */ F(SALU, 2), /* S_MIN_U32 */
    /*   8 */ F(SALU, 2), /* S_MAX_I32 */
    /*   9 */ F(SALU, 2), /* S_MAX_U32 */
    /*  10 */ F(SALU, 2), /* S_CSELECT_B32 */
    /*  11 */ F(SALU, 2), /* S_CSELECT_B64 */
    /*  12 */ NONE,       NONE,
    /*  14 */ F(SALU, 2), /* S_AND_B32 */
    /*  15 */ F(SALU, 2), /* S_AND_B64 */
    /*  16 */ F(SALU, 2), /* S_OR_B32 */
    /*  17 */ F(SALU, 2), /* S_OR_B64 */
    /*  18 */ F(SALU, 2), /* S_XOR_B32 */
    /*  19 */ F(SALU, 2), /* S_XOR_B64 */
    /*  20 */ F(SALU, 2), /* S_ANDN2_B32 */
    /*  21 */ F(SALU, 2), /* S_ANDN2_B64 */
    /*  22 */ F(SALU, 2), /* S_ORN2_B32 */
    /*  23 */ F(SALU, 2), /* S_ORN2_B64 */
    /*  24 */ F(SALU, 2), /* S_NAND_B32 */
    /*  25 */ F(SALU, 2), /* S_NAND_B64 */
    /*  26 */ F(SALU, 2), /* S_NOR_B32 */
    /*  27 */ F(SALU, 2), /* S_NOR_B64 */
    /*  28 */ F(SALU, 2), /* S_XNOR_B32 */
    /*  29 */ F(SALU, 2), /* S_XNOR_B64 */
    /*  30 */ F(SALU, 2), /* S_LSHL_B32 */
    /*  31 */ F(SALU, 2), /* S_LSHL_B64 */
    /*  32 */ F(SALU, 2), /* S_LSHR_B32 */
    /*  33 */ F(SALU, 2), /* S_LSHR_B64 */
    /*  34 */ F(SALU, 2), /* S_ASHR_I32 */
    /*  35 */ F(SALU, 2), /* S_ASHR_I64 */
    /*  36 */ F(SALU, 2), /* S_BFM_B32 */
    /*  37 */ F(SALU, 2), /* S_BFM_B64 */
    /*  38 */ F(SALU, 2), /* S_MUL_I32 */
    /*  39 */ F(SALU, 2), /* S_BFE_U32 */
    /*  40 */ F(SALU, 2), /* S_BFE_I32 */
    /*  41 */ F(SALU, 2), /* S_BFE_U64 */
    /*  42 */ F(SALU, 2), /* S_BFE_I64 */
    /*  43 */ NONE,       /* S_CBRANCH_G_FORK */
    /*  44 */ F(SALU, 2), /* S_ABSDIFF_I32 */
};

static const uint8_t gcn_vop1_formats[] = {
    /*   0 */ F(VALU, 0),  /* V_NOP */
    /*   1 */ F(VALU, 1),  /* V_MOV_B32 */
    /*   2 */ F(VALU, 1),  /* V_READFIRSTLANE_B32 */
    /*   3 */ F(VALU, 1),  /* V_CVT_I32_F64 */
    /*   4 */ F(VALU, 1),  /* V_CVT_F64_I32 */
    /*   5 */ F(VALU, 1),  /* V_CVT_F32_I32 */
    /*   6 */ F(VALU, 1),  /* V_CVT_F32_U32 */
    /*   7 */ F(VALU, 1),  /* V_CVT_U32_F32 */
    /*   8 */ F(VALU, 1),  /* V_CVT_I32_F32 */
    /*   9 */ F(OTHER, 1), /* V_MOV_FED_B32 */
    /*  10 */ F(VALU, 1),  /* V_CVT_F16_F32 */
    /*  11 */ F(VALU, 1),  /* V_CVT_F32_F16 */
    /*  12 */ F(VALU, 1),  /* V_CVT_RPI_I32_F32 */
    /*  13 */ F(VALU, 1),  /* V_CVT_FLR_I32_F32 */
    /*  14 */ F(VALU, 1),  /* V_CVT_OFF_F32_I4 */
    /*  15 */ F(VALU, 1),  /* V_CVT_F32_F64 */
    /*  16 */ F(VALU, 1),  /* V_CVT_F64_F32 */
    /*  17 */ F(VALU, 1),  /* V_CVT_F32_UBYTE0 */
    /*  18 */ F(VALU, 1),  /* V_CVT_F32_UBYTE1 */
    /*  19 */ F(VALU, 1),  /* V_CVT_F32_UBYTE2 */
    /*  20 */ F(VALU, 1),  /* V_CVT_F32_UBYTE3 */
    /*  21 */ F(VALU, 1),  /* V_CVT_U32_F64 */
    /*  22 */ F(VALU, 1),  /* V_CVT_F64_U32 */
    /*  23 */ F(VALU, 1),  /* V_TRUNC_F64 */
    /*  24 */ F(VALU, 1),  /* V_CEIL_F64 */
    /*  25 */ F(VALU, 1),  /* V_RNDNE_F64 */
    /*  26 */ F(VALU, 1),  /* V_FLOOR_F64 */
    /*  27 */ NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    /*  32 */ F(VALU, 1), /* V_FRACT_F32 */
    /*  33 */ F(VALU, 1), /* V_TRUNC_F32 */
    /*  34 */ F(VALU, 1), /* V_CEIL_F32 */
    /*  35 */ F(VALU, 1), /* V_RNDNE_F32 */
    /*  36 */ F(VALU, 1), /* V_FLOOR_F32 */
    /*  37 */ F(VALU, 1), /* V_EXP_F32 */
    /*  38 */ F(VALU, 1), /* V_LOG_CLAMP_F32 */
    /*  39 */ F(VALU, 1), /* V_LOG_F32 */
    /*  40 */ F(VALU, 1), /* V_RCP_CLAMP_F32 */
    /*  41 */ F(VALU, 1), /* V_RCP_LEGACY_F32 */
    /*  42 */ F(VALU, 1), /* V_RCP_F32 */
    /*  43 */ F(VALU, 1), /* V_RCP_IFLAG_F32 */
    /*  44 */ F(VALU, 1), /* V_RSQ_CLAMP_F32 */
    /*  45 */ F(VALU, 1), /* V_RSQ_LEGACY_F32 */
    /*  46 */ F(VALU, 1), /* V_RSQ_F32 */
    /*  47 */ F(VALU, 1), /* V_RCP_F64 */
    /*  48 */ F(VALU, 1), /* V_RCP_CLAMP_F64 */
    /*  49 */ F(VALU, 1), /* V_RSQ_F64 */
    /*  50 */ F(VALU, 1), /* V_RSQ_CLAMP_F64 */
    /*  51 */ F(VALU, 1), /* V_SQRT_F32 */
    /*  52 */ F(VALU, 1), /* V_SQRT_F64 */
    /*  53 */ F(VALU, 1), /* V_SIN_F32 */
    /*  54 */ F(VALU, 1), /* V_COS_F32 */
    /*  55 */ F(VALU, 1), /* V_NOT_B32 */
    /*  56 */ F(VALU, 1), /* V_BFREV_B32 */
    /*  57 */ F(VALU, 1), /* V_FFBH_U32 */
    /*  58 */ F(VALU, 1), /* V_FFBL_B32 */
    /*  59 */ F(VALU, 1), /* V_FFBH_I32 */
    /*  60 */ F(VALU, 1), /* V_FREXP_EXP_I32_F64 */
    /*  61 */ F(VALU, 1), /* V_FREXP_MANT_F64 */
    /*  62 */ F(VALU, 1), /* V_FRACT_F64 */
    /*  63 */ F(VALU, 1), /* V_FREXP_EXP_I32_F32 */
    /*  64 */ F(VALU, 1), /* V_FREXP_MANT_F32 */
    /*  65 */ NONE,       /* V_CLREXCP */
    /*  66 */ F(VALU, 1), /* V_MOVRELD_B32 */
    /*  67 */ F(VALU, 1), /* V_MOVRELS_B32 */
    /*  68 */ F(VALU, 1), /* V_MOVRELSD_B32 */
    /*  69 */ NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    /*  81 */ NONE,
    NONE,
    NONE,
    /*  84 */ F(VALU, 1), /* V_RCP_F16 */
    /*  85 */ F(VALU, 1), /* V_SQRT_F16 */
};

static const uint8_t gcn_vopc_formats[] = {
    /*   0 */ F(VALU, 2), /* V_CMP_F_F32 */
    /*   1 */ F(VALU, 2), /* V_CMP_LT_F32 */
    /*   2 */ F(VALU, 2), /* V_CMP_EQ_F32 */
    /*   3 */ F(VALU, 2), /* V_CMP_LE_F32 */
    /*   4 */ F(VALU, 2), /* V_CMP_GT_F32 */
    /*   5 */ F(VALU, 2), /* V_CMP_LG_F32 */
    /*   6 */ F(VALU, 2), /* V_CMP_GE_F32 */
    /*   7 */ F(VALU, 2), /* V_CMP_O_F32 */
    /*   8 */ F(VALU, 2), /* V_CMP_U_F32 */
    /*   9 */ F(VALU, 2), /* V_CMP_NGE_F32 */
    /*  10 */ F(VALU, 2), /* V_CMP_NLG_F32 */
    /*  11 */ F(VALU, 2), /* V_CMP_NGT_F32 */
    /*  12 */ F(VALU, 2), /* V_CMP_NLE_F32 */
    /*  13 */ F(VALU, 2), /* V_CMP_NEQ_F32 */
    /*  14 */ F(VALU, 2), /* V_CMP_NLT_F32 */
    /*  15 */ F(VALU, 2), /* V_CMP_TRU_F32 */
    /*  16 */ F(VALU, 2), /* V_CMPX_F_F32 */
    /*  17 */ F(VALU, 2), /* V_CMPX_LT_F32 */
    /*  18 */ F(VALU, 2), /* V_CMPX_EQ_F32 */
    /*  19 */ F(VALU, 2), /* V_CMPX_LE_F32 */
    /*  20 */ F(VALU, 2), /* V_CMPX_GT_F32 */
    /*  21 */ F(VALU, 2), /* V_CMPX_LG_F32 */
    /*  22 */ F(VALU, 2), /* V_CMPX_GE_F32 */
    /*  23 */ F(VALU, 2), /* V_CMPX_O_F32 */
    /*  24 */ F(VALU, 2), /* V_CMPX_U_F32 */
    /*  25 */ F(VALU, 2), /* V_CMPX_NGE_F32 */
    /*  26 */ F(VALU, 2), /* V_CMPX_NLG_F32 */
    /*  27 */ F(VALU, 2), /* V_CMPX_NGT_F32 */
    /*  28 */ F(VALU, 2), /* V_CMPX_NLE_F32 */
    /*  29 */ F(VALU, 2), /* V_CMPX_NEQ_F32 */
    /*  30 */ F(VALU, 2), /* V_CMPX_NLT_F32 */
    /*  31 */ F(VALU, 2), /* V_CMPX_TRU_F32 */
    /*  32 */ F(VALU, 2), /* V_CMP_F_F64 */
    /*  33 */ F(VALU, 2), /* V_CMP_LT_F64 */
    /*  34 */ F(VALU, 2), /* V_CMP_EQ_F64 */
    /*  35 */ F(VALU, 2), /* V_CMP_LE_F64 */
    /*  36 */ F(VALU, 2), /* V_CMP_GT_F64 */
    /*  37 */ F(VALU, 2), /* V_CMP_LG_F64 */
    /*  38 */ F(VALU, 2), /* V_CMP_GE_F64 */
    /*  39 */ F(VALU, 2), /* V_CMP_O_F64 */
    /*  40 */ F(VALU, 2), /* V_CMP_U_F64 */
    /*  41 */ F(VALU, 2), /* V_CMP_NGE_F64 */
    /*  42 */ F(VALU, 2), /* V_CMP_NLG_F64 */
    /*  43 */ F(VALU, 2), /* V_CMP_NGT_F64 */
    /*  44 */ F(VALU, 2), /* V_CMP_NLE_F64 */
    /*  45 */ F(VALU, 2), /* V_CMP_NEQ_F64 */
    /*  46 */ F(VALU, 2), /* V_CMP_NLT_F64 */
    /*  47 */ F(VALU, 2), /* V_CMP_TRU_F64 */
    /*  48 */ F(VALU, 2), /* V_CMPX_F_F64 */
    /*  49 */ F(VALU, 2), /* V_CMPX_LT_F64 */
    /*  50 */ F(VALU, 2), /* V_CMPX_EQ_F64 */
    /*  51 */ F(VALU, 2), /* V_CMPX_LE_F64 */
    /*  52 */ F(VALU, 2), /* V_CMPX_GT_F64 */
    /*  53 */ F(VALU, 2), /* V_CMPX_LG_F64 */
    /*  54 */ F(VALU, 2), /* V_CMPX_GE_F64 */
    /*  55 */ F(VALU, 2), /* V_CMPX_O_F64 */
    /*  56 */ F(VALU, 2), /* V_CMPX_U_F64 */
    /*  57 */ F(VALU, 2), /* V_CMPX_NGE_F64 */
    /*  58 */ F(VALU, 2), /* V_CMPX_NLG_F64 */
    /*  59 */ F(VALU, 2), /* V_CMPX_NGT_F64 */
    /*  60 */ F(VALU, 2), /* V_CMPX_NLE_F64 */
    /*  61 */ F(VALU, 2), /* V_CMPX_NEQ_F64 */
    /*  62 */ F(VALU, 2), /* V_CMPX_NLT_F64 */
    /*  63 */ F(VALU, 2), /* V_CMPX_TRU_F64 */
    /*  64 */ F(VALU, 2), /* V_CMPS_F_F32 */
    /*  65 */ F(VALU, 2), /* V_CMPS_LT_F32 */
    /*  66 */ F(VALU, 2), /* V_CMPS_EQ_F32 */
    /*  67 */ F(VALU, 2), /* V_CMPS_LE_F32 */
    /*  68 */ F(VALU, 2), /* V_CMPS_GT_F32 */
    /*  69 */ F(VALU, 2), /* V_CMPS_LG_F32 */
    /*  70 */ F(VALU, 2), /* V_CMPS_GE_F32 */
    /*  71 */ F(VALU, 2), /* V_CMPS_O_F32 */
    /*  72 */ F(VALU, 2), /* V_CMPS_U_F32 */
    /*  73 */ F(VALU, 2), /* V_CMPS_NGE_F32 */
    /*  74 */ F(VALU, 2), /* V_CMPS_NLG_F32 */
    /*  75 */ F(VALU, 2), /* V_CMPS_NGT_F32 */
    /*  76 */ F(VALU, 2), /* V_CMPS_NLE_F32 */
    /*  77 */ F(VALU, 2), /* V_CMPS_NEQ_F32 */
    /*  78 */ F(VALU, 2), /* V_CMPS_NLT_F32 */
    /*  79 */ F(VALU, 2), /* V_CMPS_TRU_F32 */
    /*  80 */ F(VALU, 2), /* V_CMPSX_F_F32 */
    /*  81 */ F(VALU, 2), /* V_CMPSX_LT_F32 */
    /*  82 */ F(VALU, 2), /* V_CMPSX_EQ_F32 */
    /*  83 */ F(VALU, 2), /* V_CMPSX_LE_F32 */
    /*  84 */ F(VALU, 2), /* V_CMPSX_GT_F32 */
    /*  85 */ F(VALU, 2), /* V_CMPSX_LG_F32 */
    /*  86 */ F(VALU, 2), /* V_CMPSX_GE_F32 */
    /*  87 */ F(VALU, 2), /* V_CMPSX_O_F32 */
    /*  88 */ F(VALU, 2), /* V_CMPSX_U_F32 */
    /*  89 */ F(VALU, 2), /* V_CMPSX_NGE_F32 */
    /*  90 */ F(VALU, 2), /* V_CMPSX_NLG_F32 */
    /*  91 */ F(VALU, 2), /* V_CMPSX_NGT_F32 */
    /*  92 */ F(VALU, 2), /* V_CMPSX_NLE_F32 */
    /*  93 */ F(VALU, 2), /* V_CMPSX_NEQ_F32 */
    /*  94 */ F(VALU, 2), /* V_CMPSX_NLT_F32 */
    /*  95 */ F(VALU, 2), /* V_CMPSX_TRU_F32 */
    /*  96 */ F(VALU, 2), /* V_CMPS_F_F64 */
    /*  97 */ F(VALU, 2), /* V_CMPS_LT_F64 */
    /*  98 */ F(VALU, 2), /* V_CMPS_EQ_F64 */
    /*  99 */ F(VALU, 2), /* V_CMPS_LE_F64 */
    /* 100 */ F(VALU, 2), /* V_CMPS_GT_F64 */
    /* 101 */ F(VALU, 2), /* V_CMPS_LG_F64 */
    /* 102 */ F(VALU, 2), /* V_CMPS_GE_F64 */
    /* 103 */ F(VALU, 2), /* V_CMPS_O_F64 */
    /* 104 */ F(VALU, 2), /* V_CMPS_U_F64 */
    /* 105 */ F(VALU, 2), /* V_CMPS_NGE_F64 */
    /* 106 */ F(VALU, 2), /* V_CMPS_NLG_F64 */
    /* 107 */ F(VALU, 2), /* V_CMPS_NGT_F64 */
    /* 108 */ F(VALU, 2), /* V_CMPS_NLE_F64 */
    /* 109 */ F(VALU, 2), /* V_CMPS_NEQ_F64 */
    /* 110 */ F(VALU, 2), /* V_CMPS_NLT_F64 */
    /* 111 */ F(VALU, 2), /* V_CMPS_TRU_F64 */
    /* 112 */ F(VALU, 2), /* V_CMPSX_F_F64 */
    /* 113 */ F(VALU, 2), /* V_CMPSX_LT_F64 */
    /* 114 */ F(VALU, 2), /* V_CMPSX_EQ_F64 */
    /* 115 */ F(VALU, 2), /* V_CMPSX_LE_F64 */
    /* 116 */ F(VALU, 2), /* V_CMPSX_GT_F64 */
    /* 117 */ F(VALU, 2), /* V_CMPSX_LG_F64 */
    /* 118 */ F(VALU, 2), /* V_CMPSX_GE_F64 */
    /* 119 */ F(VALU, 2), /* V_CMPSX_O_F64 */
    /* 120 */ F(VALU, 2), /* V_CMPSX_U_F64 */
    /* 121 */ F(VALU, 2), /* V_CMPSX_NGE_F64 */
    /* 122 */ F(VALU, 2), /* V_CMPSX_NLG_F64 */
    /* 123 */ F(VALU, 2), /* V_CMPSX_NGT_F64 */
    /* 124 */ F(VALU, 2), /* V_CMPSX_NLE_F64 */
    /* 125 */ F(VALU, 2), /* V_CMPSX_NEQ_F64 */
    /* 126 */ F(VALU, 2), /* V_CMPSX_NLT_F64 */
    /* 127 */ F(VALU, 2), /* V_CMPSX_TRU_F64 */
    /* 128 */ F(VALU, 2), /* V_CMP_F_I32 */
    /* 129 */ F(VALU, 2), /* V_CMP_LT_I32 */
    /* 130 */ F(VALU, 2), /* V_CMP_EQ_I32 */
    /* 131 */ F(VALU, 2), /* V_CMP_LE_I32 */
    /* 132 */ F(VALU, 2), /* V_CMP_GT_I32 */
    /* 133 */ F(VALU, 2), /* V_CMP_NE_I32 */
    /* 134 */ F(VALU, 2), /* V_CMP_GE_I32 */
    /* 135 */ F(VALU, 2), /* V_CMP_T_I32 */
    /* 136 */ F(VALU, 2), /* V_CMP_CLASS_F32 */
    /* 137 */ F(VALU, 2), /* V_CMP_LT_I16 */
    /* 138 */ F(VALU, 2), /* V_CMP_EQ_I16 */
    /* 139 */ F(VALU, 2), /* V_CMP_LE_I16 */
    /* 140 */ F(VALU, 2), /* V_CMP_GT_I16 */
    /* 141 */ F(VALU, 2), /* V_CMP_NE_I16 */
    /* 142 */ F(VALU, 2), /* V_CMP_GE_I16 */
    /* 143 */ NONE,
    /* 144 */ F(VALU, 2), /* V_CMPX_F_I32 */
    /* 145 */ F(VALU, 2), /* V_CMPX_LT_I32 */
    /* 146 */ F(VALU, 2), /* V_CMPX_EQ_I32 */
    /* 147 */ F(VALU, 2), /* V_CMPX_LE_I32 */
    /* 148 */ F(VALU, 2), /* V_CMPX_GT_I32 */
    /* 149 */ F(VALU, 2), /* V_CMPX_NE_I32 */
    /* 150 */ F(VALU, 2), /* V_CMPX_GE_I32 */
    /* 151 */ F(VALU, 2), /* V_CMPX_T_I32 */
    /* 152 */ F(VALU, 2), /* V_CMPX_CLASS_F32 */
    /* 153 */ NONE,       NONE, NONE, NONE, NONE, NONE, NONE,
    /* 160 */ F(VALU, 2), /* V_CMP_F_I64 */
    /* 161 */ F(VALU, 2), /* V_CMP_LT_I64 */
    /* 162 */ F(VALU, 2), /* V_CMP_EQ_I64 */
    /* 163 */ F(VALU, 2), /* V_CMP_LE_I64 */
    /* 164 */ F(VALU, 2), /* V_CMP_GT_I64 */
    /* 165 */ F(VALU, 2), /* V_CMP_NE_I64 */
    /* 166 */ F(VALU, 2), /* V_CMP_GE_I64 */
    /* 167 */ F(VALU, 2), /* V_CMP_T_I64 */
    /* 168 */ F(VALU, 2), /* V_CMP_CLASS_F64 */
    /* 169 */ NONE,
    /* 170 */ F(VALU, 2), /* V_CMP_EQ_U16 */
    /* 171 */ F(VALU, 2), /* V_CMP_LE_U16 */
    /* 172 */ F(VALU, 2), /* V_CMP_GT_U16 */
    /* 173 */ F(VALU, 2), /* V_CMP_NE_U16 */
    /* 174 */ F(VALU, 2), /* V_CMP_GE_U16 */
    /* 175 */ NONE,
    /* 176 */ F(VALU, 2), /* V_CMPX_F_I64 */
    /* 177 */ F(VALU, 2), /* V_CMPX_LT_I64 */
    /* 178 */ F(VALU, 2), /* V_CMPX_EQ_I64 */
    /* 179 */ F(VALU, 2), /* V_CMPX_LE_I64 */
    /* 180 */ F(VALU, 2), /* V_CMPX_GT_I64 */
    /* 181 */ F(VALU, 2), /* V_CMPX_NE_I64 */
    /* 182 */ F(VALU, 2), /* V_CMPX_GE_I64 */
    /* 183 */ F(VALU, 2), /* V_CMPX_T_I64 */
    /* 184 */ F(VALU, 2), /* V_CMPX_CLASS_F64 */
    /* 185 */ NONE,       NONE, NONE, NONE, NONE, NONE, NONE,
    /* 192 */ F(VALU, 2), /* V_CMP_F_U32 */
    /* 193 */ F(VALU, 2), /* V_CMP_LT_U32 */
    /* 194 */ F(VALU, 2), /* V_CMP_EQ_U32 */
    /* 195 */ F(VALU, 2), /* V_CMP_LE_U32 */
    /* 196 */ F(VALU, 2), /* V_CMP_GT_U32 */
    /* 197 */ F(VALU, 2), /* V_CMP_NE_U32 */
    /* 198 */ F(VALU, 2), /* V_CMP_GE_U32 */
    /* 199 */ F(VALU, 2), /* V_CMP_T_U32 */
    /* 200 */ F(VALU, 2), /* V_CMP_F_F16 */
    /* 201 */ F(VALU, 2), /* V_CMP_LT_F16 */
    /* 202 */ F(VALU, 2), /* V_CMP_EQ_F16 */
    /* 203 */ F(VALU, 2), /* V_CMP_LE_F16 */
    /* 204 */ F(VALU, 2), /* V_CMP_GT_F16 */
    /* 205 */ F(VALU, 2), /* V_CMP_LG_F16 */
    /* 206 */ F(VALU, 2), /* V_CMP_GE_F16 */
    /* 207 */ F(VALU, 2), /* V_CMP_O_F16 */
    /* 208 */ F(VALU, 2), /* V_CMPX_F_U32 */
    /* 209 */ F(VALU, 2), /* V_CMPX_LT_U32 */
    /* 210 */ F(VALU, 2), /* V_CMPX_EQ_U32 */
    /* 211 */ F(VALU, 2), /* V_CMPX_LE_U32 */
    /* 212 */ F(VALU, 2), /* V_CMPX_GT_U32 */
    /* 213 */ F(VALU, 2), /* V_CMPX_NE_U32 */
    /* 214 */ F(VALU, 2), /* V_CMPX_GE_U32 */
    /* 215 */ F(VALU, 2), /* V_CMPX_T_U32 */
    /* 216 */ NONE,       NONE, NONE, NONE, NONE, NONE, NONE, NONE,
    /* 224 */ F(VALU, 2), /* V_CMP_F_U64 */
    /* 225 */ F(VALU, 2), /* V_CMP_LT_U64 */
    /* 226 */ F(VALU, 2), /* V_CMP_EQ_U64 */
    /* 227 */ F(VALU, 2), /* V_CMP_LE_U64 */
    /* 228 */ F(VALU, 2), /* V_CMP_GT_U64 */
    /* 229 */ F(VALU, 2), /* V_CMP_NE_U64 */
    /* 230 */ F(VALU, 2), /* V_CMP_GE_U64 */
    /* 231 */ F(VALU, 2), /* V_CMP_T_U64 */
    /* 232 */ NONE,       NONE, NONE, NONE, NONE, NONE, NONE, NONE,
    /* 240 */ F(VALU, 2), /* V_CMPX_F_U64 */
    /* 241 */ F(VALU, 2), /* V_CMPX_LT_U64 */
    /* 242 */ F(VALU, 2), /* V_CMPX_EQ_U64 */
    /* 243 */ F(VALU, 2), /* V_CMPX_LE_U64 */
    /* 244 */ F(VALU, 2), /* V_CMPX_GT_U64 */
    /* 245 */ F(VALU, 2), /* V_CMPX_NE_U64 */
    /* 246 */ F(VALU, 2), /* V_CMPX_GE_U64 */
    /* 247 */ F(VALU, 2), /* V_CMPX_T_U64 */
};

static const uint8_t gcn_vop2_formats[] = {
    /*   0 */ F(VALU, 2), /* V_CNDMASK_B32 */
    /*   1 */ F(VALU, 2), /* V_READLANE_B32 */
    /*   2 */ F(VALU, 2), /* V_WRITELANE_B32 */
    /*   3 */ F(VALU, 2), /* V_ADD_F32 */
    /*   4 */ F(VALU, 2), /* V_SUB_F32 */
    /*   5 */ F(VALU, 2), /* V_SUBREV_F32 */
    /*   6 */ F(VALU, 2), /* V_MAC_LEGACY_F32 */
    /*   7 */ F(VALU, 2), /* V_MUL_LEGACY_F32 */
    /*   8 */ F(VALU, 2), /* V_MUL_F32 */
    /*   9 */ F(VALU, 2), /* V_MUL_I32_I24 */
    /*  10 */ F(VALU, 2), /* V_MUL_HI_I32_I24 */
    /*  11 */ F(VALU, 2), /* V_MUL_U32_U24 */
    /*  12 */ F(VALU, 2), /* V_MUL_HI_U32_U24 */
    /*  13 */ F(VALU, 2), /* V_MIN_LEGACY_F32 */
    /*  14 */ F(VALU, 2), /* V_MAX_LEGACY_F32 */
    /*  15 */ F(VALU, 2), /* V_MIN_F32 */
    /*  16 */ F(VALU, 2), /* V_MAX_F32 */
    /*  17 */ F(VALU, 2), /* V_MIN_I32 */
    /*  18 */ F(VALU, 2), /* V_MAX_I32 */
    /*  19 */ F(VALU, 2), /* V_MIN_U32 */
    /*  20 */ F(VALU, 2), /* V_MAX_U32 */
    /*  21 */ F(VALU, 2), /* V_LSHR_B32 */
    /*  22 */ F(VALU, 2), /* V_LSHRREV_B32 */
    /*  23 */ F(VALU, 2), /* V_ASHR_I32 */
    /*  24 */ F(VALU, 2), /* V_ASHRREV_I32 */
    /*  25 */ F(VALU, 2), /* V_LSHL_B32 */
    /*  26 */ F(VALU, 2), /* V_LSHLREV_B32 */
    /*  27 */ F(VALU, 2), /* V_AND_B32 */
    /*  28 */ F(VALU, 2), /* V_OR_B32 */
    /*  29 */ F(VALU, 2), /* V_XOR_B32 */
    /*  30 */ F(VALU, 2), /* V_BFM_B32 */
    /*  31 */ F(VALU, 2), /* V_MAC_F32 */
    /*  32 */ F(VALU, 2), /* V_MADMK_F32 */
    /*  33 */ F(VALU, 2), /* V_MADAK_F32 */
    /*  34 */ F(VALU, 2), /* V_BCNT_U32_B32 */
    /*  35 */ F(VALU, 2), /* V_MBCNT_LO_U32_B32 */
    /*  36 */ F(VALU, 2), /* V_MBCNT_HI_U32_B32 */
    /*  37 */ F(VALU, 2), /* V_ADD_I32 */
    /*  38 */ F(VALU, 2), /* V_SUB_I32 */
    /*  39 */ F(VALU, 2), /* V_SUBREV_I32 */
    /*  40 */ F(VALU, 2), /* V_ADDC_U32 */
    /*  41 */ F(VALU, 2), /* V_SUBB_U32 */
    /*  42 */ F(VALU, 2), /* V_SUBBREV_U32 */
    /*  43 */ F(VALU, 2), /* V_LDEXP_F32 */
    /*  44 */ F(VALU, 2), /* V_CVT_PKACCUM_U8_F32 */
    /*  45 */ F(VALU, 2), /* V_CVT_PKNORM_I16_F32 */
    /*  46 */ F(VALU, 2), /* V_CVT_PKNORM_U16_F32 */
    /*  47 */ F(VALU, 2), /* V_CVT_PKRTZ_F16_F32 */
    /*  48 */ F(VALU, 2), /* V_CVT_PK_U16_U32 */
    /*  49 */ F(VALU, 2), /* V_CVT_PK_I16_I32 */
    /*  50 */ F(VALU, 2), /* V_ADD_F16 */
    /*  51 */ F(VALU, 2), /* V_SUB_F16 */
    /*  52 */ NONE,
    /*  53 */ F(VALU, 2), /* V_MUL_F16 */
    /*  54 */ NONE,       NONE, NONE,
    /*  57 */ F(VALU, 2), /* V_MAX_F16 */
    /*  58 */ F(VALU, 2), /* V_MIN_F16 */
    /*  59 */ F(VALU, 2), /* V_LDEXP_F16 */
};

static const uint8_t gcn_smrd_formats[] = {
    /*   0 */ F(SMEM, 1), /* S_LOAD_DWORD */
    /*   1 */ F(SMEM, 1), /* S_LOAD_DWORDX2 */
    /*   2 */ F(SMEM, 1), /* S_LOAD_DWORDX4 */
    /*   3 */ F(SMEM, 1), /* S_LOAD_DWORDX8 */
    /*   4 */ F(SMEM, 1), /* S_LOAD_DWORDX16 */
    /*   5 */ NONE,
    NONE,
    NONE,
    /*   8 */ F(SMEM, 1), /* S_BUFFER_LOAD_DWORD */
    /*   9 */ F(SMEM, 1), /* S_BUFFER_LOAD_DWORDX2 */
    /*  10 */ F(SMEM, 1), /* S_BUFFER_LOAD_DWORDX4 */
    /*  11 */ F(SMEM, 1), /* S_BUFFER_LOAD_DWORDX8 */
    /*  12 */ F(SMEM, 1), /* S_BUFFER_LOAD_DWORDX16 */
    /*  13 */ NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    /*  25 */ NONE,
    NONE,
    NONE,
    NONE,
    /*  29 */ NONE,       /* S_DCACHE_INV_VOL */
    /*  30 */ F(SMEM, 0), /* S_MEMTIME */
    /*  31 */ NONE,       /* S_DCACHE_INV */
};

static const uint8_t gcn_vintrp_formats[] = {
    /*   0 */ F(INTERP, 1), /* V_INTERP_P1_F32 */
    /*   1 */ F(INTERP, 1), /* V_INTERP_P2_F32 */
    /*   2 */ F(INTERP, 1), /* V_INTERP_MOV_F32 */
};

static const uint8_t gcn_vop3_formats[] = {
    /*   0 */ F(VALU, 2),
    /*   1 */ F(VALU, 2), /* V_CMP_LT_F32 */
    /*   2 */ F(VALU, 2), /* V_CMP_EQ_F32 */
    /*   3 */ F(VALU, 2), /* V_CMP_LE_F32 */
    /*   4 */ F(VALU, 2), /* V_CMP_GT_F32 */
    /*   5 */ F(VALU, 2), /* V_CMP_LG_F32 */
    /*   6 */ F(VALU, 2), /* V_CMP_GE_F32 */
    /*   7 */ F(VALU, 2), /* V_CMP_O_F32 */
    /*   8 */ F(VALU, 2), /* V_CMP_U_F32 */
    /*   9 */ F(VALU, 2), /* V_CMP_NGE_F32 */
    /*  10 */ F(VALU, 2), /* V_CMP_NLG_F32 */
    /*  11 */ F(VALU, 2), /* V_CMP_NGT_F32 */
    /*  12 */ F(VALU, 2), /* V_CMP_NLE_F32 */
    /*  13 */ F(VALU, 2), /* V_CMP_NEQ_F32 */
    /*  14 */ F(VALU, 2), /* V_CMP_NLT_F32 */
    /*  15 */ F(VALU, 2), /* V_CMP_TRU_F32 */
    /*  16 */ F(VALU, 2), /* V_CMPX_F_F32 */
    /*  17 */ F(VALU, 2), /* V_CMPX_LT_F32 */
    /*  18 */ F(VALU, 2), /* V_CMPX_EQ_F32 */
    /*  19 */ F(VALU, 2), /* V_CMPX_LE_F32 */
    /*  20 */ F(VALU, 2), /* V_CMPX_GT_F32 */
    /*  21 */ F(VALU, 2), /* V_CMPX_LG_F32 */
    /*  22 */ F(VALU, 2), /* V_CMPX_GE_F32 */
    /*  23 */ F(VALU, 2), /* V_CMPX_O_F32 */
    /*  24 */ F(VALU, 2), /* V_CMPX_U_F32 */
    /*  25 */ F(VALU, 2), /* V_CMPX_NGE_F32 */
    /*  26 */ F(VALU, 2), /* V_CMPX_NLG_F32 */
    /*  27 */ F(VALU, 2), /* V_CMPX_NGT_F32 */
    /*  28 */ F(VALU, 2), /* V_CMPX_NLE_F32 */
    /*  29 */ F(VALU, 2), /* V_CMPX_NEQ_F32 */
    /*  30 */ F(VALU, 2), /* V_CMPX_NLT_F32 */
    /*  31 */ F(VALU, 2), /* V_CMPX_TRU_F32 */
    /*  32 */ F(VALU, 2), /* V_CMP_F_F64 */
    /*  33 */ F(VALU, 2), /* V_CMP_LT_F64 */
    /*  34 */ F(VALU, 2), /* V_CMP_EQ_F64 */
    /*  35 */ F(VALU, 2), /* V_CMP_LE_F64 */
    /*  36 */ F(VALU, 2), /* V_CMP_GT_F64 */
    /*  37 */ F(VALU, 2), /* V_CMP_LG_F64 */
    /*  38 */ F(VALU, 2), /* V_CMP_GE_F64 */
    /*  39 */ F(VALU, 2), /* V_CMP_O_F64 */
    /*  40 */ F(VALU, 2), /* V_CMP_U_F64 */
    /*  41 */ F(VALU, 2), /* V_CMP_NGE_F64 */
    /*  42 */ F(VALU, 2), /* V_CMP_NLG_F64 */
    /*  43 */ F(VALU, 2), /* V_CMP_NGT_F64 */
    /*  44 */ F(VALU, 2), /* V_CMP_NLE_F64 */
    /*  45 */ F(VALU, 2), /* V_CMP_NEQ_F64 */
    /*  46 */ F(VALU, 2), /* V_CMP_NLT_F64 */
    /*  47 */ F(VALU, 2), /* V_CMP_TRU_F64 */
    /*  48 */ F(VALU, 2), /* V_CMPX_F_F64 */
    /*  49 */ F(VALU, 2), /* V_CMPX_LT_F64 */
    /*  50 */ F(VALU, 2), /* V_CMPX_EQ_F64 */
    /*  51 */ F(VALU, 2), /* V_CMPX_LE_F64 */
    /*  52 */ F(VALU, 2), /* V_CMPX_GT_F64 */
    /*  53 */ F(VALU, 2), /* V_CMPX_LG_F64 */
    /*  54 */ F(VALU, 2), /* V_CMPX_GE_F64 */
    /*  55 */ F(VALU, 2), /* V_CMPX_O_F64 */
    /*  56 */ F(VALU, 2), /* V_CMPX_U_F64 */
    /*  57 */ F(VALU, 2), /* V_CMPX_NGE_F64 */
    /*  58 */ F(VALU, 2), /* V_CMPX_NLG_F64 */
    /*  59 */ F(VALU, 2), /* V_CMPX_NGT_F64 */
    /*  60 */ F(VALU, 2), /* V_CMPX_NLE_F64 */
    /*  61 */ F(VALU, 2), /* V_CMPX_NEQ_F64 */
    /*  62 */ F(VALU, 2), /* V_CMPX_NLT_F64 */
    /*  63 */ F(VALU, 2), /* V_CMPX_TRU_F64 */
    /*  64 */ F(VALU, 2), /* V_CMPS_F_F32 */
    /*  65 */ F(VALU, 2), /* V_CMPS_LT_F32 */
    /*  66 */ F(VALU, 2), /* V_CMPS_EQ_F32 */
    /*  67 */ F(VALU, 2), /* V_CMPS_LE_F32 */
    /*  68 */ F(VALU, 2), /* V_CMPS_GT_F32 */
    /*  69 */ F(VALU, 2), /* V_CMPS_LG_F32 */
    /*  70 */ F(VALU, 2), /* V_CMPS_GE_F32 */
    /*  71 */ F(VALU, 2), /* V_CMPS_O_F32 */
    /*  72 */ F(VALU, 2), /* V_CMPS_U_F32 */
    /*  73 */ F(VALU, 2), /* V_CMPS_NGE_F32 */
    /*  74 */ F(VALU, 2), /* V_CMPS_NLG_F32 */
    /*  75 */ F(VALU, 2), /* V_CMPS_NGT_F32 */
    /*  76 */ F(VALU, 2), /* V_CMPS_NLE_F32 */
    /*  77 */ F(VALU, 2), /* V_CMPS_NEQ_F32 */
    /*  78 */ F(VALU, 2), /* V_CMPS_NLT_F32 */
    /*  79 */ F(VALU, 2), /* V_CMPS_TRU_F32 */
    /*  80 */ F(VALU, 2), /* V_CMPSX_F_F32 */
    /*  81 */ F(VALU, 2), /* V_CMPSX_LT_F32 */
    /*  82 */ F(VALU, 2), /* V_CMPSX_EQ_F32 */
    /*  83 */ F(VALU, 2), /* V_CMPSX_LE_F32 */
    /*  84 */ F(VALU, 2), /* V_RCP_F16 */
    /*  85 */ F(VALU, 2), /* V_SQRT_F16 */
    /*  86 */ F(VALU, 2), /* V_CMPSX_GE_F32 */
    /*  87 */ F(VALU, 2), /* V_CMPSX_O_F32 */
    /*  88 */ F(VALU, 2), /* V_CMPSX_U_F32 */
    /*  89 */ F(VALU, 2), /* V_CMPSX_NGE_F32 */
    /*  90 */ F(VALU, 2), /* V_CMPSX_NLG_F32 */
    /*  91 */ F(VALU, 2), /* V_CMPSX_NGT_F32 */
    /*  92 */ F(VALU, 2), /* V_CMPSX_NLE_F32 */
    /*  93 */ F(VALU, 2), /* V_CMPSX_NEQ_F32 */
    /*  94 */ F(VALU, 2), /* V_CMPSX_NLT_F32 */
    /*  95 */ F(VALU, 2), /* V_CMPSX_TRU_F32 */
    /*  96 */ F(VALU, 2), /* V_CMPS_F_F64 */
    /*  97 */ F(VALU, 2), /* V_CMPS_LT_F64 */
    /*  98 */ F(VALU, 2), /* V_CMPS_EQ_F64 */
    /*  99 */ F(VALU, 2), /* V_CMPS_LE_F64 */
    /* 100 */ F(VALU, 2), /* V_CMPS_GT_F64 */
    /* 101 */ F(VALU, 2), /* V_CMPS_LG_F64 */
    /* 102 */ F(VALU, 2), /* V_CMPS_GE_F64 */
    /* 103 */ F(VALU, 2), /* V_CMPS_O_F64 */
    /* 104 */ F(VALU, 2), /* V_CMPS_U_F64 */
    /* 105 */ F(VALU, 2), /* V_CMPS_NGE_F64 */
    /* 106 */ F(VALU, 2), /* V_CMPS_NLG_F64 */
    /* 107 */ F(VALU, 2), /* V_CMPS_NGT_F64 */
    /* 108 */ F(VALU, 2), /* V_CMPS_NLE_F64 */
    /* 109 */ F(VALU, 2), /* V_CMPS_NEQ_F64 */
    /* 110 */ F(VALU, 2), /* V_CMPS_NLT_F64 */
    /* 111 */ F(VALU, 2), /* V_CMPS_TRU_F64 */
    /* 112 */ F(VALU, 2), /* V_CMPSX_F_F64 */
    /* 113 */ F(VALU, 2), /* V_CMPSX_LT_F64 */
    /* 114 */ F(VALU, 2), /* V_CMPSX_EQ_F64 */
    /* 115 */ F(VALU, 2), /* V_CMPSX_LE_F64 */
    /* 116 */ F(VALU, 2), /* V_CMPSX_GT_F64 */
    /* 117 */ F(VALU, 2), /* V_CMPSX_LG_F64 */
    /* 118 */ F(VALU, 2), /* V_CMPSX_GE_F64 */
    /* 119 */ F(VALU, 2), /* V_CMPSX_O_F64 */
    /* 120 */ F(VALU, 2), /* V_CMPSX_U_F64 */
    /* 121 */ F(VALU, 2), /* V_CMPSX_NGE_F64 */
    /* 122 */ F(VALU, 2), /* V_CMPSX_NLG_F64 */
    /* 123 */ F(VALU, 2), /* V_CMPSX_NGT_F64 */
    /* 124 */ F(VALU, 2), /* V_CMPSX_NLE_F64 */
    /* 125 */ F(VALU, 2), /* V_CMPSX_NEQ_F64 */
    /* 126 */ F(VALU, 2), /* V_CMPSX_NLT_F64 */
    /* 127 */ F(VALU, 2), /* V_CMPSX_TRU_F64 */
    /* 128 */ F(VALU, 2), /* V_CMP_F_I32 */
    /* 129 */ F(VALU, 2), /* V_CMP_LT_I32 */
    /* 130 */ F(VALU, 2), /* V_CMP_EQ_I32 */
    /* 131 */ F(VALU, 2), /* V_CMP_LE_I32 */
    /* 132 */ F(VALU, 2), /* V_CMP_GT_I32 */
    /* 133 */ F(VALU, 2), /* V_CMP_NE_I32 */
    /* 134 */ F(VALU, 2), /* V_CMP_GE_I32 */
    /* 135 */ F(VALU, 2), /* V_CMP_T_I32 */
    /* 136 */ F(VALU, 2), /* V_CMP_CLASS_F32 */
    /* 137 */ F(VALU, 2), /* V_CMP_LT_I16 */
    /* 138 */ F(VALU, 2), /* V_CMP_EQ_I16 */
    /* 139 */ F(VALU, 2), /* V_CMP_LE_I16 */
    /* 140 */ F(VALU, 2), /* V_CMP_GT_I16 */
    /* 141 */ F(VALU, 2), /* V_CMP_NE_I16 */
    /* 142 */ F(VALU, 2), /* V_CMP_GE_I16 */
    /* 143 */ NONE,
    /* 144 */ F(VALU, 2), /* V_CMPX_F_I32 */
    /* 145 */ F(VALU, 2), /* V_CMPX_LT_I32 */
    /* 146 */ F(VALU, 2), /* V_CMPX_EQ_I32 */
    /* 147 */ F(VALU, 2), /* V_CMPX_LE_I32 */
    /* 148 */ F(VALU, 2), /* V_CMPX_GT_I32 */
    /* 149 */ F(VALU, 2), /* V_CMPX_NE_I32 */
    /* 150 */ F(VALU, 2), /* V_CMPX_GE_I32 */
    /* 151 */ F(VALU, 2), /* V_CMPX_T_I32 */
    /* 152 */ F(VALU, 2), /* V_CMPX_CLASS_F32 */
    /* 153 */ NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    /* 160 */ F(VALU, 2), /* V_CMP_F_I64 */
    /* 161 */ F(VALU, 2), /* V_CMP_LT_I64 */
    /* 162 */ F(VALU, 2), /* V_CMP_EQ_I64 */
    /* 163 */ F(VALU, 2), /* V_CMP_LE_I64 */
    /* 164 */ F(VALU, 2), /* V_CMP_GT_I64 */
    /* 165 */ F(VALU, 2), /* V_CMP_NE_I64 */
    /* 166 */ F(VALU, 2), /* V_CMP_GE_I64 */
    /* 167 */ F(VALU, 2), /* V_CMP_T_I64 */
    /* 168 */ F(VALU, 2), /* V_CMP_CLASS_F64 */
    /* 169 */ NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    /* 176 */ F(VALU, 2), /* V_CMPX_F_I64 */
    /* 177 */ F(VALU, 2), /* V_CMPX_LT_I64 */
    /* 178 */ F(VALU, 2), /* V_CMPX_EQ_I64 */
    /* 179 */ F(VALU, 2), /* V_CMPX_LE_I64 */
    /* 180 */ F(VALU, 2), /* V_CMPX_GT_I64 */
    /* 181 */ F(VALU, 2), /* V_CMPX_NE_I64 */
    /* 182 */ F(VALU, 2), /* V_CMPX_GE_I64 */
    /* 183 */ F(VALU, 2), /* V_CMPX_T_I64 */
    /* 184 */ F(VALU, 2), /* V_CMPX_CLASS_F64 */
    /* 185 */ NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    /* 192 */ F(VALU, 2), /* V_CMP_F_U32 */
    /* 193 */ F(VALU, 2), /* V_CMP_LT_U32 */
    /* 194 */ F(VALU, 2), /* V_CMP_EQ_U32 */
    /* 195 */ F(VALU, 2), /* V_CMP_LE_U32 */
    /* 196 */ F(VALU, 2), /* V_CMP_GT_U32 */
    /* 197 */ F(VALU, 2), /* V_CMP_NE_U32 */
    /* 198 */ F(VALU, 2), /* V_CMP_GE_U32 */
    /* 199 */ F(VALU, 2), /* V_CMP_T_U32 */
    /* 200 */ F(VALU, 2), /* V_CMP_F_F16 */
    /* 201 */ F(VALU, 2), /* V_CMP_LT_F16 */
    /* 202 */ F(VALU, 2), /* V_CMP_EQ_F16 */
    /* 203 */ F(VALU, 2), /* V_CMP_LE_F16 */
    /* 204 */ F(VALU, 2), /* V_CMP_GT_F16 */
    /* 205 */ F(VALU, 2), /* V_CMP_LG_F16 */
    /* 206 */ F(VALU, 2), /* V_CMP_GE_F16 */
    /* 207 */ F(VALU, 2), /* V_CMP_O_F16 */
    /* 208 */ F(VALU, 2), /* V_CMPX_F_U32 */
    /* 209 */ F(VALU, 2), /* V_CMPX_LT_U32 */
    /* 210 */ F(VALU, 2), /* V_CMPX_EQ_U32 */
    /* 211 */ F(VALU, 2), /* V_CMPX_LE_U32 */
    /* 212 */ F(VALU, 2), /* V_CMPX_GT_U32 */
    /* 213 */ F(VALU, 2), /* V_CMPX_NE_U32 */
    /* 214 */ F(VALU, 2), /* V_CMPX_GE_U32 */
    /* 215 */ F(VALU, 2), /* V_CMPX_T_U32 */
    /* 216 */ NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    /* 224 */ F(VALU, 2), /* V_CMP_F_U64 */
    /* 225 */ F(VALU, 2), /* V_CMP_LT_U64 */
    /* 226 */ F(VALU, 2), /* V_CMP_EQ_U64 */
    /* 227 */ F(VALU, 2), /* V_CMP_LE_U64 */
    /* 228 */ F(VALU, 2), /* V_CMP_GT_U64 */
    /* 229 */ F(VALU, 2), /* V_CMP_NE_U64 */
    /* 230 */ F(VALU, 2), /* V_CMP_GE_U64 */
    /* 231 */ F(VALU, 2), /* V_CMP_T_U64 */
    /* 232 */ NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    /* 240 */ F(VALU, 2), /* V_CMPX_F_U64 */
    /* 241 */ F(VALU, 2), /* V_CMPX_LT_U64 */
    /* 242 */ F(VALU, 2), /* V_CMPX_EQ_U64 */
    /* 243 */ F(VALU, 2), /* V_CMPX_LE_U64 */
    /* 244 */ F(VALU, 2), /* V_CMPX_GT_U64 */
    /* 245 */ F(VALU, 2), /* V_CMPX_NE_U64 */
    /* 246 */ F(VALU, 2), /* V_CMPX_GE_U64 */
    /* 247 */ F(VALU, 2), /* V_CMPX_T_U64 */
    /* 248 */ NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    /* 256 */ F(VALU, 3), /* V_CNDMASK_B32 */
    /* 257 */ F(VALU, 2), /* V_READLANE_B32 */
    /* 258 */ F(VALU, 2), /* V_WRITELANE_B32 */
    /* 259 */ F(VALU, 2), /* V_ADD_F32 */
    /* 260 */ F(VALU, 2), /* V_SUB_F32 */
    /* 261 */ F(VALU, 2), /* V_SUBREV_F32 */
    /* 262 */ F(VALU, 2), /* V_MAC_LEGACY_F32 */
    /* 263 */ F(VALU, 2), /* V_MUL_LEGACY_F32 */
    /* 264 */ F(VALU, 2), /* V_MUL_F32 */
    /* 265 */ F(VALU, 2), /* V_MUL_I32_I24 */
    /* 266 */ F(VALU, 2), /* V_MUL_HI_I32_I24 */
    /* 267 */ F(VALU, 2), /* V_MUL_U32_U24 */
    /* 268 */ F(VALU, 2), /* V_MUL_HI_U32_U24 */
    /* 269 */ F(VALU, 2), /* V_MIN_LEGACY_F32 */
    /* 270 */ F(VALU, 2), /* V_MAX_LEGACY_F32 */
    /* 271 */ F(VALU, 2), /* V_MIN_F32 */
    /* 272 */ F(VALU, 2), /* V_MAX_F32 */
    /* 273 */ F(VALU, 2), /* V_MIN_I32 */
    /* 274 */ F(VALU, 2), /* V_MAX_I32 */
    /* 275 */ F(VALU, 2), /* V_MIN_U32 */
    /* 276 */ F(VALU, 2), /* V_MAX_U32 */
    /* 277 */ F(VALU, 2), /* V_LSHR_B32 */
    /* 278 */ F(VALU, 2), /* V_LSHRREV_B32 */
    /* 279 */ F(VALU, 2), /* V_ASHR_I32 */
    /* 280 */ F(VALU, 2), /* V_ASHRREV_I32 */
    /* 281 */ F(VALU, 2), /* V_LSHL_B32 */
    /* 282 */ F(VALU, 2), /* V_LSHLREV_B32 */
    /* 283 */ F(VALU, 2), /* V_AND_B32 */
    /* 284 */ F(VALU, 2), /* V_OR_B32 */
    /* 285 */ F(VALU, 2), /* V_XOR_B32 */
    /* 286 */ F(VALU, 2), /* V_BFM_B32 */
    /* 287 */ F(VALU, 2), /* V_MAC_F32 */
    /* 288 */ F(VALU, 3), /* V_MADMK_F32 */
    /* 289 */ F(VALU, 3), /* V_MADAK_F32 */
    /* 290 */ F(VALU, 2), /* V_BCNT_U32_B32 */
    /* 291 */ F(VALU, 2), /* V_MBCNT_LO_U32_B32 */
    /* 292 */ F(VALU, 2), /* V_MBCNT_HI_U32_B32 */
    /* 293 */ F(VALU, 3), /* V_ADD_I32 */
    /* 294 */ F(VALU, 3), /* V_SUB_I32 */
    /* 295 */ F(VALU, 3), /* V_SUBREV_I32 */
    /* 296 */ F(VALU, 3), /* V_ADDC_U32 */
    /* 297 */ F(VALU, 3), /* V_SUBB_U32 */
    /* 298 */ F(VALU, 3), /* V_SUBBREV_U32 */
    /* 299 */ F(VALU, 2), /* V_LDEXP_F32 */
    /* 300 */ F(VALU, 2), /* V_CVT_PKACCUM_U8_F32 */
    /* 301 */ F(VALU, 2), /* V_CVT_PKNORM_I16_F32 */
    /* 302 */ F(VALU, 2), /* V_CVT_PKNORM_U16_F32 */
    /* 303 */ F(VALU, 2), /* V_CVT_PKRTZ_F16_F32 */
    /* 304 */ F(VALU, 2), /* V_CVT_PK_U16_U32 */
    /* 305 */ F(VALU, 2), /* V_CVT_PK_I16_I32 */
    /* 306 */ F(VALU, 2), /* V_ADD_F16 */
    /* 307 */ F(VALU, 2), /* V_SUB_F16 */
    /* 308 */ F(VALU, 2), /* V_SUBREV_F16 */
    /* 309 */ F(VALU, 2), /* V_MUL_F16 */
    /* 310 */ NONE,
    NONE,
    NONE,
    /* 313 */ F(VALU, 2), /* V_MAX_F16 */
    /* 314 */ F(VALU, 2), /* V_MIN_F16 */
    /* 315 */ F(VALU, 2), /* V_LDEXP_F16 */
    /* 316 */ NONE,
    NONE,
    NONE,
    NONE,
    /* 320 */ F(VALU, 3),  /* V_MAD_LEGACY_F32 */
    /* 321 */ F(VALU, 3),  /* V_MAD_F32 */
    /* 322 */ F(VALU, 3),  /* V_MAD_I32_I24 */
    /* 323 */ F(VALU, 3),  /* V_MAD_U32_U24 */
    /* 324 */ F(VALU, 3),  /* V_CUBEID_F32 */
    /* 325 */ F(VALU, 3),  /* V_CUBESC_F32 */
    /* 326 */ F(VALU, 3),  /* V_CUBETC_F32 */
    /* 327 */ F(VALU, 3),  /* V_CUBEMA_F32 */
    /* 328 */ F(VALU, 3),  /* V_BFE_U32 */
    /* 329 */ F(VALU, 3),  /* V_BFE_I32 */
    /* 330 */ F(VALU, 3),  /* V_BFI_B32 */
    /* 331 */ F(VALU, 3),  /* V_FMA_F32 */
    /* 332 */ F(VALU, 3),  /* V_FMA_F64 */
    /* 333 */ F(VALU, 3),  /* V_LERP_U8 */
    /* 334 */ F(VALU, 3),  /* V_ALIGNBIT_B32 */
    /* 335 */ F(VALU, 3),  /* V_ALIGNBYTE_B32 */
    /* 336 */ F(VALU, 3),  /* V_MULLIT_F32 */
    /* 337 */ F(VALU, 3),  /* V_MIN3_F32 */
    /* 338 */ F(VALU, 3),  /* V_MIN3_I32 */
    /* 339 */ F(VALU, 3),  /* V_MIN3_U32 */
    /* 340 */ F(VALU, 3),  /* V_MAX3_F32 */
    /* 341 */ F(VALU, 3),  /* V_MAX3_I32 */
    /* 342 */ F(VALU, 3),  /* V_MAX3_U32 */
    /* 343 */ F(VALU, 3),  /* V_MED3_F32 */
    /* 344 */ F(VALU, 3),  /* V_MED3_I32 */
    /* 345 */ F(VALU, 3),  /* V_MED3_U32 */
    /* 346 */ F(VALU, 3),  /* V_SAD_U8 */
    /* 347 */ F(VALU, 3),  /* V_SAD_HI_U8 */
    /* 348 */ F(VALU, 3),  /* V_SAD_U16 */
    /* 349 */ F(VALU, 3),  /* V_SAD_U32 */
    /* 350 */ F(VALU, 3),  /* V_CVT_PK_U8_F32 */
    /* 351 */ F(VALU, 3),  /* V_DIV_FIXUP_F32 */
    /* 352 */ F(VALU, 3),  /* V_DIV_FIXUP_F64 */
    /* 353 */ F(VALU, 2),  /* V_LSHL_B64 */
    /* 354 */ F(VALU, 2),  /* V_LSHR_B64 */
    /* 355 */ F(VALU, 2),  /* V_ASHR_I64 */
    /* 356 */ F(VALU, 2),  /* V_ADD_F64 */
    /* 357 */ F(VALU, 2),  /* V_MUL_F64 */
    /* 358 */ F(VALU, 2),  /* V_MIN_F64 */
    /* 359 */ F(VALU, 2),  /* V_MAX_F64 */
    /* 360 */ F(VALU, 2),  /* V_LDEXP_F64 */
    /* 361 */ F(VALU, 2),  /* V_MUL_LO_U32 */
    /* 362 */ F(VALU, 2),  /* V_MUL_HI_U32 */
    /* 363 */ F(VALU, 2),  /* V_MUL_LO_I32 */
    /* 364 */ F(VALU, 2),  /* V_MUL_HI_I32 */
    /* 365 */ F(VALU, 3),  /* V_DIV_SCALE_F32 */
    /* 366 */ F(VALU, 3),  /* V_DIV_SCALE_F64 */
    /* 367 */ F(VALU, 3),  /* V_DIV_FMAS_F32 */
    /* 368 */ F(VALU, 3),  /* V_DIV_FMAS_F64 */
    /* 369 */ F(VALU, 3),  /* V_MSAD_U8 */
    /* 370 */ F(OTHER, 3), /* V_QSAD_U8 */
    /* 371 */ F(OTHER, 3), /* V_MQSAD_U8 */
    /* 372 */ F(VALU, 2),  /* V_TRIG_PREOP_F64 */
    /* 373 */ F(VALU, 3),  /* V_MQSAD_U32_U8 */
    /* 374 */ F(VALU, 3),  /* V_MAD_U64_U32 */
    /* 375 */ F(VALU, 3),  /* V_MAD_I64_I32 */
    /* 376 */ NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    /* 384 */ F(VALU, 0),  /* V_NOP */
    /* 385 */ F(VALU, 1),  /* V_MOV_B32 */
    /* 386 */ F(VALU, 1),  /* V_READFIRSTLANE_B32 */
    /* 387 */ F(VALU, 1),  /* V_CVT_I32_F64 */
    /* 388 */ F(VALU, 1),  /* V_CVT_F64_I32 */
    /* 389 */ F(VALU, 1),  /* V_CVT_F32_I32 */
    /* 390 */ F(VALU, 1),  /* V_CVT_F32_U32 */
    /* 391 */ F(VALU, 1),  /* V_CVT_U32_F32 */
    /* 392 */ F(VALU, 1),  /* V_CVT_I32_F32 */
    /* 393 */ F(OTHER, 1), /* V_MOV_FED_B32 */
    /* 394 */ F(VALU, 1),  /* V_CVT_F16_F32 */
    /* 395 */ F(VALU, 1),  /* V_CVT_F32_F16 */
    /* 396 */ F(VALU, 1),  /* V_CVT_RPI_I32_F32 */
    /* 397 */ F(VALU, 1),  /* V_CVT_FLR_I32_F32 */
    /* 398 */ F(VALU, 1),  /* V_CVT_OFF_F32_I4 */
    /* 399 */ F(VALU, 1),  /* V_CVT_F32_F64 */
    /* 400 */ F(VALU, 1),  /* V_CVT_F64_F32 */
    /* 401 */ F(VALU, 1),  /* V_CVT_F32_UBYTE0 */
    /* 402 */ F(VALU, 1),  /* V_CVT_F32_UBYTE1 */
    /* 403 */ F(VALU, 1),  /* V_CVT_F32_UBYTE2 */
    /* 404 */ F(VALU, 1),  /* V_CVT_F32_UBYTE3 */
    /* 405 */ F(VALU, 1),  /* V_CVT_U32_F64 */
    /* 406 */ F(VALU, 1),  /* V_CVT_F64_U32 */
    /* 407 */ NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    /* 416 */ F(VALU, 1), /* V_FRACT_F32 */
    /* 417 */ F(VALU, 1), /* V_TRUNC_F32 */
    /* 418 */ F(VALU, 1), /* V_CEIL_F32 */
    /* 419 */ F(VALU, 1), /* V_RNDNE_F32 */
    /* 420 */ F(VALU, 1), /* V_FLOOR_F32 */
    /* 421 */ F(VALU, 1), /* V_EXP_F32 */
    /* 422 */ F(VALU, 1), /* V_LOG_CLAMP_F32 */
    /* 423 */ F(VALU, 1), /* V_LOG_F32 */
    /* 424 */ F(VALU, 1), /* V_RCP_CLAMP_F32 */
    /* 425 */ F(VALU, 1), /* V_RCP_LEGACY_F32 */
    /* 426 */ F(VALU, 1), /* V_RCP_F32 */
    /* 427 */ F(VALU, 1), /* V_RCP_IFLAG_F32 */
    /* 428 */ F(VALU, 1), /* V_RSQ_CLAMP_F32 */
    /* 429 */ F(VALU, 1), /* V_RSQ_LEGACY_F32 */
    /* 430 */ F(VALU, 1), /* V_RSQ_F32 */
    /* 431 */ F(VALU, 1), /* V_RCP_F64 */
    /* 432 */ F(VALU, 1), /* V_RCP_CLAMP_F64 */
    /* 433 */ F(VALU, 1), /* V_RSQ_F64 */
    /* 434 */ F(VALU, 1), /* V_RSQ_CLAMP_F64 */
    /* 435 */ F(VALU, 1), /* V_SQRT_F32 */
    /* 436 */ F(VALU, 1), /* V_SQRT_F64 */
    /* 437 */ F(VALU, 1), /* V_SIN_F32 */
    /* 438 */ F(VALU, 1), /* V_COS_F32 */
    /* 439 */ F(VALU, 1), /* V_NOT_B32 */
    /* 440 */ F(VALU, 1), /* V_BFREV_B32 */
    /* 441 */ F(VALU, 1), /* V_FFBH_U32 */
    /* 442 */ F(VALU, 1), /* V_FFBL_B32 */
    /* 443 */ F(VALU, 1), /* V_FFBH_I32 */
    /* 444 */ F(VALU, 1), /* V_FREXP_EXP_I32_F64 */
    /* 445 */ F(VALU, 1), /* V_FREXP_MANT_F64 */
    /* 446 */ F(VALU, 1), /* V_FRACT_F64 */
    /* 447 */ F(VALU, 1), /* V_FREXP_EXP_I32_F32 */
    /* 448 */ F(VALU, 1), /* V_FREXP_MANT_F32 */
    /* 449 */ NONE,       /* V_CLREXCP */
    /* 450 */ F(VALU, 1), /* V_MOVRELD_B32 */
    /* 451 */ F(VALU, 1), /* V_MOVRELS_B32 */
    /* 452 */ F(VALU, 1), /* V_MOVRELSD_B32 */
    /* 453 */ NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    /* 465 */ NONE,
    NONE,
    NONE,
    /* 468 */ F(VALU, 1),
    /* 469 */ F(VALU, 1),
    /* 470 */ NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    /* 482 */ NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    /* 494 */ NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    /* 506 */ NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    /* 518 */ NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    /* 530 */ NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    /* 542 */ NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    /* 554 */ NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    /* 566 */ NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    /* 578 */ NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    /* 590 */ NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    /* 602 */ NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    /* 614 */ NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    /* 626 */ NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    /* 638 */ NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    /* 650 */ NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    /* 662 */ NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    /* 674 */ NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    /* 686 */ NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    /* 698 */ NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    /* 710 */ NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    /* 722 */ NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    /* 734 */ NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    /* 746 */ NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    /* 758 */ NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    /* 770 */ NONE,
    /* 771 */ F(VALU, 2), /* V_ADD_NC_U16 */
    /* 772 */ NONE,
    NONE,
    NONE,
    /* 775 */ F(VALU, 2), /* V_LSHRREV_B16 */
    /* 776 */ F(VALU, 2), /* V_ASHRREV_I16 */
    /* 777 */ NONE,
    NONE,
    NONE,
    NONE,
    /* 781 */ F(VALU, 2), /* V_ADD_NC_I16 */
    /* 782 */ F(VALU, 2), /* V_SUB_NC_I16 */
    /* 783 */ NONE,
    /* 784 */ F(VALU, 2), /* V_SUB_CO_U32 */
    /* 785 */ NONE,
    NONE,
    NONE,
    /* 788 */ F(VALU, 2), /* V_LSHLREV_B16 */
    /* 789 */ NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    /* 801 */ NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    /* 813 */ NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    /* 825 */ NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    /* 833 */ F(VALU, 3), /* V_MAD_F16 */
    /* 834 */ NONE,
    NONE,
    NONE,
    NONE,
    /* 838 */ F(VALU, 3), /* V_LSHL_ADD_U32 */
    /* 839 */ F(VALU, 3), /* V_ADD_LSHL_U32 */
    /* 840 */ NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    /* 849 */ F(VALU, 3), /* V_MIN3_F16 */
    /* 850 */ NONE,
    NONE,
    /* 852 */ F(VALU, 3), /* V_MAX3_F16 */
    /* 853 */ NONE,
    NONE,
    /* 855 */ F(VALU, 3), /* V_MED3_F16 */
    /* 856 */ NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    /* 862 */ F(VALU, 3), /* V_MAD_I16 */
    /* 863 */ NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    /* 875 */ NONE,
    NONE,
    /* 877 */ F(VALU, 3), /* V_ADD3_U32 */
    /* 878 */ NONE,
    /* 879 */ F(VALU, 3), /* V_LSHL_OR_B32 */
    /* 880 */ NONE,
    /* 881 */ F(VALU, 3), /* V_AND_OR_B32 */
    /* 882 */ F(VALU, 3), /* V_OR3_B32 */
};

static const uint8_t gcn_vop3p_formats[] = {
    /*   0 */ F(VALU, 3), /* V_PK_MAD_I16 */
    /*   1 */ F(VALU, 2), /* V_PK_MUL_LO_U16 */
    /*   2 */ F(VALU, 2), /* V_PK_ADD_I16 */
    /*   3 */ F(VALU, 2), /* V_PK_SUB_I16 */
    /*   4 */ F(VALU, 2), /* V_PK_LSHLREV_B16 */
    /*   5 */ F(VALU, 2), /* V_PK_LSHRREV_B16 */
    /*   6 */ F(VALU, 2), /* V_PK_ASHRREV_I16 */
    /*   7 */ F(VALU, 2), /* V_PK_MAX_I16 */
    /*   8 */ F(VALU, 2), /* V_PK_MIN_I16 */
    /*   9 */ F(VALU, 3), /* V_PK_MAD_U16 */
    /*  10 */ F(VALU, 2), /* V_PK_ADD_U16 */
    /*  11 */ F(VALU, 2), /* V_PK_SUB_U16 */
    /*  12 */ F(VALU, 2), /* V_PK_MAX_U16 */
    /*  13 */ F(VALU, 2), /* V_PK_MIN_U16 */
    /*  14 */ F(VALU, 3), /* V_PK_FMA_F16 */
    /*  15 */ F(VALU, 2), /* V_PK_ADD_F16 */
    /*  16 */ F(VALU, 2), /* V_PK_MUL_F16 */
    /*  17 */ F(VALU, 2), /* V_PK_MIN_F16 */
    /*  18 */ F(VALU, 2), /* V_PK_MAX_F16 */
    /*  19 */ NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    /*  31 */ NONE,
    /*  32 */ F(VALU, 3), /* V_MAD_MIX_F32 */
    /*  33 */ F(VALU, 3), /* V_MAD_MIXLO_F16 */
    /*  34 */ F(VALU, 3), /* V_MAD_MIXHI_F16 */
};

static const uint8_t gcn_mubuf_formats[] = {
    /*   0 */ F(VMEM, 4), /* BUFFER_LOAD_FORMAT_X */
    /*   1 */ F(VMEM, 4), /* BUFFER_LOAD_FORMAT_XY */
    /*   2 */ F(VMEM, 4), /* BUFFER_LOAD_FORMAT_XYZ */
    /*   3 */ F(VMEM, 4), /* BUFFER_LOAD_FORMAT_XYZW */
    /*   4 */ F(VMEM, 4), /* BUFFER_STORE_FORMAT_X */
    /*   5 */ F(VMEM, 4), /* BUFFER_STORE_FORMAT_XY */
    /*   6 */ F(VMEM, 4), /* BUFFER_STORE_FORMAT_XYZ */
    /*   7 */ F(VMEM, 4), /* BUFFER_STORE_FORMAT_XYZW */
    /*   8 */ F(VMEM, 4), /* BUFFER_LOAD_UBYTE */
    /*   9 */ F(VMEM, 4), /* BUFFER_LOAD_SBYTE */
    /*  10 */ F(VMEM, 4), /* BUFFER_LOAD_USHORT */
    /*  11 */ F(VMEM, 4), /* BUFFER_LOAD_SSHORT */
    /*  12 */ F(VMEM, 4), /* BUFFER_LOAD_DWORD */
    /*  13 */ F(VMEM, 4), /* BUFFER_LOAD_DWORDX2 */
    /*  14 */ F(VMEM, 4), /* BUFFER_LOAD_DWORDX4 */
    /*  15 */ F(VMEM, 4), /* BUFFER_LOAD_DWORDX3 */
    /*  16 */ NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    /*  24 */ F(VMEM, 4), /* BUFFER_STORE_BYTE */
    /*  25 */ NONE,
    /*  26 */ F(VMEM, 4), /* BUFFER_STORE_SHORT */
    /*  27 */ NONE,
    /*  28 */ F(VMEM, 4), /* BUFFER_STORE_DWORD */
    /*  29 */ F(VMEM, 4), /* BUFFER_STORE_DWORDX2 */
    /*  30 */ F(VMEM, 4), /* BUFFER_STORE_DWORDX4 */
    /*  31 */ F(VMEM, 4), /* BUFFER_STORE_DWORDX3 */
    /*  32 */ NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    /*  44 */ NONE,
    NONE,
    NONE,
    NONE,
    /*  48 */ F(VMEM, 4), /* BUFFER_ATOMIC_SWAP */
    /*  49 */ F(VMEM, 4), /* BUFFER_ATOMIC_CMPSWAP */
    /*  50 */ F(VMEM, 4), /* BUFFER_ATOMIC_ADD */
    /*  51 */ F(VMEM, 4), /* BUFFER_ATOMIC_SUB */
    /*  52 */ NONE,
    /*  53 */ F(VMEM, 4), /* BUFFER_ATOMIC_SMIN */
    /*  54 */ F(VMEM, 4), /* BUFFER_ATOMIC_UMIN */
    /*  55 */ F(VMEM, 4), /* BUFFER_ATOMIC_SMAX */
    /*  56 */ F(VMEM, 4), /* BUFFER_ATOMIC_UMAX */
    /*  57 */ F(VMEM, 4), /* BUFFER_ATOMIC_AND */
    /*  58 */ F(VMEM, 4), /* BUFFER_ATOMIC_OR */
    /*  59 */ F(VMEM, 4), /* BUFFER_ATOMIC_XOR */
    /*  60 */ F(VMEM, 4), /* BUFFER_ATOMIC_INC */
    /*  61 */ F(VMEM, 4), /* BUFFER_ATOMIC_DEC */
    /*  62 */ F(VMEM, 4), /* BUFFER_ATOMIC_FCMPSWAP */
    /*  63 */ F(VMEM, 4), /* BUFFER_ATOMIC_FMIN */
    /*  64 */ F(VMEM, 4), /* BUFFER_ATOMIC_FMAX */
    /*  65 */ NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    /*  77 */ NONE,
    NONE,
    NONE,
    /*  80 */ F(VMEM, 4), /* BUFFER_ATOMIC_SWAP_X2 */
    /*  81 */ F(VMEM, 4), /* BUFFER_ATOMIC_CMPSWAP_X2 */
    /*  82 */ F(VMEM, 4), /* BUFFER_ATOMIC_ADD_X2 */
    /*  83 */ F(VMEM, 4), /* BUFFER_ATOMIC_SUB_X2 */
    /*  84 */ NONE,
    /*  85 */ F(VMEM, 4), /* BUFFER_ATOMIC_SMIN_X2 */
    /*  86 */ F(VMEM, 4), /* BUFFER_ATOMIC_UMIN_X2 */
    /*  87 */ F(VMEM, 4), /* BUFFER_ATOMIC_SMAX_X2 */
    /*  88 */ F(VMEM, 4), /* BUFFER_ATOMIC_UMAX_X2 */
    /*  89 */ F(VMEM, 4), /* BUFFER_ATOMIC_AND_X2 */
    /*  90 */ F(VMEM, 4), /* BUFFER_ATOMIC_OR_X2 */
    /*  91 */ F(VMEM, 4), /* BUFFER_ATOMIC_XOR_X2 */
    /*  92 */ F(VMEM, 4), /* BUFFER_ATOMIC_INC_X2 */
    /*  93 */ F(VMEM, 4), /* BUFFER_ATOMIC_DEC_X2 */
    /*  94 */ F(VMEM, 4), /* BUFFER_ATOMIC_FCMPSWAP_X2 */
    /*  95 */ F(VMEM, 4), /* BUFFER_ATOMIC_FMIN_X2 */
    /*  96 */ F(VMEM, 4), /* BUFFER_ATOMIC_FMAX_X2 */
    /*  97 */ NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    /* 109 */ NONE,
    NONE,
    NONE,
    /* 112 */ F(VMEM, 0), /* BUFFER_WBINVL1_SC */
    /* 113 */ F(VMEM, 0), /* BUFFER_WBINVL1 */
};

static const uint8_t gcn_mtbuf_formats[] = {
    /*   0 */ F(VMEM, 4), /* TBUFFER_LOAD_FORMAT_X */
    /*   1 */ F(VMEM, 4), /* TBUFFER_LOAD_FORMAT_XY */
    /*   2 */ F(VMEM, 4), /* TBUFFER_LOAD_FORMAT_XYZ */
    /*   3 */ F(VMEM, 4), /* TBUFFER_LOAD_FORMAT_XYZW */
    /*   4 */ F(VMEM, 4), /* TBUFFER_STORE_FORMAT_X */
    /*   5 */ F(VMEM, 4), /* TBUFFER_STORE_FORMAT_XY */
    /*   6 */ F(VMEM, 4), /* TBUFFER_STORE_FORMAT_XYZ */
    /*   7 */ F(VMEM, 4), /* TBUFFER_STORE_FORMAT_XYZW */
};

static const uint8_t gcn_mimg_formats[] = {
    /*   0 */ F(VMEM, 4), /* IMAGE_LOAD */
    /*   1 */ F(VMEM, 4), /* IMAGE_LOAD_MIP */
    /*   2 */ F(VMEM, 4), /* IMAGE_LOAD_PCK */
    /*   3 */ F(VMEM, 4), /* IMAGE_LOAD_PCK_SGN */
    /*   4 */ F(VMEM, 4), /* IMAGE_LOAD_MIP_PCK */
    /*   5 */ F(VMEM, 4), /* IMAGE_LOAD_MIP_PCK_SGN */
    /*   6 */ NONE,       NONE,
    /*   8 */ F(VMEM, 4), /* IMAGE_STORE */
    /*   9 */ F(VMEM, 4), /* IMAGE_STORE_MIP */
    /*  10 */ F(VMEM, 4), /* IMAGE_STORE_PCK */
    /*  11 */ F(VMEM, 4), /* IMAGE_STORE_MIP_PCK */
    /*  12 */ NONE,       NONE,
    /*  14 */ F(VMEM, 4), /* IMAGE_GET_RESINFO */
    /*  15 */ F(VMEM, 4), /* IMAGE_ATOMIC_SWAP */
    /*  16 */ F(VMEM, 4), /* IMAGE_ATOMIC_CMPSWAP */
    /*  17 */ F(VMEM, 4), /* IMAGE_ATOMIC_ADD */
    /*  18 */ F(VMEM, 4), /* IMAGE_ATOMIC_SUB */
    /*  19 */ NONE,
    /*  20 */ F(VMEM, 4), /* IMAGE_ATOMIC_SMIN */
    /*  21 */ F(VMEM, 4), /* IMAGE_ATOMIC_UMIN */
    /*  22 */ F(VMEM, 4), /* IMAGE_ATOMIC_SMAX */
    /*  23 */ F(VMEM, 4), /* IMAGE_ATOMIC_UMAX */
    /*  24 */ F(VMEM, 4), /* IMAGE_ATOMIC_AND */
    /*  25 */ F(VMEM, 4), /* IMAGE_ATOMIC_OR */
    /*  26 */ F(VMEM, 4), /* IMAGE_ATOMIC_XOR */
    /*  27 */ F(VMEM, 4), /* IMAGE_ATOMIC_INC */
    /*  28 */ F(VMEM, 4), /* IMAGE_ATOMIC_DEC */
    /*  29 */ F(VMEM, 4), /* IMAGE_ATOMIC_FCMPSWAP */
    /*  30 */ F(VMEM, 4), /* IMAGE_ATOMIC_FMIN */
    /*  31 */ F(VMEM, 4), /* IMAGE_ATOMIC_FMAX */
    /*  32 */ F(VMEM, 4), /* IMAGE_SAMPLE */
    /*  33 */ F(VMEM, 4), /* IMAGE_SAMPLE_CL */
    /*  34 */ F(VMEM, 4), /* IMAGE_SAMPLE_D */
    /*  35 */ F(VMEM, 4), /* IMAGE_SAMPLE_D_CL */
    /*  36 */ F(VMEM, 4), /* IMAGE_SAMPLE_L */
    /*  37 */ F(VMEM, 4), /* IMAGE_SAMPLE_B */
    /*  38 */ F(VMEM, 4), /* IMAGE_SAMPLE_B_CL */
    /*  39 */ F(VMEM, 4), /* IMAGE_SAMPLE_LZ */
    /*  40 */ F(VMEM, 4), /* IMAGE_SAMPLE_C */
    /*  41 */ F(VMEM, 4), /* IMAGE_SAMPLE_C_CL */
    /*  42 */ F(VMEM, 4), /* IMAGE_SAMPLE_C_D */
    /*  43 */ F(VMEM, 4), /* IMAGE_SAMPLE_C_D_CL */
    /*  44 */ F(VMEM, 4), /* IMAGE_SAMPLE_C_L */
    /*  45 */ F(VMEM, 4), /* IMAGE_SAMPLE_C_B */
    /*  46 */ F(VMEM, 4), /* IMAGE_SAMPLE_C_B_CL */
    /*  47 */ F(VMEM, 4), /* IMAGE_SAMPLE_C_LZ */
    /*  48 */ F(VMEM, 4), /* IMAGE_SAMPLE_O */
    /*  49 */ F(VMEM, 4), /* IMAGE_SAMPLE_CL_O */
    /*  50 */ F(VMEM, 4), /* IMAGE_SAMPLE_D_O */
    /*  51 */ F(VMEM, 4), /* IMAGE_SAMPLE_D_CL_O */
    /*  52 */ F(VMEM, 4), /* IMAGE_SAMPLE_L_O */
    /*  53 */ F(VMEM, 4), /* IMAGE_SAMPLE_B_O */
    /*  54 */ F(VMEM, 4), /* IMAGE_SAMPLE_B_CL_O */
    /*  55 */ F(VMEM, 4), /* IMAGE_SAMPLE_LZ_O */
    /*  56 */ F(VMEM, 4), /* IMAGE_SAMPLE_C_O */
    /*  57 */ F(VMEM, 4), /* IMAGE_SAMPLE_C_CL_O */
    /*  58 */ F(VMEM, 4), /* IMAGE_SAMPLE_C_D_O */
    /*  59 */ F(VMEM, 4), /* IMAGE_SAMPLE_C_D_CL_O */
    /*  60 */ F(VMEM, 4), /* IMAGE_SAMPLE_C_L_O */
    /*  61 */ F(VMEM, 4), /* IMAGE_SAMPLE_C_B_O */
    /*  62 */ F(VMEM, 4), /* IMAGE_SAMPLE_C_B_CL_O */
    /*  63 */ F(VMEM, 4), /* IMAGE_SAMPLE_C_LZ_O */
    /*  64 */ F(VMEM, 4), /* IMAGE_GATHER4 */
    /*  65 */ F(VMEM, 4), /* IMAGE_GATHER4_CL */
    /*  66 */ NONE,       NONE,
    /*  68 */ F(VMEM, 4), /* IMAGE_GATHER4_L */
    /*  69 */ F(VMEM, 4), /* IMAGE_GATHER4_B */
    /*  70 */ F(VMEM, 4), /* IMAGE_GATHER4_B_CL */
    /*  71 */ F(VMEM, 4), /* IMAGE_GATHER4_LZ */
    /*  72 */ F(VMEM, 4), /* IMAGE_GATHER4_C */
    /*  73 */ F(VMEM, 4), /* IMAGE_GATHER4_C_CL */
    /*  74 */ NONE,       NONE,
    /*  76 */ F(VMEM, 4), /* IMAGE_GATHER4_C_L */
    /*  77 */ F(VMEM, 4), /* IMAGE_GATHER4_C_B */
    /*  78 */ F(VMEM, 4), /* IMAGE_GATHER4_C_B_CL */
    /*  79 */ F(VMEM, 4), /* IMAGE_GATHER4_C_LZ */
    /*  80 */ F(VMEM, 4), /* IMAGE_GATHER4_O */
    /*  81 */ F(VMEM, 4), /* IMAGE_GATHER4_CL_O */
    /*  82 */ NONE,       NONE,
    /*  84 */ F(VMEM, 4), /* IMAGE_GATHER4_L_O */
    /*  85 */ F(VMEM, 4), /* IMAGE_GATHER4_B_O */
    /*  86 */ F(VMEM, 4), /* IMAGE_GATHER4_B_CL_O */
    /*  87 */ F(VMEM, 4), /* IMAGE_GATHER4_LZ_O */
    /*  88 */ F(VMEM, 4), /* IMAGE_GATHER4_C_O */
    /*  89 */ F(VMEM, 4), /* IMAGE_GATHER4_C_CL_O */
    /*  90 */ NONE,       NONE,
    /*  92 */ F(VMEM, 4), /* IMAGE_GATHER4_C_L_O */
    /*  93 */ F(VMEM, 4), /* IMAGE_GATHER4_C_B_O */
    /*  94 */ F(VMEM, 4), /* IMAGE_GATHER4_C_B_CL_O */
    /*  95 */ F(VMEM, 4), /* IMAGE_GATHER4_C_LZ_O */
    /*  96 */ F(VMEM, 4), /* IMAGE_GET_LOD */
    /*  97 */ NONE,       NONE, NONE, NONE, NONE, NONE, NONE,
    /* 104 */ F(VMEM, 4), /* IMAGE_SAMPLE_CD */
    /* 105 */ NONE,       /* IMAGE_SAMPLE_CD_CL */
    /* 106 */ NONE,       /* IMAGE_SAMPLE_C_CD */
    /* 107 */ NONE,       /* IMAGE_SAMPLE_C_CD_CL */
    /* 108 */ NONE,       /* IMAGE_SAMPLE_CD_O */
    /* 109 */ NONE,       /* IMAGE_SAMPLE_CD_CL_O */
    /* 110 */ NONE,       /* IMAGE_SAMPLE_C_CD_O */
    /* 111 */ NONE,       /* IMAGE_SAMPLE_C_CD_CL_O */
};

static const uint8_t gcn_ds_formats[] = {
    /*   0 */ F(SHARE, 3), /* DS_ADD_U32 */
    /*   1 */ F(SHARE, 3), /* DS_SUB_U32 */
    /*   2 */ F(SHARE, 3), /* DS_RSUB_U32 */
    /*   3 */ F(SHARE, 3), /* DS_INC_U32 */
    /*   4 */ F(SHARE, 3), /* DS_DEC_U32 */
    /*   5 */ F(SHARE, 3), /* DS_MIN_I32 */
    /*   6 */ F(SHARE, 3), /* DS_MAX_I32 */
    /*   7 */ F(SHARE, 3), /* DS_MIN_U32 */
    /*   8 */ F(SHARE, 3), /* DS_MAX_U32 */
    /*   9 */ F(SHARE, 3), /* DS_AND_B32 */
    /*  10 */ F(SHARE, 3), /* DS_OR_B32 */
    /*  11 */ F(SHARE, 3), /* DS_XOR_B32 */
    /*  12 */ F(SHARE, 3), /* DS_MSKOR_B32 */
    /*  13 */ F(SHARE, 3), /* DS_WRITE_B32 */
    /*  14 */ F(SHARE, 3), /* DS_WRITE2_B32 */
    /*  15 */ F(SHARE, 3), /* DS_WRITE2ST64_B32 */
    /*  16 */ F(SHARE, 3), /* DS_CMPST_B32 */
    /*  17 */ F(SHARE, 3), /* DS_CMPST_F32 */
    /*  18 */ F(SHARE, 3), /* DS_MIN_F32 */
    /*  19 */ F(SHARE, 3), /* DS_MAX_F32 */
    /*  20 */ NONE,        /* DS_NOP */
    /*  21 */ NONE,
    NONE,
    NONE,
    /*  24 */ NONE,        /* DS_GWS_SEMA_RELEASE_ALL */
    /*  25 */ NONE,        /* DS_GWS_INIT */
    /*  26 */ NONE,        /* DS_GWS_SEMA_V */
    /*  27 */ NONE,        /* DS_GWS_SEMA_BR */
    /*  28 */ NONE,        /* DS_GWS_SEMA_P */
    /*  29 */ NONE,        /* DS_GWS_BARRIER */
    /*  30 */ F(SHARE, 3), /* DS_WRITE_B8 */
    /*  31 */ F(SHARE, 3), /* DS_WRITE_B16 */
    /*  32 */ F(SHARE, 3), /* DS_ADD_RTN_U32 */
    /*  33 */ F(SHARE, 3), /* DS_SUB_RTN_U32 */
    /*  34 */ F(SHARE, 3), /* DS_RSUB_RTN_U32 */
    /*  35 */ F(SHARE, 3), /* DS_INC_RTN_U32 */
    /*  36 */ F(SHARE, 3), /* DS_DEC_RTN_U32 */
    /*  37 */ F(SHARE, 3), /* DS_MIN_RTN_I32 */
    /*  38 */ F(SHARE, 3), /* DS_MAX_RTN_I32 */
    /*  39 */ F(SHARE, 3), /* DS_MIN_RTN_U32 */
    /*  40 */ F(SHARE, 3), /* DS_MAX_RTN_U32 */
    /*  41 */ F(SHARE, 3), /* DS_AND_RTN_B32 */
    /*  42 */ F(SHARE, 3), /* DS_OR_RTN_B32 */
    /*  43 */ F(SHARE, 3), /* DS_XOR_RTN_B32 */
    /*  44 */ F(SHARE, 3), /* DS_MSKOR_RTN_B32 */
    /*  45 */ F(SHARE, 3), /* DS_WRXCHG_RTN_B32 */
    /*  46 */ F(SHARE, 3), /* DS_WRXCHG2_RTN_B32 */
    /*  47 */ F(SHARE, 3), /* DS_WRXCHG2ST64_RTN_B32 */
    /*  48 */ F(SHARE, 3), /* DS_CMPST_RTN_B32 */
    /*  49 */ F(SHARE, 3), /* DS_CMPST_RTN_F32 */
    /*  50 */ F(SHARE, 3), /* DS_MIN_RTN_F32 */
    /*  51 */ F(SHARE, 3), /* DS_MAX_RTN_F32 */
    /*  52 */ F(SHARE, 3), /* DS_WRAP_RTN_B32 */
    /*  53 */ F(SHARE, 3), /* DS_SWIZZLE_B32 */
    /*  54 */ F(SHARE, 3), /* DS_READ_B32 */
    /*  55 */ F(SHARE, 3), /* DS_READ2_B32 */
    /*  56 */ F(SHARE, 3), /* DS_READ2ST64_B32 */
    /*  57 */ F(SHARE, 3), /* DS_READ_I8 */
    /*  58 */ F(SHARE, 3), /* DS_READ_U8 */
    /*  59 */ F(SHARE, 3), /* DS_READ_I16 */
    /*  60 */ F(SHARE, 3), /* DS_READ_U16 */
    /*  61 */ F(SHARE, 3), /* DS_CONSUME */
    /*  62 */ F(SHARE, 3), /* DS_APPEND */
    /*  63 */ F(SHARE, 3), /* DS_ORDERED_COUNT */
    /*  64 */ F(SHARE, 3), /* DS_ADD_U64 */
    /*  65 */ F(SHARE, 3), /* DS_SUB_U64 */
    /*  66 */ F(SHARE, 3), /* DS_RSUB_U64 */
    /*  67 */ F(SHARE, 3), /* DS_INC_U64 */
    /*  68 */ F(SHARE, 3), /* DS_DEC_U64 */
    /*  69 */ F(SHARE, 3), /* DS_MIN_I64 */
    /*  70 */ F(SHARE, 3), /* DS_MAX_I64 */
    /*  71 */ F(SHARE, 3), /* DS_MIN_U64 */
    /*  72 */ F(SHARE, 3), /* DS_MAX_U64 */
    /*  73 */ F(SHARE, 3), /* DS_AND_B64 */
    /*  74 */ F(SHARE, 3), /* DS_OR_B64 */
    /*  75 */ F(SHARE, 3), /* DS_XOR_B64 */
    /*  76 */ F(SHARE, 3), /* DS_MSKOR_B64 */
    /*  77 */ F(SHARE, 3), /* DS_WRITE_B64 */
    /*  78 */ F(SHARE, 3), /* DS_WRITE2_B64 */
    /*  79 */ F(SHARE, 3), /* DS_WRITE2ST64_B64 */
    /*  80 */ F(SHARE, 3), /* DS_CMPST_B64 */
    /*  81 */ F(SHARE, 3), /* DS_CMPST_F64 */
    /*  82 */ F(SHARE, 3), /* DS_MIN_F64 */
    /*  83 */ F(SHARE, 3), /* DS_MAX_F64 */
    /*  84 */ NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    /*  96 */ F(SHARE, 3), /* DS_ADD_RTN_U64 */
    /*  97 */ F(SHARE, 3), /* DS_SUB_RTN_U64 */
    /*  98 */ F(SHARE, 3), /* DS_RSUB_RTN_U64 */
    /*  99 */ F(SHARE, 3), /* DS_INC_RTN_U64 */
    /* 100 */ F(SHARE, 3), /* DS_DEC_RTN_U64 */
    /* 101 */ F(SHARE, 3), /* DS_MIN_RTN_I64 */
    /* 102 */ F(SHARE, 3), /* DS_MAX_RTN_I64 */
    /* 103 */ F(SHARE, 3), /* DS_MIN_RTN_U64 */
    /* 104 */ F(SHARE, 3), /* DS_MAX_RTN_U64 */
    /* 105 */ F(SHARE, 3), /* DS_AND_RTN_B64 */
    /* 106 */ F(SHARE, 3), /* DS_OR_RTN_B64 */
    /* 107 */ F(SHARE, 3), /* DS_XOR_RTN_B64 */
    /* 108 */ F(SHARE, 3), /* DS_MSKOR_RTN_B64 */
    /* 109 */ F(SHARE, 3), /* DS_WRXCHG_RTN_B64 */
    /* 110 */ F(SHARE, 3), /* DS_WRXCHG2_RTN_B64 */
    /* 111 */ F(SHARE, 3), /* DS_WRXCHG2ST64_RTN_B64 */
    /* 112 */ F(SHARE, 3), /* DS_CMPST_RTN_B64 */
    /* 113 */ F(SHARE, 3), /* DS_CMPST_RTN_F64 */
    /* 114 */ F(SHARE, 3), /* DS_MIN_RTN_F64 */
    /* 115 */ F(SHARE, 3), /* DS_MAX_RTN_F64 */
    /* 116 */ NONE,
    NONE,
    /* 118 */ F(SHARE, 3), /* DS_READ_B64 */
    /* 119 */ F(SHARE, 3), /* DS_READ2_B64 */
    /* 120 */ F(SHARE, 3), /* DS_READ2ST64_B64 */
    /* 121 */ NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    /* 126 */ F(SHARE, 3), /* DS_CONDXCHG32_RTN_B64 */
    /* 127 */ NONE,
    /* 128 */ F(SHARE, 3), /* DS_ADD_SRC2_U32 */
    /* 129 */ F(SHARE, 3), /* DS_SUB_SRC2_U32 */
    /* 130 */ F(SHARE, 3), /* DS_RSUB_SRC2_U32 */
    /* 131 */ F(SHARE, 3), /* DS_INC_SRC2_U32 */
    /* 132 */ F(SHARE, 3), /* DS_DEC_SRC2_U32 */
    /* 133 */ F(SHARE, 3), /* DS_MIN_SRC2_I32 */
    /* 134 */ F(SHARE, 3), /* DS_MAX_SRC2_I32 */
    /* 135 */ F(SHARE, 3), /* DS_MIN_SRC2_U32 */
    /* 136 */ F(SHARE, 3), /* DS_MAX_SRC2_U32 */
    /* 137 */ F(SHARE, 3), /* DS_AND_SRC2_B32 */
    /* 138 */ F(SHARE, 3), /* DS_OR_SRC2_B32 */
    /* 139 */ F(SHARE, 3), /* DS_XOR_SRC2_B32 */
    /* 140 */ NONE,
    /* 141 */ F(SHARE, 3), /* DS_WRITE_SRC2_B32 */
    /* 142 */ NONE,
    NONE,
    NONE,
    NONE,
    /* 146 */ F(SHARE, 3), /* DS_MIN_SRC2_F32 */
    /* 147 */ F(SHARE, 3), /* DS_MAX_SRC2_F32 */
    /* 148 */ NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    /* 160 */ NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    /* 172 */ NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    /* 184 */ NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    /* 192 */ F(SHARE, 3), /* DS_ADD_SRC2_U64 */
    /* 193 */ F(SHARE, 3), /* DS_SUB_SRC2_U64 */
    /* 194 */ F(SHARE, 3), /* DS_RSUB_SRC2_U64 */
    /* 195 */ F(SHARE, 3), /* DS_INC_SRC2_U64 */
    /* 196 */ F(SHARE, 3), /* DS_DEC_SRC2_U64 */
    /* 197 */ F(SHARE, 3), /* DS_MIN_SRC2_I64 */
    /* 198 */ F(SHARE, 3), /* DS_MAX_SRC2_I64 */
    /* 199 */ F(SHARE, 3), /* DS_MIN_SRC2_U64 */
    /* 200 */ F(SHARE, 3), /* DS_MAX_SRC2_U64 */
    /* 201 */ F(SHARE, 3), /* DS_AND_SRC2_B64 */
    /* 202 */ F(SHARE, 3), /* DS_OR_SRC2_B64 */
    /* 203 */ F(SHARE, 3), /* DS_XOR_SRC2_B64 */
    /* 204 */ NONE,
    /* 205 */ F(SHARE, 3), /* DS_WRITE_SRC2_B64 */
    /* 206 */ NONE,
    NONE,
    NONE,
    NONE,
    /* 210 */ F(SHARE, 3), /* DS_MIN_SRC2_F64 */
    /* 211 */ F(SHARE, 3), /* DS_MAX_SRC2_F64 */
    /* 212 */ NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    /* 222 */ F(SHARE, 3), /* DS_WRITE_B96 */
    /* 223 */ F(SHARE, 3), /* DS_WRITE_B128 */
    /* 224 */ NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    /* 236 */ NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    /* 248 */ NONE,
    NONE,
    NONE,
    NONE,
    NONE,
    /* 253 */ NONE,        /* DS_CONDXCHG32_RTN_B128 */
    /* 254 */ F(SHARE, 3), /* DS_READ_B96 */
    /* 255 */ F(SHARE, 3), /* DS_READ_B128 */
};

static const uint8_t gcn_exp_formats[] = {
    /*   0 */ F(EXPORT, 4),
};
#define ENCODING(formats, map)                                                                     \
    {formats, (uint16_t)(map), (uint16_t)(sizeof(formats) / sizeof((formats)[0]))}

/* In GCN_ENC_* order */
const gcn_encoding_formats_t gcn_encoding_formats[GCN_ENC_COUNT] = {
    ENCODING(gcn_sop1_formats, GCN_OP_MAP_SOP1),   ENCODING(gcn_sopc_formats, GCN_OP_MAP_SOPC),
    ENCODING(gcn_sopp_formats, GCN_OP_MAP_SOPP),   ENCODING(gcn_sopk_formats, GCN_OP_MAP_SOPK),
    ENCODING(gcn_sop2_formats, GCN_OP_MAP_SOP2),   ENCODING(gcn_vop1_formats, GCN_OP_MAP_VOP1),
    ENCODING(gcn_vopc_formats, GCN_OP_MAP_VOPC),   ENCODING(gcn_vop2_formats, GCN_OP_MAP_VOP2),
    ENCODING(gcn_smrd_formats, GCN_OP_MAP_SMRD),   ENCODING(gcn_vintrp_formats, GCN_OP_MAP_VINTRP),
    ENCODING(gcn_vop3_formats, GCN_OP_MAP_VOP3),   ENCODING(gcn_vop3p_formats, GCN_OP_MAP_VOP3P),
    ENCODING(gcn_mubuf_formats, GCN_OP_MAP_MUBUF), ENCODING(gcn_mtbuf_formats, GCN_OP_MAP_MTBUF),
    ENCODING(gcn_mimg_formats, GCN_OP_MAP_MIMG),   ENCODING(gcn_ds_formats, GCN_OP_MAP_DS),
    ENCODING(gcn_exp_formats, GCN_OP_MAP_EXP),
};
