/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Whole DXIL shaders: the renderer's own vertex and pixel shader, each as the container
 * Direct3D 12 takes. Checked here: the container holds together (its digest, its parts in the
 * order the compiler has them, the program header), building it in place gives the same bytes
 * as copying the parts in, the module in it is a bitstream that walks to its end with the
 * blocks expected, and too little room anywhere is refused with nothing written past the
 * buffer. With a directory as argument the two modules are written out for llvm-dis and the two
 * containers for dxil-spirv (the DXIL reader of vkd3d-proton, a second implementation that
 * takes the container whole: parts, signatures, metadata and code): run.sh runs each where it
 * is installed and looks for the lines the shaders have to come out as, and gives both
 * containers to Microsoft's validator where that is to be had (tools/dxil_validate.c).
 * Whether Direct3D 12 itself takes them is not checked here: that needs Windows. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "shader_recompiler/backend/dxil/dxil_container.h"
#include "shader_recompiler/backend/dxil/dxil_host.h"

#include "dxil_bitcode_walk.h"

static int failures;

static void check(int ok, const char* what) {
    if (!ok) {
        printf("dxil_shader_test: %s\n", what);
        failures++;
    }
}

static unsigned long word_at(const unsigned char* in, size_t at) {
    return (unsigned long)in[at] | (unsigned long)in[at + 1] << 8 |
           (unsigned long)in[at + 2] << 16 | (unsigned long)in[at + 3] << 24;
}

static void* memory(size_t size) {
    void* const got = malloc(size ? size : 1);
    if (!got) {
        printf("dxil_shader_test: no memory\n");
        exit(1);
    }
    return got;
}

static size_t build(int pixel, void* out, size_t capacity, void* scratch, size_t scratch_size) {
    static const uint32_t colour[4] = {0x3e800000u, 0x3f000000u, 0x3f400000u, 0x3f800000u};
    if (pixel) {
        return dxil_host_colour_pixel(out, capacity, scratch, scratch_size, colour);
    }
    return dxil_host_fullscreen_vertex(out, capacity, scratch, scratch_size);
}

static void shader(int pixel, const char* dir, const char* file, const char* container) {
    static const unsigned long fourccs[5] = {
        DXIL_PART_FEATURES, DXIL_PART_INPUT_SIGNATURE, DXIL_PART_OUTPUT_SIGNATURE,
        DXIL_PART_VALIDATION, DXIL_PART_DXIL};
    static unsigned char out[4096];
    static unsigned char copied[4096];
    const size_t scratch_size = dxil_host_scratch_size();
    void* const scratch = memory(scratch_size);
    dxil_part_t parts[5];
    unsigned char* exact;
    const unsigned char* program;
    unsigned long bitcode_size;
    walk_t walk;
    size_t size;
    size_t again;
    size_t n;
    unsigned i;

    memset(out, 0xee, sizeof(out));
    size = build(pixel, out, sizeof(out), scratch, scratch_size);
    check(size != 0 && (size & 3) == 0, "the shader is built");
    if (size == 0) {
        free(scratch);
        return;
    }
    check(out[size] == 0xee, "nothing is written past the container");
    check(dxil_container_valid(out, size), "the container's digest and offsets hold");
    check(save(dir, container, out, size), "the container is written out for dxil-spirv");
    check(word_at(out, 28) == 5, "five parts");
    for (i = 0; i < 5; i++) {
        const unsigned long at = word_at(out, DXIL_CONTAINER_HEADER_SIZE + i * 4);
        check(word_at(out, at) == fourccs[i], "the parts in the compiler's order");
        parts[i].fourcc = (uint32_t)fourccs[i];
        parts[i].data = out + at + 8;
        parts[i].size = (uint32_t)word_at(out, at + 4);
    }
    check(parts[0].size == 8 && word_at(out, 52 + 8) == 0 && word_at(out, 52 + 12) == 0,
          "no optional feature is asked for");

    /* The program header, and the module after it */
    program = (const unsigned char*)parts[4].data;
    bitcode_size = word_at(program, 20);
    check(word_at(program, 0) == ((pixel ? 0ul : 1ul) << 16 | 6ul << 4 | 2ul),
          "the program's kind and shader model");
    check(word_at(program, 4) == parts[4].size / 4 && word_at(program, 12) == 0x102ul &&
              word_at(program, 16) == 16 && bitcode_size + 24 == parts[4].size,
          "the program header's sizes and DXIL 1.2");
    check(walk_module(program + 24, bitcode_size, &walk), "the module walks to its end");
    check(walk.blocks[9] == 1 && walk.blocks[10] == 1, "the attributes' two blocks");
    /* A group and a list for each: the vertex shader's loadInput and storeOutput differ */
    check(walk.records[10] == (pixel ? 1u : 2u) && walk.records[9] == (pixel ? 1u : 2u),
          "one attribute list for each combination in use");
    check(walk.blocks[12] == 1 && walk.blocks[15] == 1, "one body, one block of metadata");

    /* Built in place and copied in part by part are the same container */
    again = dxil_container_write(copied, sizeof(copied), parts, 5);
    check(again == size && memcmp(out, copied, size) == 0,
          "in place and copied give the same bytes");

    /* Building it again in the same scratch gives the same bytes */
    memset(copied, 0, sizeof(copied));
    again = build(pixel, copied, sizeof(copied), scratch, scratch_size);
    check(again == size && memcmp(out, copied, size) == 0, "the same bytes every time");

    /* Too little room, whichever part it runs out in: refused, and the sanitizer sees to it
     * that nothing is written past the buffer */
    for (n = 0; n < size; n += (n < 64 || n + 64 > size) ? 1 : 13) {
        exact = (unsigned char*)memory(n);
        if (build(pixel, exact, n, scratch, scratch_size) != 0) {
            printf("dxil_shader_test: built into %lu bytes of %lu\n", (unsigned long)n,
                   (unsigned long)size);
            failures++;
        }
        free(exact);
    }
    exact = (unsigned char*)memory(size);
    check(build(pixel, exact, size, scratch, scratch_size) == size &&
              memcmp(exact, out, size) == 0,
          "exactly enough room is enough");
    free(exact);
    check(build(pixel, copied, sizeof(copied), scratch, scratch_size - 1) == 0,
          "too little scratch memory is refused");

    /* For llvm-dis: the module alone, its data layout as LLVM takes it */
    memcpy(copied, program + 24, bitcode_size);
    check(for_llvm(copied, bitcode_size), "the data layout is where it is looked for");
    check(save(dir, file, copied, bitcode_size), "the module is written out for llvm-dis");
    free(scratch);
}

int main(int argc, char** argv) {
    const char* const dir = argc > 1 ? argv[1] : NULL;
    shader(0, dir, "fullscreen_vs.bc", "fullscreen_vs.dxil");
    shader(1, dir, "colour_ps.bc", "colour_ps.dxil");
    if (failures) {
        return 1;
    }
    printf("dxil_shader_test: ok\n");
    return 0;
}
