/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <string.h>

#include "renderer_choice.h"

int renderer_choice(retro_environment_t environment, const char* option) {
    unsigned driver = RETRO_HW_CONTEXT_NONE;
    if (strcmp(option, "d3d12") == 0) {
        return RENDERER_CHOICE_D3D12;
    }
    if (strcmp(option, "vulkan") == 0) {
        return RENDERER_CHOICE_VULKAN;
    }
    /* The answer is not looked at: with driver switching off RetroArch says what its driver is
     * and returns false. What it says is what counts. */
    (void)environment(RETRO_ENVIRONMENT_GET_PREFERRED_HW_RENDER, &driver);
    return driver == RETRO_HW_CONTEXT_D3D12 ? RENDERER_CHOICE_D3D12 : RENDERER_CHOICE_VULKAN;
}
