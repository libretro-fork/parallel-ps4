/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef SHADPS4_SHADER_RECOMPILER_FRONTEND_COPY_SHADER_H
#define SHADPS4_SHADER_RECOMPILER_FRONTEND_COPY_SHADER_H

/* The console's geometry shaders write their vertices to a ring in memory. A vertex shader the
 * driver makes, the copy shader, reads them back and exports them: it alone says which output
 * each word of the ring is. */

#include <stddef.h>
#include <stdint.h>

#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* Four positions and 32 parameters of four components */
#define GCN_COPY_WORDS_MAX 144u

typedef struct gcn_copy_word {
    uint32_t ring_offset; /* of the first vertex */
    uint8_t attribute;    /* IR::Attribute's number */
    uint8_t component;
} gcn_copy_word_t;

typedef struct gcn_copy_shader {
    gcn_copy_word_t words[GCN_COPY_WORDS_MAX]; /* by their offset */
    uint32_t word_count;
    uint32_t parameter_count; /* up to the last that is exported */
    uint32_t vertex_count;    /* how many the ring has room for, 0 if one word does not tell */
    uint32_t load_count;
    uint32_t unknown_count; /* loads from where it cannot be told: they are in no word, */
    uint32_t unknown_code;  /* and the first of them */
} gcn_copy_shader_t;

/* Finds what the @word_count words of @code copy. 0 if that is no copy shader. */
int gcn_copy_shader_parse(gcn_copy_shader_t* shader, const uint32_t* code, size_t word_count);

/* The word at @ring_offset, or NULL */
const gcn_copy_word_t* gcn_copy_shader_find(const gcn_copy_shader_t* shader, uint32_t ring_offset);

RETRO_END_DECLS

#endif /* SHADPS4_SHADER_RECOMPILER_FRONTEND_COPY_SHADER_H */
