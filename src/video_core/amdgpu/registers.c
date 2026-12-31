/* SPDX-FileCopyrightText: Copyright 2025-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "video_core/amdgpu/registers.h"

#include <string.h>

/* The context registers from their 0x80th on. The values are taken from fpPS4:
 * https://github.com/red-prig/fpPS4/blob/436b43064be4c78229500f3d3c054fc76639247d/chip/pm4_pfp.pas#L410
 */
static const uint32_t registers_defaults[] = {
    0x00000000u, 0x80000000u, 0x40004000u, 0xdeadbeefu, 0x00000000u, 0x40004000u, 0x00000000u,
    0x40004000u, 0x00000000u, 0x40004000u, 0x00000000u, 0x40004000u, 0xaa99aaaau, 0x00000000u,
    0xdeadbeefu, 0xdeadbeefu, 0x80000000u, 0x40004000u, 0x00000000u, 0x00000000u, 0x80000000u,
    0x40004000u, 0x80000000u, 0x40004000u, 0x80000000u, 0x40004000u, 0x80000000u, 0x40004000u,
    0x80000000u, 0x40004000u, 0x80000000u, 0x40004000u, 0x80000000u, 0x40004000u, 0x80000000u,
    0x40004000u, 0x80000000u, 0x40004000u, 0x80000000u, 0x40004000u, 0x80000000u, 0x40004000u,
    0x80000000u, 0x40004000u, 0x80000000u, 0x40004000u, 0x80000000u, 0x40004000u, 0x80000000u,
    0x40004000u, 0x80000000u, 0x40004000u, 0x00000000u, 0x3f800000u, 0x00000000u, 0x3f800000u,
    0x00000000u, 0x3f800000u, 0x00000000u, 0x3f800000u, 0x00000000u, 0x3f800000u, 0x00000000u,
    0x3f800000u, 0x00000000u, 0x3f800000u, 0x00000000u, 0x3f800000u, 0x00000000u, 0x3f800000u,
    0x00000000u, 0x3f800000u, 0x00000000u, 0x3f800000u, 0x00000000u, 0x3f800000u, 0x00000000u,
    0x3f800000u, 0x00000000u, 0x3f800000u, 0x00000000u, 0x3f800000u, 0x00000000u, 0x3f800000u,
    0x2a00161au,
};

void amdgpu_registers_set_defaults(uint32_t* regs) {
    memset(regs, 0, AMDGPU_REGS_COUNT * sizeof(regs[0]));
    memcpy(&regs[AMDGPU_REGS_CONTEXT + 0x80], registers_defaults, sizeof(registers_defaults));
    /* And single ones among the context registers */
    regs[AMDGPU_REGS_CONTEXT + 0x000d] = 0x40004000u;
    regs[AMDGPU_REGS_CONTEXT + 0x01b6] = 0x00000002u;
    regs[AMDGPU_REGS_CONTEXT + 0x0204] = 0x00090000u;
    regs[AMDGPU_REGS_CONTEXT + 0x0205] = 0x00000004u;
    regs[AMDGPU_REGS_CONTEXT + 0x0295] = 0x00000100u;
    regs[AMDGPU_REGS_CONTEXT + 0x0296] = 0x00000080u;
    regs[AMDGPU_REGS_CONTEXT + 0x0297] = 0x00000002u;
    regs[AMDGPU_REGS_CONTEXT + 0x02aa] = 0x00001000u;
    regs[AMDGPU_REGS_CONTEXT + 0x02f7] = 0x00001000u;
    regs[AMDGPU_REGS_CONTEXT + 0x02f9] = 0x00000005u;
    regs[AMDGPU_REGS_CONTEXT + 0x02fa] = 0x3f800000u;
    regs[AMDGPU_REGS_CONTEXT + 0x02fb] = 0x3f800000u;
    regs[AMDGPU_REGS_CONTEXT + 0x02fc] = 0x3f800000u;
    regs[AMDGPU_REGS_CONTEXT + 0x02fd] = 0x3f800000u;
    regs[AMDGPU_REGS_CONTEXT + 0x0316] = 0x0000000eu;
    regs[AMDGPU_REGS_CONTEXT + 0x0317] = 0x00000010u;
}
