/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* A draw, from end to end, with what the Direct3D 12 renderer is made of: a
 * pixel shader translated from a program of the IR (dxil_emit.c) that reads two
 * buffers, the renderer's own vertex shader, a pipeline made from a key
 * (d3d12_pipeline.c) with the root signature its layout describes, the buffers'
 * data in the upload buffer and their descriptors in a table taken from the
 * heap, at the places the layout says; drawn into an image through the viewport
 * and scissor the emulated GPU's registers describe (amdgpu/viewports.c,
 * d3d12_draw_state.c), which is the middle of it; copied out, and every pixel
 * compared with what the buffers hold, or with what the image was cleared to
 * outside the viewport.
 *
 * It needs a Direct3D 12 that takes DXIL: Windows', or vkd3d-proton (which is
 * what runs it on the build machine, as a Windows program under wine). The
 * distribution's vkd3d takes none, and there the test says so and passes. */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "shader_recompiler/backend/dxil/dxil_emit.h"
#include "shader_recompiler/backend/dxil/dxil_host.h"
#include "shader_recompiler/backend/dxil/dxil_shader.h"
#include "video_core/renderer_d3d12/d3d12_commands.h"
#include "video_core/renderer_d3d12/d3d12_descriptors.h"
#include "video_core/renderer_d3d12/d3d12_draw_state.h"
#include "video_core/renderer_d3d12/d3d12_image.h"
#include "video_core/renderer_d3d12/d3d12_pipeline.h"
#include "video_core/renderer_d3d12/liverpool_to_d3d12.h"

static int failures;

static void check(int ok, const char* what) {
    if (!ok) {
        printf("d3d12_draw_test: %s\n", what);
        failures++;
    }
}

/* The pixel shader's program, laid flat by hand as dxil_emit_test lays its own */
static dxil_ir_value_t program_args[64];
static dxil_ir_inst_t program_insts[16];
static dxil_ir_block_t program_blocks[1];
static dxil_ir_node_t program_nodes[2];
static dxil_ir_program_t program;

static dxil_ir_value_t value_of(uint32_t type, uint64_t payload) {
    dxil_ir_value_t value;
    value.type = type;
    value.reserved = 0;
    value.payload = payload;
    return value;
}

static uint32_t add(unsigned opcode, uint32_t type, unsigned count, ...) {
    dxil_ir_inst_t* const inst = &program_insts[program.inst_count];
    va_list list;
    unsigned i;
    inst->opcode = (uint16_t)opcode;
    inst->arg_count = (uint16_t)count;
    inst->type = type;
    inst->first_arg = program.arg_count;
    inst->flags = 0;
    va_start(list, count);
    for (i = 0; i < count; i++) {
        program_args[program.arg_count++] = va_arg(list, dxil_ir_value_t);
    }
    va_end(list);
    program_blocks[0].inst_count++;
    return program.inst_count++;
}

#define INST(index) value_of(DXIL_IR_TYPE_OPAQUE, index)
#define U32(v) value_of(DXIL_IR_TYPE_U32, v)
#define F32(bits) value_of(DXIL_IR_TYPE_F32, bits)
#define ATTRIBUTE(a) value_of(DXIL_IR_TYPE_ATTRIBUTE, a)

/* Red: the third word of buffer 1, as a float. Green and blue: the first and the fourth of
 * four floats in buffer 4, from its second word on. Alpha: one. */
static void build_pixel_program(void) {
    uint32_t word, vec;
    memset(&program, 0, sizeof(program));
    program.stage = DXIL_SHADER_PIXEL;
    program.nodes = program_nodes;
    program.blocks = program_blocks;
    program.insts = program_insts;
    program.args = program_args;
    program_blocks[0].first_inst = 0;
    program_blocks[0].inst_count = 0;
    program.block_count = 1;
    word = add(DXIL_IR_OP_ReadConstBuffer, DXIL_IR_TYPE_U32, 2, U32(1), U32(2));
    add(DXIL_IR_OP_SetAttribute, DXIL_IR_TYPE_VOID, 3, ATTRIBUTE(DXIL_IR_ATTRIBUTE_RENDER_TARGET0),
        INST(add(DXIL_IR_OP_BitCastF32U32, DXIL_IR_TYPE_F32, 1, INST(word))), U32(0));
    vec = add(DXIL_IR_OP_LoadBufferF32x4, DXIL_IR_TYPE_F32X4, 2, U32(4), U32(1));
    add(DXIL_IR_OP_SetAttribute, DXIL_IR_TYPE_VOID, 3, ATTRIBUTE(DXIL_IR_ATTRIBUTE_RENDER_TARGET0),
        INST(add(DXIL_IR_OP_CompositeExtractF32x4, DXIL_IR_TYPE_F32, 2, INST(vec), U32(0))),
        U32(1));
    add(DXIL_IR_OP_SetAttribute, DXIL_IR_TYPE_VOID, 3, ATTRIBUTE(DXIL_IR_ATTRIBUTE_RENDER_TARGET0),
        INST(add(DXIL_IR_OP_CompositeExtractF32x4, DXIL_IR_TYPE_F32, 2, INST(vec), U32(3))),
        U32(2));
    add(DXIL_IR_OP_SetAttribute, DXIL_IR_TYPE_VOID, 3, ATTRIBUTE(DXIL_IR_ATTRIBUTE_RENDER_TARGET0),
        F32(0x3f800000u), U32(3));
    program_nodes[0].type = DXIL_IR_NODE_BLOCK;
    program_nodes[1].type = DXIL_IR_NODE_RETURN;
    program.node_count = 2;
}

static unsigned char vertex_container[4096];
static unsigned char pixel_container[8192];
static dxil_emit_result_t pixel_result;

/* Translates the pixel program; the container's size, 0 if it is refused */
static size_t translate_pixel(void) {
    static const dxil_limits_t limits = {48, 128, 32, 192, 256, 512, 8, 256, 1024, 16, 2048};
    const size_t storage_size = dxil_module_storage(&limits);
    void* const storage = malloc(storage_size);
    const size_t scratch_size = dxil_emit_scratch_size(&program);
    void* const scratch = malloc(scratch_size ? scratch_size : 1);
    dxil_module_t* module;
    size_t size = 0;
    if (storage && scratch) {
        module = dxil_module_init(storage, storage_size, &limits);
        if (module && dxil_emit(&program, module, scratch, scratch_size, &pixel_result)) {
            size = dxil_shader_write(pixel_container, sizeof(pixel_container),
                                     &pixel_result.shader, module);
        }
    }
    free(scratch);
    free(storage);
    return size;
}

#define TARGET_SIZE 16u

static ID3D12Resource* readback_create(d3d12_device_t* device, uint64_t size) {
    D3D12_HEAP_PROPERTIES heap;
    D3D12_RESOURCE_DESC desc;
    ID3D12Resource* buffer = NULL;
    memset(&heap, 0, sizeof(heap));
    heap.Type = D3D12_HEAP_TYPE_READBACK;
    memset(&desc, 0, sizeof(desc));
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = size;
    desc.Height = 1;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    if (FAILED(ID3D12Device_CreateCommittedResource(
            device->device, &heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COPY_DEST,
            NULL, &IID_ID3D12Resource, (void**)&buffer))) {
        return NULL;
    }
    return buffer;
}

/* A view of @words 32-bit words of the upload buffer from @offset, as a shader reads a
 * buffer of the game's */
static void buffer_view(d3d12_device_t* device, const d3d12_stream_buffer_t* stream,
                        uint64_t offset, uint32_t words, D3D12_CPU_DESCRIPTOR_HANDLE descriptor) {
    D3D12_SHADER_RESOURCE_VIEW_DESC desc;
    memset(&desc, 0, sizeof(desc));
    desc.Format = DXGI_FORMAT_R32_TYPELESS;
    desc.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
    desc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    desc.Buffer.FirstElement = offset / 4u;
    desc.Buffer.NumElements = words;
    desc.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;
    ID3D12Device_CreateShaderResourceView(device->device, stream->resource, &desc, descriptor);
}

int main(void) {
    static d3d12_pipeline_layout_scratch_t layout_scratch;
    static d3d12_pipeline_t pipeline;
    static const float buffer_four[5] = {9.0f, 0.5f, 7.0f, 7.0f, 0.75f};
    static const float buffer_one_third_word = 0.25f;
    d3d12_device_t device;
    d3d12_commands_t commands;
    d3d12_stream_buffer_t stream;
    d3d12_descriptor_ring_t descriptors;
    d3d12_descriptor_pool_t targets;
    d3d12_image_t image;
    d3d12_image_desc_t image_desc;
    d3d12_image_view_desc_t view;
    d3d12_pipeline_shader_t shaders[D3D12_PIPELINE_STAGES];
    d3d12_pipeline_key_t key;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT placed;
    D3D12_CPU_DESCRIPTOR_HANDLE target;
    D3D12_CPU_DESCRIPTOR_HANDLE table_cpu;
    D3D12_GPU_DESCRIPTOR_HANDLE table_gpu;
    static d3d12_draw_state_t draw_state;
    static const float cleared[4] = {0.f, 0.f, 0.f, 0.f};
    static float viewport_bounds[AMDGPU_VIEWPORTS_MAX * AMDGPU_VIEWPORT_FLOATS];
    static uint16_t
        viewport_scissors[AMDGPU_VIEWPORTS_MAX * AMDGPU_VIEWPORT_SCISSOR_WORDS];
    amdgpu_viewport_regs_t viewport_regs;
    amdgpu_viewport_t viewports[AMDGPU_VIEWPORTS_MAX];
    unsigned viewport_count;
    D3D12_RANGE range;
    ID3D12GraphicsCommandList* list;
    ID3D12Resource* readback;
    void* scratch;
    void* mapped = NULL;
    uint32_t* words;
    uint64_t offset_one = 0;
    uint64_t offset_four = 0;
    uint64_t mark;
    size_t vertex_size;
    size_t pixel_size;
    int needs_submit = 0;
    int made;
    uint32_t i;
    uint32_t bound = 0;
    char why[96];
    why[0] = 0;
    if (!d3d12_device_create(&device, NULL, why, sizeof(why))) {
        printf("d3d12_draw_test: skipped, %s\n", why);
        return 0;
    }

    /* The two shaders */
    scratch = malloc(dxil_host_scratch_size());
    vertex_size = scratch ? dxil_host_fullscreen_vertex(vertex_container, sizeof(vertex_container),
                                                        scratch, dxil_host_scratch_size())
                          : 0;
    free(scratch);
    build_pixel_program();
    pixel_size = translate_pixel();
    check(vertex_size != 0, "the renderer's own vertex shader");
    check(pixel_size != 0 && pixel_result.shader.resource_count == 2,
          "a pixel shader translated, reading two buffers");
    if (!vertex_size || !pixel_size) {
        d3d12_device_destroy(&device);
        return 1;
    }
    memset(shaders, 0, sizeof(shaders));
    shaders[D3D12_PIPELINE_STAGE_VERTEX].bytecode = vertex_container;
    shaders[D3D12_PIPELINE_STAGE_VERTEX].bytecode_size = vertex_size;
    shaders[D3D12_PIPELINE_STAGE_PIXEL].bytecode = pixel_container;
    shaders[D3D12_PIPELINE_STAGE_PIXEL].bytecode_size = pixel_size;
    shaders[D3D12_PIPELINE_STAGE_PIXEL].resources = pixel_result.resources;
    shaders[D3D12_PIPELINE_STAGE_PIXEL].resource_count = pixel_result.shader.resource_count;

    /* The pipeline, from a key */
    d3d12_pipeline_key_init(&key);
    key.stage_hashes[D3D12_PIPELINE_STAGE_VERTEX] = 1;
    key.stage_hashes[D3D12_PIPELINE_STAGE_PIXEL] = 2;
    key.target_count = 1;
    key.target_formats[0] = DXGI_FORMAT_R32G32B32A32_FLOAT;
    key.target_number_formats[0] = LIVERPOOL_NUMBER_FLOAT;
    key.target_write_masks[0] = 0xf;
    key.sample_count = 1;
    key.primitive_type = LIVERPOOL_PRIMITIVE_TRIANGLE_LIST;
    key.depth_clip_enable = 1;
    made = d3d12_pipeline_create(&pipeline, &device, &key, shaders, 0, NULL, &layout_scratch);
    if (made == D3D12_PIPELINE_REFUSED) {
#ifdef _WIN32
        check(0, "the device refuses the pipeline of the translated shaders");
        d3d12_device_destroy(&device);
        return 1;
#else
        printf("d3d12_draw_test: skipped, this Direct3D 12 takes no DXIL\n");
        d3d12_device_destroy(&device);
        return failures ? 1 : 0;
#endif
    }
    check(made == D3D12_PIPELINE_OK, "a pipeline of the translated shaders");
    check(pipeline.layout.parameter_count == 1 &&
              pipeline.layout.stages[D3D12_PIPELINE_STAGE_PIXEL].resource_table == 0 &&
              pipeline.layout.stages[D3D12_PIPELINE_STAGE_PIXEL].resource_descriptors == 2,
          "one table, of the pixel stage's two buffers");

    memset(&image_desc, 0, sizeof(image_desc));
    image_desc.format = DXGI_FORMAT_R32G32B32A32_FLOAT;
    image_desc.dimensions = 2;
    image_desc.sample_count = 1;
    image_desc.mip_count = 1;
    image_desc.depth_or_layers = 1;
    image_desc.width = TARGET_SIZE;
    image_desc.height = TARGET_SIZE;
    image_desc.usage = D3D12_IMAGE_TARGET;
    readback = readback_create(&device, 64u * 1024u);
    if (made != D3D12_PIPELINE_OK || !d3d12_commands_create(&commands, &device) ||
        !d3d12_stream_buffer_create(&stream, &device, 64u * 1024u) ||
        !d3d12_descriptor_ring_create(&descriptors, &device, 64) ||
        !d3d12_descriptor_pool_create(&targets, &device, D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 1) ||
        !d3d12_image_create(&image, &device, &image_desc) || !readback) {
        printf("d3d12_draw_test: the device gives too little to draw with\n");
        return 1;
    }
    memset(&view, 0, sizeof(view));
    view.view_kind = D3D12_IMAGE_VIEW_2D;
    view.mip_count = 1;
    view.layer_count = 1;
    target = d3d12_descriptor_pool_handle(&targets, d3d12_descriptor_pool_take(&targets));
    d3d12_image_view_target(&image, &device, &view, target);

    list = d3d12_commands_begin(&commands, &device);
    /* The buffers' data, in the upload buffer */
    words = (uint32_t*)d3d12_stream_buffer_take(&stream, &device, 16, 16, &offset_one,
                                                &needs_submit);
    if (words) {
        words[0] = 0xdeadbeefu;
        words[1] = 0xdeadbeefu;
        memcpy(&words[2], &buffer_one_third_word, 4);
        words[3] = 0xdeadbeefu;
    }
    words = (uint32_t*)d3d12_stream_buffer_take(&stream, &device, sizeof(buffer_four), 16,
                                                &offset_four, &needs_submit);
    if (words) {
        memcpy(words, buffer_four, sizeof(buffer_four));
    }
    /* Their descriptors, in a table, each at the place the layout gives its resource */
    check(d3d12_descriptor_ring_take(
              &descriptors, &device,
              pipeline.layout.stages[D3D12_PIPELINE_STAGE_PIXEL].resource_descriptors, &table_cpu,
              &table_gpu, &needs_submit),
          "a table for the draw");
    for (i = 0; i < pixel_result.shader.resource_count; i++) {
        const dxil_resource_binding_t* const resource = &pixel_result.resources[i];
        D3D12_CPU_DESCRIPTOR_HANDLE descriptor;
        descriptor.ptr =
            table_cpu.ptr +
            (size_t)pipeline.layout.stages[D3D12_PIPELINE_STAGE_PIXEL].offsets[i] * descriptors.stride;
        if (resource->type == DXIL_RESOURCE_SRV_RAW && resource->space == 0 &&
            resource->lower == 1) {
            buffer_view(&device, &stream, offset_one, 4, descriptor);
            bound++;
        } else if (resource->type == DXIL_RESOURCE_SRV_RAW && resource->space == 0 &&
                   resource->lower == 4) {
            buffer_view(&device, &stream, offset_four, 5, descriptor);
            bound++;
        }
    }
    check(bound == 2, "the shader's two buffers are the registers the program named");

    d3d12_image_transition(&image, list, D3D12_RESOURCE_STATE_RENDER_TARGET);
    ID3D12GraphicsCommandList_OMSetRenderTargets(list, 1, &target, FALSE, NULL);
    ID3D12GraphicsCommandList_ClearRenderTargetView(list, target, cleared, 0,
                                                    NULL);
    /* The registers of a game that draws into the middle of the picture, its
     * top at the top: a viewport of half the size around the centre, scissored
     * by the window */
    memset(&viewport_regs, 0, sizeof(viewport_regs));
    viewport_regs.screen_scissor[2] = 16383;
    viewport_regs.screen_scissor[3] = 16383;
    viewport_regs.window_scissor[2] = (int16_t)TARGET_SIZE;
    viewport_regs.window_scissor[3] = (int16_t)TARGET_SIZE;
    viewport_regs.generic_scissor[2] = (int16_t)TARGET_SIZE;
    viewport_regs.generic_scissor[3] = (int16_t)TARGET_SIZE;
    viewport_regs.viewport_control =
        AMDGPU_VIEWPORT_XSCALE | AMDGPU_VIEWPORT_XOFFSET |
        AMDGPU_VIEWPORT_YSCALE | AMDGPU_VIEWPORT_YOFFSET |
        AMDGPU_VIEWPORT_ZSCALE | AMDGPU_VIEWPORT_ZOFFSET;
    viewport_regs.max_viewport_width = 16384;
    viewport_regs.max_viewport_height = 16384;
    viewport_regs.scale_num = 1;
    viewport_regs.scale_den = 1;
    viewport_regs.viewports = viewport_bounds;
    viewport_regs.viewport_scissors = viewport_scissors;
    viewport_bounds[0] = (float)TARGET_SIZE / 4;
    viewport_bounds[1] = (float)TARGET_SIZE / 2;
    viewport_bounds[2] = -(float)TARGET_SIZE / 4;
    viewport_bounds[3] = (float)TARGET_SIZE / 2;
    viewport_bounds[4] = 1.f;
    viewport_count = amdgpu_viewports(&viewport_regs, viewports);
    d3d12_draw_state_invalidate(&draw_state);
    d3d12_draw_state_viewports(&draw_state, viewports, viewport_count);
    d3d12_draw_state_topology(&draw_state, (uint32_t)pipeline.info.topology);
    check(viewport_count == 1 && draw_state.viewports_y_turned == 0,
          "the registers' viewport, the way round Direct3D 12 has it");
    check((d3d12_draw_state_commit(&draw_state, list) &
           (D3D12_DRAW_STATE_VIEWPORTS | D3D12_DRAW_STATE_SCISSORS |
            D3D12_DRAW_STATE_TOPOLOGY)) ==
              (D3D12_DRAW_STATE_VIEWPORTS | D3D12_DRAW_STATE_SCISSORS |
               D3D12_DRAW_STATE_TOPOLOGY),
          "the draw's state given to the command list");
    ID3D12GraphicsCommandList_SetGraphicsRootSignature(list, pipeline.root_signature);
    ID3D12GraphicsCommandList_SetDescriptorHeaps(list, 1, &descriptors.heap);
    ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(
        list, pipeline.layout.stages[D3D12_PIPELINE_STAGE_PIXEL].resource_table, table_gpu);
    ID3D12GraphicsCommandList_SetPipelineState(list, pipeline.state);
    ID3D12GraphicsCommandList_DrawInstanced(list, 3, 1, 0, 0);
    check(d3d12_image_copy_out(&image, &device, list, 0, 0, readback, 0, &placed) != 0,
          "the target copied out");
    mark = d3d12_commands_submit(&commands, &device);
    d3d12_stream_buffer_commit(&stream, mark);
    d3d12_descriptor_ring_commit(&descriptors, mark);
    d3d12_device_wait(&device, mark);

    range.Begin = 0;
    range.End = 64u * 1024u;
    if (SUCCEEDED(ID3D12Resource_Map(readback, 0, &range, &mapped)) && mapped) {
        uint32_t wrong = 0;
        uint32_t outside = 0;
        uint32_t x;
        uint32_t y;
        float first[4];
        memcpy(first,
               (const uint8_t *)mapped + (size_t)placed.Offset +
                   (size_t)(TARGET_SIZE / 4) * placed.Footprint.RowPitch +
                   (size_t)(TARGET_SIZE / 4) * 16u,
               sizeof(first));
        for (y = 0; y < TARGET_SIZE; y++) {
            for (x = 0; x < TARGET_SIZE; x++) {
                float pixel[4];
                memcpy(pixel,
                       (const uint8_t*)mapped + (size_t)placed.Offset +
                           (size_t)y * placed.Footprint.RowPitch + (size_t)x * 16u,
                       sizeof(pixel));
                if (x >= TARGET_SIZE / 4 && x < TARGET_SIZE * 3 / 4 &&
                    y >= TARGET_SIZE / 4 && y < TARGET_SIZE * 3 / 4) {
                  if (pixel[0] != 0.25f || pixel[1] != 0.5f ||
                      pixel[2] != 0.75f || pixel[3] != 1.0f) {
                    wrong++;
                  }
                } else if (pixel[0] != 0.f || pixel[1] != 0.f ||
                           pixel[2] != 0.f || pixel[3] != 0.f) {
                  outside++;
                }
            }
        }
        if (wrong) {
          printf("d3d12_draw_test: the viewport's first pixel is %g %g %g %g\n",
                 first[0], first[1], first[2], first[3]);
        }
        check(wrong == 0, "every pixel in the viewport is what the shader read "
                          "from the two buffers");
        check(outside == 0, "and none outside it was drawn");
        range.End = 0;
        ID3D12Resource_Unmap(readback, 0, &range);
    } else {
        check(0, "the target read back");
    }

    ID3D12Resource_Release(readback);
    d3d12_image_destroy(&image);
    d3d12_descriptor_pool_destroy(&targets);
    d3d12_descriptor_ring_destroy(&descriptors);
    d3d12_stream_buffer_destroy(&stream);
    d3d12_commands_destroy(&commands);
    d3d12_pipeline_destroy(&pipeline);
    d3d12_device_destroy(&device);
    if (failures) {
        return 1;
    }
    printf("d3d12_draw_test: ok, a translated shader drew what its buffers "
           "hold, where the "
           "registers' viewport is\n");
    return 0;
}
