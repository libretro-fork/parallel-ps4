/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Which renderer a game starts with (the Renderer core option), as parallel-ps3 chooses its own:
 * Auto goes by the frontend's video driver, so that a finished frame is handed over on the GPU.
 * Numbered as SharedOptions::renderer is. */

#ifndef SHADPS4_LIBRETRO_RENDERER_CHOICE_H
#define SHADPS4_LIBRETRO_RENDERER_CHOICE_H

#include <libretro.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RENDERER_CHOICE_VULKAN 0
#define RENDERER_CHOICE_D3D12 1

/* The renderer @option ("auto", "vulkan" or "d3d12") asks for in the frontend of
 * @environment. A frontend that does not say what it draws with gets Vulkan. */
int renderer_choice(retro_environment_t environment, const char* option);

#ifdef __cplusplus
}
#endif

#endif
