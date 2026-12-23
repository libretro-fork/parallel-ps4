/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "video_core/renderer_d3d12/d3d12_untile.h"

#include <stdlib.h>
#include <string.h>

#include "shader_recompiler/backend/dxil/dxil_shader.h"
#include "video_core/amdgpu/detile.h"
#include "video_core/renderer_d3d12/d3d12_shader.h"

/* --- The shaders --- */

/* The program's buffers: the game's memory, the table, the rows */
#define UNTILE_MEMORY 0u
#define UNTILE_TABLE 1u
#define UNTILE_ROWS 2u

/* The table's first words, and what is behind them. Places are in words but for the tiles',
 * which are in bytes. */
#define UNTILE_TO 0u       /* where the rows begin */
#define UNTILE_TO_PITCH 1u /* from one to the next */
#define UNTILE_FROM 2u     /* in rows already: where the level begins */
#define UNTILE_FROM_PITCH 3u
#define UNTILE_ACROSS 4u  /* tiles in a row of them */
#define UNTILE_PIECES 5u  /* of a tile */
#define UNTILE_SHIFT 6u   /* a piece is 1 << this many bytes */
#define UNTILE_TEXEL 7u   /* a texel is 1 << this many words, of 32 bits and more */
#define UNTILE_ORDER 8u   /* 64: where each texel is in a tile */
#define UNTILE_PLACES 72u /* where each piece is */

#define UNTILE_GROUP 64u /* words of a row a group of threads writes: a row's alignment */
#define UNTILE_GROUPS_MAX 65535u

typedef struct untile_builder {
    dxil_ir_program_t program;
    dxil_ir_node_t nodes[2];
    dxil_ir_block_t block;
    dxil_ir_inst_t insts[160];
    dxil_ir_value_t args[400];
    uint32_t inst_count;
    uint32_t arg_count;
    dxil_emit_result_t result;
    uint8_t container[24576];
    d3d12_pipeline_layout_scratch_t layout;
} untile_builder_t;

static dxil_ir_value_t untile_value(unsigned type, uint32_t bits) {
    dxil_ir_value_t value;
    memset(&value, 0, sizeof(value));
    value.type = type;
    value.payload = bits;
    return value;
}

static dxil_ir_value_t untile_word(uint32_t word) {
    return untile_value(DXIL_IR_TYPE_U32, word);
}

static void untile_begin(untile_builder_t* b, unsigned opcode, unsigned type) {
    dxil_ir_inst_t* const inst = &b->insts[b->inst_count++];
    inst->opcode = (uint16_t)opcode;
    inst->type = type;
    inst->first_arg = b->arg_count;
}

static void untile_arg(untile_builder_t* b, dxil_ir_value_t value) {
    b->args[b->arg_count++] = value;
    b->insts[b->inst_count - 1u].arg_count++;
}

/* An operation on two words */
static dxil_ir_value_t untile_op(untile_builder_t* b, unsigned opcode, dxil_ir_value_t first,
                                 dxil_ir_value_t second) {
    untile_begin(b, opcode, DXIL_IR_TYPE_U32);
    untile_arg(b, first);
    untile_arg(b, second);
    return untile_value(DXIL_IR_TYPE_OPAQUE, b->inst_count - 1u);
}

#define UNTILE_ADD(x, y) untile_op(b, DXIL_IR_OP_IAdd32, (x), (y))
#define UNTILE_MUL(x, y) untile_op(b, DXIL_IR_OP_IMul32, (x), (y))
#define UNTILE_AND(x, y) untile_op(b, DXIL_IR_OP_BitwiseAnd32, (x), (y))
#define UNTILE_OR(x, y) untile_op(b, DXIL_IR_OP_BitwiseOr32, (x), (y))
#define UNTILE_LEFT(x, y) untile_op(b, DXIL_IR_OP_ShiftLeftLogical32, (x), (y))
#define UNTILE_RIGHT(x, y) untile_op(b, DXIL_IR_OP_ShiftRightLogical32, (x), (y))
#define UNTILE_LOAD(buffer, at) untile_op(b, DXIL_IR_OP_LoadBufferU32, untile_word(buffer), (at))

/* Where texel @x of row @y is in the game's memory, in bytes */
static dxil_ir_value_t untile_texel(untile_builder_t* b, dxil_ir_value_t x, dxil_ir_value_t y) {
    const dxil_ir_value_t shift = UNTILE_LOAD(UNTILE_TABLE, untile_word(UNTILE_SHIFT));
    dxil_ir_value_t tile;
    dxil_ir_value_t in_tile;
    dxil_ir_value_t piece;
    dxil_ir_value_t mask;
    tile = UNTILE_MUL(UNTILE_RIGHT(y, untile_word(3)),
                      UNTILE_LOAD(UNTILE_TABLE, untile_word(UNTILE_ACROSS)));
    tile = UNTILE_ADD(tile, UNTILE_RIGHT(x, untile_word(3)));
    in_tile = UNTILE_LEFT(UNTILE_AND(y, untile_word(7)), untile_word(3));
    in_tile = UNTILE_OR(in_tile, UNTILE_AND(x, untile_word(7)));
    in_tile = UNTILE_LOAD(UNTILE_TABLE, UNTILE_ADD(in_tile, untile_word(UNTILE_ORDER)));
    piece = UNTILE_MUL(tile, UNTILE_LOAD(UNTILE_TABLE, untile_word(UNTILE_PIECES)));
    piece = UNTILE_ADD(piece, UNTILE_RIGHT(in_tile, shift));
    piece = UNTILE_LOAD(UNTILE_TABLE, UNTILE_ADD(piece, untile_word(UNTILE_PLACES)));
    mask = UNTILE_ADD(UNTILE_LEFT(untile_word(1), shift), untile_word(0xffffffffu));
    return UNTILE_ADD(piece, UNTILE_AND(in_tile, mask));
}

/* Thread @x, @y makes word @x of row @y. @kind: texels of 8 bits, 16, 32 or more, rows. */
static void untile_program(untile_builder_t* b, unsigned kind) {
    dxil_ir_value_t at[2];
    dxil_ir_value_t word;
    dxil_ir_value_t to;
    uint32_t i;
    memset(b, 0, sizeof(*b));
    for (i = 0; i < 2; i++) {
        at[i] =
            untile_op(b, DXIL_IR_OP_GetAttributeU32,
                      untile_value(DXIL_IR_TYPE_ATTRIBUTE, DXIL_IR_ATTRIBUTE_GLOBAL_INVOCATION_ID),
                      untile_word(i));
    }
    if (kind == 3) {
        word = UNTILE_MUL(at[1], UNTILE_LOAD(UNTILE_TABLE, untile_word(UNTILE_FROM_PITCH)));
        word = UNTILE_ADD(word, UNTILE_LOAD(UNTILE_TABLE, untile_word(UNTILE_FROM)));
        word = UNTILE_LOAD(UNTILE_MEMORY, UNTILE_ADD(word, at[0]));
    } else if (kind == 2) {
        const dxil_ir_value_t texel = UNTILE_LOAD(UNTILE_TABLE, untile_word(UNTILE_TEXEL));
        const dxil_ir_value_t x = UNTILE_RIGHT(at[0], texel);
        const dxil_ir_value_t from = UNTILE_RIGHT(untile_texel(b, x, at[1]), untile_word(2));
        /* Which of the texel's words this is */
        dxil_ir_value_t part =
            UNTILE_ADD(UNTILE_LEFT(untile_word(1), texel), untile_word(0xffffffffu));
        part = UNTILE_AND(at[0], part);
        word = UNTILE_LOAD(UNTILE_MEMORY, UNTILE_ADD(from, part));
    } else {
        const uint32_t texels = kind == 0 ? 4u : 2u;
        const uint32_t bits = kind == 0 ? 8u : 16u;
        const dxil_ir_value_t first = UNTILE_LEFT(at[0], untile_word(kind == 0 ? 2u : 1u));
        word = untile_word(0);
        for (i = 0; i < texels; i++) {
            const dxil_ir_value_t from = untile_texel(b, UNTILE_ADD(first, untile_word(i)), at[1]);
            dxil_ir_value_t texel = UNTILE_LOAD(UNTILE_MEMORY, UNTILE_RIGHT(from, untile_word(2)));
            texel =
                UNTILE_RIGHT(texel, UNTILE_LEFT(UNTILE_AND(from, untile_word(3)), untile_word(3)));
            texel = UNTILE_AND(texel, untile_word((1u << bits) - 1u));
            word = UNTILE_OR(word, UNTILE_LEFT(texel, untile_word(i * bits)));
        }
    }
    to = UNTILE_MUL(at[1], UNTILE_LOAD(UNTILE_TABLE, untile_word(UNTILE_TO_PITCH)));
    to = UNTILE_ADD(to, UNTILE_LOAD(UNTILE_TABLE, untile_word(UNTILE_TO)));
    to = UNTILE_ADD(to, at[0]);
    untile_begin(b, DXIL_IR_OP_StoreBufferU32, DXIL_IR_TYPE_VOID);
    untile_arg(b, untile_word(UNTILE_ROWS));
    untile_arg(b, to);
    untile_arg(b, word);
    b->block.inst_count = b->inst_count;
    b->nodes[0].type = DXIL_IR_NODE_BLOCK;
    b->nodes[1].type = DXIL_IR_NODE_RETURN;
    b->program.stage = DXIL_SHADER_COMPUTE;
    b->program.nodes = b->nodes;
    b->program.node_count = 2;
    b->program.blocks = &b->block;
    b->program.block_count = 1;
    b->program.insts = b->insts;
    b->program.inst_count = b->inst_count;
    b->program.args = b->args;
    b->program.arg_count = b->arg_count;
    b->program.user_data_buffer = DXIL_IR_NO_BUFFER;
    b->program.group_size[0] = UNTILE_GROUP;
    b->program.group_size[1] = 1;
    b->program.group_size[2] = 1;
}

static int untile_pipeline(untile_builder_t* b, d3d12_device_t* device,
                           d3d12_pipeline_t* pipeline) {
    d3d12_pipeline_shader_t shader;
    dxil_limits_t limits;
    dxil_module_t* module;
    size_t storage_size;
    size_t scratch_size;
    void* storage;
    void* scratch;
    size_t size = 0;
    dxil_emit_limits(&b->program, &limits);
    storage_size = dxil_module_storage(&limits);
    scratch_size = dxil_emit_scratch_size(&b->program);
    storage = malloc(storage_size);
    scratch = malloc(scratch_size ? scratch_size : 1u);
    if (storage && scratch) {
        module = dxil_module_init(storage, storage_size, &limits);
        if (module && dxil_emit(&b->program, module, scratch, scratch_size, &b->result)) {
            size = dxil_shader_write(b->container, sizeof(b->container), &b->result.shader, module);
        }
    }
    free(scratch);
    free(storage);
    if (size == 0) {
        return 0;
    }
    memset(&shader, 0, sizeof(shader));
    shader.bytecode = b->container;
    shader.bytecode_size = size;
    shader.resources = b->result.resources;
    shader.resource_count = b->result.shader.resource_count;
    return d3d12_pipeline_create_compute(pipeline, device, &shader, NULL, &b->layout) ==
           D3D12_PIPELINE_OK;
}

int d3d12_untile_create(d3d12_untile_t* untile, d3d12_device_t* device) {
    untile_builder_t* const b = (untile_builder_t*)malloc(sizeof(*b));
    unsigned kind;
    unsigned i;
    int made = b != NULL;
    memset(untile, 0, sizeof(*untile));
    for (kind = 0; made && kind < D3D12_UNTILE_SHADERS; kind++) {
        untile_program(b, kind);
        made = untile_pipeline(b, device, &untile->pipelines[kind]) &&
               b->result.shader.resource_count == 3u;
        for (i = 0; made && i < 3; i++) {
            untile->buffer_numbers[kind][i] = (uint8_t)b->result.resources[i].lower;
        }
    }
    free(b);
    if (!made) {
        d3d12_untile_destroy(untile);
    }
    return made;
}

void d3d12_untile_destroy(d3d12_untile_t* untile) {
    unsigned kind;
    for (kind = 0; kind < D3D12_UNTILE_SHADERS; kind++) {
        d3d12_pipeline_destroy(&untile->pipelines[kind]);
    }
    memset(untile, 0, sizeof(*untile));
}

/* --- A level --- */

/* A view of all of @resource from byte @at (a multiple of 16) on, as words */
static void untile_view(d3d12_device_t* device, ID3D12Resource* resource, uint64_t at,
                        uint64_t bytes, int is_written, D3D12_CPU_DESCRIPTOR_HANDLE descriptor) {
    if (is_written) {
        D3D12_UNORDERED_ACCESS_VIEW_DESC desc;
        memset(&desc, 0, sizeof(desc));
        desc.Format = DXGI_FORMAT_R32_TYPELESS;
        desc.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
        desc.Buffer.FirstElement = at / 4u;
        desc.Buffer.NumElements = (UINT)(bytes / 4u);
        desc.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
        ID3D12Device_CreateUnorderedAccessView(device->device, resource, NULL, &desc, descriptor);
    } else {
        D3D12_SHADER_RESOURCE_VIEW_DESC desc;
        memset(&desc, 0, sizeof(desc));
        desc.Format = DXGI_FORMAT_R32_TYPELESS;
        desc.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
        desc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        desc.Buffer.FirstElement = at / 4u;
        desc.Buffer.NumElements = (UINT)(bytes / 4u);
        desc.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;
        ID3D12Device_CreateShaderResourceView(device->device, resource, &desc, descriptor);
    }
}

/* The size of a slice's table, and its words, but for where the rows go */
typedef struct untile_slice {
    detile_t tiling;
    detile_level_t level;
    uint32_t slice;
    uint32_t across;
    uint32_t down;
    uint32_t pieces;
    uint32_t words;
    uint16_t order[64];
    uint32_t shift;
} untile_slice_t;

static void untile_table(const untile_slice_t* slice, const d3d12_texture_desc_t* desc,
                         const d3d12_image_upload_t* rows, uint32_t from, uint64_t to,
                         uint32_t texel_shift, uint32_t* table) {
    uint32_t i;
    memset(table, 0, UNTILE_ORDER * 4u);
    table[UNTILE_TO] = (uint32_t)(to / 4u);
    table[UNTILE_TO_PITCH] = rows->row_pitch / 4u;
    if (!desc->is_tiled) {
        const uint32_t row_bytes = slice->level.pitch * (desc->texel_bits / 8u);
        table[UNTILE_FROM] = (uint32_t)((from + slice->level.offset +
                                         (uint64_t)slice->slice * row_bytes * slice->level.height) /
                                        4u);
        table[UNTILE_FROM_PITCH] = row_bytes / 4u;
        return;
    }
    table[UNTILE_ACROSS] = slice->across;
    table[UNTILE_PIECES] = slice->pieces;
    table[UNTILE_SHIFT] = slice->shift;
    table[UNTILE_TEXEL] = texel_shift;
    for (i = 0; i < 64; i++) {
        table[UNTILE_ORDER + i] = slice->order[i];
    }
    detile_table_pieces(&slice->tiling, &slice->level, slice->slice, slice->across, slice->down,
                        from, table + UNTILE_PLACES);
}

int d3d12_untile_level(d3d12_untile_t* untile, const d3d12_untile_batch_t* batch,
                       const d3d12_texture_desc_t* desc, d3d12_image_t* image,
                       d3d12_buffer_t* buffer, uint32_t mip, uint32_t layer, int* needs_submit) {
    const uint32_t texel_words = desc->texel_bits / 32u;
    const uint32_t texel_shift = texel_words >= 4u ? 2u : texel_words >= 2u ? 1u : 0u;
    const unsigned kind = !desc->is_tiled           ? 3u
                          : desc->texel_bits == 8u  ? 0u
                          : desc->texel_bits == 16u ? 1u
                                                    : 2u;
    const d3d12_pipeline_t* const pipeline = &untile->pipelines[kind];
    d3d12_image_upload_t rows;
    untile_slice_t slice;
    uint64_t total;
    uint64_t to = 0;
    uint32_t z;
    memset(&slice, 0, sizeof(slice));
    *needs_submit = 0;
    slice.level.pitch = desc->levels[mip].pitch;
    slice.level.height = desc->levels[mip].height;
    slice.level.offset = desc->levels[mip].offset;
    slice.level.is_micro = (int)(desc->micro_tiled_levels >> mip & 1u);
    total = d3d12_image_upload_layout(image, batch->device, mip, layer, &rows);
    if (total == 0 || rows.row_count > UNTILE_GROUPS_MAX ||
        ((desc->address | slice.level.offset) & 3u) ||
        (!desc->is_tiled && ((slice.level.pitch * (desc->texel_bits / 8u)) & 3u)) ||
        (desc->is_tiled && !detile_init(&slice.tiling, desc->texel_bits, desc->is_macro_tiled,
                                        desc->tiling, desc->bank_swizzle))) {
        return 0;
    }
    /* The last row is written whole, as far as the next would begin */
    total = (uint64_t)rows.row_pitch * rows.row_count * rows.slice_count;
    if (!d3d12_buffers_room(batch->buffers, batch->device, total,
                            D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT, &to, needs_submit)) {
        return 0;
    }
    d3d12_buffers_transition(buffer, batch->list, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    d3d12_buffers_transition(&batch->buffers->scratch, batch->list,
                             D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    ID3D12GraphicsCommandList_SetComputeRootSignature(batch->list, pipeline->root_signature);
    ID3D12GraphicsCommandList_SetPipelineState(batch->list, pipeline->state);
    for (z = 0; z < rows.slice_count; z++) {
        D3D12_CPU_DESCRIPTOR_HANDLE cpu;
        D3D12_GPU_DESCRIPTOR_HANDLE gpu;
        uint64_t table_at = 0;
        uint32_t* table;
        uint32_t i;
        slice.slice = desc->image.dimensions == 3 ? z : layer;
        slice.words = UNTILE_ORDER;
        if (desc->is_tiled) {
            slice.pieces = detile_table_order(&slice.tiling, &slice.level, slice.slice, slice.order,
                                              &slice.shift);
            /* As far as the rows are written */
            slice.across = (rows.row_pitch / (desc->texel_bits / 8u) + DETILE_TILE_SIDE - 1u) /
                           DETILE_TILE_SIDE;
            slice.down = (rows.row_count + DETILE_TILE_SIDE - 1u) / DETILE_TILE_SIDE;
            slice.words = UNTILE_PLACES + slice.across * slice.down * slice.pieces;
        }
        table = (uint32_t*)d3d12_stream_buffer_take(batch->stream, batch->device,
                                                    (uint64_t)slice.words * 4u, 256u, &table_at,
                                                    needs_submit);
        if (!table || !d3d12_descriptor_ring_take(batch->descriptors, batch->device,
                                                  pipeline->layout.stages[0].resource_descriptors,
                                                  &cpu, &gpu, needs_submit)) {
            return 0;
        }
        untile_table(&slice, desc, &rows, (uint32_t)(desc->address - buffer->begin),
                     (uint64_t)z * rows.row_pitch * rows.row_count, texel_shift, table);
        for (i = 0; i < 3; i++) {
            const uint32_t number = untile->buffer_numbers[kind][i];
            D3D12_CPU_DESCRIPTOR_HANDLE descriptor;
            descriptor.ptr = cpu.ptr + (size_t)pipeline->layout.stages[0].offsets[i] *
                                           batch->descriptors->stride;
            if (number == UNTILE_MEMORY) {
                untile_view(batch->device, buffer->resource, 0, buffer->end - buffer->begin, 0,
                            descriptor);
            } else if (number == UNTILE_TABLE) {
                untile_view(batch->device, batch->stream->resource, table_at,
                            (uint64_t)slice.words * 4u, 0, descriptor);
            } else {
                untile_view(batch->device, batch->buffers->scratch.resource, to, total, 1,
                            descriptor);
            }
        }
        ID3D12GraphicsCommandList_SetComputeRootDescriptorTable(
            batch->list, pipeline->layout.stages[0].resource_table, gpu);
        ID3D12GraphicsCommandList_Dispatch(batch->list,
                                           (rows.row_pitch / 4u + UNTILE_GROUP - 1u) / UNTILE_GROUP,
                                           rows.row_count, 1);
    }
    d3d12_buffers_transition(&batch->buffers->scratch, batch->list,
                             D3D12_RESOURCE_STATE_COPY_SOURCE);
    d3d12_image_upload_from(image, batch->list, batch->buffers->scratch.resource, to, &rows);
    return 1;
}
