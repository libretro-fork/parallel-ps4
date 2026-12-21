/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef SHADPS4_SHADER_RECOMPILER_BACKEND_DXIL_CONTAINER_H
#define SHADPS4_SHADER_RECOMPILER_BACKEND_DXIL_CONTAINER_H

/* The container Direct3D 12 takes a shader in.
 *
 * A header ("DXBC", a digest of everything after it, the size, the parts'
 * offsets) and the parts, each a four-character code, a size and its bytes:
 * the DXIL program, the signatures, the pipeline state validation data, the
 * feature flags. The runtime only takes a DXIL container whose digest is the
 * one the validator gives it. How that digest is computed is published
 * (DirectXShaderCompiler, lib/DxilHash): MD5's rounds, with the length and
 * padding laid out another way. dxil_container_digest is that.
 *
 * Nothing is allocated: the container is written into the caller's storage,
 * its parts given as borrowed slices that are copied once, to where they end
 * up. */

#include <stddef.h>
#include <stdint.h>

#include <retro_common_api.h>

RETRO_BEGIN_DECLS

#define DXIL_FOURCC(a, b, c, d)                                                                    \
    ((uint32_t)(uint8_t)(a) | (uint32_t)(uint8_t)(b) << 8 | (uint32_t)(uint8_t)(c) << 16 |        \
     (uint32_t)(uint8_t)(d) << 24)

#define DXIL_PART_DXIL DXIL_FOURCC('D', 'X', 'I', 'L')
#define DXIL_PART_INPUT_SIGNATURE DXIL_FOURCC('I', 'S', 'G', '1')
#define DXIL_PART_OUTPUT_SIGNATURE DXIL_FOURCC('O', 'S', 'G', '1')
#define DXIL_PART_PATCH_SIGNATURE DXIL_FOURCC('P', 'S', 'G', '1')
#define DXIL_PART_FEATURES DXIL_FOURCC('S', 'F', 'I', '0')
#define DXIL_PART_VALIDATION DXIL_FOURCC('P', 'S', 'V', '0')
#define DXIL_PART_HASH DXIL_FOURCC('H', 'A', 'S', 'H')

#define DXIL_CONTAINER_HEADER_SIZE 32u /* before the parts' offsets */
#define DXIL_CONTAINER_DIGEST_AT 4u
#define DXIL_CONTAINER_DIGEST_SIZE 16u
#define DXIL_CONTAINER_PARTS_MAX 16u

/* The shader kinds, as the program header and the validation data number them */
enum dxil_shader_kind {
    DXIL_SHADER_PIXEL = 0,
    DXIL_SHADER_VERTEX = 1,
    DXIL_SHADER_GEOMETRY = 2,
    DXIL_SHADER_HULL = 3,
    DXIL_SHADER_DOMAIN = 4,
    DXIL_SHADER_COMPUTE = 5
};

typedef struct dxil_part {
    uint32_t fourcc;
    const void* data; /* borrowed for the call */
    uint32_t size;    /* padded to a multiple of 4 in the container */
} dxil_part_t;

/* The digest of @size bytes, into @digest (DXIL_CONTAINER_DIGEST_SIZE bytes) */
void dxil_container_digest(const uint8_t* data, uint32_t size, uint8_t* digest);

/* The bytes a container of these parts takes, 0 if they cannot make one (none, too many, or a
 * size that overflows) */
size_t dxil_container_size(const dxil_part_t* parts, unsigned count);

/* Writes the container, digest and all, into @out. Returns its size, or 0 with nothing
 * written when it does not fit @capacity or the parts cannot make one. A part whose data is
 * in @out already, at the place the container has it (8 bytes past where the parts before it
 * end, the first after the header and one offset a part), is not copied: that is how a
 * container is built in place. */
size_t dxil_container_write(void* out, size_t capacity, const dxil_part_t* parts,
                            unsigned count);

/* Whether @data is a container whose digest and offsets hold: what a cache read back from
 * disk is checked with before it is handed on */
int dxil_container_valid(const void* data, size_t size);

/* The DXIL part's own header, DXIL_PROGRAM_HEADER_SIZE bytes of it, in front of @bitcode_size
 * bytes of bitcode (a multiple of 4): the shader kind and model, then where the bitcode is.
 * @model_major.@model_minor is the shader model (6.0 and up), @dxil_minor the DXIL version's
 * minor (1.@dxil_minor; the same number as the model's minor). Returns 0 if a value does not
 * fit. */
#define DXIL_PROGRAM_HEADER_SIZE 24u
int dxil_program_header_write(void* out, enum dxil_shader_kind kind, unsigned model_major,
                              unsigned model_minor, unsigned dxil_minor, uint32_t bitcode_size);

RETRO_END_DECLS

#endif
