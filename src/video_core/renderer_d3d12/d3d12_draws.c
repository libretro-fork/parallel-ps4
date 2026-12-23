/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "video_core/renderer_d3d12/d3d12_draws.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "shader_recompiler/backend/dxil/dxil_host.h"
#include "shader_recompiler/backend/dxil/dxil_shader.h"
#include "video_core/amdgpu/index_range.h"
#include "video_core/renderer_d3d12/liverpool_to_d3d12.h"

#define D3D12_DRAWS_STREAM_BYTES ((uint64_t)128 * 1024 * 1024)
#define D3D12_DRAWS_DESCRIPTORS 262144u
#define D3D12_DRAWS_BATCHES 32
/* A target not drawn into for this many frames is let go; for the fewer when half the places
 * for them are taken */
#define D3D12_DRAWS_TARGET_FRAMES_FULL 8u
#define D3D12_DRAWS_TARGET_FRAMES 600u
/* A shader's raw view of a buffer starts at a multiple of this */
#define D3D12_DRAWS_BUFFER_ALIGNMENT 16u
/* Images of the game's textures kept while they are not drawn with, where the device does not
 * say how much memory there is */
#define D3D12_DRAWS_TEXTURE_BYTES ((uint64_t)2 * 1024 * 1024 * 1024)
/* A target another size than the texture where it was drawn, and not drawn into for this many
 * frames: the game has put something else there since */
#define D3D12_DRAWS_STALE_FRAMES 2u

/* A shader reads it, whichever stage's */
#define D3D12_DRAWS_SAMPLED                                                                        \
    ((D3D12_RESOURCE_STATES)(D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE |                          \
                             D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE))

/* --- The game's picture shown --- */

static dxil_ir_value_t d3d12_draws_value(unsigned type, uint32_t bits) {
    dxil_ir_value_t value;
    memset(&value, 0, sizeof(value));
    value.type = type;
    value.payload = bits;
    return value;
}

/* A pixel shader that gives the texture laid over the target: image 0, sampler 0, at the
 * coordinates the full-screen vertex shader hands on. The container's size, 0 if not. */
static size_t d3d12_draws_show_pixel(void* out, size_t room, dxil_emit_result_t* result) {
    dxil_ir_program_t program;
    dxil_ir_node_t nodes[2];
    dxil_ir_block_t block;
    dxil_ir_inst_t insts[12];
    dxil_ir_value_t args[40];
    dxil_ir_image_t image;
    dxil_limits_t limits;
    dxil_module_t* module;
    void* storage;
    void* scratch;
    size_t storage_size;
    size_t scratch_size;
    size_t size = 0;
    uint32_t inst = 0;
    uint32_t arg = 0;
    uint32_t i;
    memset(&program, 0, sizeof(program));
    memset(nodes, 0, sizeof(nodes));
    memset(&block, 0, sizeof(block));
    memset(insts, 0, sizeof(insts));
    memset(&image, 0, sizeof(image));
    image.kind = DXIL_RESOURCE_KIND_TEXTURE_2D;
    image.component = DXIL_SIGNATURE_FLOAT32;
#define SHOW_INST(op, kind, count)                                                                 \
    insts[inst].opcode = (uint16_t)(op);                                                           \
    insts[inst].type = (kind);                                                                     \
    insts[inst].arg_count = (uint16_t)(count);                                                     \
    insts[inst].first_arg = arg;                                                                   \
    inst++
#define SHOW_ARG(kind, bits) args[arg++] = d3d12_draws_value((kind), (bits))
    for (i = 0; i < 2; i++) { /* 0, 1: the coordinates */
        SHOW_INST(DXIL_IR_OP_GetAttribute, DXIL_IR_TYPE_F32, 3);
        SHOW_ARG(DXIL_IR_TYPE_ATTRIBUTE, DXIL_IR_ATTRIBUTE_PARAM0);
        SHOW_ARG(DXIL_IR_TYPE_U32, i);
        SHOW_ARG(DXIL_IR_TYPE_U32, 0);
    }
    SHOW_INST(DXIL_IR_OP_CompositeConstructF32x2, DXIL_IR_TYPE_F32X2, 2); /* 2 */
    SHOW_ARG(DXIL_IR_TYPE_OPAQUE, 0);
    SHOW_ARG(DXIL_IR_TYPE_OPAQUE, 1);
    SHOW_INST(DXIL_IR_OP_ImageSampleImplicitLod, DXIL_IR_TYPE_F32X4, 4); /* 3 */
    SHOW_ARG(DXIL_IR_TYPE_U32, 0);
    SHOW_ARG(DXIL_IR_TYPE_OPAQUE, 2);
    SHOW_ARG(DXIL_IR_TYPE_VOID, 0);
    SHOW_ARG(DXIL_IR_TYPE_VOID, 0);
    for (i = 0; i < 4; i++) {
        if (i < 3) {
            SHOW_INST(DXIL_IR_OP_CompositeExtractF32x4, DXIL_IR_TYPE_F32, 2);
            SHOW_ARG(DXIL_IR_TYPE_OPAQUE, 3);
            SHOW_ARG(DXIL_IR_TYPE_U32, i);
        }
        SHOW_INST(DXIL_IR_OP_SetAttribute, DXIL_IR_TYPE_VOID, 3);
        SHOW_ARG(DXIL_IR_TYPE_ATTRIBUTE, DXIL_IR_ATTRIBUTE_RENDER_TARGET0);
        if (i < 3) {
            SHOW_ARG(DXIL_IR_TYPE_OPAQUE, inst - 2u);
        } else {
            SHOW_ARG(DXIL_IR_TYPE_F32, 0x3f800000u); /* the picture is not seen through */
        }
        SHOW_ARG(DXIL_IR_TYPE_U32, i);
    }
#undef SHOW_INST
#undef SHOW_ARG
    block.inst_count = inst;
    nodes[0].type = DXIL_IR_NODE_BLOCK;
    nodes[1].type = DXIL_IR_NODE_RETURN;
    program.stage = DXIL_SHADER_PIXEL;
    program.nodes = nodes;
    program.node_count = 2;
    program.blocks = &block;
    program.block_count = 1;
    program.insts = insts;
    program.inst_count = inst;
    program.args = args;
    program.arg_count = arg;
    program.images = &image;
    program.image_count = 1;
    program.user_data_buffer = DXIL_IR_NO_BUFFER;
    dxil_emit_limits(&program, &limits);
    storage_size = dxil_module_storage(&limits);
    scratch_size = dxil_emit_scratch_size(&program);
    storage = malloc(storage_size);
    scratch = malloc(scratch_size ? scratch_size : 1u);
    if (storage && scratch) {
        module = dxil_module_init(storage, storage_size, &limits);
        if (module && dxil_emit(&program, module, scratch, scratch_size, result)) {
            size = dxil_shader_write(out, room, &result->shader, module);
        }
    }
    free(scratch);
    free(storage);
    return size;
}

static int d3d12_draws_show_create(d3d12_draws_t* draws) {
    enum { SHOW_ROOM = 16384 };
    d3d12_pipeline_shader_t shaders[D3D12_PIPELINE_STAGES];
    d3d12_pipeline_layout_scratch_t* const layout_scratch =
        (d3d12_pipeline_layout_scratch_t*)malloc(sizeof(*layout_scratch));
    dxil_emit_result_t* const result = (dxil_emit_result_t*)malloc(sizeof(*result));
    const size_t host_scratch_size = dxil_host_scratch_size();
    void* const host_scratch = malloc(host_scratch_size);
    uint8_t* const vertex = (uint8_t*)malloc(SHOW_ROOM);
    uint8_t* const pixel = (uint8_t*)malloc(SHOW_ROOM);
    d3d12_pipeline_key_t key;
    int made = 0;
    memset(shaders, 0, sizeof(shaders));
    if (layout_scratch && result && host_scratch && vertex && pixel) {
        d3d12_pipeline_shader_t* const vs = &shaders[D3D12_PIPELINE_STAGE_VERTEX];
        d3d12_pipeline_shader_t* const ps = &shaders[D3D12_PIPELINE_STAGE_PIXEL];
        vs->bytecode = vertex;
        vs->bytecode_size =
            dxil_host_fullscreen_vertex(vertex, SHOW_ROOM, host_scratch, host_scratch_size);
        ps->bytecode = pixel;
        ps->bytecode_size = d3d12_draws_show_pixel(pixel, SHOW_ROOM, result);
        ps->resources = result->resources;
        ps->resource_count = result->shader.resource_count;
        d3d12_pipeline_key_init(&key);
        key.target_count = 1;
        key.target_formats[0] = draws->show_format;
        key.target_number_formats[0] = LIVERPOOL_NUMBER_UNORM;
        key.target_write_masks[0] = 0xf;
        key.logic_op = LIVERPOOL_LOGIC_COPY;
        key.sample_count = 1;
        key.primitive_type = LIVERPOOL_PRIMITIVE_TRIANGLE_LIST;
        key.depth_clip_enable = 1;
        made = vs->bytecode_size != 0 && ps->bytecode_size != 0 &&
               d3d12_pipeline_create(&draws->show_pipeline, &draws->device, &key, shaders, 0, NULL,
                                     layout_scratch) == D3D12_PIPELINE_OK;
    }
    free(pixel);
    free(vertex);
    free(host_scratch);
    free(result);
    free(layout_scratch);
    return made;
}

/* --- Made and let go --- */

int d3d12_draws_create(d3d12_draws_t* draws, const d3d12_device_t* device, uint16_t show_format) {
    memset(draws, 0, sizeof(*draws));
    draws->show_format = show_format;
    if (!d3d12_device_share(&draws->device, device)) {
        memset(&draws->device, 0, sizeof(draws->device));
        return 0;
    }
    draws->targets = (d3d12_drawn_target_t*)calloc(D3D12_DRAWS_TARGETS, sizeof(*draws->targets));
    if (!draws->targets || !d3d12_commands_create(&draws->commands, &draws->device) ||
        !d3d12_stream_buffer_create(&draws->stream, &draws->device, D3D12_DRAWS_STREAM_BYTES) ||
        !d3d12_descriptor_ring_create(&draws->descriptors, &draws->device,
                                      D3D12_DRAWS_DESCRIPTORS) ||
        !d3d12_sampler_tables_create(&draws->samplers, &draws->device) ||
        !d3d12_descriptor_pool_create(&draws->colour_views, &draws->device,
                                      D3D12_DESCRIPTOR_HEAP_TYPE_RTV, D3D12_DRAWS_TARGETS) ||
        !d3d12_descriptor_pool_create(&draws->depth_views, &draws->device,
                                      D3D12_DESCRIPTOR_HEAP_TYPE_DSV, D3D12_DRAWS_TARGETS * 2u) ||
        !d3d12_pipeline_cache_init(&draws->pipelines) ||
        !d3d12_pipeline_maker_start(&draws->maker, &draws->device) ||
        !d3d12_draws_show_create(draws)) {
        d3d12_draws_destroy(draws);
        return 0;
    }
    return 1;
}

int d3d12_draws_textures(d3d12_draws_t* draws, const d3d12_textures_host_t* host) {
    /* Half of what the system leaves the program: targets and the frontend want theirs */
    const uint64_t memory = d3d12_device_memory(&draws->device);
    return d3d12_textures_create(&draws->textures, &draws->device, host,
                                 memory ? memory / 2u : D3D12_DRAWS_TEXTURE_BYTES);
}

void d3d12_draws_destroy(d3d12_draws_t* draws) {
    uint32_t i;
    if (!draws->device.device) {
        return;
    }
    d3d12_draws_submit(draws);
    d3d12_device_wait(&draws->device, draws->device.fence_submitted);
    d3d12_pipeline_maker_stop(&draws->maker);
    d3d12_pipeline_cache_destroy(&draws->pipelines);
    d3d12_pipeline_destroy(&draws->show_pipeline);
    for (i = 0; i < draws->target_count; i++) {
        d3d12_image_destroy(&draws->targets[i].image);
    }
    free(draws->targets);
    if (draws->textures.host) {
        d3d12_textures_destroy(&draws->textures);
    }
    d3d12_descriptor_pool_destroy(&draws->depth_views);
    d3d12_descriptor_pool_destroy(&draws->colour_views);
    d3d12_sampler_tables_destroy(&draws->samplers);
    d3d12_descriptor_ring_destroy(&draws->descriptors);
    d3d12_stream_buffer_destroy(&draws->stream);
    d3d12_commands_destroy(&draws->commands);
    d3d12_device_destroy(&draws->device);
    memset(draws, 0, sizeof(*draws));
}

/* --- The list --- */

/* Nothing of a draw is set on the list any more */
static void d3d12_draws_unset(d3d12_draws_t* draws) {
    d3d12_draw_state_invalidate(&draws->state);
    draws->pipeline = NULL;
    draws->bound_any = 0;
}

static ID3D12GraphicsCommandList* d3d12_draws_begin(d3d12_draws_t* draws) {
    ID3D12DescriptorHeap* heaps[2];
    if (draws->list) {
        return draws->list;
    }
    draws->list = d3d12_commands_begin(&draws->commands, &draws->device);
    if (!draws->list) {
        return NULL;
    }
    heaps[0] = draws->descriptors.heap;
    heaps[1] = draws->samplers.heap;
    ID3D12GraphicsCommandList_SetDescriptorHeaps(draws->list, 2, heaps);
    d3d12_draws_unset(draws);
    return draws->list;
}

ID3D12GraphicsCommandList* d3d12_draws_list(d3d12_draws_t* draws) {
    ID3D12GraphicsCommandList* const list = d3d12_draws_begin(draws);
    d3d12_draws_unset(draws);
    return list;
}

uint64_t d3d12_draws_submit(d3d12_draws_t* draws) {
    uint64_t mark;
    uint32_t i;
    if (!draws->list) {
        return draws->device.fence_submitted;
    }
    mark = d3d12_commands_submit(&draws->commands, &draws->device);
    draws->list = NULL;
    d3d12_stream_buffer_commit(&draws->stream, mark);
    d3d12_descriptor_ring_commit(&draws->descriptors, mark);
    d3d12_textures_commit(&draws->textures, mark);
    for (i = 0; i < draws->target_count; i++) {
        if (draws->targets[i].last_mark == 0) {
            draws->targets[i].last_mark = mark;
        }
    }
    return mark;
}

/* --- Targets --- */

/* Whether a target of @format is made so that it can be looked at under another number format
 * of its family. The ones games do that with: a typeless resource can cost the GPU its
 * compression. */
static int d3d12_draws_is_mutable(uint16_t format) {
    switch (format) {
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
    case DXGI_FORMAT_R32_FLOAT:
    case DXGI_FORMAT_R32_UINT:
    case DXGI_FORMAT_R32_SINT:
        return 1;
    default:
        return 0;
    }
}

/* The format whose numbers are those @format stores, without the sRGB curve */
static uint16_t d3d12_draws_plain_format(uint16_t format) {
    switch (format) {
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        return DXGI_FORMAT_R8G8B8A8_UNORM;
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
        return DXGI_FORMAT_B8G8R8A8_UNORM;
    default:
        return format;
    }
}

static void d3d12_draws_target_drop(d3d12_draws_t* draws, uint32_t number) {
    d3d12_drawn_target_t* const target = &draws->targets[number];
    if (target->last_mark == 0) {
        d3d12_draws_submit(draws);
    }
    d3d12_device_wait(&draws->device, target->last_mark);
    d3d12_descriptor_pool_give_back(
        (target->image.desc.usage & D3D12_IMAGE_DEPTH) ? &draws->depth_views : &draws->colour_views,
        target->view);
    if (target->image.desc.usage & D3D12_IMAGE_DEPTH) {
        d3d12_descriptor_pool_give_back(&draws->depth_views, target->view_read_only);
    }
    d3d12_image_destroy(&target->image);
    draws->target_count--;
    if (number != draws->target_count) {
        *target = draws->targets[draws->target_count];
    }
    memset(&draws->targets[draws->target_count], 0, sizeof(*target));
}

/* Room for all the targets a draw can have, before any is looked for: the ones drawn into
 * longest ago go. It moves targets about. */
static void d3d12_draws_target_room(d3d12_draws_t* draws) {
    while (draws->target_count > D3D12_DRAWS_TARGETS - (D3D12_PIPELINE_TARGETS + 1u)) {
        uint32_t oldest = 0;
        uint32_t i;
        for (i = 1; i < draws->target_count; i++) {
            if (draws->frame - draws->targets[i].used_frame >
                draws->frame - draws->targets[oldest].used_frame) {
                oldest = i;
            }
        }
        d3d12_draws_target_drop(draws, oldest);
    }
}

/* The target the game has at @wanted, of @format: found, or made and cleared to nought. The
 * number of it, or D3D12_DRAWS_TARGETS when there can be none. */
static uint32_t d3d12_draws_target(d3d12_draws_t* draws, const d3d12_draw_target_t* wanted,
                                   uint16_t format, uint32_t samples, int is_depth,
                                   float clear_depth) {
    const uint32_t usage =
        is_depth ? D3D12_IMAGE_DEPTH
                 : D3D12_IMAGE_TARGET | (d3d12_draws_is_mutable(format) ? D3D12_IMAGE_MUTABLE : 0u);
    ID3D12GraphicsCommandList* list;
    D3D12_CPU_DESCRIPTOR_HANDLE handle;
    d3d12_drawn_target_t* target;
    d3d12_image_desc_t desc;
    d3d12_image_view_desc_t view;
    uint32_t i;
    for (i = 0; i < draws->target_count; i++) {
        const d3d12_image_desc_t* const have = &draws->targets[i].image.desc;
        if (draws->targets[i].address == wanted->address && have->width == wanted->width &&
            have->height == wanted->height && have->format == format && have->usage == usage &&
            have->sample_count == samples) {
            draws->targets[i].used_frame = draws->frame;
            draws->targets[i].meta_address = wanted->meta_address;
            return i;
        }
    }
    if (draws->target_count == D3D12_DRAWS_TARGETS) {
        return D3D12_DRAWS_TARGETS;
    }
    memset(&desc, 0, sizeof(desc));
    desc.format = format;
    desc.dimensions = 2;
    desc.sample_count = (uint8_t)samples;
    desc.mip_count = 1;
    desc.usage = (uint8_t)usage;
    desc.depth_or_layers = 1;
    desc.width = wanted->width;
    desc.height = wanted->height;
    target = &draws->targets[draws->target_count];
    memset(target, 0, sizeof(*target));
    if (wanted->width == 0 || wanted->height == 0 ||
        !d3d12_image_create(&target->image, &draws->device, &desc)) {
        return D3D12_DRAWS_TARGETS;
    }
    target->address = wanted->address;
    target->used_frame = draws->frame;
    target->meta_address = wanted->meta_address;
    target->view =
        d3d12_descriptor_pool_take(is_depth ? &draws->depth_views : &draws->colour_views);
    memset(&view, 0, sizeof(view));
    view.view_kind = D3D12_IMAGE_VIEW_2D;
    view.mip_count = 1;
    view.layer_count = 1;
    /* What the game's memory has there is not known here. One with its tiles described
     * elsewhere starts cleared, as a game does before it draws into it; another as nought. */
    list = d3d12_draws_begin(draws);
    if (target->view == D3D12_DESCRIPTOR_POOL_NONE || !list) {
        d3d12_image_destroy(&target->image);
        return D3D12_DRAWS_TARGETS;
    }
    if (is_depth) {
        handle = d3d12_descriptor_pool_handle(&draws->depth_views, target->view);
        d3d12_image_view_depth(&target->image, &draws->device, &view, 0, handle);
        target->view_read_only = d3d12_descriptor_pool_take(&draws->depth_views);
        d3d12_image_view_depth(
            &target->image, &draws->device, &view, 1,
            d3d12_descriptor_pool_handle(&draws->depth_views, target->view_read_only));
        d3d12_image_transition(&target->image, list, D3D12_RESOURCE_STATE_DEPTH_WRITE);
        ID3D12GraphicsCommandList_ClearDepthStencilView(
            list, handle,
            liverpool_d3d12_stencil_view_format((DXGI_FORMAT)format) != DXGI_FORMAT_UNKNOWN
                ? (D3D12_CLEAR_FLAGS)(D3D12_CLEAR_FLAG_DEPTH | D3D12_CLEAR_FLAG_STENCIL)
                : D3D12_CLEAR_FLAG_DEPTH,
            wanted->meta_address ? clear_depth : 0.0f, 0, 0, NULL);
    } else {
        static const float nought[4] = {0.0f, 0.0f, 0.0f, 0.0f};
        handle = d3d12_descriptor_pool_handle(&draws->colour_views, target->view);
        d3d12_image_view_target(&target->image, &draws->device, &view, handle);
        d3d12_image_transition(&target->image, list, D3D12_RESOURCE_STATE_RENDER_TARGET);
        ID3D12GraphicsCommandList_ClearRenderTargetView(
            list, handle, wanted->meta_address ? wanted->clear_colour : nought, 0, NULL);
    }
    return draws->target_count++;
}

d3d12_drawn_target_t* d3d12_draws_target_at(d3d12_draws_t* draws, uint64_t address) {
    d3d12_drawn_target_t* found = NULL;
    uint32_t i;
    for (i = 0; i < draws->target_count; i++) {
        d3d12_drawn_target_t* const target = &draws->targets[i];
        if (target->address == address && !(target->image.desc.usage & D3D12_IMAGE_DEPTH) &&
            (!found || draws->frame - target->used_frame < draws->frame - found->used_frame)) {
            found = target;
        }
    }
    return found;
}

void d3d12_draws_frame(d3d12_draws_t* draws) {
    /* More of them than a game has in use: the sooner they go, the less a draw waits for one
     * to (d3d12_draws_target_room) */
    const uint32_t kept = draws->target_count > D3D12_DRAWS_TARGETS / 2u
                              ? D3D12_DRAWS_TARGET_FRAMES_FULL
                              : D3D12_DRAWS_TARGET_FRAMES;
    uint32_t i = 0;
    draws->frame++;
    if (draws->textures.host) {
        d3d12_textures_frame(&draws->textures, &draws->device, draws->frame);
    }
    while (i < draws->target_count) {
        const d3d12_drawn_target_t* const target = &draws->targets[i];
        if (draws->frame - target->used_frame > kept && target->last_mark != 0 &&
            d3d12_device_reached(&draws->device, target->last_mark)) {
            d3d12_draws_target_drop(draws, i);
        } else {
            i++;
        }
    }
}

/* --- What a draw reads --- */

/* @size bytes at @address (@is_host: not the game's) into the upload buffer: the GPU's address of
 * them, 0 with
 * *@needs_submit as the buffer has it */
static uint64_t d3d12_draws_put(d3d12_draws_t* draws, uint64_t address, int is_host, uint64_t size,
                                uint64_t alignment, uint64_t* offset, int* needs_submit) {
    void* const to = d3d12_stream_buffer_take(&draws->stream, &draws->device, size, alignment,
                                              offset, needs_submit);
    if (!to) {
        return 0;
    }
    if (draws->copy && !is_host) {
        draws->copy(to, address, size);
    } else {
        memcpy(to, (const void*)(size_t)address, (size_t)size);
    }
    return draws->stream.gpu_address + *offset;
}

/* A view that reads as nothing, of the kind the shader names */
static void d3d12_draws_null_view(d3d12_draws_t* draws, const dxil_resource_binding_t* resource,
                                  D3D12_CPU_DESCRIPTOR_HANDLE descriptor) {
    D3D12_SHADER_RESOURCE_VIEW_DESC desc;
    memset(&desc, 0, sizeof(desc));
    desc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    desc.Format = resource->component == DXIL_SIGNATURE_UINT32   ? DXGI_FORMAT_R32G32B32A32_UINT
                  : resource->component == DXIL_SIGNATURE_SINT32 ? DXGI_FORMAT_R32G32B32A32_SINT
                                                                 : DXGI_FORMAT_R8G8B8A8_UNORM;
    switch (resource->kind) {
    case DXIL_RESOURCE_KIND_RAW_BUFFER:
        desc.Format = DXGI_FORMAT_R32_TYPELESS;
        desc.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
        desc.Buffer.NumElements = 4;
        desc.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;
        break;
    case DXIL_RESOURCE_KIND_TEXTURE_1D:
        desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE1D;
        desc.Texture1D.MipLevels = 1;
        break;
    case DXIL_RESOURCE_KIND_TEXTURE_1D_ARRAY:
        desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE1DARRAY;
        desc.Texture1DArray.MipLevels = 1;
        desc.Texture1DArray.ArraySize = 1;
        break;
    case DXIL_RESOURCE_KIND_TEXTURE_2D_ARRAY:
        desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
        desc.Texture2DArray.MipLevels = 1;
        desc.Texture2DArray.ArraySize = 1;
        break;
    case DXIL_RESOURCE_KIND_TEXTURE_2D_MS:
        desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DMS;
        break;
    case DXIL_RESOURCE_KIND_TEXTURE_2D_MS_ARRAY:
        desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DMSARRAY;
        desc.Texture2DMSArray.ArraySize = 1;
        break;
    case DXIL_RESOURCE_KIND_TEXTURE_3D:
        desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE3D;
        desc.Texture3D.MipLevels = 1;
        break;
    case DXIL_RESOURCE_KIND_TEXTURE_CUBE:
        desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURECUBE;
        desc.TextureCube.MipLevels = 1;
        break;
    case DXIL_RESOURCE_KIND_TEXTURE_CUBE_ARRAY:
        desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURECUBEARRAY;
        desc.TextureCubeArray.MipLevels = 1;
        desc.TextureCubeArray.NumCubes = 1;
        break;
    default:
        desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        desc.Texture2D.MipLevels = 1;
        break;
    }
    ID3D12Device_CreateShaderResourceView(draws->device.device, NULL, &desc, descriptor);
}

/* How the shader reads a texture of @number_format: as whole numbers, with a sign or
 * without, or as fractions */
static unsigned d3d12_draws_number_class(unsigned number_format) {
    return number_format == LIVERPOOL_NUMBER_UINT   ? DXIL_SIGNATURE_UINT32
           : number_format == LIVERPOOL_NUMBER_SINT ? DXIL_SIGNATURE_SINT32
                                                    : DXIL_SIGNATURE_FLOAT32;
}

/* The target that was drawn where the texture is: one of its size before another, and of
 * those the last drawn into */
static d3d12_drawn_target_t* d3d12_draws_find_drawn(d3d12_draws_t* draws,
                                                    const d3d12_draw_image_t* image) {
    d3d12_drawn_target_t* found = NULL;
    int found_fits = 0;
    uint32_t i;
    for (i = 0; i < draws->target_count; i++) {
        d3d12_drawn_target_t* const target = &draws->targets[i];
        int fits;
        if (target->address != image->address && target->stencil_address != image->address) {
            continue;
        }
        fits =
            target->image.desc.width == image->width && target->image.desc.height == image->height;
        if (!found || fits > found_fits ||
            (fits == found_fits &&
             draws->draw_count - target->last_draw < draws->draw_count - found->last_draw)) {
            found = target;
            found_fits = fits;
        }
    }
    return found;
}

/* What was cleared by its metadata and not drawn into since is cleared before it is read */
static void d3d12_draws_clear_pending(d3d12_draws_t* draws, d3d12_drawn_target_t* target) {
    target->cleared = 0;
    if (target->image.desc.usage & D3D12_IMAGE_DEPTH) {
        d3d12_image_transition(&target->image, draws->list, D3D12_RESOURCE_STATE_DEPTH_WRITE);
        ID3D12GraphicsCommandList_ClearDepthStencilView(
            draws->list, d3d12_descriptor_pool_handle(&draws->depth_views, target->view),
            D3D12_CLEAR_FLAG_DEPTH, target->clear_depth, 0, 0, NULL);
    } else {
        d3d12_image_transition(&target->image, draws->list, D3D12_RESOURCE_STATE_RENDER_TARGET);
        ID3D12GraphicsCommandList_ClearRenderTargetView(
            draws->list, d3d12_descriptor_pool_handle(&draws->colour_views, target->view),
            target->clear_colour, 0, NULL);
    }
}

/* A view of what was drawn where the texture is, in the state to be read. Returns 0 when there
 * is none the shader can read: nothing drawn there, a texture of another kind, or one this
 * draw writes. */
static int d3d12_draws_drawn_view(d3d12_draws_t* draws, const dxil_resource_binding_t* resource,
                                  const d3d12_draw_image_t* image,
                                  D3D12_CPU_DESCRIPTOR_HANDLE descriptor) {
    /* Red is the second component; the rest nought, nought and one */
    static const uint8_t from_green[4] = {1, 4, 4, 5};
    d3d12_drawn_target_t* const target = d3d12_draws_find_drawn(draws, image);
    /* A target was written with its components where the format has them, so they are read
     * from there: the texture's own order in the format is for what the game's memory holds */
    const uint8_t* order = NULL;
    d3d12_image_view_desc_t view;
    int multisampled;
    int is_depth;
    if (!target || target->written_draw == draws->draw_count) {
        return 0;
    }
    if (draws->textures.host && draws->frame - target->drawn_frame > D3D12_DRAWS_STALE_FRAMES &&
        (target->image.desc.width != image->width || target->image.desc.height != image->height)) {
        return 0;
    }
    multisampled = resource->kind == DXIL_RESOURCE_KIND_TEXTURE_2D_MS ||
                   resource->kind == DXIL_RESOURCE_KIND_TEXTURE_2D_MS_ARRAY;
    if (multisampled != (target->image.desc.sample_count > 1)) {
        return 0;
    }
    memset(&view, 0, sizeof(view));
    switch (resource->kind) {
    case DXIL_RESOURCE_KIND_TEXTURE_2D:
    case DXIL_RESOURCE_KIND_TEXTURE_2D_MS:
        view.view_kind = D3D12_IMAGE_VIEW_2D;
        break;
    case DXIL_RESOURCE_KIND_TEXTURE_2D_ARRAY:
    case DXIL_RESOURCE_KIND_TEXTURE_2D_MS_ARRAY:
        view.view_kind = D3D12_IMAGE_VIEW_2D_ARRAY;
        break;
    default:
        return 0;
    }
    view.mip_count = 1;
    view.layer_count = 1;
    is_depth = (target->image.desc.usage & D3D12_IMAGE_DEPTH) != 0;
    if (is_depth) {
        if (image->address == target->stencil_address &&
            liverpool_d3d12_stencil_view_format((DXGI_FORMAT)target->image.desc.format) !=
                DXGI_FORMAT_UNKNOWN) {
            view.stencil = 1;
            order = from_green;
        }
        if (d3d12_draws_number_class(image->number_format) !=
            (unsigned)(view.stencil ? DXIL_SIGNATURE_UINT32 : DXIL_SIGNATURE_FLOAT32)) {
            return 0;
        }
    } else if (image->format != target->image.desc.format) {
        const DXGI_FORMAT family = liverpool_d3d12_typeless_format((DXGI_FORMAT)image->format);
        if ((target->image.desc.usage & D3D12_IMAGE_MUTABLE) &&
            family == liverpool_d3d12_typeless_format((DXGI_FORMAT)target->image.desc.format)) {
            view.format = image->format;
        } else if (d3d12_draws_number_class(image->number_format) !=
                   d3d12_draws_number_class(target->number_format)) {
            return 0;
        }
    }
    view.component_mapping = liverpool_d3d12_component_mapping(image->swizzle, order);
    if (target->cleared) {
        d3d12_draws_clear_pending(draws, target);
    }
    target->used_frame = draws->frame;
    target->last_mark = 0;
    if (!(is_depth && target->last_draw == draws->draw_count)) {
        /* This draw's own depth target is in a state to be tested against as well */
        d3d12_image_transition(&target->image, draws->list, D3D12_DRAWS_SAMPLED);
    }
    d3d12_image_view_sampled(&target->image, &draws->device, &view, descriptor);
    return 1;
}

/* A view of the texture as the game's memory has it, read from there first if it has to be.
 * Returns 0 for none, or with *@needs_submit. */
static int d3d12_draws_memory_view(d3d12_draws_t* draws, const dxil_resource_binding_t* resource,
                                   const d3d12_draw_image_t* image,
                                   D3D12_CPU_DESCRIPTOR_HANDLE descriptor, int* needs_submit) {
    d3d12_image_view_desc_t view;
    d3d12_image_t* made;
    uint32_t layers;
    if (!draws->textures.host) {
        return 0;
    }
    memset(&view, 0, sizeof(view));
    switch (resource->kind) {
    case DXIL_RESOURCE_KIND_TEXTURE_2D:
        view.view_kind = D3D12_IMAGE_VIEW_2D;
        break;
    case DXIL_RESOURCE_KIND_TEXTURE_2D_ARRAY:
        view.view_kind = D3D12_IMAGE_VIEW_2D_ARRAY;
        break;
    case DXIL_RESOURCE_KIND_TEXTURE_3D:
        view.view_kind = D3D12_IMAGE_VIEW_3D;
        break;
    default:
        return 0;
    }
    made = d3d12_textures_get(&draws->textures, &draws->device, draws->list, &draws->stream,
                              image->words, draws->frame, needs_submit);
    if (!made || (view.view_kind == D3D12_IMAGE_VIEW_3D) != (made->desc.dimensions == 3)) {
        return 0;
    }
    layers = made->desc.dimensions == 3 ? 1u : made->desc.depth_or_layers;
    view.first_mip = image->first_mip < made->desc.mip_count ? image->first_mip
                                                             : (uint8_t)(made->desc.mip_count - 1u);
    view.mip_count = image->mip_count;
    if (view.mip_count == 0 || view.mip_count > made->desc.mip_count - view.first_mip) {
        view.mip_count = (uint8_t)(made->desc.mip_count - view.first_mip);
    }
    view.first_layer = image->first_layer < layers ? image->first_layer : (uint16_t)(layers - 1u);
    view.layer_count = image->layer_count;
    if (view.layer_count == 0 || view.layer_count > layers - view.first_layer) {
        view.layer_count = (uint16_t)(layers - view.first_layer);
    }
    view.component_mapping =
        liverpool_d3d12_component_mapping(image->swizzle, image->format_swizzle);
    d3d12_image_transition(made, draws->list, D3D12_DRAWS_SAMPLED);
    d3d12_image_view_sampled(made, &draws->device, &view, descriptor);
    return 1;
}

/* A stage's two tables, written and bound. Returns 0 with *@needs_submit as the rings have
 * it. */
static int d3d12_draws_tables(d3d12_draws_t* draws, const d3d12_pipeline_t* pipeline,
                              unsigned number, const d3d12_draw_stage_t* stage, int* needs_submit) {
    const d3d12_shader_t* const shader = stage->shader;
    const uint8_t resource_table = pipeline->layout.stages[number].resource_table;
    const uint8_t sampler_table = pipeline->layout.stages[number].sampler_table;
    D3D12_CPU_DESCRIPTOR_HANDLE cpu;
    D3D12_GPU_DESCRIPTOR_HANDLE gpu;
    uint32_t i;
    if (resource_table != D3D12_PIPELINE_NO_TABLE) {
        if (!d3d12_descriptor_ring_take(&draws->descriptors, &draws->device,
                                        pipeline->layout.stages[number].resource_descriptors, &cpu,
                                        &gpu, needs_submit)) {
            return 0;
        }
        for (i = 0; i < shader->resource_count; i++) {
            const dxil_resource_binding_t* const resource = &shader->resources[i];
            const d3d12_draw_buffer_t* buffer;
            D3D12_CPU_DESCRIPTOR_HANDLE descriptor;
            D3D12_SHADER_RESOURCE_VIEW_DESC desc;
            uint64_t offset = 0;
            if (resource->type == DXIL_RESOURCE_SAMPLER) {
                continue;
            }
            descriptor.ptr = cpu.ptr + (size_t)pipeline->layout.stages[number].offsets[i] *
                                           draws->descriptors.stride;
            buffer = resource->type == DXIL_RESOURCE_SRV_RAW && resource->space == 0 &&
                             resource->lower < stage->buffer_count
                         ? &stage->buffers[resource->lower]
                         : NULL;
            if (resource->type == DXIL_RESOURCE_SRV_TYPED && resource->space == 1 &&
                resource->lower < stage->image_count &&
                stage->images[resource->lower].address != 0) {
                const d3d12_draw_image_t* const image = &stage->images[resource->lower];
                if (d3d12_draws_drawn_view(draws, resource, image, descriptor) ||
                    d3d12_draws_memory_view(draws, resource, image, descriptor, needs_submit)) {
                    continue;
                }
                if (*needs_submit) {
                    return 0;
                }
            }
            if (!buffer || !buffer->data || buffer->bytes < 4u) {
                d3d12_draws_null_view(draws, resource, descriptor);
                continue;
            }
            /* As large as it says: what is read past its end reads as nought */
            if (!d3d12_draws_put(draws, (uint64_t)(size_t)buffer->data, (int)buffer->is_host,
                                 buffer->bytes & ~3u, D3D12_DRAWS_BUFFER_ALIGNMENT, &offset,
                                 needs_submit)) {
                return 0;
            }
            memset(&desc, 0, sizeof(desc));
            desc.Format = DXGI_FORMAT_R32_TYPELESS;
            desc.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
            desc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            desc.Buffer.FirstElement = offset / 4u;
            desc.Buffer.NumElements = buffer->bytes / 4u;
            desc.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;
            ID3D12Device_CreateShaderResourceView(draws->device.device, draws->stream.resource,
                                                  &desc, descriptor);
        }
        ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(draws->list, resource_table, gpu);
    }
    if (sampler_table != D3D12_PIPELINE_NO_TABLE) {
        D3D12_SAMPLER_DESC samplers[D3D12_SAMPLER_TABLE_SAMPLERS];
        const uint32_t count = pipeline->layout.stages[number].sampler_descriptors;
        memset(samplers, 0, sizeof(samplers));
        for (i = 0; i < shader->resource_count; i++) {
            const dxil_resource_binding_t* const resource = &shader->resources[i];
            const uint32_t at = pipeline->layout.stages[number].offsets[i];
            if (resource->type == DXIL_RESOURCE_SAMPLER && at < D3D12_SAMPLER_TABLE_SAMPLERS) {
                D3D12_SAMPLER_DESC* const sampler = &samplers[at];
                const int compares = resource->component == 1u;
                if (resource->lower < stage->sampler_count) {
                    const d3d12_draw_sampler_t* const from = &stage->samplers[resource->lower];
                    liverpool_d3d12_sampler(from->words[0], from->words[1], from->border, compares,
                                            sampler);
                    continue;
                }
                sampler->Filter = compares ? D3D12_FILTER_COMPARISON_MIN_MAG_MIP_POINT
                                           : D3D12_FILTER_MIN_MAG_MIP_POINT;
                sampler->AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
                sampler->AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
                sampler->AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
                sampler->ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
                sampler->MaxLOD = D3D12_FLOAT32_MAX;
            }
        }
        if (!d3d12_sampler_tables_get(&draws->samplers, &draws->device, samplers, count, &gpu)) {
            /* Every table is in use: once the GPU is done with them they are forgotten */
            const uint64_t mark = d3d12_draws_submit(draws);
            d3d12_device_wait(&draws->device, mark);
            d3d12_sampler_tables_reset(&draws->samplers);
            *needs_submit = 1;
            return 0;
        }
        ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(draws->list, sampler_table, gpu);
    }
    return 1;
}

/* Whether the vertex shader reads @semantic, a vertex's or an instance's number. Direct3D 12
 * counts both from the draw's own first, where the console's shader is given them with the
 * draw's offset in them. */
static int d3d12_draws_reads_number(const d3d12_shader_t* shader, unsigned semantic) {
    uint32_t i;
    for (i = 0; i < shader->input_count; i++) {
        if (shader->inputs[i].semantic == semantic) {
            return 1;
        }
    }
    return 0;
}

/* The draw's indices are given with its offset in them, so that a vertex's number has it */
static int d3d12_draws_numbers_offset(const d3d12_draw_t* draw) {
    return draw->vertex_offset != 0 &&
           d3d12_draws_reads_number(draw->stages[D3D12_PIPELINE_STAGE_VERTEX].shader,
                                    DXIL_SEMANTIC_VERTEX_ID);
}

/* A draw's vertices as they are to be given to the list */
typedef struct d3d12_draws_vertices {
    uint32_t first;     /* the lowest vertex read, the draw's offset in it */
    uint32_t count;     /* from it to the highest */
    int32_t base;       /* what the list adds to an index to find a vertex's values */
    uint32_t index_add; /* what is added to each index as it is copied */
    uint32_t index_count;
    int indexed;
} d3d12_draws_vertices_t;

/* How the draw's indices are made anew. A rectangle's are the game's: its fourth vertex is made
 * on the GPU (d3d12_pipeline_maker.c). */
static int d3d12_draws_rewrite(const d3d12_pipeline_t* pipeline) {
    return pipeline->info.rewrite == LIVERPOOL_D3D12_REWRITE_RECT_LIST
               ? LIVERPOOL_D3D12_REWRITE_NONE
               : (int)pipeline->info.rewrite;
}

static int d3d12_draws_find_vertices(const d3d12_draw_t* draw, const d3d12_pipeline_t* pipeline,
                                     d3d12_draws_vertices_t* out) {
    const int rewrite = d3d12_draws_rewrite(pipeline);
    uint32_t lowest = 0;
    uint32_t vertices = draw->vertex_count;
    memset(out, 0, sizeof(*out));
    if (draw->indices && !index_range_read(draw->indices, draw->vertex_count,
                                           draw->index_size == 4u, &lowest, &vertices)) {
        return 0;
    }
    out->first = lowest + draw->vertex_offset;
    out->count = vertices;
    out->indexed = draw->indices != NULL || rewrite != LIVERPOOL_D3D12_REWRITE_NONE;
    if (d3d12_draws_numbers_offset(draw)) {
        out->indexed = 1;
        out->index_add = draw->vertex_offset;
        out->base = (int32_t)(0u - out->first);
    } else {
        /* The values copied start with the first vertex read */
        out->base = (int32_t)(0u - lowest);
    }
    out->index_count = liverpool_d3d12_rewrite_count(rewrite, draw->vertex_count);
    return out->index_count != 0;
}

/* The attributes' memory the draw reads, copied once a stretch, and the views bound */
static int d3d12_draws_put_vertices(d3d12_draws_t* draws, const d3d12_draw_t* draw,
                                    const d3d12_draws_vertices_t* vertices, int* needs_submit) {
    d3d12_vertex_attribute_t read[D3D12_PIPELINE_VERTEX_INPUTS];
    d3d12_vertex_range_t ranges[D3D12_PIPELINE_VERTEX_INPUTS];
    D3D12_VERTEX_BUFFER_VIEW views[D3D12_PIPELINE_VERTEX_INPUTS];
    const uint32_t count = draw->attribute_count < D3D12_PIPELINE_VERTEX_INPUTS
                               ? draw->attribute_count
                               : D3D12_PIPELINE_VERTEX_INPUTS;
    unsigned range_count;
    unsigned i;
    if (count == 0) {
        return 1;
    }
    for (i = 0; i < count; i++) {
        uint64_t skipped = 0;
        uint64_t bytes;
        uint32_t values;
        read[i] = draw->attributes[i];
        if (read[i].step == D3D12_VERTEX_STEP_VERTEX) {
            skipped = (uint64_t)vertices->first * read[i].stride;
            values = vertices->count;
        } else {
            /* From the first there is, as the list counts instances */
            values = draw->first_instance + draw->instance_count;
        }
        /* The last value whole: no attribute is more than 16 bytes */
        bytes = values ? (uint64_t)(values - 1u) * read[i].stride + 16u : 0u;
        if (skipped >= read[i].size) {
            read[i].address = 0;
            read[i].size = 0;
            continue;
        }
        read[i].address += skipped;
        read[i].size -= (uint32_t)skipped;
        if (read[i].size > bytes) {
            read[i].size = (uint32_t)bytes;
        }
    }
    range_count = d3d12_vertex_ranges(read, count, ranges);
    for (i = 0; i < range_count; i++) {
        /* As far into four bytes on the GPU as in the game's memory: a view starts there */
        const uint64_t skew = ranges[i].begin & 3u;
        uint64_t offset;
        ranges[i].gpu_address =
            d3d12_draws_put(draws, ranges[i].begin - skew, 0,
                            ranges[i].end - ranges[i].begin + skew, 16u, &offset, needs_submit);
        if (ranges[i].gpu_address != 0) {
            ranges[i].gpu_address += skew;
        } else {
            return 0;
        }
    }
    d3d12_vertex_views(read, count, ranges, range_count, views);
    ID3D12GraphicsCommandList_IASetVertexBuffers(draws->list, 0, count, views);
    return 1;
}

static int d3d12_draws_put_indices(d3d12_draws_t* draws, const d3d12_draw_t* draw,
                                   const d3d12_pipeline_t* pipeline,
                                   const d3d12_draws_vertices_t* vertices, int* needs_submit) {
    const int made = d3d12_draws_rewrite(pipeline) != LIVERPOOL_D3D12_REWRITE_NONE ||
                     vertices->index_add != 0 || !draw->indices;
    const uint32_t index_size = made ? 4u : draw->index_size;
    const uint64_t bytes = (uint64_t)vertices->index_count * index_size;
    D3D12_INDEX_BUFFER_VIEW view;
    uint64_t offset = 0;
    void* const to =
        d3d12_stream_buffer_take(&draws->stream, &draws->device, bytes, 4u, &offset, needs_submit);
    if (!to) {
        return 0;
    }
    if (!made) {
        memcpy(to, draw->indices, (size_t)bytes);
    } else {
        uint32_t* const out = (uint32_t*)to;
        uint32_t i;
        if (d3d12_draws_rewrite(pipeline) != LIVERPOOL_D3D12_REWRITE_NONE) {
            liverpool_d3d12_rewrite_indices(d3d12_draws_rewrite(pipeline), draw->indices,
                                            draw->index_size, draw->vertex_count, out);
        } else if (!draw->indices) {
            for (i = 0; i < vertices->index_count; i++) {
                out[i] = i;
            }
        } else if (draw->index_size == 2u) {
            const uint16_t* const in = (const uint16_t*)draw->indices;
            const int cuts = draw->key.strip_cut != D3D12_PIPELINE_STRIP_CUT_NONE;
            for (i = 0; i < vertices->index_count; i++) {
                out[i] = cuts && in[i] == 0xffffu ? 0xffffffffu : in[i];
            }
        } else {
            memcpy(out, draw->indices, (size_t)bytes);
        }
        if (vertices->index_add != 0) {
            for (i = 0; i < vertices->index_count; i++) {
                /* The highest there is ends a strip and names no vertex */
                out[i] = out[i] == 0xffffffffu ? out[i] : out[i] + vertices->index_add;
            }
        }
    }
    view.BufferLocation = draws->stream.gpu_address + offset;
    view.SizeInBytes = (UINT)bytes;
    view.Format = index_size == 2u ? DXGI_FORMAT_R16_UINT : DXGI_FORMAT_R32_UINT;
    ID3D12GraphicsCommandList_IASetIndexBuffer(draws->list, &view);
    return 1;
}

/* --- A draw --- */

/* Whether the draw samples the depth target it is tested against, and writes nothing to it */
static int d3d12_draws_depth_is_read(const d3d12_draw_t* draw) {
    const d3d12_pipeline_key_t* const key = &draw->key;
    unsigned i;
    uint32_t n;
    if (((key->depth_control & 2u) && (key->depth_control & 4u)) ||
        ((key->depth_control & 1u) && (key->stencil_ref_mask_front & 0xff0000u)) ||
        draw->depth_clears != 0) {
        return 0;
    }
    for (i = 0; i < D3D12_PIPELINE_STAGES; i++) {
        for (n = 0; draw->stages[i].shader && n < draw->stages[i].image_count; n++) {
            const uint64_t address = draw->stages[i].images[n].address;
            if (address != 0 &&
                (address == draw->depth.address || address == draw->depth.stencil_address)) {
                return 1;
            }
        }
    }
    return 0;
}

/* Its targets, found or made, in the state to be drawn into, and bound */
static int d3d12_draws_bind_targets(d3d12_draws_t* draws, const d3d12_draw_t* draw) {
    D3D12_CPU_DESCRIPTOR_HANDLE views[D3D12_PIPELINE_TARGETS + 1u];
    uint32_t numbers[D3D12_PIPELINE_TARGETS + 1u];
    const d3d12_pipeline_key_t* const key = &draw->key;
    const uint32_t samples = key->sample_count ? key->sample_count : 1u;
    const int has_depth = key->depth_format != DXGI_FORMAT_UNKNOWN && draw->depth.address != 0;
    D3D12_CPU_DESCRIPTOR_HANDLE* const depth_view = &views[D3D12_PIPELINE_TARGETS];
    uint32_t depth_clears = draw->depth_clears;
    int depth_is_read = 0;
    uint32_t i;
    memset(views, 0, sizeof(views));
    d3d12_draws_target_room(draws);
    for (i = 0; i < key->target_count; i++) {
        numbers[i] = D3D12_DRAWS_TARGETS;
        if (draw->targets[i].address == 0 || key->target_formats[i] == DXGI_FORMAT_UNKNOWN) {
            continue;
        }
        numbers[i] =
            d3d12_draws_target(draws, &draw->targets[i], key->target_formats[i], samples, 0, 0.0f);
        if (numbers[i] == D3D12_DRAWS_TARGETS) {
            return 0;
        }
    }
    numbers[D3D12_PIPELINE_TARGETS] = D3D12_DRAWS_TARGETS;
    if (has_depth) {
        numbers[D3D12_PIPELINE_TARGETS] = d3d12_draws_target(draws, &draw->depth, key->depth_format,
                                                             samples, 1, draw->depth_clear_value);
        if (numbers[D3D12_PIPELINE_TARGETS] == D3D12_DRAWS_TARGETS) {
            return 0;
        }
    }
    if (!d3d12_draws_begin(draws)) {
        return 0;
    }
    draws->draw_count++;
    if (has_depth) {
        depth_is_read = !draws->targets[numbers[D3D12_PIPELINE_TARGETS]].cleared &&
                        d3d12_draws_depth_is_read(draw);
    }
    for (i = 0; i <= D3D12_PIPELINE_TARGETS; i++) {
        d3d12_drawn_target_t* target;
        const int is_depth = i == D3D12_PIPELINE_TARGETS;
        if ((!is_depth && i >= key->target_count) || numbers[i] == D3D12_DRAWS_TARGETS) {
            continue;
        }
        target = &draws->targets[numbers[i]];
        target->last_mark = 0;
        target->last_draw = draws->draw_count;
        target->drawn_frame = draws->frame;
        if (is_depth) {
            target->stencil_address = draw->depth.stencil_address;
            target->clear_depth = draw->depth_clear_value;
            if (depth_is_read) {
                d3d12_image_transition(
                    &target->image, draws->list,
                    (D3D12_RESOURCE_STATES)(D3D12_RESOURCE_STATE_DEPTH_READ | D3D12_DRAWS_SAMPLED));
                views[i] =
                    d3d12_descriptor_pool_handle(&draws->depth_views, target->view_read_only);
                continue;
            }
        } else {
            target->number_format = key->target_number_formats[i];
            memcpy(target->clear_colour, draw->targets[i].clear_colour,
                   sizeof(target->clear_colour));
        }
        target->written_draw = draws->draw_count;
        d3d12_image_transition(&target->image, draws->list,
                               is_depth ? D3D12_RESOURCE_STATE_DEPTH_WRITE
                                        : D3D12_RESOURCE_STATE_RENDER_TARGET);
        views[i] = d3d12_descriptor_pool_handle(
            is_depth ? &draws->depth_views : &draws->colour_views, target->view);
    }
    for (i = 0; i < key->target_count; i++) {
        d3d12_drawn_target_t* const target =
            numbers[i] != D3D12_DRAWS_TARGETS ? &draws->targets[numbers[i]] : NULL;
        if (target && target->cleared) {
            target->cleared = 0;
            ID3D12GraphicsCommandList_ClearRenderTargetView(draws->list, views[i],
                                                            draw->targets[i].clear_colour, 0, NULL);
        }
    }
    if (has_depth && draws->targets[numbers[D3D12_PIPELINE_TARGETS]].cleared) {
        draws->targets[numbers[D3D12_PIPELINE_TARGETS]].cleared = 0;
        depth_clears |= D3D12_DRAW_CLEAR_DEPTH;
    }
    if (!draws->bound_any || draws->bound_target_count != key->target_count ||
        draws->bound_depth != has_depth || memcmp(draws->bound_views, views, sizeof(views)) != 0) {
        ID3D12GraphicsCommandList_OMSetRenderTargets(draws->list, key->target_count,
                                                     key->target_count ? views : NULL, FALSE,
                                                     has_depth ? depth_view : NULL);
        memcpy(draws->bound_views, views, sizeof(views));
        draws->bound_target_count = key->target_count;
        draws->bound_depth = has_depth;
        draws->bound_any = 1;
    }
    if (has_depth && depth_clears != 0) {
        const int stencil = (depth_clears & D3D12_DRAW_CLEAR_STENCIL) &&
                            liverpool_d3d12_stencil_view_format((DXGI_FORMAT)key->depth_format) !=
                                DXGI_FORMAT_UNKNOWN;
        const unsigned flags =
            ((depth_clears & D3D12_DRAW_CLEAR_DEPTH) ? D3D12_CLEAR_FLAG_DEPTH : 0u) |
            (stencil ? D3D12_CLEAR_FLAG_STENCIL : 0u);
        if (flags != 0) {
            ID3D12GraphicsCommandList_ClearDepthStencilView(
                draws->list, *depth_view, (D3D12_CLEAR_FLAGS)flags, draw->depth_clear_value,
                (UINT8)draw->stencil_clear_value, 0, NULL);
        }
    }
    return 1;
}

/* The draw's pipeline: ready, or why not */
static int d3d12_draws_find_pipeline(d3d12_draws_t* draws, const d3d12_draw_t* draw,
                                     const d3d12_pipeline_t** pipeline) {
    const uint64_t hash = d3d12_pipeline_key_hash(&draw->key, 0);
    d3d12_pipeline_cache_entry_t* entry;
    d3d12_pipeline_maker_file(&draws->maker);
    entry = d3d12_pipeline_cache_find(&draws->pipelines, &draw->key, hash, 0);
    if (!entry) {
        const d3d12_shader_t* shaders[D3D12_PIPELINE_STAGES];
        unsigned i;
        entry = d3d12_pipeline_cache_add(&draws->pipelines, &draw->key, hash, 0);
        if (!entry) {
            return D3D12_DRAW_PIPELINE_FAILED;
        }
        for (i = 0; i < D3D12_PIPELINE_STAGES; i++) {
            shaders[i] = draw->stages[i].shader;
        }
        d3d12_pipeline_maker_ask(&draws->maker, entry, shaders);
        if (draws->waits_for_pipelines) {
            d3d12_pipeline_maker_finish(&draws->maker);
        }
    }
    if (entry->entry_state == D3D12_PIPELINE_ENTRY_READY) {
        *pipeline = &entry->pipeline;
        return D3D12_DRAWN;
    }
    return entry->entry_state == D3D12_PIPELINE_ENTRY_PENDING ? D3D12_DRAW_PIPELINE_WAITED
                                                              : D3D12_DRAW_PIPELINE_FAILED;
}

/* What can be said of a draw before anything is done for it */
static int d3d12_draws_refuse(const d3d12_draw_t* draw) {
    unsigned i;
    uint32_t r;
    if (draw->vertex_count == 0 || draw->instance_count == 0 ||
        !draw->stages[D3D12_PIPELINE_STAGE_VERTEX].shader) {
        return D3D12_DRAW_NOTHING;
    }
    if (draw->first_instance != 0 &&
        d3d12_draws_reads_number(draw->stages[D3D12_PIPELINE_STAGE_VERTEX].shader,
                                 DXIL_SEMANTIC_INSTANCE_ID)) {
        return D3D12_DRAW_INSTANCE_NUMBER;
    }
    for (i = 0; i < D3D12_PIPELINE_STAGES; i++) {
        const d3d12_shader_t* const shader = draw->stages[i].shader;
        for (r = 0; shader && r < shader->resource_count; r++) {
            if (shader->resources[r].type >= DXIL_RESOURCE_UAV_TYPED) {
                return D3D12_DRAW_WRITES;
            }
        }
    }
    return D3D12_DRAWN;
}

static int d3d12_draws_record(d3d12_draws_t* draws, const d3d12_draw_t* draw,
                              const d3d12_pipeline_t* pipeline,
                              const d3d12_draws_vertices_t* vertices, int* needs_submit) {
    unsigned i;
    if (!d3d12_draws_bind_targets(draws, draw)) {
        return D3D12_DRAW_NO_TARGET;
    }
    if (draws->pipeline != pipeline) {
        if (!draws->pipeline || draws->pipeline->root_signature != pipeline->root_signature) {
            ID3D12GraphicsCommandList_SetGraphicsRootSignature(draws->list,
                                                               pipeline->root_signature);
        }
        ID3D12GraphicsCommandList_SetPipelineState(draws->list, pipeline->state);
        draws->pipeline = pipeline;
    }
    for (i = 0; i < D3D12_PIPELINE_STAGES; i++) {
        if (draw->stages[i].shader &&
            !d3d12_draws_tables(draws, pipeline, i, &draw->stages[i], needs_submit)) {
            return D3D12_DRAW_TOO_LARGE;
        }
    }
    if (!d3d12_draws_put_vertices(draws, draw, vertices, needs_submit) ||
        (vertices->indexed &&
         !d3d12_draws_put_indices(draws, draw, pipeline, vertices, needs_submit))) {
        return D3D12_DRAW_TOO_LARGE;
    }
    if (pipeline->info.wants_alpha_constant) {
        float alpha[4];
        for (i = 0; i < 4; i++) {
            alpha[i] = draw->blend_constants[3];
        }
        d3d12_draw_state_blend_factor(&draws->state, alpha);
    } else {
        d3d12_draw_state_blend_factor(&draws->state, draw->blend_constants);
    }
    d3d12_draw_state_stencil_ref(&draws->state, draw->stencil_ref);
    d3d12_draw_state_topology(&draws->state, (uint32_t)pipeline->info.topology);
    d3d12_draw_state_commit(&draws->state, draws->list);
    if (vertices->indexed) {
        ID3D12GraphicsCommandList_DrawIndexedInstanced(draws->list, vertices->index_count,
                                                       draw->instance_count, 0, vertices->base,
                                                       draw->first_instance);
    } else {
        ID3D12GraphicsCommandList_DrawInstanced(draws->list, vertices->index_count,
                                                draw->instance_count, 0, draw->first_instance);
    }
    return D3D12_DRAWN;
}

static int d3d12_draws_try(d3d12_draws_t* draws, d3d12_draw_t* draw) {
    const d3d12_pipeline_t* pipeline = NULL;
    d3d12_draws_vertices_t vertices;
    int result = d3d12_draws_refuse(draw);
    int again;
    if (result != D3D12_DRAWN) {
        return result;
    }
    draw->key.vertex_input_count = draw->attribute_count < D3D12_PIPELINE_VERTEX_INPUTS
                                       ? draw->attribute_count
                                       : D3D12_PIPELINE_VERTEX_INPUTS;
    if (draw->key.strip_cut == D3D12_PIPELINE_STRIP_CUT_16 && d3d12_draws_numbers_offset(draw)) {
        /* Its indices are made 32 bits wide */
        draw->key.strip_cut = D3D12_PIPELINE_STRIP_CUT_32;
    }
    d3d12_vertex_inputs_key(draw->attributes, draw->key.vertex_input_count, draw->step_rate_0,
                            draw->step_rate_1, draw->key.vertex_inputs);
    result = d3d12_draws_find_pipeline(draws, draw, &pipeline);
    if (result != D3D12_DRAWN) {
        return result;
    }
    if (pipeline->info.culls_everything || !d3d12_draws_find_vertices(draw, pipeline, &vertices)) {
        return D3D12_DRAW_NOTHING;
    }
    if (!d3d12_draws_begin(draws)) {
        return D3D12_DRAW_LOST;
    }
    if (draws->textures.host) {
        d3d12_textures_update(&draws->textures);
    }
    d3d12_draw_state_viewports(&draws->state, draw->viewports, draw->viewport_count);
    if (draws->state.viewports_y_turned !=
        (draw->turns_y && draw->viewport_count ? (1u << draw->viewport_count) - 1u : 0u)) {
        return D3D12_DRAW_TURNED;
    }
    /* What a draw takes of the rings it takes whole in one batch: when the batch has had all
     * there is, it is given to the GPU and the draw begun again in the next. Its textures stay
     * read, as far as they were: many large ones met at once can take several. */
    for (again = 0; again < D3D12_DRAWS_BATCHES; again++) {
        int needs_submit = 0;
        result = d3d12_draws_record(draws, draw, pipeline, &vertices, &needs_submit);
        if (result != D3D12_DRAW_TOO_LARGE || !needs_submit) {
            return result;
        }
        d3d12_draws_submit(draws);
        if (!d3d12_draws_begin(draws)) {
            return D3D12_DRAW_LOST;
        }
    }
    return result;
}

int d3d12_draws_draw(d3d12_draws_t* draws, d3d12_draw_t* draw) {
    const int result = d3d12_draws_try(draws, draw);
    draws->results[result]++;
    return result;
}

void d3d12_draws_left_out(d3d12_draws_t* draws, int result) {
    if (result >= 0 && result < D3D12_DRAW_RESULTS) {
        draws->results[result]++;
    }
}

int d3d12_draws_is_meta(const d3d12_draws_t* draws, uint64_t address) {
    uint32_t i;
    for (i = 0; address != 0 && i < draws->target_count; i++) {
        if (draws->targets[i].meta_address == address) {
            return 1;
        }
    }
    return 0;
}

int d3d12_draws_written(d3d12_draws_t* draws, uint64_t address) {
    int found = 0;
    uint32_t i;
    for (i = 0; address != 0 && i < draws->target_count; i++) {
        if (draws->targets[i].meta_address == address) {
            draws->targets[i].cleared = 1;
            found = 1;
        }
    }
    return found;
}

void d3d12_draws_describe(const d3d12_draws_t* draws, char* text, size_t size) {
    static const char* const names[D3D12_DRAW_RESULTS] = {
        "drawn",       "nothing to draw", "pipeline being made", "no pipeline", "writes memory",
        "turned over", "no target",       "too large",           "no list",     "instance number",
        "special",     "shader waited",   "shader refused",      "stages"};
    size_t at = 0;
    unsigned i;
    if (size == 0) {
        return;
    }
    text[0] = 0;
    for (i = 0; i < D3D12_DRAW_RESULTS && at + 64u < size; i++) {
        if (draws->results[i] != 0) {
            at +=
                (size_t)sprintf(text + at, "%s%s %lu", at ? ", " : "Direct3D 12 draws: ", names[i],
                                (unsigned long)draws->results[i]);
        }
    }
}

int d3d12_draws_show(d3d12_draws_t* draws, d3d12_drawn_target_t* from,
                     D3D12_CPU_DESCRIPTOR_HANDLE view, uint32_t width, uint32_t height) {
    const d3d12_pipeline_t* const pipeline = &draws->show_pipeline;
    ID3D12GraphicsCommandList* list;
    D3D12_CPU_DESCRIPTOR_HANDLE cpu;
    D3D12_GPU_DESCRIPTOR_HANDLE gpu;
    D3D12_GPU_DESCRIPTOR_HANDLE sampler_gpu;
    D3D12_SAMPLER_DESC sampler;
    D3D12_VIEWPORT viewport;
    D3D12_RECT scissor;
    d3d12_image_view_desc_t view_desc;
    int needs_submit = 0;
    if (from->image.desc.sample_count > 1) {
        return 0;
    }
    if (!d3d12_descriptor_ring_take(&draws->descriptors, &draws->device, 1, &cpu, &gpu,
                                    &needs_submit)) {
        if (!needs_submit) {
            return 0;
        }
        d3d12_draws_submit(draws);
        if (!d3d12_descriptor_ring_take(&draws->descriptors, &draws->device, 1, &cpu, &gpu,
                                        &needs_submit)) {
            return 0;
        }
    }
    memset(&sampler, 0, sizeof(sampler));
    sampler.Filter = D3D12_FILTER_MIN_MAG_LINEAR_MIP_POINT;
    sampler.AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
    sampler.MaxLOD = D3D12_FLOAT32_MAX;
    if (!d3d12_sampler_tables_get(&draws->samplers, &draws->device, &sampler, 1, &sampler_gpu)) {
        const uint64_t mark = d3d12_draws_submit(draws);
        d3d12_device_wait(&draws->device, mark);
        d3d12_sampler_tables_reset(&draws->samplers);
        if (!d3d12_sampler_tables_get(&draws->samplers, &draws->device, &sampler, 1,
                                      &sampler_gpu)) {
            return 0;
        }
    }
    list = d3d12_draws_list(draws);
    if (!list) {
        return 0;
    }
    memset(&view_desc, 0, sizeof(view_desc));
    view_desc.view_kind = D3D12_IMAGE_VIEW_2D;
    view_desc.mip_count = 1;
    view_desc.layer_count = 1;
    /* As it is stored: what is shown is not made linear on the way */
    view_desc.format = d3d12_draws_plain_format(from->image.desc.format);
    d3d12_image_view_sampled(&from->image, &draws->device, &view_desc, cpu);
    from->last_mark = 0;
    d3d12_image_transition(&from->image, list, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    viewport.TopLeftX = 0.0f;
    viewport.TopLeftY = 0.0f;
    viewport.Width = (float)width;
    viewport.Height = (float)height;
    viewport.MinDepth = 0.0f;
    viewport.MaxDepth = 1.0f;
    scissor.left = 0;
    scissor.top = 0;
    scissor.right = (LONG)width;
    scissor.bottom = (LONG)height;
    ID3D12GraphicsCommandList_SetGraphicsRootSignature(list, pipeline->root_signature);
    ID3D12GraphicsCommandList_SetPipelineState(list, pipeline->state);
    ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(
        list, pipeline->layout.stages[D3D12_PIPELINE_STAGE_PIXEL].resource_table, gpu);
    ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(
        list, pipeline->layout.stages[D3D12_PIPELINE_STAGE_PIXEL].sampler_table, sampler_gpu);
    ID3D12GraphicsCommandList_OMSetRenderTargets(list, 1, &view, FALSE, NULL);
    ID3D12GraphicsCommandList_RSSetViewports(list, 1, &viewport);
    ID3D12GraphicsCommandList_RSSetScissorRects(list, 1, &scissor);
    ID3D12GraphicsCommandList_IASetPrimitiveTopology(list, D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D12GraphicsCommandList_DrawInstanced(list, 3, 1, 0, 0);
    /* Nothing of it is the draws' */
    d3d12_draws_unset(draws);
    return 1;
}
