/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The Direct3D 12 renderer behind the seam (d3d12_presenter.c), run for real through vkd3d
 * as d3d12_device_test is, with a stand-in for the rest of the core: frames are presented
 * and what reaches the frontend's side is looked at (black frames of the right size, in a
 * place of the shared memory when one is free and pushed when none is); the picture follows
 * the game's size; and the rasterizer that draws nothing still does the emulated GPU's own
 * writes. Called through the seam's tables, as on Windows.
 *
 * Frames handed over on the GPU are run as far as this side of them goes: the images are
 * made when the game's size is known, their handles sent once, each frame drawn into the
 * image the frontend says is free and published with no copy, and frames read back again
 * when the other side gives up. vkd3d has no handle another device opens: the images are
 * plain ones here and their handles numbers (d3d12_output_images.c). The frontend's side,
 * which opens them, is Windows' and is not run. */

#define GPU_BACKEND_DISPATCH

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <rthreads/retro_eventcount.h>
#include "core/libraries/videoout/buffer.h"
#include "shader_recompiler/backend/dxil/dxil_host.h"
#include "shader_recompiler/backend/dxil/dxil_shader.h"

#include "video_core/gpu_backend.h"
#include "video_core/renderer_d3d12/d3d12_draws.h"
#include "video_core/renderer_d3d12/liverpool_to_d3d12.h"

static int failures;

static void check(int ok, const char* what) {
    if (!ok) {
        printf("d3d12_presenter_test: %s\n", what);
        failures++;
    }
}

/* The stand-in host */
#define SLOT_BYTES (256u * 256u * 4u)
static uint8_t slot_memory[SLOT_BYTES];
static int slot_free = 1;
static uint32_t game_size[2];
static int game_size_new;
static uint32_t published_size[2];
static unsigned published, pushed, released, not_shared_told;
static const uint8_t* shown_pixels;
static uint32_t shown_size[2];

static int host_take_game_size(uint32_t* width, uint32_t* height) {
    if (!game_size_new) {
        return 0;
    }
    game_size_new = 0;
    *width = game_size[0];
    *height = game_size[1];
    return 1;
}

static void host_default_size(uint32_t* width, uint32_t* height) {
    *width = 96;
    *height = 54;
}

/* Frames handed over on the GPU */
static int frames_wanted, adapter_known, size_pending, share_accepted, frames_shared_now;
static unsigned shares, images_pushed;
static uint32_t share_seen[4];
static uint64_t share_handles[18];
static uint32_t share_formats[2];
static uint32_t image_next, image_pushed[3];
static gpu_d3d12_frame_inputs_t pushed_inputs;
static int generation_pushed;

static void host_set_game_size(uint32_t width, uint32_t height) {
    game_size[0] = width;
    game_size[1] = height;
    game_size_new = 1;
    size_pending = 0;
}

static int host_frames_wanted(void) {
    return frames_wanted;
}

/* The adapter the stand-in frontend is on: the one the first presenter's device was made
 * on (through vkd3d there is no telling adapters apart, and it is zeros) */
static uint8_t frontend_luid[8];

static int host_frontend_adapter(uint8_t* luid) {
    memcpy(luid, frontend_luid, 8);
    return adapter_known;
}

static int host_game_size_pending(void) {
    return size_pending;
}

static uint32_t host_frame_images(void) {
    return 6;
}

static int host_share_images(const uint64_t* handles, uint32_t count, uint32_t width,
                             uint32_t height, uint32_t format, uint32_t depth_format,
                             uint32_t motion_format, const uint8_t* adapter_luid) {
    check(adapter_luid != NULL, "the adapter the images are on is said");
    shares++;
    share_seen[0] = count;
    share_seen[1] = width;
    share_seen[2] = height;
    share_seen[3] = format;
    share_formats[0] = depth_format;
    share_formats[1] = motion_format;
    memset(share_handles, 0, sizeof(share_handles));
    memcpy(share_handles, handles,
           sizeof(share_handles[0]) * (count <= 6 ? count * (depth_format ? 3u : 1u) : 6u));
    frames_shared_now = share_accepted;
    return share_accepted;
}

static int host_frames_shared(void) {
    return frames_shared_now;
}

static uint32_t host_acquire_image(int* generation) {
    image_next = (image_next + 4u) % 6u;
    *generation = 40 + (int)image_next;
    return image_next;
}

static void host_push_image(uint32_t image, int generation, uint32_t width, uint32_t height,
                            const gpu_d3d12_frame_inputs_t* inputs) {
    pushed_inputs = *inputs;
    images_pushed++;
    image_pushed[0] = image;
    image_pushed[1] = width;
    image_pushed[2] = height;
    generation_pushed = generation;
}

static uint8_t* host_acquire_frame_slot(uint32_t* slot) {
    if (!slot_free) {
        return NULL;
    }
    *slot = 3;
    memset(slot_memory, 0xee, sizeof(slot_memory));
    return slot_memory;
}

static void host_publish_frame_slot(uint32_t slot, uint32_t width, uint32_t height) {
    check(slot == 3, "the place published is the one taken");
    published++;
    published_size[0] = width;
    published_size[1] = height;
    shown_pixels = slot_memory;
    shown_size[0] = width;
    shown_size[1] = height;
}

static void host_release_frame_slot(uint32_t slot) {
    (void)slot;
    released++;
}

static uint8_t pushed_copy[SLOT_BYTES];

static void host_push_frame(const void* pixels, uint32_t width, uint32_t height) {
    pushed++;
    if ((size_t)width * height * 4u <= sizeof(pushed_copy)) {
        memcpy(pushed_copy, pixels, (size_t)width * height * 4u);
    }
    shown_pixels = pushed_copy;
    shown_size[0] = width;
    shown_size[1] = height;
}

static void host_frames_not_shared(const char* why) {
    check(why && why[0], "why frames are not shared is said");
    not_shared_told++;
}

static const gpu_d3d12_host_t host = {
    host_take_game_size,     host_default_size,       host_set_game_size,
    host_acquire_frame_slot, host_publish_frame_slot, host_release_frame_slot,
    host_push_frame,         host_frames_not_shared,  host_frames_wanted,
    host_frontend_adapter,   host_game_size_pending,  host_frame_images,
    host_share_images,       host_frames_shared,      host_acquire_image,
    host_push_image};

/* Every pixel shown is black with nothing through it, and the bytes after are untouched */
static int shown_is_black(uint32_t width, uint32_t height) {
    size_t i;
    if (!shown_pixels || shown_size[0] != width || shown_size[1] != height) {
        return 0;
    }
    for (i = 0; i < (size_t)width * height; i++) {
        const uint8_t* const pixel = shown_pixels + i * 4;
        if (pixel[0] != 0 || pixel[1] != 0 || pixel[2] != 0 || pixel[3] != 0xff) {
            return 0;
        }
    }
    return shown_pixels != slot_memory || slot_memory[(size_t)width * height * 4u] == 0xee;
}

/* The game's memory as the core has it for a renderer that reads textures from it */
static uint64_t mapped_from, mapped_to, unwatched;
static int memory_told[3];

static int host_describe_texture(const uint64_t words[4], d3d12_texture_desc_t* desc) {
    (void)words;
    (void)desc;
    return 0;
}

static const void* host_lend(uint64_t address, uint64_t size, uint64_t* there) {
    (void)address;
    (void)size;
    *there = 0;
    return NULL;
}

static void host_watch(uint64_t address, uint64_t size, int on) {
    unwatched = on ? 0 : address + size;
}

/* A few texels that are drawn once, for the game to read: in rows of 16 */
static uint8_t result_memory[8 * 16 * 4];
static int is_result;

static int host_describe_target(uint32_t slot, d3d12_texture_desc_t* desc) {
    if (!is_result || slot != 1) {
        return 0;
    }
    memset(desc, 0, sizeof(*desc));
    desc->address = (uint64_t)(uintptr_t)result_memory;
    desc->bytes = sizeof(result_memory);
    desc->texel_bits = 32;
    desc->image.format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    desc->image.dimensions = 2;
    desc->image.sample_count = 1;
    desc->image.mip_count = 1;
    desc->image.depth_or_layers = 1;
    desc->image.width = desc->image.height = 8;
    desc->levels[0].pitch = 16;
    desc->levels[0].height = 8;
    return 1;
}

static void host_write_result(uint64_t address, const void* from, uint64_t size) {
    memcpy((void*)(uintptr_t)address, from, (size_t)size);
}

static const d3d12_textures_host_t textures_host = {host_describe_texture, host_lend, host_watch,
                                                    NULL, host_describe_target};

static void host_memory_changes(gpu_rasterizer_t* r, uint64_t address, uint64_t size, int what) {
    check(r != NULL, "whose memory it is");
    memory_told[what]++;
    if (what == GPU_D3D12_MEMORY_MAPPED) {
        mapped_from = address;
        mapped_to = address + size;
    } else if (what == GPU_D3D12_MEMORY_UNMAPPED) {
        mapped_to = mapped_from;
    }
}

static int host_memory_is_mapped(uint64_t address, uint64_t size) {
    return address >= mapped_from && address + size <= mapped_to;
}

static int host_memory_touches_mapped(uint64_t address, uint64_t size) {
    return address < mapped_to && address + size > mapped_from;
}

/* A renderer that draws: the stand-in describes a draw over the whole of the buffer the game
 * shows, of one colour, and a fill that clears it */
#define DRAWN_ADDRESS ((uint64_t)0x4000)
#define DRAWN_META ((uint64_t)0x5000)
static d3d12_shader_t* drawn_vertex;
static d3d12_shader_t* drawn_pixel;
static unsigned draws_started, draws_stopped, memory_reads;
static int describe_result;

static d3d12_shader_t* host_shader(int pixel) {
    static const uint32_t colour[4] = {0x3f800000u, 0x3f000000u, 0, 0x3f800000u};
    static unsigned char container[8192];
    static dxil_emit_result_t result;
    const size_t scratch_size = dxil_host_scratch_size();
    void* const scratch = malloc(scratch_size);
    d3d12_shader_t* shader = NULL;
    size_t size;
    if (!scratch) {
        return NULL;
    }
    memset(&result, 0, sizeof(result));
    result.shader.kind = pixel ? DXIL_SHADER_PIXEL : DXIL_SHADER_VERTEX;
    size = pixel
               ? dxil_host_colour_pixel(container, sizeof(container), scratch, scratch_size, colour)
               : dxil_host_fullscreen_vertex(container, sizeof(container), scratch, scratch_size);
    if (size) {
        shader = d3d12_shader_create(container, size, &result);
    }
    free(scratch);
    return shader;
}

#ifdef SHADPS4_LIBRETRO_TESTS_D3D12_STRICT_H
static d3d12_device_t reading_device;
static d3d12_commands_t reading_commands;
static int is_reading;
#endif

static d3d12_shader_t* moving_vertex[2]; /* the second stores its positions */
static d3d12_shader_t* moving_shader(int stores);

float half_number(uint16_t half);
float half_number(uint16_t half) {
    float value = 1.0f + (float)(half & 1023u) / 1024.0f;
    int exponent;
    if ((half & 0x7fffu) == 0) {
        return 0.0f;
    }
    for (exponent = half >> 10 & 31; exponent < 15; exponent++) {
        value *= 0.5f;
    }
    for (; exponent > 15; exponent--) {
        value *= 2.0f;
    }
    return half & 0x8000u ? -value : value;
}

static int host_draws_start(const struct d3d12_device* device) {
    check(device != NULL, "the device draws are made on is given");
#ifdef SHADPS4_LIBRETRO_TESTS_D3D12_STRICT_H
    check(d3d12_device_share(&reading_device, device), "a view of it for the frontend's part");
#endif
    draws_started++;
    drawn_vertex = host_shader(0);
    drawn_pixel = host_shader(1);
    moving_vertex[0] = moving_shader(0);
    moving_vertex[1] = moving_shader(1);
    return drawn_vertex && drawn_pixel && moving_vertex[0] && moving_vertex[1];
}

static void host_draws_stop(void) {
    draws_stopped++;
#ifdef SHADPS4_LIBRETRO_TESTS_D3D12_STRICT_H
    d3d12_device_destroy(&reading_device);
#endif
    d3d12_shader_free(drawn_vertex);
    d3d12_shader_free(drawn_pixel);
    d3d12_shader_free(moving_vertex[0]);
    d3d12_shader_free(moving_vertex[1]);
    drawn_vertex = NULL;
    drawn_pixel = NULL;
}

/* --- A frontend with a temporal upscaler: frames of one triangle over all of the picture, that
 * goes two pixels to the right and back, into a depth buffer --- */
#define MOVING_DEPTH ((uint64_t)0x9000)
static float moving_words[4]; /* how far to the right it is */
static int is_moving, upscaler_on, upscaler_is_ready, restarts, restart_answer = 1, sizes_retried;
static uint64_t positions_depth;
static unsigned made_storing;

static dxil_ir_value_t moving_args[96];
static dxil_ir_inst_t moving_insts[40];
static uint32_t moving_arg_count, moving_inst_count;

static uint32_t moving_inst(unsigned opcode, uint32_t type) {
    dxil_ir_inst_t* const inst = &moving_insts[moving_inst_count];
    memset(inst, 0, sizeof(*inst));
    inst->opcode = (uint16_t)opcode;
    inst->type = type;
    inst->first_arg = moving_arg_count;
    return moving_inst_count++;
}

static void moving_arg(uint32_t type, uint32_t bits) {
    memset(&moving_args[moving_arg_count], 0, sizeof(moving_args[0]));
    moving_args[moving_arg_count].type = type;
    moving_args[moving_arg_count++].payload = bits;
    moving_insts[moving_inst_count - 1u].arg_count++;
}

static uint32_t moving_op(unsigned opcode, uint32_t gives, uint32_t first, uint32_t type,
                          uint32_t second) {
    const uint32_t inst = moving_inst(opcode, gives);
    moving_arg(DXIL_IR_TYPE_OPAQUE, first);
    if (type != DXIL_IR_TYPE_VOID) {
        moving_arg(type, second);
    }
    return inst;
}

static d3d12_shader_t* moving_shader(int stores) {
    static unsigned char container[16384];
    static dxil_emit_result_t result;
    dxil_ir_program_t program;
    dxil_ir_node_t nodes[2];
    dxil_ir_block_t block;
    dxil_limits_t limits;
    d3d12_shader_t* shader = NULL;
    void* storage;
    void* scratch;
    uint32_t number;
    uint32_t i;
    moving_arg_count = moving_inst_count = 0;
    number = moving_inst(DXIL_IR_OP_GetAttributeU32, DXIL_IR_TYPE_U32);
    moving_arg(DXIL_IR_TYPE_ATTRIBUTE, DXIL_IR_ATTRIBUTE_VERTEX_ID);
    moving_arg(DXIL_IR_TYPE_U32, 0);
    for (i = 0; i < 4; i++) {
        uint32_t type = DXIL_IR_TYPE_F32;
        uint32_t value = i == 2 ? 0x3e800000u : 0x3f800000u; /* a quarter deep */
        if (i < 2) {
            uint32_t at = moving_op(i ? DXIL_IR_OP_ShiftRightLogical32 : DXIL_IR_OP_BitwiseAnd32,
                                    DXIL_IR_TYPE_U32, number, DXIL_IR_TYPE_U32, 1);
            at = moving_op(DXIL_IR_OP_ConvertF32U32, DXIL_IR_TYPE_F32, at, DXIL_IR_TYPE_VOID, 0);
            at = moving_op(DXIL_IR_OP_FPMul32, DXIL_IR_TYPE_F32, at, DXIL_IR_TYPE_F32, 0x40800000u);
            at = moving_op(DXIL_IR_OP_FPAdd32, DXIL_IR_TYPE_F32, at, DXIL_IR_TYPE_F32, 0xbf800000u);
            if (i == 0) {
                const uint32_t moved = moving_inst(DXIL_IR_OP_LoadBufferF32, DXIL_IR_TYPE_F32);
                moving_arg(DXIL_IR_TYPE_U32, 0);
                moving_arg(DXIL_IR_TYPE_U32, 0);
                at =
                    moving_op(DXIL_IR_OP_FPAdd32, DXIL_IR_TYPE_F32, at, DXIL_IR_TYPE_OPAQUE, moved);
            }
            type = DXIL_IR_TYPE_OPAQUE;
            value = at;
        }
        moving_inst(DXIL_IR_OP_SetAttribute, DXIL_IR_TYPE_VOID);
        moving_arg(DXIL_IR_TYPE_ATTRIBUTE, DXIL_IR_ATTRIBUTE_POSITION0);
        moving_arg(type, value);
        moving_arg(DXIL_IR_TYPE_U32, i);
    }
    memset(nodes, 0, sizeof(nodes));
    nodes[0].type = DXIL_IR_NODE_BLOCK;
    nodes[1].type = DXIL_IR_NODE_RETURN;
    block.first_inst = 0;
    block.inst_count = moving_inst_count;
    memset(&program, 0, sizeof(program));
    program.stage = DXIL_SHADER_VERTEX;
    program.nodes = nodes;
    program.node_count = 2;
    program.blocks = &block;
    program.block_count = 1;
    program.insts = moving_insts;
    program.inst_count = moving_inst_count;
    program.args = moving_args;
    program.arg_count = moving_arg_count;
    program.user_data_buffer = DXIL_IR_NO_BUFFER;
    program.position_changes = stores ? DXIL_IR_POSITION_STORED : 0u;
    program.position_run = 1;
    dxil_emit_limits(&program, &limits);
    storage = malloc(dxil_module_storage(&limits));
    scratch = malloc(dxil_emit_scratch_size(&program) + 1u);
    if (storage && scratch) {
        dxil_module_t* const module =
            dxil_module_init(storage, dxil_module_storage(&limits), &limits);
        if (module &&
            dxil_emit(&program, module, scratch, dxil_emit_scratch_size(&program) + 1u, &result)) {
            const size_t size =
                dxil_shader_write(container, sizeof(container), &result.shader, module);
            shader = size ? d3d12_shader_create(container, size, &result) : NULL;
        }
    }
    free(scratch);
    free(storage);
    return shader;
}

/* The draw as host_describe_draw has it, with the moving shader and a depth buffer */
static void describe_moving(struct d3d12_draw* draw) {
    static d3d12_draw_buffer_t buffers[2];
    const int stores = positions_depth == MOVING_DEPTH && !draw->without_positions;
    memset(buffers, 0, sizeof(buffers));
    buffers[0].data = moving_words;
    buffers[0].bytes = sizeof(moving_words);
    buffers[1].is_positions = 1;
    draw->key.stage_hashes[D3D12_PIPELINE_STAGE_VERTEX] = 3u + (stores ? 1u : 0u);
    draw->stages[D3D12_PIPELINE_STAGE_VERTEX].shader = moving_vertex[stores];
    draw->stages[D3D12_PIPELINE_STAGE_VERTEX].buffers = buffers;
    draw->stages[D3D12_PIPELINE_STAGE_VERTEX].buffer_count = stores ? 2 : 1;
    draw->stores_positions = (uint32_t)stores;
    made_storing += (unsigned)stores;
    draw->key.depth_format = DXGI_FORMAT_D32_FLOAT;
    draw->key.depth_present = 1;
    draw->key.depth_control = 2u | 4u | 6u << 4; /* tested, written, no nearer than it was: */
    draw->depth.address = MOVING_DEPTH;          /* nought, as a depth buffer starts */
    draw->depth.width = 100;
    draw->depth.height = 48; /* as the console rounds it up */
    draw->viewports[0].scissor_width = 100;
}

static int host_upscaler_picture(void) {
    return upscaler_on;
}

static void host_upscaler_ready(int is_ready) {
    upscaler_is_ready = is_ready;
}

static int host_frames_restart(void) {
    restarts++;
    if (restart_answer > 0) {
        frames_shared_now = 0;
    }
    return restart_answer;
}

static void host_retry_game_size(void) {
    sizes_retried++;
    game_size_new = 1;
}

static void host_positions_for(uint64_t depth_address) {
    positions_depth = depth_address;
}

static int host_describe_draw(struct d3d12_draw* draw, int is_indexed, uint32_t index_offset,
                              int is_indirect, uint16_t vertex_sgpr_offset,
                              uint16_t instance_sgpr_offset) {
    (void)is_indexed;
    (void)index_offset;
    (void)is_indirect;
    (void)vertex_sgpr_offset;
    (void)instance_sgpr_offset;
    if (describe_result != D3D12_DRAWN) {
        return describe_result;
    }
    draw->key.stage_hashes[D3D12_PIPELINE_STAGE_VERTEX] = 1;
    draw->key.stage_hashes[D3D12_PIPELINE_STAGE_PIXEL] = 2;
    draw->key.target_count = 1;
    draw->key.target_formats[0] = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    draw->key.target_number_formats[0] = LIVERPOOL_NUMBER_SRGB;
    draw->key.target_write_masks[0] = 0xf;
    draw->key.logic_op = LIVERPOOL_LOGIC_COPY;
    draw->key.sample_count = 1;
    draw->key.primitive_type = LIVERPOOL_PRIMITIVE_TRIANGLE_LIST;
    draw->key.depth_clip_enable = 1;
    draw->stages[D3D12_PIPELINE_STAGE_VERTEX].shader = drawn_vertex;
    draw->stages[D3D12_PIPELINE_STAGE_PIXEL].shader = drawn_pixel;
    draw->targets[0].address = DRAWN_ADDRESS;
    draw->targets[0].meta_address = DRAWN_META;
    draw->targets[0].width = 100;
    draw->targets[0].height = 40;
    draw->targets[0].clear_colour[2] = 1.0f;
    draw->targets[0].clear_colour[3] = 1.0f;
    /* The left half */
    draw->viewports[0].y = 40.0f;
    draw->viewports[0].width = 100.0f;
    draw->viewports[0].height = -40.0f;
    draw->viewports[0].max_depth = 1.0f;
    draw->viewports[0].scissor_width = 50;
    draw->viewports[0].scissor_height = 40;
    draw->viewport_count = 1;
    draw->vertex_count = 3;
    draw->instance_count = 1;
    if (is_moving) {
        describe_moving(draw);
    }
    if (is_result) {
        draw->targets[0].address = (uint64_t)(uintptr_t)result_memory;
        draw->targets[0].meta_address = 0;
        draw->targets[0].memory_slot = 1;
        draw->targets[0].width = draw->targets[0].height = 8;
        draw->viewports[0].y = draw->viewports[0].width = 8.0f;
        draw->viewports[0].height = -8.0f;
        draw->viewports[0].scissor_width = 4;
        draw->viewports[0].scissor_height = 8;
    }
    return D3D12_DRAWN;
}

/* The shader games copy buffers with: three groups, records of eight bytes. The second group's
 * copy runs past the source's end and the third's past the destination's. */
static int copy_dispatch_on;
static uint32_t copy_control[9];
static uint32_t copy_source[16];
static uint32_t copy_target[16];

static void copy_dispatch_set(void) {
    uint32_t i;
    for (i = 0; i < 16; i++) {
        copy_source[i] = 0xC0DE0000u + i;
        copy_target[i] = 0x11110000u + i;
    }
    /* The record in the destination, the one in the source, one less than how many */
    copy_control[0] = 1;
    copy_control[1] = 4;
    copy_control[2] = 1;
    copy_control[3] = 5;
    copy_control[4] = 7;
    copy_control[5] = 1;
    copy_control[6] = 7;
    copy_control[7] = 0;
    copy_control[8] = 1;
}

static int copy_dispatch_describe(d3d12_dispatch_t* dispatch) {
    static const uint32_t groups[3] = {3, 1, 1};
    static const uint32_t threads[3] = {1, 1, 1};
    amdgpu_known_dispatch_t* const known = &dispatch->known;
    amdgpu_known_init(known, groups, threads, 0);
    known->is_copy = 1;
    known->buffer_count = 3;
    known->buffers[0].address = (uint64_t)(uintptr_t)copy_control;
    known->buffers[0].size = sizeof(copy_control);
    known->buffers[0].stride = 12;
    known->buffers[1].address = (uint64_t)(uintptr_t)copy_source;
    known->buffers[1].size = sizeof(copy_source);
    known->buffers[1].stride = 8;
    known->buffers[2].address = (uint64_t)(uintptr_t)copy_target;
    known->buffers[2].size = sizeof(copy_target);
    known->buffers[2].stride = 8;
    known->buffers[2].is_written = 1;
    /* (it is not run: were it taken for any other dispatch, nothing would be copied) */
    return D3D12_DRAW_SHADER_REFUSED;
}

/* What the three copies leave: the first is done, the other two are past an end */
static int copy_dispatch_done(void) {
    uint32_t i;
    for (i = 0; i < 16; i++) {
        const uint32_t was = 0x11110000u + i;
        if (copy_target[i] != (i >= 2 && i < 6 ? 0xC0DE0000u + i + 6 : was)) {
            return 0;
        }
    }
    return 1;
}

static int host_describe_dispatch(d3d12_dispatch_t* dispatch) {
    /* One that fills what describes a target's tiles, and cannot be run */
    static const uint32_t one[3] = {1, 1, 1};
    if (copy_dispatch_on) {
        return copy_dispatch_describe(dispatch);
    }
    amdgpu_known_init(&dispatch->known, one, one, 0);
    dispatch->known.buffer_count = 1;
    dispatch->known.buffers[0].address = DRAWN_META;
    dispatch->known.buffers[0].size = 256;
    dispatch->known.buffers[0].is_written = 1;
    return D3D12_DRAW_SHADER_REFUSED;
}

static void host_read_memory(void* to, uint64_t address, uint64_t size) {
    memory_reads++;
    memcpy(to, (const void*)(size_t)address, (size_t)size);
}

static int host_waits_for_shaders(void) {
    return 1;
}

/* What is shown is blue, green, red: @left of the first fifty columns, @right of the rest */
static int shown_halves(const uint8_t* left, const uint8_t* right) {
    size_t i;
    if (!shown_pixels || shown_size[0] != 100 || shown_size[1] != 40) {
        return 0;
    }
    for (i = 0; i < 4000; i++) {
        const uint8_t* const wanted = i % 100 < 50 ? left : right;
        const uint8_t* const pixel = shown_pixels + i * 4;
        if (abs((int)pixel[0] - wanted[0]) > 1 || abs((int)pixel[1] - wanted[1]) > 1 ||
            abs((int)pixel[2] - wanted[2]) > 1) {
            printf("d3d12_presenter_test: pixel %u is %u %u %u\n", (unsigned)i, pixel[0], pixel[1],
                   pixel[2]);
            return 0;
        }
    }
    return 1;
}

/* The same picture in an image @width by @height: in its own shape, as large as fits, with black
 * around it. Pixels beside an edge are of both sides. */
static int shown_scaled(const uint8_t* left, const uint8_t* right, uint32_t width,
                        uint32_t height) {
    static const uint8_t black[3] = {0, 0, 0};
    const uint32_t fit_width = width * 40u > height * 100u ? height * 100u / 40u : width;
    const uint32_t fit_height = width * 40u > height * 100u ? height : width * 40u / 100u;
    const uint32_t x0 = (width - fit_width) / 2u;
    const uint32_t y0 = (height - fit_height) / 2u;
    uint32_t x;
    uint32_t y;
    if (!shown_pixels || shown_size[0] != width || shown_size[1] != height) {
        return 0;
    }
    for (y = 0; y < height; y++) {
        for (x = 0; x < width; x++) {
            const uint8_t* const pixel = shown_pixels + ((size_t)y * width + x) * 4u;
            const int is_out = x < x0 || x >= x0 + fit_width || y < y0 || y >= y0 + fit_height;
            const int from_middle = (int)(x - x0) - (int)(fit_width / 2u);
            const uint8_t* const wanted = is_out ? black : from_middle < 0 ? left : right;
            if (!is_out && from_middle >= -2 && from_middle <= 2) {
                continue;
            }
            if (abs((int)pixel[0] - wanted[0]) > 1 || abs((int)pixel[1] - wanted[1]) > 1 ||
                abs((int)pixel[2] - wanted[2]) > 1) {
                printf("d3d12_presenter_test: %u by %u: pixel %u,%u is %u %u %u\n", width, height,
                       x, y, pixel[0], pixel[1], pixel[2]);
                return 0;
            }
        }
    }
    return 1;
}

/* How wide the frame is drawn, 0 for as wide as it is */
static uint32_t render_width_now;

static uint32_t host_render_width(uint32_t frame_width) {
    check(frame_width == 100, "how wide the game's frame is");
    return render_width_now;
}

static void host_with_upscaler(gpu_d3d12_host_t* to) {
    to->render_width = host_render_width;
    to->upscaler_picture = host_upscaler_picture;
    to->upscaler_ready = host_upscaler_ready;
    to->frames_restart = host_frames_restart;
    to->retry_game_size = host_retry_game_size;
    to->positions_for = host_positions_for;
}

#ifdef SHADPS4_LIBRETRO_TESTS_D3D12_STRICT_H
/* What the frontend finds in the image pushed last: @kind 0 the picture, 1 its depth, 2 its
 * motion. Every pixel right of the first few columns is @wanted. */
static void expect_shared(unsigned kind, const float* wanted, const char* what) {
    static const uint16_t formats[3] = {DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_R32_FLOAT,
                                        DXGI_FORMAT_R16G16_FLOAT};
    d3d12_commands_t* const commands = &reading_commands;
    D3D12_HEAP_PROPERTIES heap;
    D3D12_RESOURCE_DESC desc;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT placed;
    ID3D12Resource* buffer = NULL;
    ID3D12GraphicsCommandList* list;
    d3d12_image_t image;
    void* mapped = NULL;
    uint32_t wrong = 0;
    uint32_t x;
    uint32_t y;
    memset(&image, 0, sizeof(image));
    image.resource = d3d12_strict_shared(share_handles[kind * 6u + image_pushed[0]]);
    image.desc.format = formats[kind];
    image.desc.dimensions = 2;
    image.desc.sample_count = image.desc.mip_count = 1;
    image.desc.depth_or_layers = 1;
    image.desc.width = image_pushed[1];
    image.desc.height = image_pushed[2];
    image.resource_desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    image.resource_desc.Width = image.desc.width;
    image.resource_desc.Height = image.desc.height;
    image.resource_desc.DepthOrArraySize = image.resource_desc.MipLevels = 1;
    image.resource_desc.SampleDesc.Count = 1;
    image.resource_desc.Format = (DXGI_FORMAT)formats[kind];
    memset(&heap, 0, sizeof(heap));
    heap.Type = D3D12_HEAP_TYPE_READBACK;
    memset(&desc, 0, sizeof(desc));
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = 65536;
    desc.Height = desc.DepthOrArraySize = desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    if (!image.resource ||
        (!is_reading && !(is_reading = d3d12_commands_create(commands, &reading_device)))) {
        check(0, what);
        return;
    }
    list = d3d12_commands_begin(commands, &reading_device);
    if (!list ||
        FAILED(ID3D12Device_CreateCommittedResource(
            reading_device.device, &heap, D3D12_HEAP_FLAG_NONE, &desc,
            D3D12_RESOURCE_STATE_COPY_DEST, NULL, &IID_ID3D12Resource, (void**)&buffer)) ||
        !d3d12_image_copy_out(&image, &reading_device, list, 0, 0, buffer, 0, &placed)) {
        check(0, what);
        return;
    }
    d3d12_image_transition(&image, list, D3D12_RESOURCE_STATE_COMMON);
    d3d12_device_wait(&reading_device, d3d12_commands_submit(commands, &reading_device));
    if (SUCCEEDED(ID3D12Resource_Map(buffer, 0, NULL, &mapped)) && mapped) {
        for (y = 0; y < image_pushed[2]; y++) {
            for (x = 4; x < image_pushed[1]; x++) {
                const uint8_t* const pixel =
                    (const uint8_t*)mapped + (size_t)y * placed.Footprint.RowPitch + (size_t)x * 4u;
                float got[2];
                got[1] = 0.0f;
                memcpy(got, pixel, 4);
                if (kind == 0) {
                    got[0] = (float)pixel[0];
                    got[1] = (float)pixel[2];
                } else if (kind == 2) {
                    uint16_t halves[2];
                    memcpy(halves, pixel, 4);
                    got[0] = half_number(halves[0]);
                    got[1] = half_number(halves[1]);
                }
                if (fabs(got[0] - wanted[0]) > 0.01 || fabs(got[1] - wanted[1]) > 0.01) {
                    if (!wrong++) {
                        printf("d3d12_presenter_test: %s: %u,%u is %g %g, not %g %g\n", what, x, y,
                               got[0], got[1], wanted[0], wanted[1]);
                    }
                }
            }
        }
        ID3D12Resource_Unmap(buffer, 0, NULL);
    }
    check(mapped && !wrong, what);
    ID3D12Resource_Release(buffer);
}
#endif

/* Frames handed over with their depth and motion, at the game's size and then at half of it */
static void run_upscaler(void) {
    gpu_d3d12_host_t drawing = host;
    struct BufferAttributeGroup group;
    struct videoout_frame* shown;
    gpu_presenter_t* presenter;
    gpu_rasterizer_t* rasterizer;
    unsigned frame;
    unsigned known = 0;
    drawing.draws_start = host_draws_start;
    drawing.draws_stop = host_draws_stop;
    drawing.describe_draw = host_describe_draw;
    drawing.describe_dispatch = host_describe_dispatch;
    drawing.read_memory = host_read_memory;
    drawing.waits_for_shaders = host_waits_for_shaders;
    host_with_upscaler(&drawing);
    frames_wanted = adapter_known = share_accepted = 1;
    size_pending = 1;
    frames_shared_now = game_size_new = 0;
    shares = images_pushed = 0;
    draws_started = draws_stopped = 0;
    render_width_now = 0;
    presenter = gpu_d3d12_presenter_create(&drawing, NULL, 0);
    check(presenter != NULL, "a renderer for a frontend with an upscaler");
    if (!presenter) {
        return;
    }
    if (!gpu_d3d12_presenter_draws(presenter)) {
        check(!upscaler_is_ready, "without draws no upscaler is fed");
        gpu_presenter_destroy(presenter);
        return;
    }
    check(upscaler_is_ready == 1, "it is said that an upscaler can be fed");
    rasterizer = gpu_d3d12_presenter_rasterizer(presenter);
    memset(&group, 0, sizeof(group));
    group.attrib.pixel_format = VIDEO_OUT_PIXEL_FORMAT_A8B8G8R8_SRGB;
    group.attrib.width = 100;
    group.attrib.height = 40;
    gpu_presenter_register_surface(presenter, &group, DRAWN_ADDRESS);
    is_moving = 1;
    for (frame = 0; frame < 30; frame++) {
        const int odd = (int)(frame & 1u);
        const uint32_t width = frame < 18 ? 100u : 50u;
        if (frame == 2) {
            /* It is turned on, and wants the size there is; the core has yet to take the images
             * made first */
            upscaler_on = 1;
            game_size_new = 1;
            restart_answer = -1;
        } else if (frame == 3) {
            check(shares == 1 && restarts == 1 && sizes_retried == 1 && !pushed_inputs.written,
                  "images are not made again before the core took the last");
            restart_answer = 1;
        } else if (frame == 18) {
            /* Another mode: half the size */
            render_width_now = 50;
            game_size[0] = 50;
            game_size[1] = 20;
            game_size_new = 1;
        }
        moving_words[0] = odd ? 0.04f : 0.0f; /* two pixels of a hundred */
        gpu_rasterizer_draw(rasterizer, 0, 0);
        shown = gpu_presenter_prepare_frame(presenter, &group, DRAWN_ADDRESS, 0);
        gpu_presenter_present(presenter, shown, 0, 1);
        check(images_pushed == frame + 1u && image_pushed[1] == width, "each frame handed over");
        if (frame < 3) {
            continue;
        }
        check(share_formats[0] == (uint32_t)DXGI_FORMAT_R32_FLOAT &&
                  share_formats[1] == (uint32_t)DXGI_FORMAT_R16G16_FLOAT &&
                  share_handles[17] != 0 && (pushed_inputs.written & 1u),
              "with depth and motion beside it");
        if (!(pushed_inputs.written & 2u)) {
            known++;
#ifdef SHADPS4_LIBRETRO_TESTS_D3D12_STRICT_H
            {
                static const float still[2] = {0.0f, 0.0f};
                static const float picture[2] = {0.0f, 255.0f};
                static const float depth[2] = {0.25f, 0.0f};
                float moved[2];
                moved[0] = (odd ? -2.0f : 2.0f) * (float)width / 100.0f;
                moved[1] = 0.0f;
                expect_shared(0, picture, "the picture");
                expect_shared(1, depth, "the depth");
                expect_shared(2, moved, "the way back");
                /* The same frame again: nothing has moved */
                gpu_presenter_present(presenter, shown, 1, 1);
                images_pushed--;
                expect_shared(2, still, "a frame shown again");
                check(!(pushed_inputs.written & 2u), "which is known");
            }
#endif
            check(pushed_inputs.written & 4u, "which way the depth runs");
        }
    }
    check(shares == 3 && restarts == 3, "three sets of images in all");
    check(known >= 18, "motion is known but for a few frames");
    check(made_storing >= 18, "by the shader that stores its positions");
    /* Turned off: the same images do, and nothing is said to be beside the picture's */
    upscaler_on = 0;
    render_width_now = 0;
    gpu_rasterizer_draw(rasterizer, 0, 0);
    shown = gpu_presenter_prepare_frame(presenter, &group, DRAWN_ADDRESS, 0);
    check(positions_depth == 0, "no positions are stored any more");
#ifdef SHADPS4_LIBRETRO_TESTS_D3D12_STRICT_H
    if (is_reading) {
        d3d12_commands_destroy(&reading_commands);
        is_reading = 0;
    }
#endif
    gpu_presenter_destroy(presenter);
    is_moving = 0;
}

/* --- Occlusion queries --- */

#define QUERY_VALID ((uint64_t)1 << 63)
#define QUERY_PIXELS 2000u /* a draw's: the left half */

static retro_eventcount_t queries_answered;
static uint64_t query_words[8][32];

static void host_query_answered(void) {
    retro_eventcount_notify(&queries_answered);
}

/* The draws between the two are the query's */
static void query_mark(gpu_rasterizer_t* rasterizer, unsigned query, int is_end) {
    check(gpu_rasterizer_occlusion_dump(rasterizer,
                                        (uint64_t)(uintptr_t)&query_words[query][is_end], 8),
          "queries are answered");
}

static void query_draws(gpu_rasterizer_t* rasterizer, unsigned count) {
    while (count--) {
        gpu_rasterizer_draw(rasterizer, 0, 0);
    }
}

/* What the query says once every result is there. Nothing more is given to the GPU: a game waits
 * so. */
static uint64_t query_pixels(gpu_rasterizer_t* rasterizer, unsigned query) {
    unsigned i;
    for (;;) {
        const int key = retro_eventcount_prepare_wait(&queries_answered);
        if (gpu_rasterizer_occlusion_pending(rasterizer) == 0) {
            retro_eventcount_cancel_wait(&queries_answered);
            break;
        }
        retro_eventcount_commit_wait(&queries_answered, key);
    }
    for (i = 0; i < 16; i++) {
        check((query_words[query][i] & QUERY_VALID) != 0, "every counter holds a result");
    }
    return (query_words[query][1] & ~QUERY_VALID) - (query_words[query][0] & ~QUERY_VALID);
}

static void run_queries(gpu_rasterizer_t* rasterizer) {
    const uint32_t before = gpu_rasterizer_occlusion_done(rasterizer);
    unsigned round;
    unsigned i;
    memset(query_words, 0x11, sizeof(query_words));
    query_mark(rasterizer, 0, 0);
    query_draws(rasterizer, 1);
    query_mark(rasterizer, 0, 1);
    check((query_words[0][1] & QUERY_VALID) == 0 &&
              gpu_rasterizer_occlusion_pending(rasterizer) == 1,
          "a result is not there before the GPU is done");
    gpu_rasterizer_on_submit(rasterizer);
    check(query_pixels(rasterizer, 0) == QUERY_PIXELS, "the pixels of one draw");
    check(query_words[0][16] == 0x1111111111111111ull, "and nothing past the counters is written");
    /* One of none, one in another, and one whose draws are in two batches */
    query_draws(rasterizer, 1);
    query_mark(rasterizer, 0, 0);
    query_mark(rasterizer, 1, 0);
    query_mark(rasterizer, 1, 1);
    query_draws(rasterizer, 1);
    query_mark(rasterizer, 2, 0);
    query_draws(rasterizer, 2);
    gpu_rasterizer_on_submit(rasterizer);
    query_draws(rasterizer, 3);
    query_mark(rasterizer, 2, 1);
    query_draws(rasterizer, 1);
    query_mark(rasterizer, 0, 1);
    query_draws(rasterizer, 1);
    gpu_rasterizer_on_submit(rasterizer);
    check(query_pixels(rasterizer, 0) == 7u * QUERY_PIXELS, "a query with another in it");
    check(query_pixels(rasterizer, 1) == 0, "a query of no draws");
    check(query_pixels(rasterizer, 2) == 5u * QUERY_PIXELS, "a query over two batches");
    /* Ended with nothing to be given to the GPU any more */
    query_mark(rasterizer, 0, 0);
    query_draws(rasterizer, 2);
    gpu_rasterizer_on_submit(rasterizer);
    query_mark(rasterizer, 0, 1);
    check(query_pixels(rasterizer, 0) == 2u * QUERY_PIXELS, "a query ended after its batch");
    /* What a draw that was left out would have covered is not known: a lot */
    query_mark(rasterizer, 0, 0);
    query_draws(rasterizer, 1);
    describe_result = D3D12_DRAW_SHADER_REFUSED;
    query_draws(rasterizer, 1);
    describe_result = D3D12_DRAWN;
    query_mark(rasterizer, 0, 1);
    gpu_rasterizer_on_submit(rasterizer);
    check(query_pixels(rasterizer, 0) == 0x2ffffffu, "a query with a draw left out sees much");
    /* More draws than there is room to count at once: the room comes back */
    for (round = 0; round < 36; round++) {
        for (i = 0; i < 4; i++) {
            query_mark(rasterizer, i, 0);
            query_draws(rasterizer, 125u + i);
            query_mark(rasterizer, i, 1);
        }
        gpu_rasterizer_on_submit(rasterizer);
        for (i = 0; i < 4; i++) {
            if (query_pixels(rasterizer, i) != (uint64_t)(125u + i) * QUERY_PIXELS) {
                check(0, "eighteen thousand draws counted, in turn");
                return;
            }
        }
    }
    check(gpu_rasterizer_occlusion_done(rasterizer) - before == 6u + 36u * 4u,
          "each result is told of once");
}

/* --- What the game reads of what was drawn --- */

static void run_result(gpu_rasterizer_t* rasterizer) {
    /* As the target has it: the frontend is shown blue first */
    static const uint8_t drawn[3] = {255, 188, 0};
    unsigned wrong = 0;
    unsigned i;
    unsigned c;
    memset(result_memory, 0x11, sizeof(result_memory));
    is_result = 1;
    gpu_rasterizer_draw(rasterizer, 0, 0);
    is_result = 0;
    gpu_rasterizer_on_fence(rasterizer);
    for (i = 0; i < 8 * 16; i++) {
        for (c = 0; c < 3; c++) {
            const int texel = result_memory[i * 4u + c];
            const int want = i % 16 < 4 ? drawn[c] : i % 16 < 8 ? 0 : 0x11;
            /* The sRGB curve may round either way */
            wrong += texel - want > 1 || want - texel > 1;
        }
    }
    check(wrong == 0, "a few texels drawn once are in the game's memory at the next fence");
}

static void run_drawing(void) {
    static const uint32_t sizes[6][3] = {{50, 20, 0},  {200, 80, 0}, {100, 100, 0},
                                         {240, 80, 0}, {50, 20, 50}, {200, 80, 75}};
    /* One half linear is 188 as sRGB stores it, and is shown as it is stored */
    static const uint8_t drawn[3] = {0, 188, 255};
    static const uint8_t cleared[3] = {255, 0, 0};
    gpu_d3d12_host_t drawing = host;
    struct BufferAttributeGroup group;
    gpu_presenter_t* presenter;
    gpu_rasterizer_t* rasterizer;
    struct videoout_frame* frame;
    char progress[256];
    unsigned i;
    drawing.draws_start = host_draws_start;
    drawing.draws_stop = host_draws_stop;
    drawing.describe_draw = host_describe_draw;
    drawing.describe_dispatch = host_describe_dispatch;
    drawing.read_memory = host_read_memory;
    drawing.waits_for_shaders = host_waits_for_shaders;
    drawing.textures = &textures_host;
    drawing.memory_changes = host_memory_changes;
    drawing.memory_is_mapped = host_memory_is_mapped;
    drawing.memory_touches_mapped = host_memory_touches_mapped;
    drawing.render_width = host_render_width;
    drawing.query_answered = host_query_answered;
    drawing.write_result = host_write_result;
    retro_eventcount_init(&queries_answered);
    game_size_new = 0;
    presenter = gpu_d3d12_presenter_create(&drawing, NULL, 0);
    if (!presenter) {
        check(0, "a renderer that draws");
        return;
    }
    check(draws_started == 1, "the core is asked to describe draws");
    memset(&group, 0, sizeof(group));
    group.attrib.pixel_format = VIDEO_OUT_PIXEL_FORMAT_A8B8G8R8_SRGB;
    group.attrib.width = 100;
    group.attrib.height = 40;
    gpu_presenter_register_surface(presenter, &group, DRAWN_ADDRESS);
    if (!gpu_d3d12_presenter_draws(presenter)) {
        /* This Direct3D 12 takes no DXIL (vkd3d): black, as before */
#ifdef _WIN32
        check(0, "draws can be made here");
#endif
        check(draws_stopped == 1, "draws that cannot be made: the core is told");
        gpu_presenter_present(
            presenter, gpu_presenter_prepare_frame(presenter, &group, DRAWN_ADDRESS, 0), 0, 1);
        check(shown_is_black(100, 40), "and the picture is black");
        gpu_presenter_destroy(presenter);
        return;
    }
    rasterizer = gpu_d3d12_presenter_rasterizer(presenter);
    gpu_presenter_present(presenter,
                          gpu_presenter_prepare_frame(presenter, &group, DRAWN_ADDRESS, 0), 0, 1);
    check(shown_is_black(100, 40), "nothing drawn into the buffer yet: black");
    for (i = 0; i < 20; i++) {
        gpu_rasterizer_draw(rasterizer, 0, 0);
        gpu_rasterizer_on_submit(rasterizer);
        gpu_presenter_present(
            presenter, gpu_presenter_prepare_frame(presenter, &group, DRAWN_ADDRESS, 0), 0, 1);
        if (!shown_halves(drawn, cleared)) {
            check(0, "what was drawn is shown, over the colour the target was cleared to");
            break;
        }
    }
    /* Another buffer has had nothing drawn into it */
    gpu_presenter_present(
        presenter, gpu_presenter_prepare_frame(presenter, &group, DRAWN_ADDRESS + 0x100, 0), 0, 1);
    check(shown_is_black(100, 40), "a buffer not drawn into is black");
    /* A dispatch that writes where the tiles are described clears it at the next draw; a draw
     * left out draws nothing, and is counted */
    gpu_rasterizer_dispatch_direct(rasterizer);
    /* The shader games copy buffers with, with the renderer there: memory the GPU has none
     * of is copied in memory */
    copy_dispatch_on = 1;
    copy_dispatch_set();
    gpu_rasterizer_dispatch_direct(rasterizer);
    check(copy_dispatch_done(), "a dispatch of the copy shader copies, and not past a buffer");
    copy_dispatch_set();
    gpu_rasterizer_dispatch_indirect(rasterizer, (uint64_t)(uintptr_t)copy_source, 0, 12);
    check(copy_target[2] == 0x11110002u, "one whose groups are in memory is not taken for it");
    copy_dispatch_on = 0;
    describe_result = D3D12_DRAW_SPECIAL;
    gpu_rasterizer_draw(rasterizer, 0, 0);
    describe_result = D3D12_DRAWN;
    gpu_rasterizer_describe_progress(rasterizer, progress, sizeof(progress));
    check(strstr(progress, "drawn 20") && strstr(progress, "special 1"),
          "what was drawn and what was left out, as text");
    gpu_rasterizer_draw(rasterizer, 0, 0);
    gpu_presenter_present(presenter,
                          gpu_presenter_prepare_frame(presenter, &group, DRAWN_ADDRESS, 0), 0, 1);
    check(shown_halves(drawn, cleared), "cleared and drawn again");
    run_queries(rasterizer);
    run_result(rasterizer);
    /* The frontend's image is of another size, as the Resolution option has it, and the frame
     * drawn at that size or another */
    for (i = 0; i < 6; i++) {
        unsigned n;
        render_width_now = sizes[i][2];
        game_size[0] = sizes[i][0];
        game_size[1] = sizes[i][1];
        game_size_new = 1;
        for (n = 0; n < 3; n++) {
            gpu_rasterizer_draw(rasterizer, 0, 0);
            frame = gpu_presenter_prepare_frame(presenter, &group, DRAWN_ADDRESS, 0);
            gpu_presenter_present(presenter, frame, 0, 1);
        }
        check(shown_scaled(drawn, cleared, sizes[i][0], sizes[i][1]),
              "a picture scaled to the frontend's image");
    }
    /* The game's memory: the core is told of it, and a write to what is the GPU's is served */
    gpu_rasterizer_register_memory(rasterizer, 0x100000, 0x10000);
    gpu_rasterizer_map_memory(rasterizer, 0x100000, 0x10000);
    check(memory_told[GPU_D3D12_MEMORY_REGISTERED] == 1 &&
              memory_told[GPU_D3D12_MEMORY_MAPPED] == 1,
          "the core is told of memory that comes");
    check(gpu_rasterizer_is_mapped(rasterizer, 0x100000, 0x10000) &&
              !gpu_rasterizer_is_mapped(rasterizer, 0x100000, 0x10001) &&
              gpu_rasterizer_touches_mapped(rasterizer, 0x10ffff, 0x1000),
          "memory that is the GPU's");
    check(gpu_rasterizer_on_write_fault(rasterizer, 0x101000, 8, 0) && unwatched == 0x101008 &&
              gpu_rasterizer_invalidate_memory(rasterizer, 0x102000, 0x2000, 0) &&
              unwatched == 0x104000,
          "a write there is served, and its pages watched no more");
    check(!gpu_rasterizer_on_write_fault(rasterizer, 0x200000, 8, 0),
          "a write elsewhere is not the renderer's");
    gpu_rasterizer_unmap_memory(rasterizer, 0x100000, 0x10000);
    check(memory_told[GPU_D3D12_MEMORY_UNMAPPED] == 1 &&
              !gpu_rasterizer_is_mapped(rasterizer, 0x100000, 0x1000),
          "and of memory that goes");
    gpu_presenter_destroy(presenter);
    check(draws_stopped == 1, "the core is told that no more is drawn");
}

static unsigned in_order_ran;

static void in_order(void* ctx, const uint32_t* data, uint32_t words) {
    check(ctx == &in_order_ran && words == 2 && data[0] == 7 && data[1] == 9,
          "work in order is given what it was given");
    in_order_ran++;
}

int main(void) {
    char why[96];
    gpu_presenter_t* presenter;
    gpu_rasterizer_t* rasterizer;
    struct videoout_frame* frame;
    struct videoout_frame* other;
    struct BufferAttributeGroup group;
    uint32_t words[8];
    uint64_t counters[4];
    static const uint32_t ordered[2] = {7, 9};
    char progress[48];
    unsigned i;
    why[0] = 0;
    presenter = gpu_d3d12_presenter_create(&host, why, sizeof(why));
    if (!presenter) {
        printf("d3d12_presenter_test: skipped, %s\n", why);
        return 0;
    }
    gpu_d3d12_presenter_adapter(presenter, frontend_luid);
    check(gpu_presenter_prepare_last_frame(presenter) == NULL,
          "no frame shown yet, none to repeat");
    check(!gpu_presenter_is_hdr_supported(presenter), "no HDR until the output pass is written");

    /* A blank frame at the size shown before the game says its own */
    frame = gpu_presenter_prepare_blank_frame(presenter, 1);
    check(frame != NULL, "a blank frame to show");
    gpu_presenter_present(presenter, frame, 0, 0);
    check(not_shared_told == 1, "the frontend is told once that frames come through memory");
    check(published == 1 && pushed == 0 && shown_is_black(96, 54),
          "a black frame in the shared memory's place, rows closed up, nothing past it");
    check(gpu_presenter_prepare_last_frame(presenter) == frame, "the frame shown is the last");

    /* The game registers a buffer: the picture takes its size */
    memset(&group, 0, sizeof(group));
    group.attrib.pixel_format = VIDEO_OUT_PIXEL_FORMAT_A8B8G8R8_SRGB;
    group.attrib.width = 100;
    group.attrib.height = 40;
    gpu_presenter_register_surface(presenter, &group, 0x1000);
    other = gpu_presenter_prepare_frame(presenter, &group, 0x1000, 0);
    check(other != NULL && other != frame, "a frame of the game's buffer, another handle");
    gpu_presenter_present(presenter, other, 0, 1);
    check(published == 2 && shown_is_black(100, 40), "the picture at the game's size");

    /* No place free: the frame is pushed, its rows closed up first (100 pixels are not a
     * whole number of the copy's row alignment) */
    slot_free = 0;
    gpu_presenter_present(presenter, other, 1, 1);
    check(published == 2 && pushed == 1 && shown_is_black(100, 40),
          "with no place free the frame is pushed, rows closed up");
    check(gpu_presenter_prepare_last_frame(presenter) == other,
          "a frame shown again does not become another");
    slot_free = 1;
    for (i = 0; i < 12; i++) {
        gpu_presenter_present(presenter, gpu_presenter_prepare_blank_frame(presenter, 0), 0, 0);
    }
    check(published == 14 && not_shared_told == 1 && shown_is_black(100, 40),
          "frame after frame, each shown");
    gpu_presenter_set_gamma(presenter, 2.2f);

    /* The rasterizer: draws are taken and not done; the GPU's own writes are */
    rasterizer = gpu_d3d12_presenter_rasterizer(presenter);
    check(rasterizer != NULL && !gpu_rasterizer_pipe_on(rasterizer), "a rasterizer, no draw pipe");
    gpu_rasterizer_draw(rasterizer, 1, 0);
    gpu_rasterizer_dispatch_direct(rasterizer);
    gpu_rasterizer_on_submit(rasterizer);
    check(gpu_rasterizer_flush(rasterizer) == 0, "nothing to flush");
    gpu_rasterizer_describe_progress(rasterizer, progress, sizeof(progress));
    check(progress[0] != 0 && strlen(progress) < sizeof(progress), "what it is doing, as text");
    memset(words, 0, sizeof(words));
    gpu_rasterizer_fill_buffer(rasterizer, (uint64_t)(uintptr_t)&words[1], 8, 0xabcd1234u, 0);
    check(words[0] == 0 && words[1] == 0xabcd1234u && words[2] == 0xabcd1234u && words[3] == 0,
          "a fill of the game's memory is done, and no further");
    gpu_rasterizer_copy_buffer(rasterizer, (uint64_t)(uintptr_t)&words[5],
                               (uint64_t)(uintptr_t)&words[1], 8, 0, 0);
    check(words[5] == 0xabcd1234u && words[6] == 0xabcd1234u && words[7] == 0, "and a copy");
    gpu_rasterizer_fill_buffer(rasterizer, 0x40, 4, 0x55aa55aau, 1);
    check(gpu_rasterizer_read_data_from_gds(rasterizer, 0x40) == 0x55aa55aau &&
              gpu_rasterizer_read_data_from_gds(rasterizer, 0x44) == 0,
          "the GPU's data store keeps what is filled into it");
    gpu_rasterizer_copy_buffer(rasterizer, (uint64_t)(uintptr_t)&words[0], 0x40, 4, 0, 1);
    check(words[0] == 0x55aa55aau, "and gives it back to the game's memory");
    gpu_rasterizer_fill_buffer(rasterizer, 0xfffe, 8, 1, 1);
    check(gpu_rasterizer_read_data_from_gds(rasterizer, 0xfffc) == 0,
          "a fill past the data store's end is not done");
    gpu_rasterizer_in_order(rasterizer, in_order, &in_order_ran, ordered, 2, 0, 0);
    check(in_order_ran == 1, "work to be done in order with the draws is done at once");
    memset(counters, 0x11, sizeof(counters));
    check(gpu_rasterizer_occlusion_dump(rasterizer, (uint64_t)(uintptr_t)counters, 2) &&
              counters[0] == ((uint64_t)1 << 63) && counters[2] == ((uint64_t)1 << 63) &&
              counters[1] == 0x1111111111111111ull,
          "an occlusion query has its result at once: no pixels");
    check(!gpu_rasterizer_invalidate_memory(rasterizer, 0x1000, 0x1000, 0) &&
              !gpu_rasterizer_is_mapped(rasterizer, 0x1000, 0x1000) &&
              !gpu_rasterizer_on_write_fault(rasterizer, 0x1000, 8, 0),
          "none of the game's memory is the renderer's");

    gpu_presenter_destroy(presenter);
    check(released == 0, "no place was taken and not used");
    check(shares == 0 && images_pushed == 0, "no frame was handed over that was not asked for");
    run_drawing();
    shown_pixels = NULL;
    run_upscaler();
    if (getenv("D3D12_TEST_NO_SHARED_IMAGES")) {
        /* A driver with no memory another device opens (the software one, under
         * vkd3d-proton): plain images stand in for shared ones above (d3d12_strict.h), and the
         * rest, which draws nothing, is run where there are some */
        if (failures) {
            return 1;
        }
        printf("d3d12_presenter_test: ok\n");
        return 0;
    }

    /* Frames handed over on the GPU: the frontend has a device for them, and the game has
     * not said its size yet */
    frames_wanted = 1;
    adapter_known = 1;
    size_pending = 1;
    share_accepted = 1;
    game_size_new = 0;
    not_shared_told = 0;
    published = 0;
    pushed = 0;
    presenter = gpu_d3d12_presenter_create(&host, why, sizeof(why));
    check(presenter != NULL, "a renderer on the frontend's adapter");
    if (!presenter) {
        return 1;
    }
    gpu_presenter_present(presenter, gpu_presenter_prepare_blank_frame(presenter, 0), 0, 0);
    check(shares == 0 && images_pushed == 0 && published == 1,
          "until the game's size is known no image is handed over");
    group.attrib.pixel_format = VIDEO_OUT_PIXEL_FORMAT_A8B8G8R8_SRGB;
    group.attrib.width = 64;
    group.attrib.height = 32;
    gpu_presenter_register_surface(presenter, &group, 0x2000);
    frame = gpu_presenter_prepare_frame(presenter, &group, 0x2000, 0);
    gpu_presenter_present(presenter, frame, 0, 1);
    check(shares == 1 && share_seen[0] == 6 && share_seen[1] == 64 && share_seen[2] == 32 &&
              share_seen[3] == (uint32_t)87 /* DXGI_FORMAT_B8G8R8A8_UNORM */,
          "the images are made at the game's size and their handles sent");
    for (i = 0; i < 6; i++) {
        check(share_handles[i] != 0, "a handle to each image");
    }
    check(images_pushed == 1 && image_pushed[0] == 4 && generation_pushed == 44 &&
              image_pushed[1] == 64 && image_pushed[2] == 32 && published == 1 && pushed == 0,
          "the frame is drawn into the image said and published there, nothing copied");
    /* Another size: the images the frontend has opened stay */
    group.attrib.pixel_format = VIDEO_OUT_PIXEL_FORMAT_A8B8G8R8_SRGB;
    group.attrib.width = 80;
    group.attrib.height = 40;
    gpu_presenter_register_surface(presenter, &group, 0x3000);
    for (i = 0; i < 9; i++) {
        gpu_presenter_present(presenter, frame, 0, 1);
    }
    check(shares == 1 && images_pushed == 10 && image_pushed[0] == 4 && image_pushed[1] == 64 &&
              image_pushed[2] == 32 && published == 1,
          "frame after frame handed over, the images as they were sent");
    check(gpu_presenter_prepare_last_frame(presenter) == frame, "the frame shown is the last");
    /* The frontend's side gives up: frames are read back from the same images */
    frames_shared_now = 0;
    gpu_presenter_present(presenter, frame, 0, 1);
    check(images_pushed == 10 && published == 2 && shown_is_black(64, 32),
          "when the other side cannot go on, frames are read back");
    check(not_shared_told == 0, "nothing is said to have failed that this side did not find");
    gpu_presenter_destroy(presenter);

    /* The handles cannot be sent: said once, and frames read back */
    size_pending = 0;
    share_accepted = 0;
    shares = 0;
    published = 0;
    presenter = gpu_d3d12_presenter_create(&host, why, sizeof(why));
    if (!presenter) {
        return 1;
    }
    for (i = 0; i < 3; i++) {
        gpu_presenter_present(presenter, gpu_presenter_prepare_blank_frame(presenter, 0), 0, 0);
    }
    check(shares == 1 && not_shared_told == 1 && published == 3 && images_pushed == 10 &&
              shown_is_black(96, 54),
          "handles that cannot be sent: said once, and frames read back");
    gpu_presenter_destroy(presenter);

    /* The frontend's adapter is not known: nothing is tried */
    adapter_known = 0;
    share_accepted = 1;
    shares = 0;
    not_shared_told = 0;
    presenter = gpu_d3d12_presenter_create(&host, why, sizeof(why));
    if (!presenter) {
        return 1;
    }
    for (i = 0; i < 2; i++) {
        gpu_presenter_present(presenter, gpu_presenter_prepare_blank_frame(presenter, 0), 0, 0);
    }
    check(shares == 0 && not_shared_told == 1 && published == 5,
          "the frontend's adapter not known: said once, and frames read back");
    gpu_presenter_destroy(presenter);
    if (failures) {
        return 1;
    }
    printf("d3d12_presenter_test: ok\n");
    return 0;
}
