/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* A whole DXIL shader: what a module has to say about itself beside its code, the operations
 * its code reads inputs and writes outputs with, and the container Direct3D 12 takes, written
 * in place with nothing copied on the way. One description of the shader (dxil_validation_t)
 * gives the signatures in all three places they are stated: the module's metadata, the
 * signature parts and the validation data. Plain C89, nothing allocated. */

#ifndef SHADPS4_SHADER_RECOMPILER_BACKEND_DXIL_SHADER_H
#define SHADPS4_SHADER_RECOMPILER_BACKEND_DXIL_SHADER_H

#include <stddef.h>
#include <stdint.h>

#include <retro_common_api.h>

#include "shader_recompiler/backend/dxil/dxil_module.h"
#include "shader_recompiler/backend/dxil/dxil_parts.h"

RETRO_BEGIN_DECLS

/* The shader model the core writes, and the DXIL and validator versions that go with it */
#define DXIL_SHADER_MODEL_MAJOR 6u
#define DXIL_SHADER_MODEL_MINOR 2u
/* The most resources a shader can have described */
#define DXIL_SHADER_RESOURCES_MAX 96u
/* The validator whose rules the parts follow (1.7): names kept once, parts padded, the
 * columns a shader uses said, validation data in its second form */
#define DXIL_SHADER_VALIDATOR_MINOR 7u

/* The types and dx.op functions a shader's code uses, each declared in the module the first
 * time it is wanted */
typedef struct dxil_shader_ops {
    dxil_type_t type_void;
    dxil_type_t type_i8;
    dxil_type_t type_i32;
    dxil_type_t type_float;
    dxil_value_t load_input[2]; /* the i32 form, the f32 form */
    dxil_value_t store_output[2];
    /* Resources: the handle one is used through, and a raw buffer's load with what it gives */
    dxil_type_t type_i1;
    dxil_type_t type_handle;
    dxil_type_t type_loaded[2];
    dxil_value_t create_handle;
    dxil_value_t raw_buffer_load[2];
    dxil_value_t attribute_at_vertex;
    dxil_value_t sample[3]; /* enum dxil_sample */
    dxil_value_t texture_load[2];
    dxil_value_t sample_compare[2]; /* at the filter's level, at level zero */
    dxil_value_t sample_gradient;
    dxil_value_t gather[2]; /* of i32, of float */
    dxil_value_t gather_compare;
    dxil_type_t type_dimensions;
    dxil_value_t dimensions;
    dxil_value_t level_of_detail;
    dxil_value_t texture_store[2]; /* of i32, of float */
    dxil_value_t raw_buffer_store[2];
    dxil_value_t atomic;
    dxil_value_t atomic_compare_exchange;
    dxil_value_t stream[2]; /* a vertex given, a strip ended */
    dxil_value_t patch[3];  /* a point's output read, a patch's number read, and written */
} dxil_shader_ops_t;

void dxil_shader_ops_init(dxil_shader_ops_t* ops, dxil_module_t* module);

/* Column @column of row @row (counted from the element's own first) of input @element, which
 * is of @type (enum dxil_signature_type): an i32 or a float. DXIL_NONE if it cannot be made. */
dxil_value_t dxil_shader_load_input(dxil_module_t* module, dxil_shader_ops_t* ops, unsigned type,
                                    unsigned element, unsigned row, unsigned column);

/* A pixel shader's float input @element as it is at vertex @vertex (0 to 2) of the triangle,
 * not interpolated: the element has to be one that is not (DXIL_INTERPOLATION_CONSTANT). The
 * weights to combine the three with are the input SV_Barycentrics. */
dxil_value_t dxil_shader_attribute_at_vertex(dxil_module_t* module, dxil_shader_ops_t* ops,
                                             unsigned element, unsigned row, unsigned column,
                                             unsigned vertex);

/* @value into that column of output @element */
void dxil_shader_store_output(dxil_module_t* module, dxil_shader_ops_t* ops, unsigned type,
                              unsigned element, unsigned row, unsigned column,
                              dxil_value_t value);
/* The same with a row the shader works out, an i32 value */
void dxil_shader_store_output_at(dxil_module_t* module, dxil_shader_ops_t* ops, unsigned type,
                                 unsigned element, dxil_value_t row, unsigned column,
                                 dxil_value_t value);

/* The handle of resource @range (its place among the shader's resources of that class: enum
 * dxil_resource_class), which is in register @index. Made where it is asked for: once, in
 * the function's first block, is how a shader has it. */
enum dxil_resource_class {
    DXIL_RESOURCE_CLASS_SRV = 0,
    DXIL_RESOURCE_CLASS_UAV = 1,
    DXIL_RESOURCE_CLASS_CBV = 2,
    DXIL_RESOURCE_CLASS_SAMPLER = 3
};
dxil_value_t dxil_shader_create_handle(dxil_module_t* module, dxil_shader_ops_t* ops,
                                       unsigned resource_class, unsigned range, unsigned index);

/* Up to four 32-bit values (@mask: a bit each, from the first) read from the raw buffer
 * @handle at byte @offset (an i32), as i32 or as float (@type: enum dxil_signature_type).
 * What it gives is one value of several members: dxil_inst_extract takes value n out as
 * member n. Past the buffer's end it reads zeros. */
dxil_value_t dxil_shader_raw_buffer_load(dxil_module_t* module, dxil_shader_ops_t* ops,
                                         unsigned type, dxil_value_t handle,
                                         dxil_value_t offset, unsigned mask);

/* Which of its class resource @index of @shader is, counted from 0: what
 * dxil_shader_create_handle takes as @range. The classes are numbered apart, each in the
 * order of the shader's resources. */
unsigned dxil_shader_resource_range(const dxil_validation_t* shader, unsigned index);
unsigned dxil_shader_resource_class(const dxil_resource_binding_t* resource);

/* A texture of floats sampled: with the filter's own choice of level (a pixel shader's
 * alone, as it takes the level from how the coordinates change between pixels), with that
 * choice moved by @extra, or at level @extra. @coordinates: four, DXIL_NONE those the
 * texture's kind has not; @offsets: three, whole texels and constants, DXIL_NONE likewise.
 * Gives a value of four floats and a status: dxil_inst_extract takes component n as member
 * n. */
enum dxil_sample { DXIL_SAMPLE = 0, DXIL_SAMPLE_BIAS = 1, DXIL_SAMPLE_LEVEL = 2 };
dxil_value_t dxil_shader_sample(dxil_module_t* module, dxil_shader_ops_t* ops,
                                enum dxil_sample how, dxil_value_t texture,
                                dxil_value_t sampler, const dxil_value_t* coordinates,
                                const dxil_value_t* offsets, dxil_value_t extra);

/* A texture sampled and each texel compared with @reference before the filter, through a
 * sampler that compares: at the level the filter works out (a pixel shader's), or with
 * @level_zero at the first level. Coordinates and offsets as dxil_shader_sample. The first
 * of the four values is the result. */
dxil_value_t dxil_shader_sample_compare(dxil_module_t* module, dxil_shader_ops_t* ops,
                                        int level_zero, dxil_value_t texture,
                                        dxil_value_t sampler, const dxil_value_t* coordinates,
                                        const dxil_value_t* offsets, dxil_value_t reference);

/* A texture sampled at the level its coordinates' given rates of change across the screen
 * make (@ddx, @ddy: three each, DXIL_NONE those the texture's kind has not). @least_level:
 * DXIL_NONE for none. */
dxil_value_t dxil_shader_sample_gradient(dxil_module_t* module, dxil_shader_ops_t* ops,
                                         dxil_value_t texture, dxil_value_t sampler,
                                         const dxil_value_t* coordinates,
                                         const dxil_value_t* offsets, const dxil_value_t* ddx,
                                         const dxil_value_t* ddy, dxil_value_t least_level);

/* The four texels a filter would mix at @coordinates, one channel (0 to 3) of each: of a
 * texture of floats or of integers (@type: enum dxil_signature_type). @offsets: two, and
 * they need not be constants. With @reference not DXIL_NONE each texel is compared with it
 * instead (a sampler that compares, floats only, the channel not used). */
dxil_value_t dxil_shader_gather(dxil_module_t* module, dxil_shader_ops_t* ops, unsigned type,
                                dxil_value_t texture, dxil_value_t sampler,
                                const dxil_value_t* coordinates, const dxil_value_t* offsets,
                                unsigned channel, dxil_value_t reference);

/* A texture's size at @level: four i32, the width, the height, the depth or the layers, and
 * how many levels it has (of a multisampled texture, how many samples). */
dxil_value_t dxil_shader_dimensions(dxil_module_t* module, dxil_shader_ops_t* ops,
                                    dxil_value_t texture, dxil_value_t level);

/* The level a sample at @coordinates (three, DXIL_NONE those there are not) would be taken
 * from, a float: @clamped to the levels the texture has, or as worked out. A pixel
 * shader's. */
dxil_value_t dxil_shader_level_of_detail(dxil_module_t* module, dxil_shader_ops_t* ops,
                                         dxil_value_t texture, dxil_value_t sampler,
                                         const dxil_value_t* coordinates, int clamped);

/* One texel of a texture read without a sampler: at whole coordinates (three, DXIL_NONE those
 * the texture's kind has not; a layered texture's layer is one of them), from level
 * @level_or_sample of its levels, or sample @level_or_sample of a multisampled texture's
 * texel (DXIL_NONE for a texture the shader writes, which is read at its one level). As i32
 * or as float (@type: enum dxil_signature_type), by what the texture holds.
 * Gives four values and a status, as a sample does. Outside the texture it reads zeros. */
dxil_value_t dxil_shader_texture_load(dxil_module_t* module, dxil_shader_ops_t* ops,
                                      unsigned type, dxil_value_t texture,
                                      dxil_value_t level_or_sample,
                                      const dxil_value_t* coordinates);

/* Up to four 32-bit values (i32 or float by @type; @mask says which of @values, from the
 * first on) written to a raw buffer the shader writes, from byte @offset on. */
dxil_value_t dxil_shader_raw_buffer_store(dxil_module_t* module, dxil_shader_ops_t* ops,
                                          unsigned type, dxil_value_t handle,
                                          dxil_value_t offset, const dxil_value_t* values,
                                          unsigned mask);

/* An input as one of the vertices a geometry shader is given has it. */
dxil_value_t dxil_shader_load_input_of_vertex(dxil_module_t* module, dxil_shader_ops_t* ops,
                                              unsigned type, unsigned element, unsigned row,
                                              unsigned column, unsigned vertex);

/* A parameter of control point @point of a patch, a float: the input @element of a hull or
 * domain shader, or (@written) the output of a hull shader's, which its function for the whole
 * patch can read. @row and @point: i32 values. */
dxil_value_t dxil_shader_load_point(dxil_module_t* module, dxil_shader_ops_t* ops, int written,
                                    unsigned element, dxil_value_t row, unsigned column,
                                    dxil_value_t point);

/* A float of the patch's: read (@value DXIL_NONE: a domain shader), or @value put there (a hull
 * shader's function for the whole patch) */
dxil_value_t dxil_shader_patch_constant(dxil_module_t* module, dxil_shader_ops_t* ops,
                                        unsigned element, unsigned row, unsigned column,
                                        dxil_value_t value);

/* A geometry shader's: the outputs as they stand are a vertex given (@end_strip 0), or the
 * strip of vertices given so far is ended. The first stream. */
dxil_value_t dxil_shader_stream(dxil_module_t* module, dxil_shader_ops_t* ops, int end_strip);

/* A 32-bit word of something the shader writes changed in one step that nothing else's can
 * fall inside, and the word as it was given back. @coordinates: three, DXIL_NONE those the
 * resource has not (a raw buffer's one is the byte). */
enum dxil_atomic {
    DXIL_ATOMIC_ADD = 0,
    DXIL_ATOMIC_AND = 1,
    DXIL_ATOMIC_OR = 2,
    DXIL_ATOMIC_XOR = 3,
    DXIL_ATOMIC_SIGNED_MIN = 4,
    DXIL_ATOMIC_SIGNED_MAX = 5,
    DXIL_ATOMIC_UNSIGNED_MIN = 6,
    DXIL_ATOMIC_UNSIGNED_MAX = 7,
    DXIL_ATOMIC_EXCHANGE = 8
};
dxil_value_t dxil_shader_atomic(dxil_module_t* module, dxil_shader_ops_t* ops,
                                dxil_value_t handle, enum dxil_atomic operation,
                                const dxil_value_t* coordinates, dxil_value_t value);

/* The same, the word made @value only if it is @compare. */
dxil_value_t dxil_shader_atomic_compare_exchange(dxil_module_t* module, dxil_shader_ops_t* ops,
                                                 dxil_value_t handle,
                                                 const dxil_value_t* coordinates,
                                                 dxil_value_t compare, dxil_value_t value);

/* One texel of a texture the shader writes: four values (i32 or float by @type) at whole
 * coordinates (three, DXIL_NONE those the texture's kind has not). */
dxil_value_t dxil_shader_texture_store(dxil_module_t* module, dxil_shader_ops_t* ops,
                                       unsigned type, dxil_value_t texture,
                                       const dxil_value_t* coordinates,
                                       const dxil_value_t* values);

/* The module's metadata for @shader, whose code is @entry (a defined function): the versions,
 * the shader model, the entry point with its signatures and its resources. @patch_entry: a hull
 * shader's function for the whole patch, DXIL_NONE for the others. Returns 0 if it
 * cannot be given, which for now includes a resource that is not a raw buffer to read, a
 * texture to read or a sampler. */
int dxil_shader_metadata(dxil_module_t* module, dxil_value_t entry, dxil_value_t patch_entry,
                         const dxil_validation_t* shader);

/* The container of @shader with @module as its code: the feature flags, both signatures, the
 * validation data and the module, each written where it stays, then the digest. Returns the
 * container's size, 0 if it does not fit @capacity or a part cannot be made. */
size_t dxil_shader_write(void* out, size_t capacity, const dxil_validation_t* shader,
                         dxil_module_t* module);

RETRO_END_DECLS

#endif
