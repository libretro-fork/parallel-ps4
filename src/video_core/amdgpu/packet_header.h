/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The first word of a packet of the GPU's command stream, which says what kind it is and how
 * many words follow, and what the first word of a NOP packet's body says the rest is */

#ifndef SHADPS4_VIDEO_CORE_AMDGPU_PACKET_HEADER_H
#define SHADPS4_VIDEO_CORE_AMDGPU_PACKET_HEADER_H

/* The kind, in the top two bits: 0 writes registers from a base on, 2 is a word of padding,
 * 3 has an opcode (pm4_opcodes.h) */
#define AMDGPU_PACKET_TYPE(header) ((header) >> 30)

/* The 14 bits both kinds count their body with: one less than its words */
#define AMDGPU_PACKET_COUNT(header) (((header) >> 16) & 0x3FFFu)

/* Type 0: the first register's number, and how many words follow the header */
#define AMDGPU_PACKET0_BASE(header) ((header) & 0xFFFFu)
#define AMDGPU_PACKET0_BODY_WORDS(header) (AMDGPU_PACKET_COUNT(header) + 1u)

/* Type 3: the opcode, and how many words follow the header (a count of all ones is none) */
#define AMDGPU_PACKET3_OPCODE(header) (((header) >> 8) & 0xFFu)
#define AMDGPU_PACKET3_BODY_WORDS(header) ((AMDGPU_PACKET_COUNT(header) + 1u) & 0x3FFFu)

/* What the console's library puts in a NOP packet's first word for what follows it */
#define AMDGPU_NOP_DEBUG_MARKER_PUSH 0x68750001u       /* a label: a scope begins */
#define AMDGPU_NOP_DEBUG_MARKER_POP 0x68750002u        /* and ends */
#define AMDGPU_NOP_DEBUG_COLOR_MARKER_PUSH 0x6875000Eu /* a label and its colour */
#define AMDGPU_NOP_PATCHED_FLIP 0x68750776u            /* the frame is flipped here */

#endif
