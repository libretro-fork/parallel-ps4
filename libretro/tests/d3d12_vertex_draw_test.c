/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* A draw from vertex buffers, end to end: a vertex shader and a pixel shader
 * translated from programs of the IR, the vertex shader reading three
 * attributes as a fetch shader would name them (a position and a colour in one
 * buffer of the game's memory, an offset an instance in another); the pipeline
 * key's inputs, the stretches of memory to put before the GPU and the views to
 * bind all from d3d12_draw_state.c; the memory copied into the upload buffer
 * once a stretch; two instances drawn, and every pixel compared. The shaders
 * are given to the pipeline as the renderer keeps them (d3d12_shader.c), after
 * what the translator made them in has been written over.
 *
 * It needs a Direct3D 12 that takes DXIL: Windows', or vkd3d-proton (the wine
 * rig). The distribution's vkd3d takes none, and there the test says so and
 * passes. */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "shader_recompiler/backend/dxil/dxil_emit.h"
#include "shader_recompiler/backend/dxil/dxil_shader.h"
#include "video_core/renderer_d3d12/d3d12_commands.h"
#include "video_core/renderer_d3d12/d3d12_descriptors.h"
#include "video_core/renderer_d3d12/d3d12_draw_state.h"
#include "video_core/renderer_d3d12/d3d12_image.h"
#include "video_core/renderer_d3d12/d3d12_pipeline.h"
#include "video_core/renderer_d3d12/d3d12_shader.h"
#include "video_core/renderer_d3d12/d3d12_stream_buffer.h"
#include "video_core/renderer_d3d12/liverpool_to_d3d12.h"

static int failures;

static void check(int ok, const char* what) {
    if (!ok) {
        printf("d3d12_vertex_draw_test: FAILED: %s\n", what);
        failures++;
    }
}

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

static void program_begin(unsigned stage) {
    memset(&program, 0, sizeof(program));
    program.stage = stage;
    program.nodes = program_nodes;
    program.blocks = program_blocks;
    program.insts = program_insts;
    program.args = program_args;
    program_blocks[0].first_inst = 0;
    program_blocks[0].inst_count = 0;
    program.block_count = 1;
    program_nodes[0].type = DXIL_IR_NODE_BLOCK;
    program_nodes[1].type = DXIL_IR_NODE_RETURN;
    program.node_count = 2;
}

static dxil_ir_value_t get(unsigned attribute, unsigned component) {
    return INST(add(DXIL_IR_OP_GetAttribute, DXIL_IR_TYPE_F32, 3, ATTRIBUTE(attribute),
                    U32(component), U32(0)));
}

static void set(unsigned attribute, dxil_ir_value_t value, unsigned component) {
    add(DXIL_IR_OP_SetAttribute, DXIL_IR_TYPE_VOID, 3, ATTRIBUTE(attribute), value, U32(component));
}

/* The position: attribute 0's two floats, x moved by attribute 2's first. The
 * colour, attribute 1's four floats, handed on. */
static void build_vertex_program(void) {
    dxil_ir_value_t x;
    dxil_ir_value_t y;
    unsigned i;
    program_begin(DXIL_SHADER_VERTEX);
    x = INST(add(DXIL_IR_OP_FPAdd32, DXIL_IR_TYPE_F32, 2, get(DXIL_IR_ATTRIBUTE_PARAM0, 0),
                 get(DXIL_IR_ATTRIBUTE_PARAM0 + 2, 0)));
    y = get(DXIL_IR_ATTRIBUTE_PARAM0, 1);
    set(DXIL_IR_ATTRIBUTE_POSITION0, x, 0);
    set(DXIL_IR_ATTRIBUTE_POSITION0, y, 1);
    set(DXIL_IR_ATTRIBUTE_POSITION0, F32(0), 2);
    set(DXIL_IR_ATTRIBUTE_POSITION0, F32(0x3f800000u), 3);
    for (i = 0; i < 4; i++) {
        set(DXIL_IR_ATTRIBUTE_PARAM0, get(DXIL_IR_ATTRIBUTE_PARAM0 + 1, i), i);
    }
}

static void build_pixel_program(void) {
    unsigned i;
    program_begin(DXIL_SHADER_PIXEL);
    for (i = 0; i < 4; i++) {
        set(DXIL_IR_ATTRIBUTE_RENDER_TARGET0, get(DXIL_IR_ATTRIBUTE_PARAM0, i), i);
    }
}

static unsigned char vertex_container[8192];
static unsigned char pixel_container[8192];
static dxil_emit_result_t vertex_result;
static dxil_emit_result_t pixel_result;

/* Translates the program; the container's size, 0 if it is refused */
static size_t translate(unsigned char* container, size_t room, dxil_emit_result_t* result) {
    static const dxil_limits_t limits = {48, 128, 32, 192, 256, 512, 8, 256, 1024, 16, 2048};
    const size_t storage_size = dxil_module_storage(&limits);
    void* const storage = malloc(storage_size);
    const size_t scratch_size = dxil_emit_scratch_size(&program);
    void* const scratch = malloc(scratch_size ? scratch_size : 1);
    dxil_module_t* module;
    size_t size = 0;
    if (storage && scratch) {
        module = dxil_module_init(storage, storage_size, &limits);
        if (module && dxil_emit(&program, module, scratch, scratch_size, result)) {
            size = dxil_shader_write(container, room, &result->shader, module);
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
    if (FAILED(ID3D12Device_CreateCommittedResource(device->device, &heap, D3D12_HEAP_FLAG_NONE,
                                                    &desc, D3D12_RESOURCE_STATE_COPY_DEST, NULL,
                                                    &IID_ID3D12Resource, (void**)&buffer))) {
        return NULL;
    }
    return buffer;
}

/* A view of @words 32-bit words of the upload buffer from @offset, as a shader
 * reads a buffer of the game's */
/* The game's memory: six vertices of a rectangle over the left quarter of the
 * picture, each a position and a colour, 24 bytes a vertex; and, a little
 * further on, an offset an instance */
static const struct {
    float vertices[6][6];
    float between[4];
    float instance_offsets[2][2];
} memory = {
    {
        {-1.0f, -1.0f, 0.25f, 0.5f, 0.75f, 1.0f},
        {-1.0f, 1.0f, 0.25f, 0.5f, 0.75f, 1.0f},
        {-0.5f, 1.0f, 0.25f, 0.5f, 0.75f, 1.0f},
        {-1.0f, -1.0f, 0.25f, 0.5f, 0.75f, 1.0f},
        {-0.5f, 1.0f, 0.25f, 0.5f, 0.75f, 1.0f},
        {-0.5f, -1.0f, 0.25f, 0.5f, 0.75f, 1.0f},
    },
    {9.0f, 9.0f, 9.0f, 9.0f},
    {{0.0f, 0.0f}, {1.0f, 0.0f}},
};

int main(void) {
    static d3d12_pipeline_layout_scratch_t layout_scratch;
    static d3d12_pipeline_t pipeline;
    static d3d12_draw_state_t draw_state;
    static const float cleared[4] = {0.f, 0.f, 0.f, 0.f};
    d3d12_device_t device;
    d3d12_commands_t commands;
    d3d12_stream_buffer_t stream;
    d3d12_descriptor_pool_t targets;
    d3d12_image_t image;
    d3d12_image_desc_t image_desc;
    d3d12_image_view_desc_t view;
    d3d12_pipeline_shader_t shaders[D3D12_PIPELINE_STAGES];
    d3d12_pipeline_key_t key;
    d3d12_vertex_attribute_t attributes[3];
    d3d12_vertex_range_t ranges[3];
    D3D12_VERTEX_BUFFER_VIEW views[3];
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT placed;
    D3D12_CPU_DESCRIPTOR_HANDLE target;
    D3D12_RANGE range;
    ID3D12GraphicsCommandList* list;
    ID3D12Resource* readback;
    d3d12_shader_t* kept_vertex;
    d3d12_shader_t* kept_pixel;
    amdgpu_viewport_t viewport;
    void* mapped = NULL;
    uint64_t mark;
    size_t vertex_size;
    size_t pixel_size;
    unsigned range_count;
    unsigned i;
    int made;
    char why[96];
    why[0] = 0;
    if (!d3d12_device_create(&device, NULL, why, sizeof(why))) {
        printf("d3d12_vertex_draw_test: skipped, %s\n", why);
        return 0;
    }

    build_vertex_program();
    vertex_size = translate(vertex_container, sizeof(vertex_container), &vertex_result);
    build_pixel_program();
    pixel_size = translate(pixel_container, sizeof(pixel_container), &pixel_result);
    check(vertex_size != 0 && vertex_result.shader.input_count == 3,
          "a vertex shader translated, reading three attributes");
    check(pixel_size != 0, "a pixel shader translated");
    if (!vertex_size || !pixel_size) {
        d3d12_device_destroy(&device);
        return 1;
    }
    /* Kept as the renderer keeps a translated shader; what they were made in is
     * then written over, as the translator's memory is by the next shader */
    kept_vertex = d3d12_shader_create(vertex_container, vertex_size, &vertex_result);
    kept_pixel = d3d12_shader_create(pixel_container, pixel_size, &pixel_result);
    memset(vertex_container, 0xcd, sizeof(vertex_container));
    memset(pixel_container, 0xcd, sizeof(pixel_container));
    memset(&vertex_result, 0xcd, sizeof(vertex_result));
    memset(&pixel_result, 0xcd, sizeof(pixel_result));
    check(kept_vertex && kept_pixel, "the two shaders kept");
    if (!kept_vertex || !kept_pixel) {
        d3d12_device_destroy(&device);
        return 1;
    }
    check(kept_vertex->kind == DXIL_SHADER_VERTEX && kept_vertex->input_count == 3 &&
              kept_vertex->bytecode_size == vertex_size && kept_pixel->kind == DXIL_SHADER_PIXEL &&
              kept_pixel->resource_count == 0 && kept_pixel->input_count >= 1,
          "what was said of them kept with them");
    memset(shaders, 0, sizeof(shaders));
    d3d12_shader_stage(kept_vertex, &shaders[D3D12_PIPELINE_STAGE_VERTEX]);
    d3d12_shader_stage(kept_pixel, &shaders[D3D12_PIPELINE_STAGE_PIXEL]);
    d3d12_shader_stage(NULL, &shaders[D3D12_PIPELINE_STAGE_GEOMETRY]);
    check(shaders[D3D12_PIPELINE_STAGE_GEOMETRY].bytecode == NULL,
          "no shader is a stage the pipeline has not");

    /* The attributes, as the fetch shader's descriptors would give them: the
     * addresses are this program's own memory */
    memset(attributes, 0, sizeof(attributes));
    attributes[0].address = (uint64_t)(size_t)&memory.vertices[0][0];
    attributes[0].size = sizeof(memory.vertices);
    attributes[0].stride = sizeof(memory.vertices[0]);
    attributes[0].data_format = LIVERPOOL_FORMAT_32_32;
    attributes[0].number_format = LIVERPOOL_NUMBER_FLOAT;
    attributes[1].address = (uint64_t)(size_t)&memory.vertices[0][2];
    attributes[1].size = sizeof(memory.vertices) - 2 * sizeof(float);
    attributes[1].stride = sizeof(memory.vertices[0]);
    attributes[1].data_format = LIVERPOOL_FORMAT_32_32_32_32;
    attributes[1].number_format = LIVERPOOL_NUMBER_FLOAT;
    attributes[2].address = (uint64_t)(size_t)&memory.instance_offsets[0][0];
    attributes[2].size = sizeof(memory.instance_offsets);
    attributes[2].stride = sizeof(memory.instance_offsets[0]);
    attributes[2].data_format = LIVERPOOL_FORMAT_32_32;
    attributes[2].number_format = LIVERPOOL_NUMBER_FLOAT;
    attributes[2].step = D3D12_VERTEX_STEP_INSTANCE;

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
    key.vertex_input_count = 3;
    check(d3d12_vertex_inputs_key(attributes, 3, 1, 1, key.vertex_inputs) == 0,
          "the key's vertex inputs");
    made = d3d12_pipeline_create(&pipeline, &device, &key, shaders, 0, NULL, &layout_scratch);
    if (made == D3D12_PIPELINE_REFUSED) {
#ifdef _WIN32
        check(0, "the device refuses the pipeline of the translated shaders");
        d3d12_device_destroy(&device);
        return 1;
#else
        printf("d3d12_vertex_draw_test: skipped, this Direct3D 12 takes no DXIL\n");
        d3d12_device_destroy(&device);
        return failures ? 1 : 0;
#endif
    }
    check(made == D3D12_PIPELINE_OK, "the pipeline, with its three inputs");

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
        !d3d12_descriptor_pool_create(&targets, &device, D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 1) ||
        !d3d12_image_create(&image, &device, &image_desc) || !readback) {
        printf("d3d12_vertex_draw_test: the device gives too little to draw with\n");
        return 1;
    }
    memset(&view, 0, sizeof(view));
    view.view_kind = D3D12_IMAGE_VIEW_2D;
    view.mip_count = 1;
    view.layer_count = 1;
    target = d3d12_descriptor_pool_handle(&targets, d3d12_descriptor_pool_take(&targets));
    d3d12_image_view_target(&image, &device, &view, target);

    list = d3d12_commands_begin(&commands, &device);
    /* The vertex buffers' memory, once a stretch, into the upload buffer */
    range_count = d3d12_vertex_ranges(attributes, 3, ranges);
    check(range_count == 2, "two stretches of memory for three attributes");
    for (i = 0; i < range_count; i++) {
        const uint64_t size = ranges[i].end - ranges[i].begin;
        uint64_t offset = 0;
        int needs_submit = 0;
        void* const to =
            d3d12_stream_buffer_take(&stream, &device, size, 4, &offset, &needs_submit);
        check(to != NULL, "room in the upload buffer");
        if (to) {
            memcpy(to, (const void*)(size_t)ranges[i].begin, (size_t)size);
        }
        ranges[i].gpu_address = stream.gpu_address + offset;
    }
    d3d12_vertex_views(attributes, 3, ranges, range_count, views);

    d3d12_image_transition(&image, list, D3D12_RESOURCE_STATE_RENDER_TARGET);
    ID3D12GraphicsCommandList_OMSetRenderTargets(list, 1, &target, FALSE, NULL);
    ID3D12GraphicsCommandList_ClearRenderTargetView(list, target, cleared, 0, NULL);
    memset(&viewport, 0, sizeof(viewport));
    viewport.y = (float)TARGET_SIZE;
    viewport.width = (float)TARGET_SIZE;
    viewport.height = -(float)TARGET_SIZE;
    viewport.max_depth = 1.f;
    viewport.scissor_width = TARGET_SIZE;
    viewport.scissor_height = TARGET_SIZE;
    d3d12_draw_state_invalidate(&draw_state);
    d3d12_draw_state_viewports(&draw_state, &viewport, 1);
    d3d12_draw_state_topology(&draw_state, (uint32_t)pipeline.info.topology);
    d3d12_draw_state_commit(&draw_state, list);
    ID3D12GraphicsCommandList_SetGraphicsRootSignature(list, pipeline.root_signature);
    ID3D12GraphicsCommandList_SetPipelineState(list, pipeline.state);
    ID3D12GraphicsCommandList_IASetVertexBuffers(list, 0, 3, views);
    ID3D12GraphicsCommandList_DrawInstanced(list, 6, 2, 0, 0);
    check(d3d12_image_copy_out(&image, &device, list, 0, 0, readback, 0, &placed) != 0,
          "the target copied out");
    mark = d3d12_commands_submit(&commands, &device);
    d3d12_stream_buffer_commit(&stream, mark);
    d3d12_device_wait(&device, mark);

    range.Begin = 0;
    range.End = 64u * 1024u;
    if (SUCCEEDED(ID3D12Resource_Map(readback, 0, &range, &mapped)) && mapped) {
        uint32_t wrong = 0;
        uint32_t outside = 0;
        uint32_t x;
        uint32_t y;
        for (y = 0; y < TARGET_SIZE; y++) {
            for (x = 0; x < TARGET_SIZE; x++) {
                /* The first instance is the first quarter's columns, the second, one to
                 * the right in clip space, the third's */
                const uint32_t quarter = x / (TARGET_SIZE / 4);
                float pixel[4];
                memcpy(pixel,
                       (const uint8_t*)mapped + (size_t)placed.Offset +
                           (size_t)y * placed.Footprint.RowPitch + (size_t)x * 16u,
                       sizeof(pixel));
                if (quarter == 0 || quarter == 2) {
                    if (pixel[0] != 0.25f || pixel[1] != 0.5f || pixel[2] != 0.75f ||
                        pixel[3] != 1.0f) {
                        if (!wrong) {
                            printf("d3d12_vertex_draw_test: pixel %u,%u is %g %g %g %g\n", x, y,
                                   pixel[0], pixel[1], pixel[2], pixel[3]);
                        }
                        wrong++;
                    }
                } else if (pixel[0] != 0.f || pixel[1] != 0.f || pixel[2] != 0.f ||
                           pixel[3] != 0.f) {
                    outside++;
                }
            }
        }
        check(wrong == 0, "both instances drawn where their offsets put them, in the colour "
                          "the vertex buffer holds");
        check(outside == 0, "and nothing drawn elsewhere");
        range.End = 0;
        ID3D12Resource_Unmap(readback, 0, &range);
    } else {
        check(0, "the target read back");
    }

    ID3D12Resource_Release(readback);
    d3d12_image_destroy(&image);
    d3d12_descriptor_pool_destroy(&targets);
    d3d12_stream_buffer_destroy(&stream);
    d3d12_commands_destroy(&commands);
    d3d12_pipeline_destroy(&pipeline);
    d3d12_shader_free(kept_vertex);
    d3d12_shader_free(kept_pixel);
    d3d12_device_destroy(&device);
    if (failures) {
        return 1;
    }
    printf("d3d12_vertex_draw_test: ok, two instances drawn from vertex buffers\n");
    return 0;
}
