/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "video_core/renderer_d3d12/d3d12_kernel.h"

#include <stdlib.h>
#include <string.h>

#include "shader_recompiler/backend/dxil/dxil_shader.h"

/* --- Putting one together --- */

void d3d12_kernel_begin(d3d12_kernel_builder_t* b) {
    memset(b, 0, sizeof(*b));
}

static dxil_ir_value_t d3d12_kernel_value(unsigned type, uint32_t bits) {
    dxil_ir_value_t value;
    memset(&value, 0, sizeof(value));
    value.type = type;
    value.payload = bits;
    return value;
}

dxil_ir_value_t d3d12_kernel_word(uint32_t word) {
    return d3d12_kernel_value(DXIL_IR_TYPE_U32, word);
}

static void d3d12_kernel_inst(d3d12_kernel_builder_t* b, unsigned opcode, unsigned type) {
    dxil_ir_inst_t* const inst = &b->insts[b->inst_count++];
    inst->opcode = (uint16_t)opcode;
    inst->type = type;
    inst->first_arg = b->arg_count;
}

static void d3d12_kernel_arg(d3d12_kernel_builder_t* b, dxil_ir_value_t value) {
    b->args[b->arg_count++] = value;
    b->insts[b->inst_count - 1u].arg_count++;
}

static dxil_ir_value_t d3d12_kernel_made(const d3d12_kernel_builder_t* b) {
    return d3d12_kernel_value(DXIL_IR_TYPE_OPAQUE, b->inst_count - 1u);
}

dxil_ir_value_t d3d12_kernel_op(d3d12_kernel_builder_t* b, unsigned opcode, dxil_ir_value_t first,
                                dxil_ir_value_t second) {
    d3d12_kernel_inst(b, opcode, DXIL_IR_TYPE_U32);
    d3d12_kernel_arg(b, first);
    d3d12_kernel_arg(b, second);
    return d3d12_kernel_made(b);
}

dxil_ir_value_t d3d12_kernel_is(d3d12_kernel_builder_t* b, unsigned opcode, dxil_ir_value_t first,
                                dxil_ir_value_t second) {
    d3d12_kernel_inst(b, opcode, DXIL_IR_TYPE_U1);
    d3d12_kernel_arg(b, first);
    d3d12_kernel_arg(b, second);
    return d3d12_kernel_made(b);
}

dxil_ir_value_t d3d12_kernel_select(d3d12_kernel_builder_t* b, dxil_ir_value_t is,
                                    dxil_ir_value_t yes, dxil_ir_value_t no) {
    d3d12_kernel_inst(b, DXIL_IR_OP_SelectU32, DXIL_IR_TYPE_U32);
    d3d12_kernel_arg(b, is);
    d3d12_kernel_arg(b, yes);
    d3d12_kernel_arg(b, no);
    return d3d12_kernel_made(b);
}

dxil_ir_value_t d3d12_kernel_thread(d3d12_kernel_builder_t* b, uint32_t axis) {
    return d3d12_kernel_op(
        b, DXIL_IR_OP_GetAttributeU32,
        d3d12_kernel_value(DXIL_IR_TYPE_ATTRIBUTE, DXIL_IR_ATTRIBUTE_GLOBAL_INVOCATION_ID),
        d3d12_kernel_word(axis));
}

dxil_ir_value_t d3d12_kernel_load(d3d12_kernel_builder_t* b, uint32_t buffer, dxil_ir_value_t at) {
    return d3d12_kernel_op(b, DXIL_IR_OP_LoadBufferU32, d3d12_kernel_word(buffer), at);
}

void d3d12_kernel_store(d3d12_kernel_builder_t* b, uint32_t buffer, dxil_ir_value_t at,
                        dxil_ir_value_t word) {
    d3d12_kernel_inst(b, DXIL_IR_OP_StoreBufferU32, DXIL_IR_TYPE_VOID);
    d3d12_kernel_arg(b, d3d12_kernel_word(buffer));
    d3d12_kernel_arg(b, at);
    d3d12_kernel_arg(b, word);
}

static void d3d12_kernel_end(d3d12_kernel_builder_t* b, uint32_t group) {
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
    b->program.group_size[0] = group;
    b->program.group_size[1] = 1;
    b->program.group_size[2] = 1;
}

size_t d3d12_kernel_translate(d3d12_kernel_builder_t* b, uint32_t group) {
    dxil_limits_t limits;
    dxil_module_t* module;
    size_t storage_size;
    size_t scratch_size;
    void* storage;
    void* scratch;
    size_t size = 0;
    d3d12_kernel_end(b, group);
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
    return size;
}

int d3d12_kernel_create(d3d12_kernel_t* kernel, d3d12_kernel_builder_t* b, d3d12_device_t* device,
                        uint32_t group) {
    const size_t size = d3d12_kernel_translate(b, group);
    d3d12_pipeline_shader_t shader;
    uint32_t i;
    memset(kernel, 0, sizeof(*kernel));
    if (size == 0 || b->result.shader.resource_count > D3D12_KERNEL_BUFFERS) {
        return 0;
    }
    memset(&shader, 0, sizeof(shader));
    shader.bytecode = b->container;
    shader.bytecode_size = size;
    shader.resources = b->result.resources;
    shader.resource_count = b->result.shader.resource_count;
    kernel->buffer_count = (uint8_t)shader.resource_count;
    for (i = 0; i < shader.resource_count; i++) {
        kernel->buffer_numbers[i] = (uint8_t)b->result.resources[i].lower;
    }
    return d3d12_pipeline_create_compute(&kernel->pipeline, device, &shader, NULL, &b->layout) ==
           D3D12_PIPELINE_OK;
}

void d3d12_kernel_destroy(d3d12_kernel_t* kernel) {
    d3d12_pipeline_destroy(&kernel->pipeline);
    memset(kernel, 0, sizeof(*kernel));
}

/* --- Running one --- */

static void d3d12_kernel_view(d3d12_device_t* device, const d3d12_kernel_buffer_t* buffer,
                              D3D12_CPU_DESCRIPTOR_HANDLE descriptor) {
    if (buffer->is_written) {
        D3D12_UNORDERED_ACCESS_VIEW_DESC desc;
        memset(&desc, 0, sizeof(desc));
        desc.Format = DXGI_FORMAT_R32_TYPELESS;
        desc.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
        desc.Buffer.FirstElement = buffer->at / 4u;
        desc.Buffer.NumElements = (UINT)(buffer->bytes / 4u);
        desc.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
        ID3D12Device_CreateUnorderedAccessView(device->device, buffer->resource, NULL, &desc,
                                               descriptor);
    } else {
        D3D12_SHADER_RESOURCE_VIEW_DESC desc;
        memset(&desc, 0, sizeof(desc));
        desc.Format = DXGI_FORMAT_R32_TYPELESS;
        desc.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
        desc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        desc.Buffer.FirstElement = buffer->at / 4u;
        desc.Buffer.NumElements = (UINT)(buffer->bytes / 4u);
        desc.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;
        ID3D12Device_CreateShaderResourceView(device->device, buffer->resource, &desc, descriptor);
    }
}

int d3d12_kernel_set(const d3d12_kernel_t* kernel, const d3d12_kernel_batch_t* batch,
                     const d3d12_kernel_buffer_t* buffers, int* needs_submit) {
    const d3d12_pipeline_t* const pipeline = &kernel->pipeline;
    D3D12_CPU_DESCRIPTOR_HANDLE cpu;
    D3D12_GPU_DESCRIPTOR_HANDLE gpu;
    uint32_t i;
    if (!d3d12_descriptor_ring_take(batch->descriptors, batch->device,
                                    pipeline->layout.stages[0].resource_descriptors, &cpu, &gpu,
                                    needs_submit)) {
        return 0;
    }
    for (i = 0; i < kernel->buffer_count; i++) {
        D3D12_CPU_DESCRIPTOR_HANDLE descriptor;
        descriptor.ptr =
            cpu.ptr + (size_t)pipeline->layout.stages[0].offsets[i] * batch->descriptors->stride;
        d3d12_kernel_view(batch->device, &buffers[kernel->buffer_numbers[i]], descriptor);
    }
    ID3D12GraphicsCommandList_SetComputeRootSignature(batch->list, pipeline->root_signature);
    ID3D12GraphicsCommandList_SetPipelineState(batch->list, pipeline->state);
    ID3D12GraphicsCommandList_SetComputeRootDescriptorTable(
        batch->list, pipeline->layout.stages[0].resource_table, gpu);
    return 1;
}
