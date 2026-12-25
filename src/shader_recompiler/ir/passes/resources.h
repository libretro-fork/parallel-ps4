/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef SHADPS4_SHADER_RECOMPILER_IR_PASSES_RESOURCES_H
#define SHADPS4_SHADER_RECOMPILER_IR_PASSES_RESOURCES_H

/* The buffers, images and samplers a program uses. The console's instructions are given the
 * words of a descriptor; the host's a binding. ir_discover_resources finds where those words
 * come from. Once each has its place in the flat buffer (flatten_user_data.h) the
 * descriptors can be read, and ir_patch_* make of each instruction one the host has, for what
 * its descriptor says. */

#include "shader_recompiler/ir/ir_block.h"

RETRO_BEGIN_DECLS

/* --- Finding them: resources.c --- */

/* What an instruction does with a resource */
enum ir_access {
    IR_ACCESS_BUFFER = 1 << 0,
    IR_ACCESS_IMAGE = 1 << 1,
    IR_ACCESS_GLOBAL_SHARE = 1 << 2, /* the memory all of the GPU shares */
    IR_ACCESS_WRITES = 1 << 3,
    IR_ACCESS_ATOMIC = 1 << 4 /* of an image */
};

/* What a shader did to a descriptor's words after it read them.
 * The one that reads the descriptor does it too. */
enum ir_sharp_fixup {
    IR_FIXUP_NONE,
    IR_FIXUP_OR_WORD_1,     /* with fixup_number */
    IR_FIXUP_PROGRAM_BASE,  /* its address counts from the program's */
    IR_FIXUP_SHIFT_RECORDS, /* no stride, and the records shifted left by fixup_number */
    IR_FIXUP_CUBE_TO_ARRAY,
    IR_FIXUP_NO_ANISO_ONE_LEVEL, /* where the image whose word 3 lod_source is has one level */
    IR_FIXUP_WRAP,
    IR_FIXUP_LAST_TEXEL,
    IR_FIXUP_NO_ANISO
};

#define IR_SHARP_WORDS 8u

/* A descriptor's words: each a constant, or what an instruction reads from the user data or
 * through it */
typedef struct ir_sharp {
    ir_inst_t* sources[IR_SHARP_WORDS]; /* NULL: a constant, or a word nothing is known of */
    uint32_t constants[IR_SHARP_WORDS];
    uint32_t word_count;
    uint32_t unknown_mask; /* which words are nothing the emulator can read ahead */
    uint32_t fixup;
    uint32_t fixup_number;
    ir_inst_t* lod_source;
} ir_sharp_t;

typedef struct ir_resource {
    struct ir_resource* next;
    ir_inst_t* user;
    uint32_t access;
    uint32_t sharp_count;
    ir_sharp_t* sharps; /* the buffer's or image's, and the sampler's */
} ir_resource_t;

/* The IR_ACCESS_* of an instruction, 0 for one that uses no resource */
uint32_t ir_inst_access(const ir_inst_t* inst);

/* The first of a list of every use of a resource, in the program's order. It stays until the
 * pool is reset. What it reads through a constant buffer is marked (IR_BUFFER_SHARP_SOURCE). */
ir_resource_t* ir_discover_resources(ir_block_t* const* blocks, uint32_t count);

/* The words lie one behind the other; each is where it is, or a constant; not known */
enum ir_fetch_summary { IR_FETCH_SINGLE_LOAD, IR_FETCH_MULTI_LOAD, IR_FETCH_INVALID };

#define IR_FETCH_UNKNOWN 0xFFFFu

/* Where a descriptor's words are in the flat buffer */
typedef struct ir_sharp_fetch {
    uint32_t immediates[IR_SHARP_WORDS];
    uint16_t offsets[IR_SHARP_WORDS];
    uint8_t load_mask;
    uint8_t summary;
} ir_sharp_fetch_t;

/* The word of the flat buffer @source reads, or IR_FETCH_UNKNOWN */
uint32_t ir_flat_offset(const ir_inst_t* source);
void ir_sharp_find(const ir_sharp_t* sharp, ir_sharp_fetch_t* fetch);

/* --- Formats: formats.c --- */

/* AmdGpu::DataFormat's numbers */
enum ir_data_format {
    IR_FORMAT_INVALID = 0,
    IR_FORMAT_8 = 1,
    IR_FORMAT_16 = 2,
    IR_FORMAT_8_8 = 3,
    IR_FORMAT_32 = 4,
    IR_FORMAT_16_16 = 5,
    IR_FORMAT_10_11_11 = 6,
    IR_FORMAT_2_10_10_10 = 9,
    IR_FORMAT_8_8_8_8 = 10,
    IR_FORMAT_32_32 = 11,
    IR_FORMAT_16_16_16_16 = 12,
    IR_FORMAT_32_32_32 = 13,
    IR_FORMAT_32_32_32_32 = 14
};

/* AmdGpu::NumberFormat's */
enum ir_number_format {
    IR_NUMBER_UNORM = 0,
    IR_NUMBER_SNORM = 1,
    IR_NUMBER_UINT = 4,
    IR_NUMBER_SINT = 5,
    IR_NUMBER_FLOAT = 7
};

/* AmdGpu::NumberConversion's: what the shader has to make of a number, as the host has no such
 * format */
enum ir_conversion {
    IR_CONVERT_NONE,
    IR_CONVERT_UINT_TO_USCALED,
    IR_CONVERT_SINT_TO_SSCALED,
    IR_CONVERT_UNORM_TO_UBNORM,
    IR_CONVERT_SINT8_TO_SNORM_NZ,
    IR_CONVERT_SINT16_TO_SNORM_NZ,
    IR_CONVERT_UINT32_TO_UNORM,
    IR_CONVERT_SRGB_TO_NORM
};

/* A swizzle's selectors (AmdGpu::CompSwizzle): 0, 1, and component n of four */
#define IR_SELECT_ONE 1u
#define IR_SELECT_COMPONENT 4u

/* A format of numbers, and how the components of a read are put together of them */
typedef struct ir_format {
    uint32_t data_format;
    uint32_t number_format;
    uint32_t conversion;
    uint8_t selectors[4];
} ir_format_t;

/* The float @number as it is read, or written. Writing has no way back from sRGB: no value. */
ir_value_t ir_convert_read(ir_place_t place, ir_value_t number, uint32_t conversion);
ir_value_t ir_convert_write(ir_place_t place, ir_value_t number, uint32_t conversion);

/* What a selector picks of four components: those that are not picked need no value */
ir_value_t ir_select_component(const ir_value_t* components, uint32_t selector);

/* The selector that puts @component back where @selectors took it from, or 0 */
uint32_t ir_inverse_selector(const uint8_t* selectors, uint32_t component);

/* Component @index of a vector of four: the value itself where the vector was put together */
ir_value_t ir_vector_component(ir_place_t place, ir_value_t vector, uint32_t index);

/* A vector of four read, or to be written, with its swizzle and conversion. Writing: no value
 * if ir_convert_write has none. */
ir_value_t ir_format_read(ir_place_t place, ir_value_t vector, const ir_format_t* format,
                          int is_swizzled);
ir_value_t ir_format_write(ir_place_t place, ir_value_t vector, const ir_format_t* format,
                           int is_swizzled);

/* From sRGB to linear, of the first three */
ir_value_t ir_force_degamma(ir_place_t place, ir_value_t vector);

/* Makes plain loads or stores of an instruction that reads or writes a buffer by a format, its
 * address worked out. 0 if there is no such format. */
int ir_lower_buffer_format(ir_inst_t* inst, const ir_format_t* format);

/* --- What becomes of the instructions: resource_args.c --- */

/* BufferInstInfo's fields */
#define IR_BUFFER_INDEX ((uint64_t)1 << 0)
#define IR_BUFFER_OFFSET ((uint64_t)1 << 1)
#define IR_BUFFER_INST_OFFSET(flags) ((uint32_t)((flags) >> 2) & 0xFFFu)
#define IR_BUFFER_SYSTEM_COHERENT ((uint64_t)1 << 14)
#define IR_BUFFER_GLOBALLY_COHERENT ((uint64_t)1 << 15)
#define IR_BUFFER_TYPED ((uint64_t)1 << 16)
#define IR_BUFFER_INST_DATA_FORMAT 17   /* where the instruction's own format starts: 4 bits, */
#define IR_BUFFER_INST_NUMBER_FORMAT 21 /* and 3 */
#define IR_BUFFER_SHARP_SOURCE ((uint64_t)1 << 24)
#define IR_BUFFER_FLAT_OFFSET(flags) ((uint32_t)((flags) >> 48))
#define IR_BUFFER_FLAT_OFFSET_MASK ((uint64_t)0xFFFF << 48)

/* TextureInstInfo's */
#define IR_TEXTURE_IS_DEPTH 0x0001u
#define IR_TEXTURE_HAS_BIAS 0x0002u
#define IR_TEXTURE_HAS_LOD_CLAMP 0x0004u
#define IR_TEXTURE_FORCE_LEVEL_0 0x0008u
#define IR_TEXTURE_HAS_LOD 0x0010u
#define IR_TEXTURE_HAS_OFFSET 0x0020u
#define IR_TEXTURE_GATHER_COMPONENT 6 /* where its two bits start */
#define IR_TEXTURE_HAS_DERIVATIVES 0x0100u
#define IR_TEXTURE_IS_ARRAY 0x0200u
#define IR_TEXTURE_IS_UNNORMALIZED 0x0400u
#define IR_TEXTURE_IS_GATHER 0x0800u
#define IR_TEXTURE_IS_R128 0x1000u
#define IR_TEXTURE_IS_LEVEL_QUERY 0x2000u

/* AmdGpu::ImageType's numbers */
enum ir_image_type {
    IR_IMAGE_1D = 8,
    IR_IMAGE_2D = 9,
    IR_IMAGE_3D = 10,
    IR_IMAGE_CUBE = 11,
    IR_IMAGE_1D_ARRAY = 12,
    IR_IMAGE_2D_ARRAY = 13,
    IR_IMAGE_2D_MSAA = 14,
    IR_IMAGE_2D_MSAA_ARRAY = 15
};

typedef struct ir_buffer_view {
    ir_format_t format; /* the instruction's own, if it has one, else the descriptor's */
    uint32_t stride;
    uint32_t index_stride;
    uint32_t element_size;
    int is_swizzled;
    int adds_thread_id;
} ir_buffer_view_t;

typedef struct ir_image_view {
    ir_format_t format;
    uint32_t view_type;
    int is_storage;      /* bound to be written, by any of its uses */
    int is_one_level;    /* bound as the one level its uses name */
    int is_unnormalized; /* the sampler's coordinates count texels */
    int is_degamma;      /* and it takes what it reads for sRGB, which the image is not */
} ir_image_view_t;

/* Each gives 0 if it cannot be done */

/* A buffer's use, of binding @binding */
int ir_patch_buffer(ir_inst_t* inst, uint32_t binding, const ir_buffer_view_t* view);

/* An image's use. Its first operand is the binding already (the sampler's in the upper half). */
int ir_patch_image(ir_inst_t* inst, const ir_image_view_t* view);

/* Whether a use of an image names the level by a constant: then it is @level */
int ir_image_constant_level(const ir_inst_t* inst, uint32_t view_type, uint32_t* level);

/* A read of the table of an image's samples, which the host has none of: as if each sample was
 * in its place */
int ir_patch_fmask(ir_inst_t* inst, uint32_t width, uint32_t height);

/* A use of the memory all of the GPU shares, made one of buffer @binding. Gives the types it
 * uses that as. */
uint32_t ir_patch_global_share(ir_inst_t* inst, uint32_t binding);

/* --- usage.c --- */

enum ir_usage_bits {
    IR_USES_FLAT_BUFFER = 1 << 0,
    IR_USES_TESS_LEVEL_OUTER = 1 << 1,
    IR_USES_TESS_LEVEL_INNER = 1 << 2,
    IR_USES_SHARED_INT64_ATOMICS = 1 << 3,
    IR_USES_FP16 = 1 << 4,
    IR_USES_FP64 = 1 << 5,
    IR_USES_STORAGE_IMAGES = 1 << 6,
    IR_USES_QUAD = 1 << 7,
    IR_USES_SHUFFLE = 1 << 8,
    IR_USES_BALLOT = 1 << 9,
    IR_USES_DISCARD = 1 << 10,
    IR_USES_XOR = 1 << 11,
    IR_USES_GATHER = 1 << 12,
    IR_USES_IMAGE_QUERY = 1 << 13,
    IR_USES_IMAGE_FLOAT_MIN_MAX = 1 << 14,
    IR_USES_BUFFER_FLOAT_MIN_MAX = 1 << 15,
    IR_USES_BUFFER_INT64_ATOMICS = 1 << 16,
    IR_USES_LANE_ID = 1 << 17,
    IR_USES_CLOCK = 1 << 18,
    IR_USES_GAME_MEMORY = 1 << 19, /* read through an address only the shader knows */
    IR_USES_PACK_10_11_11 = 1 << 20,
    IR_USES_UNPACK_10_11_11 = 1 << 21,
    IR_USES_TEXELS = 1 << 22 /* read, written or counted on by their number */
};

typedef struct ir_usage {
    uint32_t bits;         /* IR_USES_* */
    uint32_t shared_types; /* IR_VALUE_*, together */
    uint32_t patches;      /* a bit for each generic one, of four components */
    uint8_t* loads;        /* per attribute, a bit for each component */
    uint8_t* stores;
} ir_usage_t;

/* Adds what the program uses to @usage */
void ir_collect_usage(ir_block_t* const* blocks, uint32_t count, ir_usage_t* usage);

RETRO_END_DECLS

#endif /* SHADPS4_SHADER_RECOMPILER_IR_PASSES_RESOURCES_H */
