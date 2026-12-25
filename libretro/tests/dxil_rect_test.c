/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The shaders that stand between the console's drawing and Direct3D's (dxil_rect.c, and the
 * position's changes in dxil_emit.c): made, with every parameter there can be, and written out
 * for the suite's validator. What they draw is d3d12_draws_test's to look at. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "shader_recompiler/backend/dxil/dxil_emit.h"
#include "shader_recompiler/backend/dxil/dxil_rect.h"
#include "shader_recompiler/backend/dxil/dxil_shader.h"

static int failures;
static unsigned char container[DXIL_RECT_ROOM];

static void check(int ok, const char* what) {
    if (!ok) {
        printf("dxil_rect_test: FAILED: %s\n", what);
        failures++;
    }
}

static void keep(const char* dir, const char* name, size_t size) {
    char path[512];
    FILE* file;
    check(size != 0, name);
    if (!dir || size == 0 || strlen(dir) + strlen(name) + 2 > sizeof(path)) {
        return;
    }
    sprintf(path, "%s/%s", dir, name);
    file = fopen(path, "wb");
    check(file && fwrite(container, 1, size, file) == size, "written out");
    if (file) {
        fclose(file);
    }
}

/* A vertex shader that writes @components of its position, all its changes made. @split: some
 * in one block and the rest in another. */
static size_t changed(unsigned components, int split) {
    static dxil_emit_result_t result;
    dxil_ir_program_t program;
    dxil_ir_node_t nodes[3];
    dxil_ir_block_t blocks[2];
    dxil_ir_inst_t insts[4];
    dxil_ir_value_t args[12];
    dxil_limits_t limits;
    dxil_module_t* module;
    void* storage;
    void* scratch;
    size_t size = 0;
    unsigned i;
    memset(&program, 0, sizeof(program));
    memset(nodes, 0, sizeof(nodes));
    memset(blocks, 0, sizeof(blocks));
    memset(insts, 0, sizeof(insts));
    memset(args, 0, sizeof(args));
    for (i = 0; i < components; i++) {
        insts[i].opcode = DXIL_IR_OP_SetAttribute;
        insts[i].arg_count = 3;
        insts[i].type = DXIL_IR_TYPE_VOID;
        insts[i].first_arg = i * 3;
        args[i * 3].type = DXIL_IR_TYPE_ATTRIBUTE;
        args[i * 3].payload = DXIL_IR_ATTRIBUTE_POSITION0;
        args[i * 3 + 1].type = DXIL_IR_TYPE_F32;
        args[i * 3 + 1].payload = 0x3f000000u + i;
        args[i * 3 + 2].type = DXIL_IR_TYPE_U32;
        args[i * 3 + 2].payload = i;
    }
    blocks[0].inst_count = split ? 1 : components;
    blocks[1].first_inst = 1;
    blocks[1].inst_count = components - 1;
    nodes[0].type = DXIL_IR_NODE_BLOCK;
    nodes[1].type = split ? DXIL_IR_NODE_BLOCK : DXIL_IR_NODE_RETURN;
    nodes[1].block = split ? 1 : 0;
    nodes[2].type = DXIL_IR_NODE_RETURN;
    program.stage = DXIL_SHADER_VERTEX;
    program.nodes = nodes;
    program.node_count = split ? 3 : 2;
    program.blocks = blocks;
    program.block_count = split ? 2 : 1;
    program.insts = insts;
    program.inst_count = components;
    program.args = args;
    program.arg_count = components * 3;
    program.user_data_buffer = DXIL_IR_NO_BUFFER;
    program.position_changes =
        DXIL_IR_POSITION_DEPTH_FROM_MINUS_W | DXIL_IR_POSITION_WINDOW | DXIL_IR_POSITION_TURN_Y;
    program.position_buffer = 3;
    dxil_emit_limits(&program, &limits);
    storage = malloc(dxil_module_storage(&limits));
    scratch = malloc(dxil_emit_scratch_size(&program));
    module = storage ? dxil_module_init(storage, dxil_module_storage(&limits), &limits) : NULL;
    if (module && scratch &&
        dxil_emit(&program, module, scratch, dxil_emit_scratch_size(&program), &result)) {
        check(result.shader.resource_count == 1 && result.resources[0].lower == 3,
              "the window's buffer is the shader's");
        size = dxil_shader_write(container, sizeof(container), &result.shader, module);
    }
    free(scratch);
    free(storage);
    return size;
}

/* @indices: 1 the layer's, 2 the viewport's */
static size_t between(enum dxil_rect_kind kind, uint32_t written, uint32_t read, unsigned clips,
                      unsigned culls, unsigned indices) {
    dxil_rect_t rect;
    rect.kind = kind;
    rect.written = written;
    rect.read = read;
    rect.clip_count = (uint8_t)clips;
    rect.cull_count = (uint8_t)culls;
    rect.has_layer = (uint8_t)(indices & 1u);
    rect.has_viewport = (uint8_t)(indices >> 1);
    return dxil_rect_geometry(container, sizeof(container), &rect);
}

int main(int argc, char** argv) {
    const char* const dir = argc > 1 ? argv[1] : NULL;
    keep(dir, "rect_gs.dxil", between(DXIL_RECT_RECTANGLE, 0x7u, 0x5u, 0, 0, 0));
    keep(dir, "missing_gs.dxil", between(DXIL_RECT_TRIANGLE, 0x3u, 0x12u, 0, 0, 0));
    keep(dir, "missing_line_gs.dxil", between(DXIL_RECT_LINE, 0x3u, 0x12u, 1, 0, 1));
    keep(dir, "missing_point_gs.dxil", between(DXIL_RECT_POINT, 0x3u, 0x12u, 0, 8, 2));
    keep(dir, "position_gs.dxil", between(DXIL_RECT_RECTANGLE, 0, 0, 0, 0, 0));
    keep(dir, "distances_gs.dxil", between(DXIL_RECT_RECTANGLE, 1, 1, 5, 2, 3));
    check(between(DXIL_RECT_RECTANGLE, 1, 1, 5, 4, 0) == 0, "more distances than there can be");
    /* The most a pixel shader reads here: 31 registers beside the position's */
    check(between(DXIL_RECT_RECTANGLE, 0x7fffffffu, 0x7fffffffu, 0, 0, 0) != 0,
          "with every parameter");
    keep(dir, "changed_vs.dxil", changed(4, 0));
    keep(dir, "changed_part_vs.dxil", changed(2, 0));
    check(changed(4, 1) == 0, "a position set in two blocks is refused, not written in part");
    if (failures) {
        return 1;
    }
    printf("dxil_rect_test: ok\n");
    return 0;
}
