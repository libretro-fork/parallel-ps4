/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The registers as a console that has just started has them (registers.h): all of the file is
 * written, and to what the C++ this replaced wrote, by its sum. */

#include <stdio.h>
#include <string.h>

#include "video_core/amdgpu/registers.h"

static uint32_t regs[AMDGPU_REGS_COUNT];

/* The file is its words and no more: the thread that records draws copies blocks of it by
 * their number */
typedef char registers_test_file_is_words
    [sizeof(amdgpu_regs_t) == AMDGPU_REGS_COUNT * sizeof(uint32_t) ? 1 : -1];

int main(void) {
    uint32_t sum = 0;
    uint32_t set = 0;
    uint32_t i;
    int failures = 0;
    memset(regs, 0xA5, sizeof(regs));
    amdgpu_registers_set_defaults(regs);
    for (i = 0; i < AMDGPU_REGS_COUNT; i++) {
        sum = sum * 31u + regs[i] + i * (regs[i] != 0);
        set += regs[i] != 0;
    }
    if (sum != 0x4dda52a1u || set != 77u) {
        printf("registers_test: FAILED: the defaults are others: sum 0x%08x, %u set\n",
               (unsigned)sum, (unsigned)set);
        failures++;
    }
    /* Some by name: a line is a pixel wide, a point's size has no limits yet, depth is to 1 */
    if (regs[AMDGPU_REG_LINE_CONTROL] != 0 || regs[AMDGPU_REGS_CONTEXT + 0x8C] != 0xaa99aaaau ||
        regs[AMDGPU_REGS_CONTEXT + 0x317] != 0x10u ||
        regs[AMDGPU_REGS_CONTEXT + 0x0D] != 0x40004000u || regs[AMDGPU_REGS_CONFIG] != 0 ||
        regs[AMDGPU_REGS_USER_CONFIG] != 0) {
        printf("registers_test: FAILED: a default is not what it was\n");
        failures++;
    }
    if (failures) {
        return 1;
    }
    printf("registers_test: ok\n");
    return 0;
}
