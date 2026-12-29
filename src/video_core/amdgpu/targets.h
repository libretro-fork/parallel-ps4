/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The registers of a colour target (AmdGpu::ColorBuffer) and of the depth target
 * (AmdGpu::DepthBuffer), as the words they are, and what a fast clear makes of a colour target. For
 * both renderers. */

#ifndef SHADPS4_VIDEO_CORE_AMDGPU_TARGETS_H
#define SHADPS4_VIDEO_CORE_AMDGPU_TARGETS_H

#include <retro_common_api.h>
#include <stdint.h>

RETRO_BEGIN_DECLS

#define AMDGPU_COLOUR_WORDS 15u
#define AMDGPU_COLOUR_BASE(words) ((uint64_t)(words)[0] << 8)
#define AMDGPU_COLOUR_PITCH(words) ((((words)[1] & 0x7FFu) + 1u) * 8u)
#define AMDGPU_COLOUR_TILES(words) (((words)[2] & 0x3FFFFFu) + 1u) /* of 8 by 8, in a slice */
#define AMDGPU_COLOUR_FIRST_SLICE(words) ((words)[3] & 0x7FFu)
#define AMDGPU_COLOUR_LAST_SLICE(words) ((words)[3] >> 13 & 0x7FFu)
#define AMDGPU_COLOUR_FORMAT(words) ((words)[4] >> 2 & 31u)
#define AMDGPU_COLOUR_IS_LINEAR_GENERAL(words) ((words)[4] >> 7 & 1u)
#define AMDGPU_COLOUR_NUMBER(words) ((words)[4] >> 8 & 7u)
#define AMDGPU_COLOUR_ORDER(words) ((words)[4] >> 11 & 3u)
#define AMDGPU_COLOUR_IS_FAST_CLEAR(words) ((words)[4] >> 13 & 1u)
#define AMDGPU_COLOUR_IS_COMPRESSED(words) ((words)[4] >> 14 & 1u)
#define AMDGPU_COLOUR_IS_BLEND_BYPASSED(words) ((words)[4] >> 16 & 1u)
#define AMDGPU_COLOUR_IS_ALT_TILED(words) ((words)[4] >> 31)
#define AMDGPU_COLOUR_TILE_MODE(words) ((words)[5] & 31u)
#define AMDGPU_COLOUR_SAMPLES(words) (1u << ((words)[5] >> 15 & 3u))
#define AMDGPU_COLOUR_CMASK(words) ((uint64_t)(words)[7] << 8)
#define AMDGPU_COLOUR_FMASK(words) ((uint64_t)(words)[9] << 8)
#define AMDGPU_COLOUR_CLEAR(words, i) ((words)[11u + (i)])

#define AMDGPU_DEPTH_WORDS 8u
#define AMDGPU_DEPTH_FORMAT(words) ((words)[0] & 3u)
#define AMDGPU_DEPTH_SAMPLES(words) (1u << ((words)[0] >> 2 & 3u))
#define AMDGPU_DEPTH_TILE_MODE(words) ((words)[0] >> 20 & 7u)
#define AMDGPU_DEPTH_HAS_HTILE(words) ((words)[0] >> 29 & 1u)
#define AMDGPU_DEPTH_STENCIL_FORMAT(words) ((words)[1] & 1u)
#define AMDGPU_DEPTH_ADDRESS(words, is_written) ((uint64_t)(words)[(is_written) ? 4 : 2] << 8)
#define AMDGPU_DEPTH_STENCIL(words, is_written) ((uint64_t)(words)[(is_written) ? 5 : 3] << 8)
#define AMDGPU_DEPTH_PITCH(words) ((((words)[6] & 0x7FFu) + 1u) * 8u)
#define AMDGPU_DEPTH_HEIGHT(words) ((((words)[6] >> 11 & 0x7FFu) + 1u) * 8u)
#define AMDGPU_DEPTH_TILES(words) (((words)[7] & 0x3FFFFFu) + 1u)

/* A target's number format as a T#'s: they differ in the one with the sRGB curve */
uint32_t amdgpu_colour_number(const uint32_t words[AMDGPU_COLOUR_WORDS]);
/* Which of the components a shader gives each of the target's is (LIVERPOOL_SWIZZLE_*, three bits
 * each, red's lowest), as the format there is of it here */
uint32_t amdgpu_colour_selectors(const uint32_t words[AMDGPU_COLOUR_WORDS]);

typedef union amdgpu_clear {
    float numbers[4];
    uint32_t bits[4]; /* of a target of whole numbers, with a sign or without */
} amdgpu_clear_t;

/* What the words a fast clear fills the target with are as a colour, which a device's clear puts
 * through the target's format again. The words are texels as they are in memory: one with the sRGB
 * curve in it is without it here. */
void amdgpu_clear_colour(const uint32_t words[AMDGPU_COLOUR_WORDS], amdgpu_clear_t* colour);

/* What a draw is in place of a draw with its shaders */
enum amdgpu_special_draw {
    AMDGPU_SPECIAL_DRAW_NONE = 0,       /* a draw */
    AMDGPU_SPECIAL_DRAW_FAST_CLEAR_OUT, /* what a fast clear left out is written */
    AMDGPU_SPECIAL_DRAW_FMASK_OUT,      /* the same, of a multisampled target's samples */
    AMDGPU_SPECIAL_DRAW_RESOLVE,        /* the first colour target's samples into the second */
    AMDGPU_SPECIAL_DRAW_NO_PRIMITIVE,   /* nothing */
    /* The depth block writes a sample of what it reads to the first colour target: depth as its
     * red, where the target's mask has red, or else stencil as its green where it has green */
    AMDGPU_SPECIAL_DRAW_DEPTH_TO_COLOUR,
    /* Depth, stencil or both are copied from where they are read to where they are written */
    AMDGPU_SPECIAL_DRAW_DEPTH_COPY
};

typedef struct amdgpu_special_draw_info {
    uint8_t is_depth;   /* depth is copied */
    uint8_t is_stencil; /* stencil is; of a copy to colour, where depth is not */
    uint8_t has_source; /* of a copy to colour: there is a target of what is copied */
    uint8_t sample;     /* of a copy to colour: the one that is */
} amdgpu_special_draw_info_t;

/* Which of those the draw the registers at @regs describe is, and into @info what of it the two
 * copies are. Reads the registers and nothing else. */
int amdgpu_special_draw(const uint32_t* regs, amdgpu_special_draw_info_t* info);

/* What of the depth target the draw the registers at @regs describe writes by its tests: bit 0
 * depth (it tests depth and writes it), bit 1 stencil (it tests stencil, or clears it: stencil can
 * be written while depth is not) */
#define AMDGPU_TARGETS_WRITES_DEPTH 1u
#define AMDGPU_TARGETS_WRITES_STENCIL 2u
uint32_t amdgpu_targets_depth_writes(const uint32_t* regs);

/* What of the depth target the draw clears, in the same bits: depth where it is said to and the
 * draw tests and writes depth, stencil where it is said to */
uint32_t amdgpu_targets_depth_clears(const uint32_t* regs);

/* The addresses of what the draw the registers at @regs describe draws into: its colour targets
 * that are written, each at its number, and after them the depth target, or the stencil target
 * where there is no depth. 0 for one that is not there. Returns how many there are. */
#define AMDGPU_TARGETS_WRITTEN 9u
unsigned amdgpu_targets_written(const uint32_t* regs, uint64_t addresses[AMDGPU_TARGETS_WRITTEN]);

/* Whether the draw the registers at @regs describe has targets and every one of them (the colour
 * targets it writes, the depth or stencil target) is of at most 256 by 256 texels. What a game
 * carries from one frame to the next is kept in such images (exposure, the average luminance). */
int amdgpu_targets_are_small(const uint32_t* regs);

/* Whether the draw is of filled triangles straight from a vertex shader that tests and writes
 * depth, without clearing it, into the depth target at @address, of one sample a pixel */
int amdgpu_targets_write_depth_at(const uint32_t* regs, uint64_t address);

RETRO_END_DECLS

#endif
