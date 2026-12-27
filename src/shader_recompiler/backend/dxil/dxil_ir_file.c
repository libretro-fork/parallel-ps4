/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <string.h>

#include "shader_recompiler/backend/dxil/dxil_ir_file.h"

/* "PS4IRFLT" */
static const uint8_t dxil_ir_file_magic[8] = {'P', 'S', '4', 'I', 'R', 'F', 'L', 'T'};

typedef struct dxil_ir_file_header {
    uint8_t magic[8];
    uint32_t version;
    uint32_t stage;
    uint32_t node_count;
    uint32_t block_count;
    uint32_t inst_count;
    uint32_t arg_count;
    uint32_t image_count;
    uint32_t group_size[3];
    uint32_t user_data_buffer;
    uint32_t geometry[4]; /* input, output, the most vertices, instances */
    /* What is done to a vertex shader's position, from bit 8 the buffer it is done with, and
     * from bit 16 those it is stored with;
     * the bytes a compute shader's group shares; what a pixel shader's targets hold, and from
     * bit 16 its ways */
    uint32_t stage_own;
    uint32_t parameters[2]; /* absent, extra */
    uint32_t tess[10];      /* absent patches, and dxil_ir_program_t's tess_* in their order */
} dxil_ir_file_header_t;

/* The file is the structures as the compiler lays them out: these are the sizes it has to
 * give them for a file to be read back by another build */
typedef char dxil_ir_file_header_is_120[sizeof(dxil_ir_file_header_t) == 120 ? 1 : -1];
typedef char dxil_ir_file_node_is_32[sizeof(dxil_ir_node_t) == 32 ? 1 : -1];
typedef char dxil_ir_file_block_is_8[sizeof(dxil_ir_block_t) == 8 ? 1 : -1];
typedef char dxil_ir_file_inst_is_16[sizeof(dxil_ir_inst_t) == 16 ? 1 : -1];
typedef char dxil_ir_file_value_is_16[sizeof(dxil_ir_value_t) == 16 ? 1 : -1];
typedef char dxil_ir_file_image_is_4[sizeof(dxil_ir_image_t) == 4 ? 1 : -1];

static size_t dxil_ir_file_pad(size_t size) {
    return (size + 7u) & ~(size_t)7u;
}

/* The arrays' sizes in the order they are written; 0 when together they are more than
 * @limit bytes (which also keeps the sum from wrapping) */
static int dxil_ir_file_layout(const dxil_ir_file_header_t* header, size_t limit,
                               size_t* sizes) {
    static const size_t entry[5] = {sizeof(dxil_ir_node_t), sizeof(dxil_ir_block_t),
                                    sizeof(dxil_ir_inst_t), sizeof(dxil_ir_value_t),
                                    sizeof(dxil_ir_image_t)};
    uint32_t counts[5];
    size_t total = sizeof(dxil_ir_file_header_t);
    unsigned i;
    counts[0] = header->node_count;
    counts[1] = header->block_count;
    counts[2] = header->inst_count;
    counts[3] = header->arg_count;
    counts[4] = header->image_count;
    for (i = 0; i < 5; i++) {
        if (counts[i] > (limit - total) / entry[i]) {
            return 0;
        }
        sizes[i] = dxil_ir_file_pad((size_t)counts[i] * entry[i]);
        if (sizes[i] > limit - total) {
            return 0;
        }
        total += sizes[i];
    }
    sizes[5] = total;
    return 1;
}

static void dxil_ir_file_header_of(const dxil_ir_program_t* program,
                                   dxil_ir_file_header_t* header) {
    unsigned i;
    memcpy(header->magic, dxil_ir_file_magic, sizeof(header->magic));
    header->version = DXIL_IR_FILE_VERSION;
    header->stage = (uint32_t)program->stage;
    header->node_count = program->node_count;
    header->block_count = program->block_count;
    header->inst_count = program->inst_count;
    header->arg_count = program->arg_count;
    header->image_count = program->image_count;
    header->group_size[0] = program->group_size[0];
    header->group_size[1] = program->group_size[1];
    header->group_size[2] = program->group_size[2];
    header->user_data_buffer = program->user_data_buffer;
    header->geometry[0] = program->geometry_input;
    header->geometry[1] = program->geometry_output;
    header->geometry[2] = program->geometry_max_vertices;
    header->geometry[3] = program->geometry_instances;
    header->stage_own = program->stage == DXIL_SHADER_COMPUTE ? program->shared_memory_size
                        : program->stage == DXIL_SHADER_PIXEL
                            ? program->target_types | program->pixel_ways << 16
                            : program->position_changes | program->position_buffer << 8 |
                                  program->position_run << 16;
    header->parameters[0] = program->absent_parameters;
    header->parameters[1] = program->extra_parameters;
    header->tess[0] = program->absent_patches;
    header->tess[1] = program->tess_domain;
    header->tess[2] = program->tess_partitioning;
    header->tess[3] = program->tess_output;
    header->tess[4] = program->tess_points_in;
    header->tess[5] = program->tess_points_out;
    header->tess[6] = program->tess_parameters_in;
    header->tess[7] = program->tess_parameters_out;
    header->tess[8] = program->tess_one_thread;
    header->tess[9] = program->scale_buffer;
    if (program->stage == DXIL_SHADER_PIXEL) {
        /* It has none of those: there, how its parameters are interpolated, four bits each */
        for (i = 0; i < 4u; i++) {
            header->tess[1u + i] = 0;
        }
        for (i = 0; i < 32u; i++) {
            header->tess[1u + i / 8u] |= (uint32_t)(program->input_ways[i] & 15u) << i % 8u * 4u;
        }
        /* And which of the stage before's each is, six bits each, five to a word */
        for (i = 0; i < 7u; i++) {
            *(i < 4u ? &header->geometry[i] : &header->tess[1u + i]) = 0;
        }
        for (i = 0; i < 32u; i++) {
            *(i / 5u < 4u ? &header->geometry[i / 5u] : &header->tess[1u + i / 5u]) |=
                (uint32_t)(program->input_parameters[i] & 63u) << i % 5u * 6u;
        }
    }
}

size_t dxil_ir_file_size(const dxil_ir_program_t* program) {
    dxil_ir_file_header_t header;
    size_t sizes[6];
    dxil_ir_file_header_of(program, &header);
    return dxil_ir_file_layout(&header, ~(size_t)0 - 8u, sizes) ? sizes[5] : 0;
}

size_t dxil_ir_file_write(const dxil_ir_program_t* program, void* out, size_t capacity) {
    dxil_ir_file_header_t header;
    size_t sizes[6];
    size_t lengths[5];
    const void* arrays[5];
    uint8_t* at = (uint8_t*)out;
    unsigned i;
    dxil_ir_file_header_of(program, &header);
    if (capacity < sizeof(header) || !dxil_ir_file_layout(&header, capacity, sizes)) {
        return 0;
    }
    arrays[0] = program->nodes;
    arrays[1] = program->blocks;
    arrays[2] = program->insts;
    arrays[3] = program->args;
    arrays[4] = program->images;
    lengths[0] = (size_t)program->node_count * sizeof(dxil_ir_node_t);
    lengths[1] = (size_t)program->block_count * sizeof(dxil_ir_block_t);
    lengths[2] = (size_t)program->inst_count * sizeof(dxil_ir_inst_t);
    lengths[3] = (size_t)program->arg_count * sizeof(dxil_ir_value_t);
    lengths[4] = (size_t)program->image_count * sizeof(dxil_ir_image_t);
    memcpy(at, &header, sizeof(header));
    at += sizeof(header);
    for (i = 0; i < 5; i++) {
        if (lengths[i] != 0) {
            memcpy(at, arrays[i], lengths[i]);
        }
        /* What rounds an array up to 8 is zeros, so that the same program is the same
         * bytes */
        memset(at + lengths[i], 0, sizes[i] - lengths[i]);
        at += sizes[i];
    }
    return sizes[5];
}

static int dxil_ir_file_value_ok(const dxil_ir_value_t* value, uint32_t inst_count) {
    return value->type != DXIL_IR_TYPE_OPAQUE || value->payload < inst_count;
}

int dxil_ir_file_read(const void* bytes, size_t size, dxil_ir_program_t* program) {
    const uint8_t* at = (const uint8_t*)bytes;
    dxil_ir_file_header_t header;
    size_t sizes[6];
    unsigned i;
    if (!bytes || size < sizeof(header) || ((size_t)at & 7u) != 0) {
        return 0;
    }
    memcpy(&header, at, sizeof(header));
    if (memcmp(header.magic, dxil_ir_file_magic, sizeof(header.magic)) != 0 ||
        header.version != DXIL_IR_FILE_VERSION || header.stage > (uint32_t)DXIL_SHADER_COMPUTE ||
        !dxil_ir_file_layout(&header, size, sizes)) {
        return 0;
    }
    at += sizeof(header);
    program->stage = (enum dxil_shader_kind)header.stage;
    program->group_size[0] = header.group_size[0];
    program->group_size[1] = header.group_size[1];
    program->group_size[2] = header.group_size[2];
    program->user_data_buffer = header.user_data_buffer;
    program->geometry_input = header.geometry[0];
    program->geometry_output = header.geometry[1];
    program->geometry_max_vertices = header.geometry[2];
    program->geometry_instances = header.geometry[3];
    program->shared_memory_size = 0;
    program->position_changes = 0;
    program->position_buffer = 0;
    program->position_run = 0;
    program->target_types = 0;
    program->pixel_ways = 0;
    memset(program->input_ways, 0, sizeof(program->input_ways));
    memset(program->input_parameters, 0, sizeof(program->input_parameters));
    program->absent_parameters = header.parameters[0];
    program->extra_parameters = header.parameters[1];
    program->absent_patches = header.tess[0];
    program->tess_domain = header.tess[1];
    program->tess_partitioning = header.tess[2];
    program->tess_output = header.tess[3];
    program->tess_points_in = header.tess[4];
    program->tess_points_out = header.tess[5];
    program->tess_parameters_in = header.tess[6];
    program->tess_parameters_out = header.tess[7];
    program->tess_one_thread = header.tess[8];
    program->scale_buffer = header.tess[9];
    if (program->stage == DXIL_SHADER_COMPUTE) {
        program->shared_memory_size = header.stage_own;
    } else if (program->stage == DXIL_SHADER_PIXEL) {
        program->target_types = header.stage_own & 0xffffu;
        program->pixel_ways = header.stage_own >> 16;
        for (i = 0; i < 32u; i++) {
            program->input_ways[i] = (uint8_t)(header.tess[1u + i / 8u] >> i % 8u * 4u & 15u);
        }
        for (i = 0; i < 32u; i++) {
            program->input_parameters[i] =
                (uint8_t)((i / 5u < 4u ? header.geometry[i / 5u] : header.tess[1u + i / 5u]) >>
                              i % 5u * 6u &
                          63u);
        }
        program->tess_domain = program->tess_partitioning = 0;
        program->tess_output = program->tess_points_in = 0;
        program->tess_points_out = program->tess_parameters_in = 0;
        program->tess_parameters_out = 0;
        program->geometry_input = program->geometry_output = 0;
        program->geometry_max_vertices = program->geometry_instances = 0;
    } else {
        program->position_changes = header.stage_own & 0xffu;
        program->position_buffer = header.stage_own >> 8 & 0xffu;
        program->position_run = header.stage_own >> 16;
    }
    program->nodes = (const dxil_ir_node_t*)(const void*)at;
    program->node_count = header.node_count;
    at += sizes[0];
    program->blocks = (const dxil_ir_block_t*)(const void*)at;
    program->block_count = header.block_count;
    at += sizes[1];
    program->insts = (const dxil_ir_inst_t*)(const void*)at;
    program->inst_count = header.inst_count;
    at += sizes[2];
    program->args = (const dxil_ir_value_t*)(const void*)at;
    program->arg_count = header.arg_count;
    at += sizes[3];
    program->images = (const dxil_ir_image_t*)(const void*)at;
    program->image_count = header.image_count;
    return dxil_ir_file_check(program);
}

int dxil_ir_file_check(const dxil_ir_program_t* program) {
    uint32_t i;
    uint32_t n;
    if ((unsigned)program->stage > (unsigned)DXIL_SHADER_COMPUTE) {
        return 0;
    }
    for (i = 0; i < program->block_count; i++) {
        const dxil_ir_block_t* const block = &program->blocks[i];
        if (block->first_inst > program->inst_count ||
            block->inst_count > program->inst_count - block->first_inst) {
            return 0;
        }
    }
    for (i = 0; i < program->inst_count; i++) {
        const dxil_ir_inst_t* const inst = &program->insts[i];
        if (inst->opcode >= DXIL_IR_OP_COUNT || inst->first_arg > program->arg_count ||
            inst->arg_count > program->arg_count - inst->first_arg) {
            return 0;
        }
        for (n = 0; n < inst->arg_count; n++) {
            const dxil_ir_value_t* const value = &program->args[inst->first_arg + n];
            if (!dxil_ir_file_value_ok(value, program->inst_count)) {
                return 0;
            }
            /* Where a phi's value comes from */
            if (inst->opcode == DXIL_IR_OP_Phi && (n & 1u) == 0 &&
                (value->type != DXIL_IR_TYPE_VOID || value->payload >= program->block_count)) {
                return 0;
            }
        }
    }
    for (i = 0; i < program->node_count; i++) {
        const dxil_ir_node_t* const node = &program->nodes[i];
        /* A kind that names no block in a field leaves it 0 */
        if (node->type > (uint32_t)DXIL_IR_NODE_UNREACHABLE ||
            (program->block_count == 0 && (node->block | node->merge | node->other) != 0) ||
            (program->block_count != 0 &&
             (node->block >= program->block_count || node->merge >= program->block_count ||
              node->other >= program->block_count)) ||
            !dxil_ir_file_value_ok(&node->condition, program->inst_count)) {
            return 0;
        }
    }
    return 1;
}
