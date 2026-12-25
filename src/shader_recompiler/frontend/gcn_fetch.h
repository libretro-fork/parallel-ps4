/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef SHADPS4_SHADER_RECOMPILER_FRONTEND_GCN_FETCH_H
#define SHADPS4_SHADER_RECOMPILER_FRONTEND_GCN_FETCH_H

/* A vertex shader's fetch shader: code the game's libraries make on the CPU, which the vertex
 * shader calls to load its attributes into registers:
 *
 *   s_load_dwordx4 s[8:11], s[2:3], 0x00
 *   s_load_dwordx4 s[12:15], s[2:3], 0x04
 *   s_waitcnt     lgkmcnt(0)
 *   buffer_load_format_xyzw v[4:7], v0, s[8:11], 0 idxen
 *   buffer_load_format_xyz v[8:10], v0, s[12:15], 0 idxen
 *   s_waitcnt     0
 *   s_setpc_b64   s[0:1]
 *
 * or with each attribute's two loads side by side. This finds the attributes in it again. */

#include <stddef.h>
#include <stdint.h>

#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* What a vertex shader can have */
#define GCN_FETCH_ATTRIBUTES_MAX 32u
/* More words than any has: 32 attributes, each a load of its V# and one through it with a wait
 * beside either */
#define GCN_FETCH_WORDS_MAX 512u

typedef struct gcn_fetch_attribute {
    uint16_t inst_offset;  /* bytes added to the V#'s address */
    uint8_t dest_vgpr;     /* the register its first element goes to */
    uint8_t num_elements;  /* how many elements are loaded */
    uint8_t sgpr_base;     /* the registers with the address of the table of V#s */
    uint8_t dword_offset;  /* where in it the V# is */
    uint8_t instance_data; /* the register it is indexed with: 0 is the vertex, 1 to 3 the
                              instance, divided by step rate 0, by step rate 1, and as it is */
    uint8_t data_format;   /* a typed load's own format, in place of the V#'s, or 0 */
    uint8_t num_format;
    uint8_t unused_byte;
} gcn_fetch_attribute_t;

/* A register the fetch shader sets to 1.0 (v_mov_b32 vN, 1.0): the element an attribute with
 * fewer of them than the vertex shader reads is given, an alpha or a w */
typedef struct gcn_fetch_one {
    uint8_t vgpr;
    uint8_t attributes; /* how many attributes were loaded before it */
} gcn_fetch_one_t;

typedef struct gcn_fetch {
    uint32_t size; /* of the code, in bytes */
    uint32_t num_attributes;
    uint32_t num_ones;
    int8_t vertex_offset_sgpr; /* the register added to the vertex's index, or -1 */
    int8_t instance_offset_sgpr;
    gcn_fetch_attribute_t attributes[GCN_FETCH_ATTRIBUTES_MAX];
    gcn_fetch_one_t ones[GCN_FETCH_ATTRIBUTES_MAX];
} gcn_fetch_t;

/* Fills @fetch from the code at @code, of which no more than @max_words words are read. NULL, or
 * what is wrong: it does what no fetch shader does. */
const char* gcn_fetch_parse(gcn_fetch_t* fetch, const uint32_t* code, size_t max_words);

/* Whether the code at @code is the @count words at @kept, which one has parsed: then that is what
 * it does. No word is read past the first that differs, so none past the end of its own code. */
int gcn_fetch_is_code(const uint32_t* kept, size_t count, const uint32_t* code);

/* Whether they load the same (their code may still differ) */
int gcn_fetch_is_equal(const gcn_fetch_t* fetch, const gcn_fetch_t* other);

RETRO_END_DECLS

#endif /* SHADPS4_SHADER_RECOMPILER_FRONTEND_GCN_FETCH_H */
