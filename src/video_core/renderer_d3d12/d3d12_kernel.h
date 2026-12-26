/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The Direct3D 12 renderer's own compute shaders: small programs over buffers of words, put
 * together an instruction at a time and translated as the game's are (dxil_emit.h). They are
 * made at the start (d3d12_untile.h, d3d12_remake.h); nothing is allocated after.
 *
 * The drawing thread's. */

#ifndef SHADPS4_VIDEO_CORE_RENDERER_D3D12_KERNEL_H
#define SHADPS4_VIDEO_CORE_RENDERER_D3D12_KERNEL_H

#include "video_core/renderer_d3d12/d3d12_buffers.h"
#include "video_core/renderer_d3d12/d3d12_descriptors.h"
#include "video_core/renderer_d3d12/d3d12_pipeline.h"
#include "video_core/renderer_d3d12/d3d12_shader.h"

RETRO_BEGIN_DECLS

#define D3D12_KERNEL_BUFFERS 4u
#define D3D12_KERNEL_GROUPS_MAX 65535u

/* --- Putting one together --- */

typedef struct d3d12_kernel_builder {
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
} d3d12_kernel_builder_t;

typedef struct d3d12_kernel {
    d3d12_pipeline_t pipeline;
    uint8_t buffer_count;
    uint8_t buffer_numbers[D3D12_KERNEL_BUFFERS]; /* of its resources, in their order */
} d3d12_kernel_t;

void d3d12_kernel_begin(d3d12_kernel_builder_t* b);
dxil_ir_value_t d3d12_kernel_word(uint32_t word);
/* The number of the thread, across (0) or down (1) */
dxil_ir_value_t d3d12_kernel_thread(d3d12_kernel_builder_t* b, uint32_t axis);
/* An operation on two words, and one that says whether something is so of them */
dxil_ir_value_t d3d12_kernel_op(d3d12_kernel_builder_t* b, unsigned opcode, dxil_ir_value_t first,
                                dxil_ir_value_t second);
dxil_ir_value_t d3d12_kernel_is(d3d12_kernel_builder_t* b, unsigned opcode, dxil_ir_value_t first,
                                dxil_ir_value_t second);
dxil_ir_value_t d3d12_kernel_select(d3d12_kernel_builder_t* b, dxil_ir_value_t is,
                                    dxil_ir_value_t yes, dxil_ir_value_t no);
/* Word @at of buffer @buffer read, and written */
dxil_ir_value_t d3d12_kernel_load(d3d12_kernel_builder_t* b, uint32_t buffer, dxil_ir_value_t at);
void d3d12_kernel_store(d3d12_kernel_builder_t* b, uint32_t buffer, dxil_ir_value_t at,
                        dxil_ir_value_t word);

/* The program is whole, for @group threads at a time: translated into @b->container. Returns the
 * bytes, 0 if it could not be. */
size_t d3d12_kernel_translate(d3d12_kernel_builder_t* b, uint32_t group);
/* The same, and its pipeline. Returns 0 if it could not be
 * made. */
int d3d12_kernel_create(d3d12_kernel_t* kernel, d3d12_kernel_builder_t* b, d3d12_device_t* device,
                        uint32_t group);
void d3d12_kernel_destroy(d3d12_kernel_t* kernel);

/* --- Running one --- */

/* What it is done with: the batch being recorded, and where it takes room */
typedef struct d3d12_kernel_batch {
    d3d12_device_t* device;
    ID3D12GraphicsCommandList* list;
    d3d12_stream_buffer_t* stream;
    d3d12_descriptor_ring_t* descriptors;
    d3d12_buffers_t* buffers;
} d3d12_kernel_batch_t;

/* @bytes of @resource from byte @at (a multiple of 16) on, as words. It is in the state it is
 * read or written in. */
typedef struct d3d12_kernel_buffer {
    ID3D12Resource* resource;
    uint64_t at;
    uint64_t bytes;
    int is_written;
} d3d12_kernel_buffer_t;

/* Records the kernel set, and @buffers, by their numbers in the program. The list's pipeline and
 * its compute root signature are others after. Returns 0 without room, as
 * d3d12_descriptor_ring_take does. */
int d3d12_kernel_set(const d3d12_kernel_t* kernel, const d3d12_kernel_batch_t* batch,
                     const d3d12_kernel_buffer_t* buffers, int* needs_submit);

RETRO_END_DECLS

#endif
