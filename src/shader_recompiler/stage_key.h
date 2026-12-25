/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef SHADPS4_SHADER_RECOMPILER_STAGE_KEY_H
#define SHADPS4_SHADER_RECOMPILER_STAGE_KEY_H

/* What of a draw's descriptors a shader's code was made for. A program has a permutation for
 * each kind of descriptors it was drawn with, found again at each draw by this: a word for each
 * resource, with all of its V# or T# that the code depends on, and nothing that it does not. */

#include "shader_recompiler/frontend/gcn_fetch.h"
#include "shader_recompiler/gcn_sharp.h"

RETRO_BEGIN_DECLS

#define GCN_KEY_WORDS_MAX                                                                          \
    (2u + GCN_FETCH_ATTRIBUTES_MAX + GCN_FMASKS_MAX + GCN_BUFFERS_MAX + GCN_IMAGES_MAX)

typedef struct gcn_stage_key {
    uint32_t start_unified; /* the bindings before the stage's own */
    uint32_t start_buffer;
    uint32_t exact_count; /* how many words have to be the same: how many there are of each kind,
                             the samplers, attributes and sample tables */
    uint32_t word_count;  /* with those of the buffers and images: 0 for one there is none of,
                             and any code does for that */
    uint64_t words[GCN_KEY_WORDS_MAX];
} gcn_stage_key_t;

/* In this order: begin, the attributes, the resources */
void gcn_key_begin(gcn_stage_key_t* key, uint32_t start_unified, uint32_t start_buffer);

/* A vertex attribute by its V#. @divisor: how many instances have the same, 0 for a vertex's */
void gcn_key_add_attribute(gcn_stage_key_t* key, const uint32_t* sharp, uint32_t divisor);

void gcn_key_add_resources(gcn_stage_key_t* key, const gcn_resources_t* resources,
                           const uint32_t* flat, uint64_t program_base);

/* Whether code made for @kept does for a draw with @now */
int gcn_key_does_for(const gcn_stage_key_t* kept, const gcn_stage_key_t* now);

/* The bytes of a key that say anything: it is kept as those. And whether @size bytes read back
 * are one's. */
size_t gcn_key_size(const gcn_stage_key_t* key);
int gcn_key_is_whole(const gcn_stage_key_t* key, size_t size);

RETRO_END_DECLS

#endif /* SHADPS4_SHADER_RECOMPILER_STAGE_KEY_H */
