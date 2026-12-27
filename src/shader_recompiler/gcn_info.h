/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef SHADPS4_SHADER_RECOMPILER_GCN_INFO_H
#define SHADPS4_SHADER_RECOMPILER_GCN_INFO_H

/* What there is to know of a shader's stage beside its code: what its translation found, which is
 * kept with it, and the user data of the draw at hand. In C++ it is Shader::Info (info.h). */

#include "shader_recompiler/frontend/gcn_fetch.h"
#include "shader_recompiler/gcn_runtime_info.h"
#include "shader_recompiler/gcn_sharp.h"
#include "shader_recompiler/ir/passes/flatten_user_data.h"
#include "shader_recompiler/ir/passes/stages.h"

RETRO_BEGIN_DECLS

#define GCN_USER_DATA_WORDS 16u

/* In place of a register of the user data with a pointer: the words are in the user data. The
 * number after the last scalar register's. */
#define GCN_NO_POINTER 104u

/* A V# read through a pointer in the user data, as the draw saw it */
typedef struct gcn_snapshot_read {
    uint32_t ptr_index;
    uint32_t dword_offset;
    uint32_t words[4];
} gcn_snapshot_read_t;

/* What a translation on the compiler thread reads of the game's memory, taken on the drawing
 * thread at the draw. By the time the compiler thread gets to a shader the game may have reused
 * that memory (a level or a save loading): the SRT walker would follow pointers into whatever is
 * there now, and the shader, its specialization and its pipeline would be made from garbage, or
 * the walk would fault. With a snapshot nothing of the game's is read. All of it is lent (the
 * compile job's) for the translation only. */
typedef struct gcn_snapshot {
    /* The SRT walker's result: gcn_info_t's flat buffer */
    const uint32_t* flat;
    size_t flat_count;
    /* A vertex shader's fetch shader, parsed; NULL if it has none */
    const gcn_fetch_t* fetch;
    /* The V#s read through pointers: the vertex buffers', the tessellation constants' */
    const gcn_snapshot_read_t* reads;
    size_t read_count;
    /* The tessellation constants a hull or domain shader reads; NULL if none */
    const gcn_tess_constants_t* tess;
    /* Only what the drawing thread needs to take the snapshot is wanted: the walker, where the
     * fetch shader and the tessellation constants are. The translation stops after the walker is
     * made, and reads nothing of the game's but the code (owned by the cache). */
    int discover_only;
    /* For a discovery: set when the shader turned out to read nothing of the game's beyond its
     * user data, which the discovery has (no SRT walker, no fetch shader, not a tessellation
     * stage). Its translation then goes on to the end where it stopped, instead of being made
     * again from the start by a translation after the next draw. NULL: a discovery stops. */
    bool* finished;
    /* For a discovery of a hull or domain shader without @tess: set when it has found where its
     * tessellation constants are (tess_consts_ptr_base, tess_consts_dword_offset) and stopped
     * there, as their values decide the rest of the translation. The next draw reads them, where
     * they are valid, and the discovery is made again with them (@tess). */
    bool* tess_wanted;
} gcn_snapshot_t;

typedef struct gcn_info {
    /* --- Kept with the shader, up to the lists: as the bytes they are --- */
    uint64_t pgm_hash;
    uint32_t hw_stage; /* GCN_HARDWARE_* */
    uint32_t sw_stage; /* GCN_STAGE_* */
    uint32_t fetch_shader_sgpr_base;
    uint32_t shared_memory_scratch_size;
    /* Where a hull or domain shader's constants have their V#: the pointer's register or
     * GCN_NO_POINTER, and the word behind it. -1: not found yet, or none */
    int32_t tess_consts_dword_offset;
    uint32_t tess_consts_ptr_base;
    uint32_t gs_num_params; /* a geometry shader's, by its copy shader */
    uint32_t uses_patches;
    uint32_t usage_bits;   /* IR_USES_* (passes/resources.h) */
    uint32_t shared_types; /* IR_VALUE_* */
    uint32_t flat_words;   /* of the flat buffer */
    uint32_t buffer_count;
    uint32_t image_count;
    uint32_t sampler_count;
    uint32_t fmask_count;
    uint8_t mrt_mask;
    uint8_t has_fetch_shader;
    uint8_t has_bitwise_xor;
    uint8_t uses_dma;
    uint8_t has_flatbuf;
    uint8_t translation_failed;
    uint8_t loads[IR_ATTRIBUTE_COUNT]; /* a bit for each component */
    uint8_t stores[IR_ATTRIBUTE_COUNT];
    uint8_t fs_interpolation[GCN_RUNTIME_INPUTS][2]; /* GCN_QUALIFIER_* */

    /* --- And so many of each of these --- */
    gcn_buffer_resource_t buffers[GCN_BUFFERS_MAX];
    gcn_image_resource_t images[GCN_IMAGES_MAX];
    gcn_sampler_resource_t samplers[GCN_SAMPLERS_MAX];
    gcn_fmask_resource_t fmasks[GCN_FMASKS_MAX];

    /* --- The draw's --- */
    const uint32_t* user_data; /* lent */
    uint32_t user_data_count;
    uint64_t pgm_base;
    /* What fills the flat buffer at a draw from the tables the user data points to, or NULL:
     * lent for good */
    const srt_walker_t* walker;
    /* The user data, and behind it what the walker read: gcn_info_refresh's */
    uint32_t* flat;
    uint32_t flat_count;
    uint32_t flat_room;
    /* Set for a translation on the compiler thread: what it reads instead of the game's memory.
     * NULL on the drawing thread, which reads that. */
    const gcn_snapshot_t* snapshot;
} gcn_info_t;

/* The bytes of what is before the lists */
#define GCN_INFO_HEAD_SIZE offsetof(gcn_info_t, buffers)

/* One of a shader not translated yet. The lists' unused places are left as they are, here and
 * below. */
void gcn_info_init(gcn_info_t* info, uint32_t hw_stage, uint32_t sw_stage, uint64_t hash);
void gcn_info_free(gcn_info_t* info);

/* @info becomes @from, whose flat buffer is copied, or taken over. @info was initialized. */
void gcn_info_copy(gcn_info_t* info, const gcn_info_t* from);
void gcn_info_move(gcn_info_t* info, gcn_info_t* from);

/* Makes the flat buffer @count words long: those it had not are 0 */
void gcn_info_size_flat(gcn_info_t* info, uint32_t count);

/* Fills the flat buffer from the draw's user data and what that points to: from the snapshot, if
 * there is one. It is made larger if it has to be, which is once. */
void gcn_info_refresh(gcn_info_t* info);

/* The tessellation constants of the draw with @user_data. From a snapshot if there is one: all 0
 * for a discovery without. */
void gcn_info_read_tess(const gcn_info_t* info, const uint32_t* user_data,
                        gcn_tess_constants_t* constants);

/* What the shader's fetch shader does, or NULL if it has none. With a snapshot that is the
 * snapshot's own, lent as long as that is there; else it is parsed into @storage. */
const gcn_fetch_t* gcn_info_find_fetch(const gcn_info_t* info, const uint32_t* user_data,
                                       gcn_fetch_t* storage);

/* Whether the shader counts in pixels, not in parts of a size: where its pixel is, texels by their
 * numbers, or how large an image is */
int gcn_info_counts_pixels(const gcn_info_t* info);

static INLINE void gcn_info_add_buffer(gcn_info_t* info, gcn_buffer_resource_t buffer) {
    info->buffers[info->buffer_count++] = buffer;
}

/* The address in the user data from @pointer_register on */
static INLINE uint64_t gcn_user_address(const uint32_t* user_data, uint32_t pointer_register) {
    uint64_t address;

    memcpy(&address, user_data + pointer_register, sizeof(address));
    return address;
}

/* The four words at @word_offset of the table register @pointer_register of @user_data has the
 * address of, or with GCN_NO_POINTER of the user data itself. From a snapshot if there is one: 0
 * for what that has not. */
static INLINE void gcn_info_read_words(const gcn_info_t* info, const uint32_t* user_data,
                                       uint32_t pointer_register, uint32_t word_offset,
                                       uint32_t* words) {
    const gcn_snapshot_t* const snapshot = info->snapshot;
    size_t i;

    if (pointer_register == GCN_NO_POINTER) {
        memcpy(words, user_data + word_offset, 16);
        return;
    }
    if (snapshot && !snapshot->discover_only) {
        memset(words, 0, 16);
        for (i = 0; i < snapshot->read_count; i++) {
            const gcn_snapshot_read_t* const read = &snapshot->reads[i];

            if (read->ptr_index == pointer_register && read->dword_offset == word_offset) {
                memcpy(words, read->words, 16);
                return;
            }
        }
        return;
    }
    memcpy(words,
           (const uint32_t*)(uintptr_t)(gcn_user_address(user_data, pointer_register) &
                                        (((uint64_t)1 << 48) - 1)) +
               word_offset,
           16);
}

/* The V# an attribute of the fetch shader is read by, its own offset and format in it */
static INLINE void gcn_info_attribute_sharp(const gcn_info_t* info, const uint32_t* user_data,
                                            const gcn_fetch_attribute_t* attribute,
                                            uint32_t* words) {
    uint64_t address;

    gcn_info_read_words(info, user_data, attribute->sgpr_base, attribute->dword_offset, words);
    address = (words[0] | (uint64_t)(words[1] & 0xFFu) << 32) + attribute->inst_offset;
    words[0] = (uint32_t)address;
    words[1] = (words[1] & ~0xFFu) | ((uint32_t)(address >> 32) & 0xFFu);
    if (attribute->data_format) {
        words[3] = (words[3] & ~(0x7Fu << 12)) | (attribute->num_format & 7u) << 12 |
                   (attribute->data_format & 15u) << 15;
    }
}

/* The lists as gcn_sharp.h has them: lent */
static INLINE gcn_resources_t gcn_info_resources(const gcn_info_t* info) {
    gcn_resources_t resources;

    resources.buffers = (gcn_buffer_resource_t*)info->buffers;
    resources.images = (gcn_image_resource_t*)info->images;
    resources.samplers = (gcn_sampler_resource_t*)info->samplers;
    resources.fmasks = (gcn_fmask_resource_t*)info->fmasks;
    resources.buffer_count = info->buffer_count;
    resources.image_count = info->image_count;
    resources.sampler_count = info->sampler_count;
    resources.fmask_count = info->fmask_count;
    return resources;
}

/* How many descriptors a stage's images are bound with: one, but for each level of an image whose
 * shader writes one it picks by a number */
static INLINE uint32_t gcn_info_image_bindings(const gcn_info_t* info, uint32_t image,
                                               const uint32_t* flat) {
    const gcn_image_resource_t* const resource = &info->images[image];
    uint32_t words[8];

    if (resource->level_binding != GCN_LEVELS_ARRAY) {
        return 1;
    }
    gcn_image_sharp(resource, flat, words);
    return gcn_image_bindings(resource, words);
}

/* The bindings before a stage's own: of all kinds together, and of the buffers alone */
typedef struct gcn_bindings {
    uint32_t unified;
    uint32_t buffer;
} gcn_bindings_t;

/* The bindings of a pipeline's next stage begin here: behind the last one's, but for a vertex
 * shader with no stage but the pixel shader beside it. Its begin at one of a few places, so that
 * its code is not another for each pixel shader it is drawn with, by how much those have.
 * @buffer_count: its own. There is room for GCN_BUFFERS_MAX of both, and where that would
 * be too little they are put close. */
#define GCN_BINDINGS_STEP 64u
#define GCN_BINDINGS_BUFFER_STEP 16u
void gcn_bindings_begin_stage(gcn_bindings_t* bindings, uint32_t hw_stage, uint32_t sw_stage,
                              uint32_t buffer_count);

/* Goes past the stage's */
static INLINE void gcn_info_add_bindings(const gcn_info_t* info, const uint32_t* flat,
                                         gcn_bindings_t* bindings) {
    uint32_t i;

    bindings->buffer += info->buffer_count;
    bindings->unified += info->buffer_count + info->sampler_count;
    for (i = 0; i < info->image_count; i++) {
        bindings->unified += gcn_info_image_bindings(info, i, flat);
    }
}

RETRO_END_DECLS

#endif /* SHADPS4_SHADER_RECOMPILER_GCN_INFO_H */
