/* SPDX-FileCopyrightText: Copyright 2025-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Where the GPU's registers are in the file of them (amdgpu_regs_t's reg_array): each one's number,
 * which is all that says where it is. */

#ifndef SHADPS4_VIDEO_CORE_AMDGPU_REGISTERS_H
#define SHADPS4_VIDEO_CORE_AMDGPU_REGISTERS_H

#include <stdint.h>

/* (by hand, not RETRO_BEGIN_DECLS: tests take this header with nothing else beside it) */
#ifdef __cplusplus
extern "C" {
#endif

/* The file: how many words it is of, and where its parts start. A packet that sets registers
 * names one by its place in a part. */
#define AMDGPU_REGS_COUNT 0xD000u

/* The register file: its words, which this header has the numbers of */
typedef struct amdgpu_regs {
    uint32_t reg_array[AMDGPU_REGS_COUNT];
} amdgpu_regs_t;

/* How many colour targets and user clip planes the registers are of (viewports.h has how many
 * viewports) */
#define AMDGPU_COLOR_BUFFERS 8u
#define AMDGPU_CLIP_PLANES 6u
#define AMDGPU_REGS_CONFIG 0x2000u
#define AMDGPU_REGS_SHADER 0x2C00u
#define AMDGPU_REGS_CONTEXT 0xA000u
#define AMDGPU_REGS_USER_CONFIG 0xC000u

/* The registers as a console that has just started has them: all of @regs (AMDGPU_REGS_COUNT
 * words) is written */
void amdgpu_registers_set_defaults(uint32_t* regs);

/* A stage's program: its address in two words, its settings (SPI_SHADER_PGM_RSRC1 and 2), and
 * what the game puts in its first registers */
enum amdgpu_program_words {
    AMDGPU_PROGRAM_RESOURCES_1 = 2,
    AMDGPU_PROGRAM_RESOURCES_2 = 3,
    AMDGPU_PROGRAM_USER_DATA = 4
};

/* The same of a compute program, from its first word on */
enum amdgpu_compute_words {
    AMDGPU_COMPUTE_GROUPS_X = 1,
    AMDGPU_COMPUTE_THREADS_X = 7, /* in its low half: how many, in all but the last group */
    AMDGPU_COMPUTE_ADDRESS = 12,  /* forty bits, in units of 256 bytes */
    AMDGPU_COMPUTE_RESOURCES_1 = 18,
    AMDGPU_COMPUTE_RESOURCES_2 = 19,
    AMDGPU_COMPUTE_USER_DATA = 64
};

/* A compute program's registers: each queue has its own, apart from the register file. Word 0 is
 * the dispatch initiator, then how many groups there are each way. */
#define AMDGPU_COMPUTE_WORDS 80u
typedef struct amdgpu_compute_regs {
    uint32_t words[AMDGPU_COMPUTE_WORDS];
} amdgpu_compute_regs_t;

/* How many groups a dispatch is of, along axis @i */
#define AMDGPU_COMPUTE_GROUPS(compute, i) ((compute)->words[AMDGPU_COMPUTE_GROUPS_X + (i)])
/* How many threads a group has along it, in all but the last group */
#define AMDGPU_COMPUTE_THREADS(compute, i)                                                         \
    ((compute)->words[AMDGPU_COMPUTE_THREADS_X + (i)] & 0xFFFFu)
/* The bytes of memory the threads of a group share: nine bits, in units of 128 words */
#define AMDGPU_COMPUTE_SHARED_BYTES(compute)                                                       \
    (((compute)->words[AMDGPU_COMPUTE_RESOURCES_2] >> 15 & 0x1FFu) * 128u * 4u)

enum amdgpu_register {
    AMDGPU_REG_PS_PROGRAM = 0x2C08,
    AMDGPU_REG_VS_PROGRAM = 0x2C48,
    AMDGPU_REG_GS_PROGRAM = 0x2C88,
    AMDGPU_REG_ES_PROGRAM = 0x2CC8,
    AMDGPU_REG_HS_PROGRAM = 0x2D08,
    AMDGPU_REG_LS_PROGRAM = 0x2D48,
    AMDGPU_REG_DEPTH_RENDER_CONTROL = 0xA000,
    AMDGPU_REG_DEPTH_VIEW = 0xA002,
    AMDGPU_REG_DEPTH_RENDER_OVERRIDE = 0xA003,
    AMDGPU_REG_DEPTH_HTILE = 0xA005,
    AMDGPU_REG_DEPTH_BOUNDS = 0xA008, /* the least, then the most */
    AMDGPU_REG_STENCIL_CLEAR = 0xA00A,
    AMDGPU_REG_DEPTH_CLEAR = 0xA00B,
    AMDGPU_REG_SCREEN_SCISSOR = 0xA00C,
    AMDGPU_REG_DEPTH_BUFFER = 0xA010,
    AMDGPU_REG_BORDER_COLORS = 0xA020, /* the lower word first */
    AMDGPU_REG_WINDOW_OFFSET = 0xA080,
    AMDGPU_REG_WINDOW_SCISSOR = 0xA081,
    AMDGPU_REG_COLOR_TARGET_MASK = 0xA08E,
    AMDGPU_REG_COLOR_SHADER_MASK = 0xA08F,
    AMDGPU_REG_GENERIC_SCISSOR = 0xA090,
    AMDGPU_REG_VIEWPORT_SCISSORS = 0xA094,
    AMDGPU_REG_INDEX_OFFSET = 0xA102,
    AMDGPU_REG_PRIMITIVE_RESTART_INDEX = 0xA103,
    AMDGPU_REG_BLEND_CONSTANTS = 0xA105,
    AMDGPU_REG_STENCIL_CONTROL = 0xA10B,
    AMDGPU_REG_STENCIL_REF_FRONT = 0xA10C,
    AMDGPU_REG_STENCIL_REF_BACK = 0xA10D,
    AMDGPU_REG_VIEWPORTS = 0xA10F,   /* six floats each: the second pair of them is y's */
    AMDGPU_REG_CLIP_PLANES = 0xA16F, /* six of four floats */
    AMDGPU_REG_PS_INPUTS = 0xA191,
    AMDGPU_REG_PS_INPUT_ENA = 0xA1B3,
    AMDGPU_REG_PS_INPUT_ADDR = 0xA1B4,
    AMDGPU_REG_NUM_INTERP = 0xA1B6,
    AMDGPU_REG_BARYCENTRIC_CONTROL = 0xA1B8,
    AMDGPU_REG_Z_EXPORT_FORMAT = 0xA1C4,
    AMDGPU_REG_COLOR_EXPORT_FORMAT = 0xA1C5,
    AMDGPU_REG_BLEND_CONTROL = 0xA1E0,
    AMDGPU_REG_INDEX_BASE = 0xA1F9, /* the upper word first */
    AMDGPU_REG_DRAW_INITIATOR = 0xA1FC,
    AMDGPU_REG_DEPTH_CONTROL = 0xA200,
    AMDGPU_REG_COLOR_CONTROL = 0xA202,
    AMDGPU_REG_DEPTH_SHADER_CONTROL = 0xA203,
    AMDGPU_REG_CLIPPER_CONTROL = 0xA204,
    AMDGPU_REG_POLYGON_CONTROL = 0xA205,
    AMDGPU_REG_DB_EQAA = 0xA201,
    AMDGPU_REG_VIEWPORT_CONTROL = 0xA206,
    AMDGPU_REG_VS_OUTPUT_CONTROL = 0xA207,
    AMDGPU_REG_LINE_CONTROL = 0xA282, /* a line's width in eighths of a pixel */
    AMDGPU_REG_GS_MODE = 0xA290,
    AMDGPU_REG_MODE_CONTROL = 0xA292,
    AMDGPU_REG_GS_OUT_PRIMITIVE = 0xA29B,
    AMDGPU_REG_INDEX_MOST = 0xA29E, /* how many indices there are */
    AMDGPU_REG_INDEX_TYPE = 0xA29F,
    AMDGPU_REG_PRIMITIVE_RESTART = 0xA2A5,
    AMDGPU_REG_INSTANCE_STEP_RATE_0 = 0xA2A8,
    AMDGPU_REG_INSTANCE_STEP_RATE_1 = 0xA2A9,
    AMDGPU_REG_ESGS_RING_ITEMSIZE = 0xA2AB,
    AMDGPU_REG_GS_MAX_VERT_OUT = 0xA2CE,
    AMDGPU_REG_STAGE_ENABLE = 0xA2D5,
    AMDGPU_REG_LS_HS_CONFIG = 0xA2D6,
    AMDGPU_REG_GS_VERT_ITEMSIZE = 0xA2D7,
    AMDGPU_REG_TESS_CONFIG = 0xA2DB,
    AMDGPU_REG_ALPHA_TO_MASK = 0xA2DC,
    AMDGPU_REG_POLYGON_OFFSET_FORMAT = 0xA2DE,
    AMDGPU_REG_POLYGON_OFFSETS = 0xA2DF, /* five floats */
    AMDGPU_REG_GS_INSTANCE_COUNT = 0xA2E4,
    AMDGPU_REG_STREAM_OUT_CONFIG = 0xA2E5,
    AMDGPU_REG_AA_CONFIG = 0xA2F8,
    AMDGPU_REG_AA_SAMPLE_LOCS = 0xA2FE,
    AMDGPU_REG_AA_MASK = 0xA30E,       /* two words */
    AMDGPU_REG_COLOR_BUFFERS = 0xA318, /* targets.h: 15 words each */
    AMDGPU_REG_PRIMITIVE_TYPE = 0xC242,
    AMDGPU_REG_INDEX_COUNT = 0xC24C,
    AMDGPU_REG_STREAM_OUT_CONTROL = 0xC03F, /* bit 0: the offsets are updated */
    AMDGPU_REG_ESGS_RING_SIZE = 0xC240,
    AMDGPU_REG_GSVS_RING_SIZE = 0xC241,
    AMDGPU_REG_INSTANCE_COUNT = 0xC24D
};

/* VGT_SHADER_STAGES_EN: which stages a draw has */
#define AMDGPU_STAGES_VS 0x00u
#define AMDGPU_STAGES_LS_HS 0x45u
#define AMDGPU_STAGES_LS_HS_ES_GS 0xADu
#define AMDGPU_STAGES_ES_GS 0xB0u

#ifdef __cplusplus
}
#endif

#endif
