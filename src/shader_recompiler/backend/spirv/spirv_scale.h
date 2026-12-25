/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Shaders of a game whose targets are made smaller than it takes them to be (the core's
 * Resolution, and the frontend's temporal upscaler: docs/temporal_upscaler.md).
 *
 * Whatever a shader samples by parts of the size comes out right by itself. What it counts in
 * pixels does not: where the pixel it draws is, a texel it reads or writes by its number, how
 * large an image is. A shader made to know of it (gcn_stage_props_t's knows_scale) has all of
 * these in the game's pixels, and turns them into the host's and back here:
 *
 *   - the game's pixel p is in the host's pixel floor((p + 1/2) * scale);
 *   - the host's pixel h is drawn as the game's floor((h + 1/2) / scale), which is one of
 *     those in it. So a pass that reads the texel it stands on reads the one it stands on.
 *   - of the game's pixels that are in one of the host's, only that one is written. A compute
 *     shader runs for them all: which was the last would be left to chance, and flicker.
 *
 * The scale, and which images have it, is known where they are bound: push constants. */

#ifndef SHADPS4_SHADER_RECOMPILER_BACKEND_SPIRV_SCALE_H
#define SHADPS4_SHADER_RECOMPILER_BACKEND_SPIRV_SCALE_H

#include <stdint.h>

#include <retro_common_api.h>
#include <retro_inline.h>

RETRO_BEGIN_DECLS

/* Behind Shader::PushData and spv_positions_push_t: the last of the 128 bytes there are */
#define SPIRV_SCALE_PUSH_OFFSET 96u
#define SPIRV_SCALE_PUSH_MEMBERS 8u
#define SPIRV_SCALE_IMAGE_WORDS 5u

typedef struct spirv_scale_push {
    float image_scale;   /* the scaled images' size for the game's, not above 1 */
    float image_unscale; /* 1 / image_scale */
    float pixel_unscale; /* the game's pixels for one of the target's */
    uint32_t scaled_images[SPIRV_SCALE_IMAGE_WORDS]; /* a bit for each binding */
} spirv_scale_push_t;

/* The image at @binding is one of the scaled. Those behind the last bit are taken for the
 * game's size: no shader has been seen with so many bindings. */
static INLINE void spirv_scale_note_image(spirv_scale_push_t* push, uint32_t binding) {
    if (binding < SPIRV_SCALE_IMAGE_WORDS * 32u) {
        push->scaled_images[binding >> 5] |= (uint32_t)1 << (binding & 31u);
    }
}

RETRO_END_DECLS

#endif /* SHADPS4_SHADER_RECOMPILER_BACKEND_SPIRV_SCALE_H */
