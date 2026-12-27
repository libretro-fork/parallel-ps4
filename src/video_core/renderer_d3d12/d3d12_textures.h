/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The Direct3D 12 renderer's textures: images made of what is in the game's memory.
 *
 * A texture is known by its descriptor's words, as the shader is given them. The first time
 * they are met the core's C++ says what image they describe (d3d12_textures_host_t), and the
 * same image under other words (another view, another order of its components) is the same
 * texture. Its texels are untiled from where the game has them straight into the upload
 * buffer, and copied from there on the GPU, before the draw that wants them.
 *
 * The game changes its textures. The pages a texture is in are watched from just before it is
 * read: a write to one is told (d3d12_textures_written, from the thread that wrote, which goes
 * on at once), and the texture is read again when it is next drawn with, and only then. A
 * page at either end that a texture shares with something else is written for that other
 * thing's sake too, so for such a write the bytes there are compared with what they were.
 *
 * But for d3d12_textures_written and d3d12_textures_gone, all of this is the drawing thread's,
 * and nothing of it waits: not for the GPU, nor for the thread that wrote. What is allocated
 * is a texture's image, when it is first met. */

#ifndef SHADPS4_VIDEO_CORE_RENDERER_D3D12_TEXTURES_H
#define SHADPS4_VIDEO_CORE_RENDERER_D3D12_TEXTURES_H

#include <retro_atomic.h>

#include "common/mpsc_ring.h"
#include "video_core/renderer_d3d12/d3d12_image.h"

RETRO_BEGIN_DECLS

#define D3D12_TEXTURES_MAX 4096u
#define D3D12_TEXTURES_WORDS 4096u /* descriptors remembered: a power of two */
#define D3D12_TEXTURES_LEVELS 16u
#define D3D12_TEXTURES_RETIRED 512u

typedef struct d3d12_texture_level {
    uint32_t pitch; /* texels, or blocks, with the padding */
    uint32_t height;
    uint32_t offset; /* bytes from the texture's start */
    uint32_t layer_bytes; /* from a layer of it to the next; 0: not known (d3d12_layers.h) */
} d3d12_texture_level_t;

/* The image a descriptor describes, and how the game has it. All nought but what is set: it
 * is compared whole. */
typedef struct d3d12_texture_desc {
    uint64_t address;
    uint32_t bytes;      /* all of it */
    uint32_t texel_bits; /* or a block's */
    d3d12_image_desc_t image;
    uint8_t is_tiled;
    uint8_t is_macro_tiled;
    uint8_t is_block;
    uint8_t bank_swizzle;
    uint8_t is_turned;           /* the image has each texel turned (liverpool_d3d12_format_t) */
    uint32_t micro_tiled_levels; /* a bit for each level too small for macro tiles */
    uint32_t tiling[12];         /* detile_init's */
    d3d12_texture_level_t levels[D3D12_TEXTURES_LEVELS];
    /* What @address is the start of is this layer of the console's, whose tiles lie in an order of
     * its own. It has one level then. */
    uint32_t first_layer;
} d3d12_texture_desc_t;

typedef struct d3d12_textures_host {
    /* The image of the descriptor @words, into @desc (all nought). 0 for one this renderer
     * does not read. It says nothing of whether the memory is there. */
    int (*describe)(const uint64_t words[4], d3d12_texture_desc_t* desc);
    /* Where the game's memory at @address can be read, @size bytes or, in *@there, what there
     * is of them from the start. NULL for none. */
    const void* (*lend)(uint64_t address, uint64_t size, uint64_t* there);
    /* Writes to the pages of @address, @size are told of from now on (@on), or no more */
    void (*watch)(uint64_t address, uint64_t size, int on);
    /* Whether they can be: all of it is memory whose writes are told of. NULL: not known, and
     * nothing is kept that would have to be sure (d3d12_still.h) */
    int (*is_watchable)(uint64_t address, uint64_t size);
    /* The same as describe of the draw's colour target @slot (from 1), from its first layer, and of
     * the picture the game shows from @address, which @group (a BufferAttributeGroup) says. NULL:
     * what memory has under what is drawn is not known (d3d12_draws.h) */
    int (*describe_target)(uint32_t slot, d3d12_texture_desc_t* desc);
    int (*describe_shown)(const void* group, uint64_t address, d3d12_texture_desc_t* desc);
} d3d12_textures_host_t;

typedef struct d3d12_texture {
    d3d12_texture_desc_t desc;
    d3d12_image_t image;
    uint32_t serial; /* another each time the place is used for another texture */
    uint32_t used_frame;
    uint32_t next_part;      /* of its levels' layers, what is still to be read from */
    uint8_t is_dirty;        /* written since it was read */
    uint8_t is_doubtful;     /* something was written in a page it shares */
    uint8_t is_refused;      /* the device makes no such image, or the upload buffer is too small */
    uint8_t is_written;      /* by shaders: made so that they can, and theirs since */
    uint8_t is_untiling;     /* by the GPU, and not through with it: next_part says how far */
    uint32_t written_number; /* the draw or dispatch that last did */
    uint64_t edge_hash;      /* of its bytes in the pages it shares */
    uint32_t used_batch;     /* the last its image was used in, or written by the list itself */
    uint32_t looked_at; /* by fill's owner: when it last saw what shaders wrote of its memory */
    uint32_t fills;     /* times it was read, or filled: all of it is another each time */
    /* The draw or dispatch that last wrote each level, by those who write them; since it was read
     */
    uint32_t level_numbers[D3D12_TEXTURES_LEVELS];
    uint32_t renamed_at;    /* the user's: the last draw that looked for its texels under another */
    uint32_t renamed_fills; /* format, and how often it had been read then */
    uint32_t targets_version; /* the user's, of when it last knew this: */
    uint16_t layers_place;    /* where d3d12_layers.h last had it */
    uint8_t is_drawn;         /* a target is a part of it */
} d3d12_texture_t;

typedef struct d3d12_texture_words {
    uint64_t words[4];
    uint32_t serial;
    uint32_t number; /* the texture's place + 1; 0: free; ~0: one that is not read */
} d3d12_texture_words_t;

typedef struct d3d12_texture_retired {
    ID3D12Resource* resource;
    uint64_t mark; /* 0: the batch being recorded */
} d3d12_texture_retired_t;

#define D3D12_TEXTURES_ASKED 64u /* a power of two */

typedef struct d3d12_textures_asked {
    uint64_t address;
    uint32_t version;
    uint32_t last;
} d3d12_textures_asked_t;

typedef struct d3d12_textures {
    const d3d12_textures_host_t* host;
    d3d12_texture_t* textures;
    /* Where each lies, apart from the rest: what is looked through for every write told of.
     * An end of 0 is a free place. */
    uint64_t* begins;
    uint64_t* ends;
    uint32_t count; /* places used so far, free ones among them */
    d3d12_texture_words_t* words;
    d3d12_texture_retired_t* retired;
    uint32_t retired_count;
    uint32_t next_serial;
    mpsc_ring_t writes; /* d3d12_texture_write_t, from any thread */
    retro_atomic_int_t writes_lost;
    uint64_t bytes;         /* of the images made */
    uint64_t budget;        /* what they are kept under */
    uint32_t uploads;       /* textures read since the start */
    int unaligned_blocks;   /* the device takes compressed images of any size */
    uint32_t written_count; /* textures shaders have written, since the start */
    uint32_t written_last;  /* the last draw or dispatch that wrote one */
    /* What d3d12_textures_last_written said, while the textures shaders wrote are the same */
    uint32_t written_version;
    d3d12_textures_asked_t asked[D3D12_TEXTURES_ASKED];
    /* Told of what d3d12_textures_update is told of, and of pages watched no more: for others
     * that watch the same memory. May be NULL. */
    void (*tell)(void* ctx, uint64_t address, uint64_t size, int is_gone);
    void* tell_ctx;
    /* Asked before a texture is read from the game's memory, or found to be as it was read: where
     * shaders wrote the memory, fills it from there (d3d12_textures_filled) and returns 1. 0:
     * they did not. -1: it could not now, with *@needs_submit. May be NULL. */
    int (*fill)(void* ctx, d3d12_texture_t* texture, int* needs_submit);
    void* fill_ctx;
    /* The list the GPU goes through before the one draws are recorded in: a texture none of them
     * has used yet is read there, so that no pass is broken into for it. NULL, or giving NULL:
     * there is none. */
    ID3D12GraphicsCommandList* (*before)(void* ctx);
    /* Asked for each level of a layer of a tiled texture that is read by that list, with where
     * the texture is in the game's memory, all of it there: has the GPU put it in rows, and
     * returns 1. 0: the CPU is to; -1: with *@needs_submit. May be NULL. */
    int (*untile)(void* ctx, d3d12_texture_t* texture, ID3D12GraphicsCommandList* list,
                  const uint8_t* memory, uint32_t mip, uint32_t layer, int* needs_submit);
    void* before_ctx;
    uint32_t batch;   /* of the draws' */
    uint32_t untiled; /* levels the GPU has, since the start */
} d3d12_textures_t;

/* For fill: the texture's image, made if there is none (0 if the device makes none); and that it
 * has now been filled, so that it is as the game's memory is until that is written. */
int d3d12_textures_image(d3d12_textures_t* textures, d3d12_device_t* device,
                         d3d12_texture_t* texture);
void d3d12_textures_filled(d3d12_textures_t* textures, d3d12_texture_t* texture);

/* A texture that is not among the ones kept here, but as one of them otherwise: @texture->image is
 * made, and is what is filled. What was written is what its owner was told (tell). As
 * d3d12_textures_get has it: 1 for filled, 0 for not, or with *@needs_submit. */
int d3d12_textures_refill(d3d12_textures_t* textures, d3d12_device_t* device,
                          ID3D12GraphicsCommandList* list, d3d12_stream_buffer_t* stream,
                          d3d12_texture_t* texture, int* needs_submit);
/* Something was written in a page it shares: whether in the texture (is_dirty) */
void d3d12_textures_look(d3d12_textures_t* textures, d3d12_texture_t* texture);
/* The whole pages from @begin to @end were written in and are watched no more: whoever has
 * something there takes it as written */
void d3d12_textures_unwatch(d3d12_textures_t* textures, uint64_t begin, uint64_t end);

/* @budget: bytes of images kept while they are not used. Returns 0 if out of memory. */
int d3d12_textures_create(d3d12_textures_t* textures, d3d12_device_t* device,
                          const d3d12_textures_host_t* host, uint64_t budget);
/* The GPU is done with everything */
void d3d12_textures_destroy(d3d12_textures_t* textures);

/* From any thread: the game writes @size bytes at @address, whose pages are watched no more.
 * To be told after that is so, and before it writes. */
void d3d12_textures_written(d3d12_textures_t* textures, uint64_t address, uint64_t size);
/* From any thread: the memory there is the game's no longer, or not yet */
void d3d12_textures_gone(d3d12_textures_t* textures, uint64_t address, uint64_t size);

/* What was told of so far is acted on: before each draw. Costs a look when there is nothing. */
void d3d12_textures_update(d3d12_textures_t* textures);

/* The image of the descriptor @words, holding what the game's memory does: what has to be
 * copied for that is recorded on @list. NULL when there is none, or with *@needs_submit set
 * when the batch has to be given to the GPU first; then it goes on from there when asked
 * again. @written_number: the draw or dispatch that will write it, for an image shaders can
 * write; 0 for one that is only read. What they wrote is what is read, by any descriptor of the
 * same picture, until the game writes the memory. */
d3d12_image_t* d3d12_textures_get(d3d12_textures_t* textures, d3d12_device_t* device,
                                  ID3D12GraphicsCommandList* list, d3d12_stream_buffer_t* stream,
                                  const uint64_t words[4], uint32_t frame, uint32_t written_number,
                                  int* needs_submit);

/* The same of a texture that was found (d3d12_textures_find) for this draw */
d3d12_image_t* d3d12_textures_get_found(d3d12_textures_t* textures, d3d12_device_t* device,
                                        ID3D12GraphicsCommandList* list,
                                        d3d12_stream_buffer_t* stream, d3d12_texture_t* texture,
                                        uint32_t written_number, int* needs_submit);

/* The texture alone, with no image made or read. NULL for one that is not read. */
d3d12_texture_t* d3d12_textures_find(d3d12_textures_t* textures, const uint64_t words[4],
                                     uint32_t frame);
/* The texture whose image d3d12_textures_get gave */
d3d12_texture_t* d3d12_textures_of(d3d12_image_t* image);

/* The last draw or dispatch that wrote a texture at @address; 0 for none */
uint32_t d3d12_textures_last_written(d3d12_textures_t* textures, uint64_t address);

/* The batch being recorded was given to the GPU, which is done with it at @mark */
void d3d12_textures_commit(d3d12_textures_t* textures, uint64_t mark);

/* The game's frame is done: the ones not used for long, or while there are too many the ones
 * not used for longest, are let go. */
void d3d12_textures_frame(d3d12_textures_t* textures, d3d12_device_t* device, uint32_t frame);

RETRO_END_DECLS

#endif
