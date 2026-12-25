/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The signature and validation parts of a DXIL container, byte for byte against the layout
 * DirectXShaderCompiler's headers give (DxilContainer.h, DxilPipelineStateValidation.h), for a
 * vertex shader with a position and a texture coordinate in and out, and a pixel shader with a
 * resource. The expected bytes are that layout read by hand. Microsoft's validator, which
 * makes these parts itself from a module and compares, is run on whole shaders where it is
 * to be had (run.sh, dxil_shader_test). */

#include <stdio.h>
#include <string.h>

#include "shader_recompiler/backend/dxil/dxil_parts.h"

static int failures;

static void check(int ok, const char* what) {
    if (!ok) {
        printf("dxil_parts_test: %s\n", what);
        failures++;
    }
}

static unsigned long word_at(const unsigned char* in, size_t at) {
    return (unsigned long)in[at] | (unsigned long)in[at + 1] << 8 |
           (unsigned long)in[at + 2] << 16 | (unsigned long)in[at + 3] << 24;
}

static dxil_signature_element_t element(const char* name, unsigned index, unsigned semantic,
                                        unsigned row, unsigned columns, unsigned used,
                                        unsigned interpolation) {
    dxil_signature_element_t e;
    memset(&e, 0, sizeof(e));
    e.name = name;
    e.index = index;
    e.semantic = (uint8_t)semantic;
    e.type = DXIL_SIGNATURE_FLOAT32;
    e.interpolation = (uint8_t)interpolation;
    e.row = (uint8_t)row;
    e.columns = (uint8_t)columns;
    e.used = (uint8_t)used;
    return e;
}

int main(void) {
    static unsigned char out[512];
    dxil_signature_element_t in[2];
    dxil_signature_element_t outs[2];
    dxil_resource_binding_t resource;
    dxil_validation_t v;
    size_t size;
    unsigned i;

    in[0] = element("POSITION", 0, DXIL_SEMANTIC_ARBITRARY, 0, 3, 7, 0);
    in[1] = element("TEXCOORD", 0, DXIL_SEMANTIC_ARBITRARY, 1, 2, 3, 0);
    outs[0] = element("SV_Position", 0, DXIL_SEMANTIC_POSITION, 0, 4, 0xf,
                      DXIL_INTERPOLATION_LINEAR_NOPERSPECTIVE);
    outs[1] = element("TEXCOORD", 0, DXIL_SEMANTIC_ARBITRARY, 1, 2, 1, DXIL_INTERPOLATION_LINEAR);

    /* The input signature */
    memset(out, 0xee, sizeof(out));
    size = dxil_signature_write(out, sizeof(out), in, 2, 0);
    check(size == 92, "inputs: 8 + 2 * 32 + two names of nine bytes, padded");
    check(word_at(out, 0) == 2 && word_at(out, 4) == 8, "inputs: the count and where they start");
    check(word_at(out, 8) == 0 && word_at(out, 12) == 72 && word_at(out, 16) == 0 &&
              word_at(out, 20) == 0 && word_at(out, 24) == 3 && word_at(out, 28) == 0,
          "inputs: the position's stream, name, index, system value, type and register");
    check(out[32] == 7 && out[33] == 7 && out[34] == 0 && out[35] == 0 && word_at(out, 36) == 0,
          "inputs: the position's mask, what is read of it, and the precision");
    check(word_at(out, 44) == 81 && word_at(out, 60) == 1 && out[64] == 3 && out[65] == 3,
          "inputs: the texture coordinate");
    check(memcmp(out + 72, "POSITION\0TEXCOORD\0\0\0", 20) == 0, "inputs: the names and padding");
    check(out[92] == 0xee, "inputs: nothing written past the part");

    /* The output signature: a system value, and a column that is never written */
    size = dxil_signature_write(out, sizeof(out), outs, 2, 1);
    check(size == 96, "outputs: the size");
    check(word_at(out, 20) == 1 && out[32] == 0xf && out[33] == 0,
          "outputs: the position is a system value, all of it written");
    /* Of the register's four columns: the second, and the two that are not the element's */
    check(out[64] == 3 && out[65] == 0xe,
          "outputs: all of the coordinate's register but its first column never written");
    check(memcmp(out + 72, "SV_Position\0TEXCOORD\0\0\0\0", 24) == 0, "outputs: the names");

    /* A name used twice is kept once */
    in[1].name = "POSITION";
    in[1].index = 1;
    size = dxil_signature_write(out, sizeof(out), in, 2, 0);
    check(size == 84 && word_at(out, 12) == 72 && word_at(out, 44) == 72 && word_at(out, 48) == 1,
          "a name shared by two elements is kept once");
    in[1].name = "TEXCOORD";
    in[1].index = 0;

    /* Given out of order, the part has them by register all the same */
    {
        dxil_signature_element_t swapped[2];
        static unsigned char ordered[256];
        size_t ordered_size;
        swapped[0] = in[1];
        swapped[1] = in[0];
        ordered_size = dxil_signature_write(ordered, sizeof(ordered), in, 2, 0);
        size = dxil_signature_write(out, sizeof(out), swapped, 2, 0);
        check(size == ordered_size && word_at(out, 8 + 20) == 0 && word_at(out, 40 + 20) == 1,
              "elements given out of order are written by register");
        /* Their names are kept in the order given, so only the names' places differ */
        check(word_at(out, 8 + 4) == 81 && word_at(out, 40 + 4) == 72 &&
                  memcmp(out + 72, "TEXCOORD\0POSITION\0\0\0", 20) == 0,
              "and each still has its own name");
    }

    /* An element in no register: last in the part, its register all ones, its columns
     * counted from the first */
    {
        dxil_signature_element_t mixed[2];
        dxil_validation_t w;
        mixed[0] = element("SV_Barycentrics", 0, DXIL_SEMANTIC_BARYCENTRICS, 0, 3, 6,
                           DXIL_INTERPOLATION_LINEAR);
        mixed[0].no_register = 1;
        mixed[1] = element("TEXCOORD", 0, DXIL_SEMANTIC_ARBITRARY, 2, 4, 1,
                           DXIL_INTERPOLATION_CONSTANT);
        size = dxil_signature_write(out, sizeof(out), mixed, 2, 0);
        check(size != 0 && word_at(out, 8 + 20) == 2 && word_at(out, 40 + 20) == 0xfffffffful &&
                  word_at(out, 40 + 12) == 23 && out[40 + 24] == 7 && out[40 + 25] == 6,
              "an element in no register comes last, with its mask from the first column");
        memset(&w, 0, sizeof(w));
        w.kind = DXIL_SHADER_PIXEL;
        w.inputs = mixed;
        w.input_count = 2;
        w.outputs = outs;
        w.output_count = 1;
        size = dxil_validation_write(out, sizeof(out), &w);
        /* Three rows of inputs, the parameter's: the weights take none */
        check(size != 0 && out[35] == 3, "an element in no register adds no row");
    }

    /* What is not a signature */
    check(dxil_signature_write(out, 91, in, 2, 0) == 0, "too small a buffer is refused");
    check(dxil_signature_write(out, sizeof(out), in, 0, 0) == 8 && word_at(out, 0) == 0,
          "no elements is a header alone");
    in[0].columns = 3;
    in[0].first_column = 2;
    check(dxil_signature_write(out, sizeof(out), in, 2, 0) == 0, "columns past the fourth");
    in[0].first_column = 0;
    in[0].type = 0;
    check(dxil_signature_write(out, sizeof(out), in, 2, 0) == 0, "no type");
    in[0].type = DXIL_SIGNATURE_FLOAT32;

    /* The validation data of the vertex shader */
    memset(&v, 0, sizeof(v));
    v.kind = DXIL_SHADER_VERTEX;
    v.inputs = in;
    v.input_count = 2;
    v.outputs = outs;
    v.output_count = 2;
    memset(out, 0xee, sizeof(out));
    size = dxil_validation_write(out, sizeof(out), &v);
    check(size == 200, "validation: the size");
    check(word_at(out, 0) == 48, "validation: the runtime info's size");
    check(word_at(out, 40) == 0 && word_at(out, 44) == 0 && word_at(out, 48) == 0,
          "validation: no thread counts, a compute shader's");
    check(out[4] == 1, "validation: a position is written");
    check(word_at(out, 20) == 0 && word_at(out, 24) == 0xfffffffful, "validation: any lane count");
    check(out[28] == 1 && out[29] == 0, "validation: a vertex shader, no view id");
    check(out[32] == 2 && out[33] == 2 && out[34] == 0 && out[35] == 2 && out[36] == 2 &&
              out[37] == 0,
          "validation: two inputs and outputs, two rows each");
    check(word_at(out, 52) == 0, "validation: no resources");
    check(word_at(out, 56) == 20 && memcmp(out + 60, "\0POSITION\0TEXCOORD\0\0", 20) == 0,
          "validation: the string table, the empty string first, a name once");
    check(word_at(out, 80) == 4, "validation: four semantic indices");
    check(word_at(out, 100) == 16, "validation: an element's size");
    /* The position in: name at 1, index 0, one row, row 0, three columns allocated, arbitrary,
     * float */
    check(word_at(out, 104) == 1 && word_at(out, 108) == 0 && out[112] == 1 && out[113] == 0 &&
              out[114] == (3 | 1 << 6) && out[115] == 0 && out[116] == 3 && out[117] == 0,
          "validation: the position in");
    check(word_at(out, 120) == 10 && word_at(out, 124) == 1 && out[129] == 1 &&
              out[130] == (2 | 1 << 6),
          "validation: the coordinate in");
    check(word_at(out, 136) == 0 && word_at(out, 140) == 2 && out[146] == (4 | 1 << 6) &&
              out[147] == DXIL_SEMANTIC_POSITION && out[149] == 4,
          "validation: the position out has no name of its own, and its interpolation");
    check(word_at(out, 152) == 10 && out[161] == 1 && out[165] == 2,
          "validation: the coordinate out shares the name");
    /* Inputs read: row 0 columns 0 to 2, row 1 columns 0 and 1. Outputs written: row 0 all,
     * row 1 column 0. */
    for (i = 0; i < 8; i++) {
        const unsigned long want = (i < 3 || i == 4 || i == 5) ? 0x1ful : 0;
        if (word_at(out, 168 + i * 4) != want) {
            printf("dxil_parts_test: validation: what depends on input component %u\n", i);
            failures++;
        }
    }
    check(out[200] == 0xee, "validation: nothing written past the part");

    /* The dependencies as the shader's maker states them, in place of every one on every
     * other; and the columns used counted from the element's first */
    {
        static const uint32_t stated[8] = {0x11, 0, 0x02, 0, 0, 0x30, 0, 0};
        uint32_t table[DXIL_DEPENDENCY_WORDS_MAX];
        unsigned input_components = 0;
        unsigned output_components = 0;
        v.dependencies = stated;
        check(dxil_validation_dependencies(&v, table, &input_components,
                                           &output_components) == 8 &&
                  input_components == 8 && output_components == 8 &&
                  memcmp(table, stated, sizeof(stated)) == 0,
              "dependencies: as stated");
        size = dxil_validation_write(out, sizeof(out), &v);
        check(size == 200 && word_at(out, 168) == 0x11 && word_at(out, 176) == 0x02 &&
                  word_at(out, 188) == 0x30 && word_at(out, 196) == 0,
              "dependencies: written as stated");
        v.dependencies = NULL;
        /* Columns 2 and 3 of row 0, the first of them read: component 2 alone */
        in[0].first_column = 2;
        in[0].columns = 2;
        in[0].used = 1;
        check(dxil_validation_dependencies(&v, table, &input_components,
                                           &output_components) == 8 &&
                  table[0] == 0 && table[1] == 0 && table[2] == 0x1f && table[3] == 0,
              "dependencies: a column used is counted from the element's first");
        check(dxil_signature_write(out, sizeof(out), in, 2, 0) != 0 && out[32] == 0xc &&
                  out[33] == 0x4,
              "inputs: the mask and what is read of an element that starts at column 2");
        in[0].first_column = 0;
        in[0].columns = 3;
        in[0].used = 7;
    }
    check(dxil_validation_write(out, 199, &v) == 0, "validation: too small a buffer is refused");

    /* A pixel shader: a resource, depth written, no inputs to depend on */
    resource.type = DXIL_RESOURCE_SRV_TYPED;
    resource.space = 0;
    resource.lower = 3;
    resource.upper = 3;
    resource.kind = DXIL_RESOURCE_KIND_TEXTURE_2D;
    resource.flags = 0;
    outs[0] = element("SV_Target", 0, DXIL_SEMANTIC_TARGET, 0, 4, 0xf, 0);
    v.kind = DXIL_SHADER_PIXEL;
    v.inputs = NULL;
    v.input_count = 0;
    v.output_count = 1;
    v.resources = &resource;
    v.resource_count = 1;
    v.depth_output = 1;
    size = dxil_validation_write(out, sizeof(out), &v);
    /* 4 + 48 + 4, 4 + 24 for the resource, 4 + 4 of strings, 4 + 4 of indices, 4 + 16 */
    check(size == 120, "pixel: the size");
    check(out[4] == 1 && out[5] == 0 && out[28] == 0, "pixel: depth written, a pixel shader");
    check(word_at(out, 52) == 1 && word_at(out, 56) == 24 &&
              word_at(out, 60) == DXIL_RESOURCE_SRV_TYPED && word_at(out, 64) == 0 &&
              word_at(out, 68) == 3 && word_at(out, 72) == 3 &&
              word_at(out, 76) == DXIL_RESOURCE_KIND_TEXTURE_2D && word_at(out, 80) == 0,
          "pixel: the resource");
    check(word_at(out, 84) == 4 && word_at(out, 88) == 0, "pixel: an empty string table");
    check(out[115] == DXIL_SEMANTIC_TARGET, "pixel: the target");
    v.kind = (enum dxil_shader_kind)6;
    check(dxil_validation_write(out, sizeof(out), &v) == 0, "a stage there is none of is refused");
    {
        /* A hull shader's outputs for a triangle: three edges below each other in the last
         * column, the inside, and four numbers. Each row is an element of its own in the
         * signature part, with the next index, and one element in the validation data. */
        dxil_signature_element_t patches[3];
        patches[0] = element("SV_TessFactor", 0, DXIL_SEMANTIC_TESS_FACTOR, 0, 1, 1, 0);
        patches[0].first_column = 3;
        patches[0].more_rows = 2;
        patches[1] = element("SV_InsideTessFactor", 0, DXIL_SEMANTIC_INSIDE_TESS_FACTOR, 3, 1, 1, 0);
        patches[2] = element("PATCH", 1, DXIL_SEMANTIC_ARBITRARY, 5, 4, 0xf, 0);
        size = dxil_patch_signature_write(out, sizeof(out), patches, 3, 1, 2);
        /* 8, five of 32, 14 + 20 + 6 of names */
        check(size == 208 && word_at(out, 0) == 5, "patch: five rows");
        check(word_at(out, 8 + 32 + 8) == 1 && word_at(out, 8 + 32 + 12) == 13 &&
                  word_at(out, 8 + 32 + 20) == 1 && out[8 + 32 + 24] == 8 &&
                  out[8 + 32 + 25] == 7 && word_at(out, 8 + 32 + 4) == word_at(out, 8 + 4),
              "patch: the second edge");
        check(word_at(out, 8 + 96 + 12) == 14 && word_at(out, 8 + 96 + 20) == 3 &&
                  word_at(out, 8 + 128 + 8) == 1 && word_at(out, 8 + 128 + 20) == 5,
              "patch: the inside, and the numbers");
        v.kind = DXIL_SHADER_HULL;
        v.patches = patches;
        v.patch_count = 3;
        v.tess_domain = 2;
        v.tess_output = 3;
        v.tess_points_in = 3;
        v.tess_points_out = 4;
        size = dxil_validation_write(out, sizeof(out), &v);
        /* The points, what is divided and into what; the registers and elements of the patch */
        check(size != 0 && word_at(out, 4) == 3 && word_at(out, 8) == 4 && word_at(out, 12) == 2 &&
                  word_at(out, 16) == 3 && out[28] == DXIL_SHADER_HULL && out[30] == 6 &&
                  out[34] == 3,
              "hull: what the validation data says of the patch");
        v.kind = DXIL_SHADER_DOMAIN;
        size = dxil_validation_write(out, sizeof(out), &v);
        check(size != 0 && word_at(out, 4) == 3 && out[8] == 0 && word_at(out, 12) == 2,
              "domain: the points, no position, what is divided");
        v.patches = NULL;
        v.patch_count = 0;
    }
    /* A geometry shader: its primitives at the start of the runtime info, the most
     * vertices after the stage */
    v.kind = DXIL_SHADER_GEOMETRY;
    v.geometry_input = 3;
    v.geometry_output = 5;
    v.geometry_max_vertices = 300;
    v.geometry_instances = 1;
    check(dxil_validation_write(out, sizeof(out), &v) != 0 && word_at(out, 4) == 3 &&
              word_at(out, 8) == 5 && word_at(out, 12) == 1 &&
              out[4 + 24] == DXIL_SHADER_GEOMETRY && out[4 + 26] == (300 & 0xff) &&
              out[4 + 27] == (300 >> 8),
          "geometry: the primitives, the one stream, the most vertices");
    /* A compute shader: no signatures, and its group's size at the end of the runtime info */
    v.kind = DXIL_SHADER_COMPUTE;
    v.inputs = NULL;
    v.input_count = 0;
    v.outputs = NULL;
    v.output_count = 0;
    v.group_size[0] = 8;
    v.group_size[1] = 4;
    v.group_size[2] = 2;
    check(dxil_validation_write(out, sizeof(out), &v) != 0 && word_at(out, 0) == 48 &&
              out[4 + 24] == DXIL_SHADER_COMPUTE && word_at(out, 4 + 36) == 8 &&
              word_at(out, 4 + 40) == 4 && word_at(out, 4 + 44) == 2,
          "compute: the stage and the group's size");

    if (failures) {
        return 1;
    }
    printf("dxil_parts_test: ok\n");
    return 0;
}
