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
} dxil_shader_ops_t;

void dxil_shader_ops_init(dxil_shader_ops_t* ops, dxil_module_t* module);

/* Column @column of row @row (counted from the element's own first) of input @element, which
 * is of @type (enum dxil_signature_type): an i32 or a float. DXIL_NONE if it cannot be made. */
dxil_value_t dxil_shader_load_input(dxil_module_t* module, dxil_shader_ops_t* ops, unsigned type,
                                    unsigned element, unsigned row, unsigned column);

/* @value into that column of output @element */
void dxil_shader_store_output(dxil_module_t* module, dxil_shader_ops_t* ops, unsigned type,
                              unsigned element, unsigned row, unsigned column,
                              dxil_value_t value);

/* The module's metadata for @shader, whose code is @entry (a defined function): the versions,
 * the shader model, the entry point and its signatures. Returns 0 if it cannot be given, which
 * for now includes a shader with resources. */
int dxil_shader_metadata(dxil_module_t* module, dxil_value_t entry,
                         const dxil_validation_t* shader);

/* The container of @shader with @module as its code: the feature flags, both signatures, the
 * validation data and the module, each written where it stays, then the digest. Returns the
 * container's size, 0 if it does not fit @capacity or a part cannot be made. */
size_t dxil_shader_write(void* out, size_t capacity, const dxil_validation_t* shader,
                         dxil_module_t* module);

RETRO_END_DECLS

#endif
