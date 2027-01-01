/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Compute shaders that are known by what they are given. On the console a target is memory, and
 * games clear and copy targets as that, with shaders that fill or copy buffers. Here a target is
 * an image of the host's, and has to be cleared or copied as one. */

#ifndef SHADPS4_VIDEO_CORE_AMDGPU_KNOWN_DISPATCH_H
#define SHADPS4_VIDEO_CORE_AMDGPU_KNOWN_DISPATCH_H

#include <retro_common_api.h>
#include <stdint.h>

#include "shader_recompiler/gcn_sharp.h"

RETRO_BEGIN_DECLS

#define AMDGPU_KNOWN_BUFFERS 8u /* a shader with more is none of these */

typedef struct amdgpu_known_buffer {
    uint64_t address;
    uint64_t size; /* bytes */
    uint8_t is_written;
    uint8_t is_formatted;
    uint8_t is_in_order; /* its components are in the texel's order */
    uint8_t data_format;
    uint8_t number_format;
    uint8_t texel_bytes; /* 0: of no format */
    uint16_t stride;     /* the bytes of one of its records; 0: they are bytes */
} amdgpu_known_buffer_t;

typedef struct amdgpu_known_dispatch {
    uint32_t groups[3];
    uint32_t threads[3]; /* of a group */
    uint8_t has_groups;  /* 0: they are in memory, and those above are of something else */
    uint8_t has_xor;     /* it works out where in a tiled surface it writes */
    uint8_t has_images;
    uint8_t has_others;    /* a buffer of the emulator's own beside its user data */
    uint8_t writes_others; /* an image, or one of those */
    uint8_t has_more;      /* buffers than fit here */
    uint8_t is_copy;       /* the shader is the one games copy buffers with (copy_dispatch.h) */
    uint32_t buffer_count; /* the game's */
    amdgpu_known_buffer_t buffers[AMDGPU_KNOWN_BUFFERS];
} amdgpu_known_dispatch_t;

/* A dispatch that nothing is known of yet, of a shader that has no resources */
void amdgpu_known_init(amdgpu_known_dispatch_t* known, const uint32_t groups[3],
                       const uint32_t threads[3], int has_xor);
/* And its resources, in their order. @words: the buffer's V#, not looked at for one of the
 * emulator's own. */
void amdgpu_known_add_buffer(amdgpu_known_dispatch_t* known, const gcn_buffer_resource_t* buffer,
                             const uint32_t words[4]);
void amdgpu_known_add_image(amdgpu_known_dispatch_t* known, int is_written);

/* It fills what the console keeps beside targets (@is_meta says of an address whether that is
 * there). Which buffers those are goes to @metas. *@is_all: it writes nothing else, and does not
 * have to be run. Returns how many. */
uint32_t amdgpu_known_metas(const amdgpu_known_dispatch_t* known,
                            int (*is_meta)(void* ctx, uint64_t address), void* ctx,
                            uint32_t metas[AMDGPU_KNOWN_BUFFERS], int* is_all);

/* Whether tiles filled with @word are cleared ones: the low bits of a depth's say how a tile is
 * kept, as each four bits of a colour's do, and nought is cleared. A game fills them with others
 * to have the target taken as it is in memory. */
int amdgpu_known_is_clear(uint32_t word);

/* It copies all of buffer *@from to *@to, texel by texel */
int amdgpu_known_copy(const amdgpu_known_dispatch_t* known, uint32_t* from, uint32_t* to);

/* It fills the texels of buffer *@to with the four numbers in *@value */
int amdgpu_known_clear(const amdgpu_known_dispatch_t* known, uint32_t* value, uint32_t* to);

/* What those numbers, @colour as they are in memory, make of the texels of @buffer, as the colour a
 * host's image of the same format is cleared to: or, with @is_srgb, one of the same bits that are
 * sRGB. Returns 0 when that is not known. */
int amdgpu_known_colour(const amdgpu_known_buffer_t* buffer, int is_srgb, uint32_t colour[4]);

/* It may fill buffer *@to with one word: buffer *@value has that and how many of them, if it does.
 * What is there decides (stencil_fill.h). */
int amdgpu_known_fill(const amdgpu_known_dispatch_t* known, uint32_t* value, uint32_t* to);
/* All threads there are: a number left at nought is one */
uint64_t amdgpu_known_threads(const amdgpu_known_dispatch_t* known);

RETRO_END_DECLS

#endif
