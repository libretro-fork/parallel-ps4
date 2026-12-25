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

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/libraries/videoout/buffer.h"
#include "shader_recompiler/backend/dxil/dxil_host.h"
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
static uint64_t share_handles[6];
static uint32_t image_next, image_pushed[3];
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
                             uint32_t height, uint32_t format, const uint8_t* adapter_luid) {
    check(adapter_luid != NULL, "the adapter the images are on is said");
    shares++;
    share_seen[0] = count;
    share_seen[1] = width;
    share_seen[2] = height;
    share_seen[3] = format;
    memcpy(share_handles, handles, sizeof(share_handles[0]) * (count <= 6 ? count : 6));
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

static void host_push_image(uint32_t image, int generation, uint32_t width, uint32_t height) {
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

static const d3d12_textures_host_t textures_host = {host_describe_texture, host_lend, host_watch};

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

static int host_draws_start(const struct d3d12_device* device) {
    check(device != NULL, "the device draws are made on is given");
    draws_started++;
    drawn_vertex = host_shader(0);
    drawn_pixel = host_shader(1);
    return drawn_vertex && drawn_pixel;
}

static void host_draws_stop(void) {
    draws_stopped++;
    d3d12_shader_free(drawn_vertex);
    d3d12_shader_free(drawn_pixel);
    drawn_vertex = NULL;
    drawn_pixel = NULL;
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
    return D3D12_DRAWN;
}

static int host_describe_dispatch(d3d12_dispatch_t* dispatch) {
    (void)dispatch;
    return D3D12_DRAW_SHADER_REFUSED;
}

static uint32_t host_describe_fill(uint64_t* addresses, uint32_t room,
                                   int (*is_meta)(void* ctx, uint64_t address), void* ctx) {
    check(room >= 1 && is_meta(ctx, DRAWN_META) && !is_meta(ctx, DRAWN_META + 1),
          "where a target's tiles are described is known");
    addresses[0] = DRAWN_META;
    return 1;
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
    drawing.describe_fill = host_describe_fill;
    drawing.describe_dispatch = host_describe_dispatch;
    drawing.read_memory = host_read_memory;
    drawing.waits_for_shaders = host_waits_for_shaders;
    drawing.textures = &textures_host;
    drawing.memory_changes = host_memory_changes;
    drawing.memory_is_mapped = host_memory_is_mapped;
    drawing.memory_touches_mapped = host_memory_touches_mapped;
    drawing.render_width = host_render_width;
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
    check(!gpu_rasterizer_occlusion_dump(rasterizer, 0, 0),
          "draws are not counted: the caller is to say that queries saw them");
    /* Another buffer has had nothing drawn into it */
    gpu_presenter_present(
        presenter, gpu_presenter_prepare_frame(presenter, &group, DRAWN_ADDRESS + 0x100, 0), 0, 1);
    check(shown_is_black(100, 40), "a buffer not drawn into is black");
    /* A dispatch that writes where the tiles are described clears it at the next draw; a draw
     * left out draws nothing, and is counted */
    gpu_rasterizer_dispatch_direct(rasterizer);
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
    if (getenv("D3D12_TEST_NO_SHARED_IMAGES")) {
        /* A driver with no memory another device opens (the software one, under
         * vkd3d-proton): the hand-over is not run there */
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
