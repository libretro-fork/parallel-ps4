/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef SHADPS4_SHADER_RECOMPILER_GCN_SHARP_H
#define SHADPS4_SHADER_RECOMPILER_GCN_SHARP_H

/* The console's descriptors (V#, T#, S#: "sharps") as a shader's resources have them: where their
 * words are in the flat buffer, and what those say. In C++ they are BufferResource, ImageResource,
 * SamplerResource and FMaskResource (resource.h), and the words of a V#, a T# and an
 * S#. All of it is done for each draw: hence in line. */

#include <stdint.h>
#include <string.h>

#include <retro_inline.h>

#include "shader_recompiler/ir/passes/resources.h"

RETRO_BEGIN_DECLS

/* --- The resources --- */

/* Where the words of a descriptor of four are: IR_FETCH_*, and ir_sharp_fetch_t's fields */
typedef struct gcn_sharp4 {
    uint8_t summary; /* IR_FETCH_* */
    uint32_t immediates[4];
    uint16_t offsets[4];
    uint8_t load_mask;
} gcn_sharp4_t;

typedef struct gcn_sharp8 {
    uint8_t summary;
    uint32_t immediates[8];
    uint16_t offsets[8];
    uint8_t load_mask;
} gcn_sharp8_t;

/* What a buffer is: the game's, by its V#, or one of the emulator's own */
enum gcn_buffer_kind {
    GCN_BUFFER_GUEST,
    GCN_BUFFER_USER_DATA,  /* the flat buffer */
    GCN_BUFFER_PAGE_TABLE, /* where the host has the game's memory, */
    GCN_BUFFER_FAULTS,     /* and what of it a shader wanted that it has not */
    GCN_BUFFER_GLOBAL_SHARE,
    GCN_BUFFER_SHARED_MEMORY,
    GCN_BUFFER_CLIP_PLANES,
    GCN_BUFFER_DRAW_START /* an indirect draw's first vertex and first instance */
};

/* What of a V# the code of its uses is made for */
#define GCN_DEPENDS_ON_LAYOUT 1u /* swizzled or not, and how */
#define GCN_DEPENDS_ON_STRIDE 2u
#define GCN_DEPENDS_ON_FORMAT 4u

typedef struct gcn_buffer_resource {
    gcn_sharp4_t sharp;
    uint32_t used_types; /* IR_VALUE_* */
    uint8_t buffer_kind; /* GCN_BUFFER_* */
    uint8_t is_written;
    uint8_t is_formatted;
    uint8_t fixup; /* IR_FIXUP_* */
    uint32_t fixup_number;
    uint8_t depends_on; /* GCN_DEPENDS_* */
} gcn_buffer_resource_t;

/* How the levels of an image that is written are bound, on a host that
 * writes to none by its number: the one a constant names, or an array of all of them */
enum gcn_level_binding { GCN_LEVELS_AS_THEY_ARE, GCN_LEVELS_ARRAY, GCN_LEVEL_CONSTANT };

typedef struct gcn_image_resource {
    gcn_sharp8_t sharp;
    uint8_t is_depth;
    uint8_t is_atomic;
    uint8_t is_atomic_on_bits; /* it takes them as whole numbers, or as floats the host has no
                                  atomics for */
    uint8_t is_array;
    uint8_t is_written;
    uint8_t is_r128;
    uint8_t constant_level;
    uint16_t level_binding; /* GCN_LEVEL* */
    uint8_t fixup;
} gcn_image_resource_t;

/* How the reads through a sampler come by their level. A bias of the core's own (the frontend's
 * temporal upscaler) is for the automatic one: a level the shader names is what it wants, and
 * for level 0 or none (any) it would change nothing. */
enum gcn_sampler_level { GCN_LEVEL_ANY, GCN_LEVEL_AUTOMATIC, GCN_LEVEL_NAMED };

typedef struct gcn_sampler_resource {
    gcn_sharp4_t sharp;
    uint8_t fixup;
    uint16_t image_word_3; /* where it is, for IR_FIXUP_NO_ANISO_ONE_LEVEL */
    uint8_t is_depth;
    uint8_t level_kind; /* GCN_LEVEL_* */
} gcn_sampler_resource_t;

/* A table of where an image's samples are. The host has none, and nothing is left of the uses of
 * one: the code is made for its being one. */
typedef struct gcn_fmask_resource {
    uint16_t sharp_at;
    uint8_t is_measured; /* and has its size in it */
} gcn_fmask_resource_t;

/* A buffer of the emulator's own: it has no V# */
static INLINE gcn_buffer_resource_t gcn_own_buffer(uint32_t kind, uint32_t used_types,
                                                   int is_written) {
    gcn_buffer_resource_t buffer;

    memset(&buffer, 0, sizeof(buffer));
    buffer.sharp.summary = IR_FETCH_MULTI_LOAD; /* of zeroes: no records */
    buffer.used_types = used_types;
    buffer.buffer_kind = (uint8_t)kind;
    buffer.is_written = (uint8_t)is_written;
    return buffer;
}

/* What a shader has of each, and how many: a list with room for GCN_*_MAX */
#define GCN_BUFFERS_MAX 56u
#define GCN_IMAGES_MAX 64u
#define GCN_SAMPLERS_MAX 16u
#define GCN_FMASKS_MAX 16u

typedef struct gcn_resources {
    gcn_buffer_resource_t* buffers;
    gcn_image_resource_t* images;
    gcn_sampler_resource_t* samplers;
    gcn_fmask_resource_t* fmasks;
    uint32_t buffer_count;
    uint32_t image_count;
    uint32_t sampler_count;
    uint32_t fmask_count;
} gcn_resources_t;

/* --- Formats: AmdGpu::DataFormat, NumberFormat, NumberConversion and CompSwizzle's numbers --- */

/* The host's format for the console's: the same but for the order of its components */
static INLINE uint32_t gcn_map_data_format(uint32_t data_format) {
    switch (data_format) {
    case 7: /* 11_11_10 */
        return IR_FORMAT_10_11_11;
    case 8: /* 10_10_10_2 */
        return IR_FORMAT_2_10_10_10;
    default:
        return data_format;
    }
}

#define GCN_NUMBER_USCALED 2u
#define GCN_NUMBER_SSCALED 3u
#define GCN_NUMBER_SNORM_NZ 6u
#define GCN_NUMBER_SRGB 9u
#define GCN_NUMBER_UBNORM 10u
#define GCN_FORMAT_BC4 38u
#define GCN_FORMAT_BC5 39u
#define GCN_FORMAT_BC6 40u

static INLINE int gcn_is_of_32_bits(uint32_t data_format) {
    return data_format == IR_FORMAT_32 || data_format == IR_FORMAT_32_32 ||
           data_format == IR_FORMAT_32_32_32 || data_format == IR_FORMAT_32_32_32_32;
}

/* And its numbers: what is left to do to them is gcn_map_conversion's */
static INLINE uint32_t gcn_map_number_format(uint32_t number_format, uint32_t data_format) {
    switch (number_format) {
    case IR_NUMBER_UNORM:
        return gcn_is_of_32_bits(data_format) ? IR_NUMBER_UINT : IR_NUMBER_UNORM;
    case GCN_NUMBER_SRGB:
        /* BC4 and BC5 have data that is no colour, and BC6 is floats: the host has no sRGB of
         * them */
        return data_format >= GCN_FORMAT_BC4 && data_format <= GCN_FORMAT_BC6 ? IR_NUMBER_UNORM
                                                                              : GCN_NUMBER_SRGB;
    case GCN_NUMBER_USCALED:
        return IR_NUMBER_UINT;
    case GCN_NUMBER_SSCALED:
    case GCN_NUMBER_SNORM_NZ:
        return IR_NUMBER_SINT;
    case GCN_NUMBER_UBNORM:
        return IR_NUMBER_UNORM;
    case IR_NUMBER_FLOAT:
        /* Games may ask for a float of 8 bits when they want the stencil of an image with depth
         * and stencil: the bits as they are, as its format on the host has them */
        return data_format == IR_FORMAT_8 ? IR_NUMBER_UINT : IR_NUMBER_FLOAT;
    default:
        return number_format;
    }
}

/* IR_CONVERT_* */
static INLINE uint32_t gcn_map_conversion(uint32_t number_format, uint32_t data_format) {
    switch (number_format) {
    case IR_NUMBER_UNORM:
        return gcn_is_of_32_bits(data_format) ? IR_CONVERT_UINT32_TO_UNORM : IR_CONVERT_NONE;
    case GCN_NUMBER_SRGB:
        return data_format == GCN_FORMAT_BC6 ? IR_CONVERT_SRGB_TO_NORM : IR_CONVERT_NONE;
    case GCN_NUMBER_USCALED:
        return IR_CONVERT_UINT_TO_USCALED;
    case GCN_NUMBER_SSCALED:
        return IR_CONVERT_SINT_TO_SSCALED;
    case GCN_NUMBER_UBNORM:
        return IR_CONVERT_UNORM_TO_UBNORM;
    case GCN_NUMBER_SNORM_NZ:
        /* From -1 to 1, the least number not -1 twice. The other formats have none such. */
        switch (data_format) {
        case IR_FORMAT_8:
        case IR_FORMAT_8_8:
        case IR_FORMAT_8_8_8_8:
            return IR_CONVERT_SINT8_TO_SNORM_NZ;
        case IR_FORMAT_16:
        case IR_FORMAT_16_16:
        case IR_FORMAT_16_16_16_16:
            return IR_CONVERT_SINT16_TO_SNORM_NZ;
        default:
            return IR_CONVERT_NONE;
        }
    default:
        return IR_CONVERT_NONE;
    }
}

/* What draws gives a target, and a clear: which of the console's components each of the host's is,
 * for @selectors that say what goes into each of the console's. Four of three bits, the first the
 * lowest. */
static INLINE uint32_t gcn_map_order(uint32_t data_format, uint32_t selectors) {
    const uint32_t x = selectors & 7u;
    const uint32_t y = selectors >> 3 & 7u;
    const uint32_t z = selectors >> 6 & 7u;
    const uint32_t w = selectors >> 9 & 7u;

    switch (data_format) {
    case 7:  /* 11_11_10 */
    case 16: /* 5_6_5 */
    case 17: /* 1_5_5_5 */
    case 19: /* 4_4_4_4 */
        return z | y << 3 | x << 6 | w << 9;
    case 8:  /* 10_10_10_2 */
    case 18: /* 5_5_5_1 */
        return w | z << 3 | y << 6 | x << 9;
    default:
        return selectors;
    }
}

/* What a read gives a shader: where the host has the component of the console's that each selector
 * names. (The way back from gcn_map_order: what is drawn is read as it was.) */
static INLINE uint32_t gcn_map_selectors(uint32_t data_format, uint32_t selectors) {
    /* The host's red, green, blue and alpha for x, y, z and w, and nought and one as they are */
    uint32_t host;
    uint32_t i;
    uint32_t mapped = 0;

    switch (data_format) {
    case 7:
    case 16:
    case 17:
    case 19:
        host = 074563210u;
        break;
    case 8:
    case 18:
        host = 045673210u;
        break;
    case IR_FORMAT_8:
    case IR_FORMAT_16:
    case IR_FORMAT_32:
        /* The console gives the one component as red or as alpha, the host as red alone. Alpha,
         * 7, becomes red, 4: the lower two bits go where all three are set. */
        return selectors & ~((selectors & selectors >> 1 & selectors >> 2 & 01111u) * 3u);
    default:
        return selectors;
    }
    for (i = 0; i < 12u; i += 3u) {
        mapped |= (host >> (selectors >> i & 7u) * 3u & 7u) << i;
    }
    return mapped;
}

#define GCN_SELECTORS_IDENTITY 07654u

/* --- Buffers --- */

/* The words of a descriptor: lent, where they are one behind the other in @flat, else put
 * together at @room. NULL if they are not known. */
static INLINE const uint32_t* gcn_sharp_words(uint32_t summary, const uint32_t* immediates,
                                              const uint16_t* offsets, uint32_t load_mask,
                                              uint32_t count, const uint32_t* flat,
                                              uint32_t* room) {
    uint32_t i;

    if (summary == IR_FETCH_SINGLE_LOAD) {
        return flat + offsets[0];
    }
    if (summary == IR_FETCH_INVALID) {
        return NULL;
    }
    for (i = 0; i < count; i++) {
        room[i] = load_mask >> i & 1 ? flat[offsets[i]] : immediates[i];
    }
    return room;
}

/* The V# of a buffer into @words. One there is none of, or that is none, is of no records. */
static INLINE void gcn_buffer_sharp(const gcn_buffer_resource_t* buffer, const uint32_t* flat,
                                    uint64_t program_base, uint32_t* words) {
    uint32_t room[4];
    const uint32_t* const from =
        gcn_sharp_words(buffer->sharp.summary, buffer->sharp.immediates, buffer->sharp.offsets,
                        buffer->sharp.load_mask, 4, flat, room);

    if (from && !(from[3] >> 30)) { /* (another kind of descriptor has its type there) */
        memcpy(words, from, 16);
        if (buffer->fixup == IR_FIXUP_OR_WORD_1) {
            words[1] |= buffer->fixup_number;
        } else if (buffer->fixup == IR_FIXUP_SHIFT_RECORDS) {
            words[1] &= ~(0x3FFFu << 16);
            words[2] <<= buffer->fixup_number;
        } else if (buffer->fixup == IR_FIXUP_PROGRAM_BASE) {
            const uint64_t address = (words[0] | (uint64_t)(words[1] & 0xFFu) << 32) + program_base;

            words[0] = (uint32_t)address;
            words[1] = (words[1] & ~0xFFu) | ((uint32_t)(address >> 32) & 0xFFu);
        }
        return;
    }
    words[0] = 1;
    words[1] = words[2] = words[3] = 0;
}

/* A V# as its four words, where one is kept or handed on */
typedef struct gcn_vsharp {
    uint32_t words[4];
} gcn_vsharp_t;

/* Where its memory is: forty bits */
#define GCN_BUFFER_ADDRESS(words) ((uint64_t)(words)[0] | (uint64_t)((words)[1] & 0xFFu) << 32)
#define GCN_BUFFER_STRIDE(words) ((words)[1] >> 16 & 0x3FFFu)
#define GCN_BUFFER_IS_SWIZZLED(words) ((words)[1] >> 31)
#define GCN_BUFFER_RECORDS(words) ((words)[2])
#define GCN_BUFFER_SELECTORS(words) ((words)[3] & 0xFFFu)
#define GCN_BUFFER_NUMBER_FORMAT(words) ((words)[3] >> 12 & 7u)
#define GCN_BUFFER_DATA_FORMAT(words) ((words)[3] >> 15 & 15u)
#define GCN_BUFFER_ELEMENT_SIZE(words) ((words)[3] >> 19 & 3u) /* 2 bytes, 4, 8 or 16 */
#define GCN_BUFFER_INDEX_STRIDE(words) ((words)[3] >> 21 & 3u) /* 8 indices, 16, 32 or 64 */
#define GCN_BUFFER_ADDS_THREAD(words) ((words)[3] >> 23 & 1u)
#define GCN_BUFFER_MEMORY_TYPE(words) ((words)[3] >> 27 & 7u)
/* How many bytes it is of: its records, each a stride long; with no stride the records are
 * bytes */
static INLINE uint32_t gcn_buffer_bytes(const uint32_t* words) {
    const uint32_t stride = GCN_BUFFER_STRIDE(words);
    return stride ? stride * GCN_BUFFER_RECORDS(words) : GCN_BUFFER_RECORDS(words);
}

/* What all threads see at once what others write to */
#define GCN_MEMORY_SHARED 3u

/* --- Images --- */

/* A T# as its eight words, where one is kept or handed on */
typedef struct gcn_tsharp {
    uint32_t words[8];
} gcn_tsharp_t;

/* Where its memory is: 38 bits of units of 256 bytes */
#define GCN_IMAGE_ADDRESS(words)                                                                   \
    (((uint64_t)(words)[0] | (uint64_t)((words)[1] & 0x3Fu) << 32) << 8)
#define GCN_IMAGE_DATA_FORMAT(words) ((words)[1] >> 20 & 0x3Fu)
#define GCN_IMAGE_NUMBER_FORMAT(words) ((words)[1] >> 26 & 15u)
#define GCN_IMAGE_WIDTH(words) ((words)[2] & 0x3FFFu)
#define GCN_IMAGE_HEIGHT(words) ((words)[2] >> 14 & 0x3FFFu)
#define GCN_IMAGE_SELECTORS(words) ((words)[3] & 0xFFFu)
#define GCN_IMAGE_FIRST_LEVEL(words) ((words)[3] >> 12 & 15u)
#define GCN_IMAGE_LAST_LEVEL(words) ((words)[3] >> 16 & 15u)
#define GCN_IMAGE_TILING(words) ((words)[3] >> 20 & 31u) /* tiling.h's AMDGPU_TILE_* */
#define GCN_IMAGE_TYPE(words) ((words)[3] >> 28)
/* One less than how many texels a row has in memory */
#define GCN_IMAGE_PITCH_LESS_ONE(words) ((words)[4] >> 13 & 0x3FFFu)
/* Whether the hardware counts which of its levels are read (IT_GET_LOD_STATS), and into which
 * of its banks */
#define GCN_IMAGE_COUNTS_LEVELS(words) ((words)[6] >> 20 & 1u)
#define GCN_IMAGE_COUNTER_BANK(words) ((words)[6] >> 12 & 0xFFu)
/* (there is something at its address) */
#define GCN_IMAGE_IS_THERE(words) (((words)[0] | ((words)[1] & 0x3Fu)) != 0)

/* The T# that stands for none: one texel, of floats of 32 bits where depth is wanted */
static INLINE void gcn_image_none(int is_depth, uint32_t* words) {
    memset(words, 0, 32);
    words[1] = is_depth ? IR_FORMAT_32 << 20 | (uint32_t)IR_NUMBER_FLOAT << 26
                        : IR_FORMAT_8_8_8_8 << 20 | (uint32_t)IR_NUMBER_UNORM << 26;
    words[3] = GCN_SELECTORS_IDENTITY | 13u << 20 /* tiled in one dimension */ |
               (uint32_t)IR_IMAGE_2D << 28;
}

static INLINE void gcn_image_sharp(const gcn_image_resource_t* image, const uint32_t* flat,
                                   uint32_t* words) {
    const uint32_t count = image->is_r128 ? 4 : 8;
    uint32_t room[8];
    const uint32_t* const from =
        gcn_sharp_words(image->sharp.summary, image->sharp.immediates, image->sharp.offsets,
                        image->sharp.load_mask, count, flat, room);

    if (!from || !(from[3] >> 31 || image->fixup == IR_FIXUP_CUBE_TO_ARRAY)) {
        gcn_image_none(image->is_depth, words);
        return;
    }
    memcpy(words, from, count * 4);
    if (count == 4) {
        /* A short one ends here: its pitch is its width */
        words[4] = GCN_IMAGE_WIDTH(words) << 13;
        words[5] = words[6] = words[7] = 0;
    }
    if (image->fixup == IR_FIXUP_CUBE_TO_ARRAY) {
        const uint32_t layers = ((words[4] & 0x1FFFu) + 1) * 6;

        words[3] = (words[3] & 0x0FFFFFFFu) | (uint32_t)IR_IMAGE_2D_ARRAY << 28;
        words[4] = (words[4] & ~0x1FFFu) | ((layers - 1) & 0x1FFFu);
    }
    if (image->is_depth) {
        const uint32_t data_format = GCN_IMAGE_DATA_FORMAT(words);

        if (data_format != IR_FORMAT_16 && data_format != IR_FORMAT_32) {
            gcn_image_none(1, words);
        }
    }
}

/* IR_IMAGE_*: what the shader sees of it */
static INLINE uint32_t gcn_image_view(const uint32_t* words, int is_array) {
    const uint32_t type = GCN_IMAGE_TYPE(words);

    return is_array                         ? type
           : type == IR_IMAGE_1D_ARRAY      ? IR_IMAGE_1D
           : type == IR_IMAGE_2D_ARRAY      ? IR_IMAGE_2D
           : type == IR_IMAGE_2D_MSAA_ARRAY ? IR_IMAGE_2D_MSAA
                                            : type;
}

/* A table of where an image's samples are, which the host has none of */
static INLINE int gcn_is_fmask(uint32_t data_format) {
    return data_format >= 44 && data_format <= 56;
}

/* Whether a texel has 32 bits */
static INLINE int gcn_is_texel_of_32(uint32_t data_format) {
    return data_format < 64 &&
           ((((uint64_t)1 << IR_FORMAT_32 | (uint64_t)1 << IR_FORMAT_16_16 | (uint64_t)1 << 6 |
              (uint64_t)1 << 7 | (uint64_t)1 << 8 | (uint64_t)1 << 9 | (uint64_t)1 << 10 |
              (uint64_t)1 << 20 | (uint64_t)1 << 21 | (uint64_t)1 << 34) >>
             data_format) &
            1) != 0;
}

/* The host has the bits of its texels, as whole numbers: atomics have to be of the view's own
 * type, and the console's care for no format */
static INLINE int gcn_image_is_raw(const gcn_image_resource_t* image, const uint32_t* words) {
    return image->is_atomic_on_bits &&
           gcn_is_texel_of_32(gcn_map_data_format(GCN_IMAGE_DATA_FORMAT(words)));
}

/* How many descriptors it is bound with */
static INLINE uint32_t gcn_image_bindings(const gcn_image_resource_t* image,
                                          const uint32_t* words) {
    return image->level_binding == GCN_LEVELS_ARRAY
               ? GCN_IMAGE_LAST_LEVEL(words) - GCN_IMAGE_FIRST_LEVEL(words) + 1
               : 1;
}

/* --- Samplers --- */

static INLINE void gcn_sampler_sharp(const gcn_sampler_resource_t* sampler, const uint32_t* flat,
                                     uint32_t* words) {
    uint32_t room[4];
    const uint32_t* const from =
        gcn_sharp_words(sampler->sharp.summary, sampler->sharp.immediates, sampler->sharp.offsets,
                        sampler->sharp.load_mask, 4, flat, room);

    if (!from) {
        words[0] = words[1] = words[2] = words[3] = 0;
    } else {
        memcpy(words, from, 16);
    }
    switch (sampler->fixup) {
    case IR_FIXUP_NO_ANISO_ONE_LEVEL:
        if (!(flat[sampler->image_word_3] >> 12 & 0xFFu)) {
            words[0] &= ~(7u << 9);
        }
        break;
    case IR_FIXUP_WRAP: /* 0 of each axis */
        words[0] &= ~0777u;
        break;
    case IR_FIXUP_LAST_TEXEL:
        words[0] = (words[0] & ~0777u) | 022u;
        break;
    case IR_FIXUP_NO_ANISO:
        words[0] &= ~(7u << 9 | 7u << 16);
        break;
    default:
        break;
    }
}

#define GCN_SAMPLER_IS_UNNORMALIZED(words) ((words)[0] >> 15 & 1u)
#define GCN_SAMPLER_IS_DEGAMMA(words) ((words)[0] >> 20 & 1u)

/* --- bind_resources.c --- */

/* What the shader and the host are, as far as its resources go */
typedef struct gcn_binding_info {
    const uint32_t* flat; /* the flat buffer */
    uint64_t program_base;
    int is_pixel;
    int is_compute;
    int has_buffer_float_extremes; /* atomics that take the lesser or the greater float */
    int has_image_float_extremes;
    int has_storage_levels; /* storage images are read and written at any level */
} gcn_binding_info_t;

/* Gives the resources ir_discover_resources found their bindings, those there are added to
 * @resources, and makes of their uses what the host has */
void gcn_bind_resources(gcn_resources_t* resources, ir_resource_t* uses,
                        const gcn_binding_info_t* info);

RETRO_END_DECLS

#endif /* SHADPS4_SHADER_RECOMPILER_GCN_SHARP_H */
