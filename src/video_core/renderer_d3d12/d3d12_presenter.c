/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The Direct3D 12 renderer behind the seam (video_core/gpu_backend.h): its presenter, which
 * owns the device, and its rasterizer.
 *
 * The rasterizer has each draw described by the core's C++ (gpu_d3d12_host_t) and makes it
 * (d3d12_draws.c): geometry with its shaders, constants and textures. It is told of the
 * game's memory as it comes and goes and when what is watched of it is written.
 * Dispatches are made the same way, but for those that only clear a target's metadata, which
 * clear the target. What the emulated GPU does to the game's memory by itself (fills, copies,
 * work kept in order with the draws) it does on the CPU, and fills and copies on the GPU too
 * where shaders write the memory. Occlusion queries are answered with what the GPU counted
 * (d3d12_counting.h). The presenter shows
 * what was drawn into the buffer the game shows, black when nothing was; the overlays come
 * with the next steps (docs/d3d12_renderer.md).
 *
 * Two threads: the one that processes the GPU's commands draws, and copies the picture a
 * frame shows into an image of the frame's own; the one that presents copies that into the
 * image the frontend gets. Each has its view of the device (d3d12_device_share). A frame is
 * given to the second only once the first has given its copy to the queue, so the GPU has
 * them in order. */

#include <stdlib.h>
#include <string.h>

#include "core/libraries/videoout/buffer.h"
#include "video_core/amdgpu/copy_dispatch.h"
#include "video_core/gpu_backend.h"
#include "video_core/renderer_d3d12/d3d12_commands.h"
#include "video_core/renderer_d3d12/d3d12_device.h"
#include "video_core/renderer_d3d12/d3d12_draws.h"
#include "video_core/renderer_d3d12/d3d12_output_images.h"

/* The memory the emulated GPU keeps small results in (its global data store) */
#define D3D12_PRESENTER_GDS_BYTES 0x10000u

/* A frame as libSceVideoOut holds one between preparing and presenting it: to it a handle */
struct videoout_frame {
    uint32_t presenter_frame_id;
    int has_picture;       /* the game's, in @picture; else the frame is black */
    /* Ready to be copied from and to be sampled, between the two threads. As large as the game's
     * frame is drawn. */
    d3d12_image_t picture;
    uint32_t picture_view;
    int has_picture_view;
    uint32_t game_width; /* the frame's size to the game: the shape it is shown in */
    uint32_t game_height;
    /* For the frontend's temporal upscaler, as large as the game's depth buffer is drawn: its
     * depth, and the way back to where each pixel was (D3D12_OUTPUT_DEPTH, _MOTION) */
    d3d12_image_t inputs[D3D12_OUTPUT_INPUTS];
    uint32_t input_views[D3D12_OUTPUT_INPUTS];
    int has_input_views;
    int has_depth;
    int has_motion;
    int is_depth_inverted;
};

#define D3D12_PRESENTER_PICTURE_READ                                                               \
    ((D3D12_RESOURCE_STATES)(D3D12_RESOURCE_STATE_COPY_SOURCE |                                    \
                             D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE))

/* Images of a frame made for another size are kept for this many frames: the presenting thread
 * may be about to show one. Without a place for more a frame keeps the size it has. */
#define D3D12_PRESENTER_OLD_PICTURES (D3D12_OUTPUT_IMAGES_ALL * 4u)
#define D3D12_PRESENTER_OLD_FRAMES 64u
#define D3D12_PRESENTER_PICTURE_FORMAT DXGI_FORMAT_B8G8R8A8_UNORM

#define D3D12_PRESENTER_NOT_SHARED 0
#define D3D12_PRESENTER_SHARE_PENDING 1
#define D3D12_PRESENTER_SHARED 2

typedef struct d3d12_presenter {
    gpu_presenter_t gpu;
    gpu_rasterizer_t rasterizer;
    const gpu_d3d12_host_t* host;
    d3d12_device_t device;
    d3d12_commands_t commands;
    d3d12_output_images_t images;
    d3d12_readback_t readback;
    /* A frame's pixels with nothing between the rows, for when no place in the shared
     * memory is free: made when the size changes, never as frames go by */
    uint8_t* packed_pixels;
    size_t packed_bytes;
    struct videoout_frame frames[D3D12_OUTPUT_IMAGES_MAX];
    uint32_t frame_next;
    struct videoout_frame* frame_last;
    /* Frames handed over on the GPU: asked for and still to be tried (the images are made
     * once the game's size is known), done, or not to be (why_not_shared, said once) */
    int share_state;
    const char* why_not_shared;
    int told_not_shared;
    int told_refused;
    uint8_t gds[D3D12_PRESENTER_GDS_BYTES];
    /* The game's draws; NULL when none are made */
    d3d12_draws_t* draws;
    d3d12_dispatch_t dispatch;
    d3d12_draw_t draw;
    int drew; /* since the last submission */
    d3d12_descriptor_pool_t picture_views;
    struct {
        ID3D12Resource* resource;
        uint64_t mark; /* the drawing thread's work with it is done */
        uint32_t frame;
    } old_pictures[D3D12_PRESENTER_OLD_PICTURES]; /* the oldest first */
    uint32_t old_picture_count;
    uint32_t prepared_frames;
    /* What the presenting thread scales a picture with, where the frontend's image is of another
     * size: a view of each frame's, and one sampler. NULL: neither. */
    ID3D12DescriptorHeap* scale_views;
    ID3D12DescriptorHeap* scale_sampler;
} d3d12_presenter_t;

static d3d12_presenter_t* d3d12_presenter_of(gpu_presenter_t* p) {
    return (d3d12_presenter_t*)(void*)((char*)p - offsetof(d3d12_presenter_t, gpu));
}

static d3d12_presenter_t* d3d12_presenter_of_rasterizer(gpu_rasterizer_t* r) {
    return (d3d12_presenter_t*)(void*)((char*)r - offsetof(d3d12_presenter_t, rasterizer));
}

/* The rasterizer */

static void gpu_d3d12_rasterizer_describe_progress(const gpu_rasterizer_t* r, char* text,
                                                   size_t size) {
    static const char progress[] = "Direct3D 12: draws nothing";
    const d3d12_presenter_t* const presenter =
        (const d3d12_presenter_t*)(const void*)((const char*)r -
                                                offsetof(d3d12_presenter_t, rasterizer));
    if (presenter->draws) {
        d3d12_draws_describe(presenter->draws, text, size);
        return;
    }
    if (size != 0) {
        const size_t length = sizeof(progress) - 1 < size - 1 ? sizeof(progress) - 1 : size - 1;
        memcpy(text, progress, length);
        text[length] = 0;
    }
}

/* The draw of the registers, as presenter->draw has begun to be filled in. Returns what became of
 * it. */
static int d3d12_presenter_draw(d3d12_presenter_t* presenter, int result) {
    if (result != D3D12_DRAWN) {
        if (!presenter->draw.stores_positions) {
            d3d12_draws_left_out(presenter->draws, result);
        }
        return result;
    }
    presenter->drew = 1;
    return d3d12_draws_draw(presenter->draws, &presenter->draw);
}

/* What a draw that was left out would have covered is not known to the queries it lies in. One of
 * nothing covers nothing. */
static void d3d12_presenter_drawn(d3d12_presenter_t* presenter, int result) {
    if (result != D3D12_DRAWN && result != D3D12_DRAW_NOTHING && result != D3D12_DRAW_SPECIAL) {
        d3d12_counting_missed(&presenter->draws->counting);
    }
}

static void gpu_d3d12_rasterizer_draw(gpu_rasterizer_t* r, int is_indexed, uint32_t index_offset) {
    d3d12_presenter_t* const presenter = d3d12_presenter_of_rasterizer(r);
    uint32_t is_without = 0;
    int result;
    if (!presenter->draws) {
        return;
    }
    do {
        memset(&presenter->draw, 0, sizeof(presenter->draw));
        d3d12_pipeline_key_init(&presenter->draw.key);
        presenter->draw.without_positions = is_without;
        result = d3d12_presenter_draw(
            presenter,
            presenter->host->describe_draw(&presenter->draw, is_indexed, index_offset, 0, 0, 0));
        /* The shader that stores its positions, or its pipeline, is not there: made without */
    } while (presenter->draw.stores_positions && result != D3D12_DRAWN &&
             result != D3D12_DRAW_NOTHING && !is_without++);
    d3d12_presenter_drawn(presenter, result);
}

static void gpu_d3d12_rasterizer_draw_indirect(gpu_rasterizer_t* r, int is_indexed,
                                               uint64_t arg_address, uint32_t offset, uint32_t size,
                                               uint32_t max_count, uint64_t count_address,
                                               uint16_t vertex_sgpr_offset,
                                               uint16_t instance_sgpr_offset) {
    d3d12_presenter_t* const presenter = d3d12_presenter_of_rasterizer(r);
    int result;
    if (!presenter->draws) {
        return;
    }
    memset(&presenter->draw, 0, sizeof(presenter->draw));
    d3d12_pipeline_key_init(&presenter->draw.key);
    result = presenter->host->describe_draw(&presenter->draw, is_indexed, 0, 1, vertex_sgpr_offset,
                                            instance_sgpr_offset);
    presenter->draw.arguments_address = arg_address + offset;
    presenter->draw.arguments_stride = size;
    presenter->draw.arguments_count = max_count;
    presenter->draw.count_address = count_address;
    d3d12_presenter_drawn(presenter, d3d12_presenter_draw(presenter, result));
}

static int d3d12_presenter_is_meta(void* ctx, uint64_t address) {
    return d3d12_draws_is_meta((const d3d12_draws_t*)ctx, address);
}

/* What a dispatch does to targets by filling their memory. Returns whether that is all it does. */
static int d3d12_presenter_known(d3d12_presenter_t* presenter,
                                 const amdgpu_known_dispatch_t* known) {
    uint32_t metas[AMDGPU_KNOWN_BUFFERS];
    uint32_t fill[2] = {0, 0}; /* the word, and how many */
    uint32_t from;
    uint32_t to;
    uint32_t count;
    uint32_t i;
    int is_all = 0;
    const int has_fill = amdgpu_known_fill(known, &from, &to);
    if (has_fill) {
        presenter->host->read_memory(fill, known->buffers[from].address, sizeof(fill));
    }
    count =
        d3d12_draws_has_meta(presenter->draws)
            ? amdgpu_known_metas(known, d3d12_presenter_is_meta, presenter->draws, metas, &is_all)
            : 0;
    for (i = 0; i < count; i++) {
        const amdgpu_known_buffer_t* const buffer = &known->buffers[metas[i]];
        d3d12_draws_written(presenter->draws, buffer->address,
                            !has_fill || (uint64_t)fill[1] * 4u != buffer->size ||
                                amdgpu_known_is_clear(fill[0]));
    }
    if (count != 0 && is_all) {
        return 1; /* what describes the tiles is not looked at */
    }
    if (has_fill) {
        const uint64_t threads = amdgpu_known_threads(known);
        uint64_t bytes = known->buffers[to].size;
        bytes = (uint64_t)fill[1] * 4u < bytes ? (uint64_t)fill[1] * 4u : bytes;
        bytes = threads * 4u < bytes ? threads * 4u : bytes;
        if (d3d12_draws_fill_stencil(presenter->draws, known->buffers[to].address, bytes,
                                     fill[0])) {
            presenter->drew = 1;
            return 1;
        }
    }
    return 0;
}

/* The dispatch of the shader games copy buffers with, done as the copies it is of
 * (copy_dispatch.h): the shader would have the whole of both buffers the GPU's, tens of MiB
 * for copies of a few KiB each. Each copy is one of the emulated GPU's own: between buffers
 * the GPU has, or in memory where it has neither. Returns 0 for a dispatch that is not that,
 * or whose control the GPU wrote: it is dispatched as any other. */
static int d3d12_presenter_copies(d3d12_presenter_t* presenter,
                                  const amdgpu_known_dispatch_t* known) {
    const amdgpu_known_buffer_t* const control = &known->buffers[0];
    const amdgpu_known_buffer_t* const source = &known->buffers[1];
    const amdgpu_known_buffer_t* const target = &known->buffers[2];
    const uint32_t groups = known->groups[0];
    amdgpu_copy_dispatch_batch_t batch;
    uint32_t at;
    uint32_t i;
    if (!known->is_copy || !known->has_groups || known->buffer_count != 3 || known->has_more ||
        known->has_others || known->has_images ||
        control->stride != AMDGPU_COPY_DISPATCH_CONTROL_WORDS * 4u || source->stride == 0 ||
        source->stride != target->stride || (uint64_t)groups * control->stride > control->size) {
        return 0;
    }
    if (presenter->draws && d3d12_buffers_gpu_wrote(&presenter->draws->buffers, control->address,
                                                    (uint64_t)groups * control->stride)) {
        return 0;
    }
    for (at = 0; at < groups;) {
        at = amdgpu_copy_dispatch_take((const uint32_t*)(uintptr_t)control->address, at, groups,
                                       source->stride, &batch);
        for (i = 0; i < batch.count; i++) {
            const amdgpu_copy_dispatch_copy_t* const copy = &batch.copies[i];
            void* const to = (void*)(uintptr_t)(target->address + copy->dst);
            const void* const from = (const void*)(uintptr_t)(source->address + copy->src);
            /* The shader reads nothing past a buffer's end and writes nothing there */
            if (copy->bytes == 0 || copy->src + copy->bytes > source->size ||
                copy->dst + copy->bytes > target->size) {
                continue;
            }
            if (presenter->draws) {
                presenter->drew = 1;
                if (!d3d12_draws_copy(presenter->draws, (uint64_t)(uintptr_t)to,
                                      (uint64_t)(uintptr_t)from, (uint32_t)copy->bytes)) {
                    continue; /* it is the GPU's: what memory has there is older */
                }
            }
            memmove(to, from, (size_t)copy->bytes);
        }
    }
    return 1;
}

/* The dispatch of the registers; its groups are at @groups_address, if that is not 0 */
static void d3d12_presenter_dispatch(d3d12_presenter_t* presenter, uint64_t groups_address) {
    d3d12_dispatch_t* const dispatch = &presenter->dispatch;
    int result;
    memset(dispatch, 0, sizeof(*dispatch));
    result = presenter->host->describe_dispatch(dispatch);
    dispatch->known.has_groups = groups_address == 0;
    if (d3d12_presenter_copies(presenter, &dispatch->known) ||
        d3d12_presenter_known(presenter, &dispatch->known)) {
        return;
    }
    if (result != D3D12_DRAWN) {
        d3d12_draws_dispatch_left_out(presenter->draws, result);
        return;
    }
    dispatch->groups_address = groups_address;
    d3d12_draws_dispatch(presenter->draws, dispatch);
    presenter->drew = 1;
}

static void gpu_d3d12_rasterizer_dispatch_direct(gpu_rasterizer_t* r) {
    d3d12_presenter_t* const presenter = d3d12_presenter_of_rasterizer(r);
    if (presenter->draws) {
        d3d12_presenter_dispatch(presenter, 0);
    }
}

static void gpu_d3d12_rasterizer_dispatch_indirect(gpu_rasterizer_t* r, uint64_t address,
                                                   uint32_t offset, uint32_t size) {
    d3d12_presenter_t* const presenter = d3d12_presenter_of_rasterizer(r);
    (void)size;
    if (presenter->draws) {
        d3d12_presenter_dispatch(presenter, address + offset);
    }
}

static void gpu_d3d12_rasterizer_marker_begin(gpu_rasterizer_t* r, const char* text,
                                              int from_guest) {
    (void)r;
    (void)text;
    (void)from_guest;
}

static void gpu_d3d12_rasterizer_marker_end(gpu_rasterizer_t* r, int from_guest) {
    (void)r;
    (void)from_guest;
}

static void gpu_d3d12_rasterizer_marker_insert_color(gpu_rasterizer_t* r, const char* text,
                                                     uint32_t color, int from_guest) {
    (void)r;
    (void)text;
    (void)color;
    (void)from_guest;
}

/* The GPU's own fill of memory: of the game's, which is there to write (nothing of it is
 * the GPU's alone while nothing is drawn), or of its data store */
static void gpu_d3d12_rasterizer_fill_buffer(gpu_rasterizer_t* r, uint64_t address,
                                             uint32_t num_bytes, uint32_t value, int is_gds) {
    d3d12_presenter_t* const presenter = d3d12_presenter_of_rasterizer(r);
    uint32_t i;
    if (is_gds) {
        if (address > D3D12_PRESENTER_GDS_BYTES ||
            num_bytes > D3D12_PRESENTER_GDS_BYTES - address) {
            return;
        }
        if (presenter->draws) {
            d3d12_draws_fill(presenter->draws, (uint64_t)(uintptr_t)(presenter->gds + address),
                             num_bytes, value);
            presenter->drew = 1;
        }
        for (i = 0; i + 4 <= num_bytes; i += 4) {
            memcpy(presenter->gds + address + i, &value, 4);
        }
        return;
    }
    if (presenter->draws) {
        d3d12_draws_written(presenter->draws, address, amdgpu_known_is_clear(value));
        d3d12_draws_fill(presenter->draws, address, num_bytes, value);
        presenter->drew = 1;
    }
    for (i = 0; i + 4 <= num_bytes; i += 4) {
        memcpy((void*)(uintptr_t)(address + i), &value, 4);
    }
}

static void gpu_d3d12_rasterizer_copy_buffer(gpu_rasterizer_t* r, uint64_t dst, uint64_t src,
                                             uint32_t num_bytes, int dst_gds, int src_gds) {
    d3d12_presenter_t* const presenter = d3d12_presenter_of_rasterizer(r);
    void* to = (void*)(uintptr_t)dst;
    const void* from = (const void*)(uintptr_t)src;
    if (dst_gds) {
        if (dst > D3D12_PRESENTER_GDS_BYTES || num_bytes > D3D12_PRESENTER_GDS_BYTES - dst) {
            return;
        }
        to = presenter->gds + dst;
    }
    if (src_gds) {
        if (src > D3D12_PRESENTER_GDS_BYTES || num_bytes > D3D12_PRESENTER_GDS_BYTES - src) {
            return;
        }
        from = presenter->gds + src;
    }
    if (presenter->draws) {
        presenter->drew = 1;
        if (!d3d12_draws_copy(presenter->draws, (uint64_t)(uintptr_t)to, (uint64_t)(uintptr_t)from,
                              num_bytes)) {
            return; /* it is the GPU's: what memory has there is older */
        }
    }
    memmove(to, from, num_bytes);
}

/* The textures that are read from the game's memory, NULL when none are */
static d3d12_textures_t* d3d12_presenter_textures(d3d12_presenter_t* presenter) {
    return presenter->draws && presenter->draws->textures.host ? &presenter->draws->textures : NULL;
}

static void d3d12_presenter_memory_changes(gpu_rasterizer_t* r, uint64_t address, uint64_t size,
                                           int what) {
    d3d12_presenter_t* const presenter = d3d12_presenter_of_rasterizer(r);
    d3d12_textures_t* const textures = d3d12_presenter_textures(presenter);
    if (!textures) {
        return;
    }
    presenter->host->memory_changes(r, address, size, what);
    if (what != GPU_D3D12_MEMORY_REGISTERED) {
        /* Other memory from now on, or none: what a texture was read from is not there */
        d3d12_textures_gone(textures, address, size);
    }
}

typedef struct d3d12_presenter_touched {
    d3d12_draws_t* draws;
    uint64_t address;
    uint64_t size;
} d3d12_presenter_touched_t;

static void d3d12_presenter_land(void* ctx) {
    const d3d12_presenter_touched_t* const touched = (const d3d12_presenter_touched_t*)ctx;
    d3d12_draws_land(touched->draws, touched->address, touched->size);
}

/* What the GPU wrote there and has not brought back is there when this returns: 0 if there was
 * none. Any thread. */
static int d3d12_presenter_bring_back(d3d12_presenter_t* presenter, uint64_t address,
                                      uint64_t size) {
    if (d3d12_landing_is_wanted(&presenter->draws->landing, address, size)) {
        d3d12_presenter_touched_t touched;
        touched.draws = presenter->draws;
        touched.address = address;
        touched.size = size;
        presenter->host->run_with_draws(d3d12_presenter_land, &touched);
        return 1;
    }
    return 0;
}

/* The CPU writes, or is about to, where the GPU may have a copy: the pages are let go of, and
 * then the drawing thread is told. Any thread, one stopped at the write among them. */
static int d3d12_presenter_memory_written(gpu_rasterizer_t* r, uint64_t address, uint64_t size) {
    d3d12_presenter_t* const presenter = d3d12_presenter_of_rasterizer(r);
    d3d12_textures_t* const textures = d3d12_presenter_textures(presenter);
    if (!textures || !presenter->host->memory_is_mapped(address, size)) {
        return 0;
    }
    d3d12_presenter_bring_back(presenter, address, size);
    presenter->host->textures->watch(address, size, 0);
    d3d12_textures_written(textures, address, size);
    return 1;
}

static void gpu_d3d12_rasterizer_map_memory(gpu_rasterizer_t* r, uint64_t address, uint64_t size) {
    d3d12_presenter_memory_changes(r, address, size, GPU_D3D12_MEMORY_MAPPED);
}

static void gpu_d3d12_rasterizer_register_memory(gpu_rasterizer_t* r, uint64_t address,
                                                 uint64_t size) {
    d3d12_presenter_memory_changes(r, address, size, GPU_D3D12_MEMORY_REGISTERED);
}

static void gpu_d3d12_rasterizer_unmap_memory(gpu_rasterizer_t* r, uint64_t address,
                                              uint64_t size) {
    d3d12_presenter_memory_changes(r, address, size, GPU_D3D12_MEMORY_UNMAPPED);
}

/* What went wrong on the device, if anything did, is told */
static void d3d12_presenter_tell(d3d12_presenter_t* presenter) {
    char text[448];
    if (d3d12_draws_trouble(presenter->draws, text, sizeof(text)) && presenter->host->trouble) {
        presenter->host->trouble(text);
    }
    while (d3d12_draws_lost_where(presenter->draws, text, sizeof(text))) {
        if (presenter->host->trouble) {
            presenter->host->trouble(text);
        }
    }
    /* (of a device that records only: 24 messages in a run at most) */
    while (d3d12_draws_said(presenter->draws, text, sizeof(text))) {
        if (presenter->host->trouble) {
            presenter->host->trouble(text);
        }
    }
}

/* What has been recorded is given to the GPU: it draws while the game goes on */
static void d3d12_presenter_submit(d3d12_presenter_t* presenter) {
    if (presenter->drew) {
        presenter->drew = 0;
        d3d12_draws_submit(presenter->draws);
        d3d12_presenter_tell(presenter);
    }
}

static void gpu_d3d12_rasterizer_finish(gpu_rasterizer_t* r) {
    d3d12_presenter_submit(d3d12_presenter_of_rasterizer(r));
}

/* The game is about to be told that the GPU is done: what it drew for the game to read is there */
static void d3d12_presenter_done(d3d12_presenter_t* presenter) {
    if (presenter->draws) {
        d3d12_draws_bring_results(presenter->draws);
    }
    d3d12_presenter_submit(presenter);
}

static void gpu_d3d12_rasterizer_on_submit(gpu_rasterizer_t* r) {
    d3d12_presenter_done(d3d12_presenter_of_rasterizer(r));
}

static void gpu_d3d12_rasterizer_on_fence(gpu_rasterizer_t* r) {
    d3d12_presenter_done(d3d12_presenter_of_rasterizer(r));
}

static void gpu_d3d12_rasterizer_before_memory_read(gpu_rasterizer_t* r) {
    (void)r;
}

static void gpu_d3d12_rasterizer_pipe_note_label(gpu_rasterizer_t* r, uint64_t address,
                                                 uint64_t value, uint32_t bytes) {
    (void)r;
    (void)address;
    (void)value;
    (void)bytes;
}

/* Work to be done in order with the draws: there are none to order it with, so now */
static void gpu_d3d12_rasterizer_in_order(gpu_rasterizer_t* r, gpu_in_order_fn fn, void* ctx,
                                          const void* data, uint32_t words, uint64_t write_address,
                                          uint64_t write_size) {
    (void)r;
    (void)write_address;
    (void)write_size;
    fn(ctx, (const uint32_t*)data, words);
}

static uint32_t gpu_d3d12_rasterizer_read_data_from_gds(gpu_rasterizer_t* r, uint32_t gds_offset) {
    d3d12_presenter_t* const presenter = d3d12_presenter_of_rasterizer(r);
    uint32_t value = 0;
    if (presenter->draws) {
        d3d12_draws_read_gds(presenter->draws, presenter->gds, D3D12_PRESENTER_GDS_BYTES);
    }
    if (gds_offset <= D3D12_PRESENTER_GDS_BYTES - 4) {
        memcpy(&value, presenter->gds + gds_offset, 4);
    }
    return value;
}

static int gpu_d3d12_rasterizer_invalidate_memory(gpu_rasterizer_t* r, uint64_t address,
                                                  uint64_t size, int assume_locks) {
    (void)assume_locks;
    return d3d12_presenter_memory_written(r, address, size);
}

static int gpu_d3d12_rasterizer_on_write_fault(gpu_rasterizer_t* r, uint64_t address, uint64_t size,
                                               int assume_locks) {
    (void)assume_locks;
    return d3d12_presenter_memory_written(r, address, size);
}

/* The game was stopped at a read: of a page the GPU has written (precise readbacks) */
static int gpu_d3d12_rasterizer_read_memory(gpu_rasterizer_t* r, uint64_t address, uint64_t size,
                                            int assume_locks) {
    d3d12_presenter_t* const presenter = d3d12_presenter_of_rasterizer(r);
    const d3d12_landing_host_t* const readbacks =
        d3d12_presenter_textures(presenter) ? presenter->draws->landing.host : NULL;
    (void)assume_locks;
    if (!readbacks || !readbacks->watch_reads ||
        !presenter->host->memory_is_mapped(address, size)) {
        return 0;
    }
    if (!d3d12_presenter_bring_back(presenter, address, size)) {
        /* Another thread has seen to it meanwhile */
        readbacks->watch_reads(address, size, 0);
    }
    return 1;
}

static int gpu_d3d12_rasterizer_is_mapped(gpu_rasterizer_t* r, uint64_t address, uint64_t size) {
    d3d12_presenter_t* const presenter = d3d12_presenter_of_rasterizer(r);
    return d3d12_presenter_textures(presenter) && presenter->host->memory_is_mapped(address, size);
}

static int gpu_d3d12_rasterizer_touches_mapped(gpu_rasterizer_t* r, uint64_t address,
                                               uint64_t size) {
    d3d12_presenter_t* const presenter = d3d12_presenter_of_rasterizer(r);
    return d3d12_presenter_textures(presenter) &&
           presenter->host->memory_touches_mapped(address, size);
}

static uint64_t gpu_d3d12_rasterizer_flush(gpu_rasterizer_t* r) {
    d3d12_presenter_submit(d3d12_presenter_of_rasterizer(r));
    return 0;
}

static int gpu_d3d12_rasterizer_pipe_label(const gpu_rasterizer_t* r, uint64_t address,
                                           uint32_t* value) {
    (void)r;
    (void)address;
    (void)value;
    return 0;
}

static int gpu_d3d12_rasterizer_pipe_on_stage_a(const gpu_rasterizer_t* r) {
    (void)r;
    return 0;
}

/* A result of an occlusion query is to come, or is there: counted for whoever waits for the GPU.
 * The counting thread's as well as the drawing thread's. */
static void d3d12_presenter_counted(void* ctx, int is_written) {
    d3d12_presenter_t* const presenter = (d3d12_presenter_t*)ctx;
    if (!is_written) {
        retro_atomic_fetch_add_int(&presenter->rasterizer.occlusion_pending, 1);
        return;
    }
    retro_atomic_fetch_add_int(&presenter->rasterizer.occlusion_done, 1);
    retro_atomic_fetch_add_int(&presenter->rasterizer.occlusion_pending, -1);
    if (presenter->host->query_answered) {
        presenter->host->query_answered();
    }
}

/* The counters of an occlusion query written out. With nothing drawn each holds a result of no
 * pixels, at once. */
static int gpu_d3d12_rasterizer_occlusion_dump(gpu_rasterizer_t* r, uint64_t address,
                                               uint32_t pairs) {
    d3d12_presenter_t* const presenter = d3d12_presenter_of_rasterizer(r);
    d3d12_draws_t* const draws = presenter->draws;
    const uint64_t result = D3D12_COUNTING_VALID;
    uint32_t i;
    if (draws) {
        d3d12_counting_write(&draws->counting, address, pairs, draws->list != NULL,
                             draws->device.fence_submitted);
        if (draws->list) {
            presenter->drew = 1; /* it is given to the GPU with the game's submission */
        }
        return 1;
    }
    for (i = 0; i < pairs; i++) {
        memcpy((void*)(uintptr_t)(address + (uint64_t)i * 16u), &result, sizeof(result));
    }
    return 1;
}

/* No thread of this renderer has to be told apart from the game's */
static uintptr_t gpu_d3d12_rasterizer_gpu_thread(gpu_rasterizer_t* r) {
    (void)r;
    return 0;
}

static uint32_t gpu_d3d12_rasterizer_gpu_thread_id(gpu_rasterizer_t* r) {
    (void)r;
    return 0;
}

#define GPU_D3D12_RASTERIZER_ENTRY_VOID(name, parameters, arguments) gpu_d3d12_rasterizer_##name,
#define GPU_D3D12_RASTERIZER_ENTRY(result, name, parameters, arguments) gpu_d3d12_rasterizer_##name,
static const gpu_rasterizer_ops_t gpu_d3d12_rasterizer_ops = {GPU_RASTERIZER_VOID_ENTRIES(
    GPU_D3D12_RASTERIZER_ENTRY_VOID) GPU_RASTERIZER_VALUE_ENTRIES(GPU_D3D12_RASTERIZER_ENTRY)};
#undef GPU_D3D12_RASTERIZER_ENTRY_VOID
#undef GPU_D3D12_RASTERIZER_ENTRY

/* The presenter */

/* The heaps a picture is scaled with. Without them one is copied as it is. */
static void d3d12_presenter_scale_create(d3d12_presenter_t* presenter) {
    ID3D12Device* const device = presenter->device.device;
    D3D12_DESCRIPTOR_HEAP_DESC desc;
    D3D12_CPU_DESCRIPTOR_HANDLE at;
    D3D12_SAMPLER_DESC sampler;
    memset(&desc, 0, sizeof(desc));
    desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    desc.NumDescriptors = D3D12_OUTPUT_IMAGES_MAX;
    desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    if (FAILED(ID3D12Device_CreateDescriptorHeap(device, &desc, &IID_ID3D12DescriptorHeap,
                                                 (void**)&presenter->scale_views))) {
        presenter->scale_views = NULL;
        return;
    }
    desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER;
    desc.NumDescriptors = 1;
    if (FAILED(ID3D12Device_CreateDescriptorHeap(device, &desc, &IID_ID3D12DescriptorHeap,
                                                 (void**)&presenter->scale_sampler))) {
        ID3D12DescriptorHeap_Release(presenter->scale_views);
        presenter->scale_views = NULL;
        presenter->scale_sampler = NULL;
        return;
    }
    memset(&sampler, 0, sizeof(sampler));
    sampler.Filter = D3D12_FILTER_MIN_MAG_LINEAR_MIP_POINT;
    sampler.AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
    sampler.MaxLOD = D3D12_FLOAT32_MAX;
    at = d3d12_heap_cpu_start(presenter->scale_sampler);
    ID3D12Device_CreateSampler(device, &sampler, at);
}

static void d3d12_presenter_scale_destroy(d3d12_presenter_t* presenter) {
    if (presenter->scale_views) {
        ID3D12DescriptorHeap_Release(presenter->scale_views);
        ID3D12DescriptorHeap_Release(presenter->scale_sampler);
    }
    presenter->scale_views = NULL;
    presenter->scale_sampler = NULL;
}

/* Where a frame of the game's goes in the frontend's image: as large as fits in its own shape, in
 * the middle, as the Vulkan renderer has it */
static void d3d12_presenter_fit(const struct videoout_frame* frame, uint32_t width, uint32_t height,
                                D3D12_RECT* rect) {
    const uint64_t across = (uint64_t)frame->game_width * height;
    const uint64_t down = (uint64_t)frame->game_height * width;
    uint32_t fit_width = width;
    uint32_t fit_height = height;
    if (across > down) {
        fit_height = (uint32_t)(down / frame->game_width);
    } else {
        fit_width = (uint32_t)(across / frame->game_height);
    }
    rect->left = (LONG)((width - fit_width) / 2u);
    rect->top = (LONG)((height - fit_height) / 2u);
    rect->right = rect->left + (LONG)fit_width;
    rect->bottom = rect->top + (LONG)fit_height;
}

/* The frame's picture into the image taken, over @rgba: copied where it is as large as its place,
 * else drawn, scaled. The presenting thread's. */
static void d3d12_presenter_put(d3d12_presenter_t* presenter, ID3D12GraphicsCommandList* list,
                                const struct videoout_frame* frame, const float* rgba) {
    const d3d12_output_images_t* const images = &presenter->images;
    const d3d12_pipeline_t* const pipeline = &presenter->draws->show_pipeline;
    const uint32_t number = frame->presenter_frame_id;
    ID3D12DescriptorHeap* heaps[2];
    D3D12_CPU_DESCRIPTOR_HANDLE cpu;
    D3D12_GPU_DESCRIPTOR_HANDLE view;
    D3D12_GPU_DESCRIPTOR_HANDLE sampler;
    d3d12_image_view_desc_t desc;
    D3D12_VIEWPORT viewport;
    D3D12_RECT rect;
    uint32_t stride;
    d3d12_presenter_fit(frame, images->width, images->height, &rect);
    if (!presenter->scale_views || (images->width == frame->picture.desc.width &&
                                    images->height == frame->picture.desc.height)) {
        d3d12_output_images_blank(images, list, rgba);
        d3d12_output_images_copy(images, list, frame->picture.resource, frame->picture.desc.width,
                                 frame->picture.desc.height);
        return;
    }
    stride = ID3D12Device_GetDescriptorHandleIncrementSize(presenter->device.device,
                                                           D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    cpu = d3d12_heap_cpu_start(presenter->scale_views);
    view = d3d12_heap_gpu_start(presenter->scale_views);
    sampler = d3d12_heap_gpu_start(presenter->scale_sampler);
    cpu.ptr += (size_t)number * stride;
    view.ptr += (uint64_t)number * stride;
    memset(&desc, 0, sizeof(desc));
    desc.view_kind = D3D12_IMAGE_VIEW_2D;
    desc.mip_count = 1;
    desc.layer_count = 1;
    d3d12_image_view_sampled(&frame->picture, &presenter->device, &desc, cpu);
    viewport.TopLeftX = (float)rect.left;
    viewport.TopLeftY = (float)rect.top;
    viewport.Width = (float)(rect.right - rect.left);
    viewport.Height = (float)(rect.bottom - rect.top);
    viewport.MinDepth = 0.0f;
    viewport.MaxDepth = 1.0f;
    heaps[0] = presenter->scale_views;
    heaps[1] = presenter->scale_sampler;
    d3d12_output_images_open(images, list, rgba);
    ID3D12GraphicsCommandList_SetDescriptorHeaps(list, 2, heaps);
    ID3D12GraphicsCommandList_SetGraphicsRootSignature(list, pipeline->root_signature);
    ID3D12GraphicsCommandList_SetPipelineState(list, pipeline->state);
    ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(
        list, pipeline->layout.stages[D3D12_PIPELINE_STAGE_PIXEL].resource_table, view);
    ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(
        list, pipeline->layout.stages[D3D12_PIPELINE_STAGE_PIXEL].sampler_table, sampler);
    ID3D12GraphicsCommandList_RSSetViewports(list, 1, &viewport);
    ID3D12GraphicsCommandList_RSSetScissorRects(list, 1, &rect);
    ID3D12GraphicsCommandList_IASetPrimitiveTopology(list, D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D12GraphicsCommandList_DrawInstanced(list, 3, 1, 0, 0);
    d3d12_output_images_close(images, list);
}

static void gpu_d3d12_presenter_destroy(gpu_presenter_t* p) {
    d3d12_presenter_t* const presenter = d3d12_presenter_of(p);
    if (presenter->draws) {
        uint32_t i;
        /* The presenting thread's work reads the frames' pictures */
        d3d12_device_wait(&presenter->device, presenter->device.fence_submitted);
        d3d12_draws_destroy(presenter->draws);
        free(presenter->draws);
        for (i = 0; i < D3D12_OUTPUT_IMAGES_MAX; i++) {
            uint32_t kind;
            if (presenter->frames[i].picture.resource) {
                d3d12_image_destroy(&presenter->frames[i].picture);
            }
            for (kind = 0; kind < D3D12_OUTPUT_INPUTS; kind++) {
                if (presenter->frames[i].inputs[kind].resource) {
                    d3d12_image_destroy(&presenter->frames[i].inputs[kind]);
                }
            }
        }
        for (i = 0; i < presenter->old_picture_count; i++) {
            ID3D12Resource_Release(presenter->old_pictures[i].resource);
        }
        d3d12_descriptor_pool_destroy(&presenter->picture_views);
        d3d12_presenter_scale_destroy(presenter);
        presenter->host->draws_stop();
    }
    if (presenter->device.device) {
        d3d12_readback_destroy(&presenter->readback);
        d3d12_output_images_destroy(&presenter->images, &presenter->device);
        d3d12_commands_destroy(&presenter->commands);
        d3d12_device_destroy(&presenter->device);
    }
    free(presenter->packed_pixels);
    free(presenter);
}

static void gpu_d3d12_presenter_register_surface(gpu_presenter_t* p,
                                                 const struct BufferAttributeGroup* group,
                                                 uint64_t address) {
    d3d12_presenter_t* const presenter = d3d12_presenter_of(p);
    (void)address;
    /* The picture is shown at the game's size once it has said it */
    presenter->host->set_game_size(group->attrib.width, group->attrib.height);
}

/* The next of the frames to hand out: a handle only, nothing of the GPU's yet */
static struct videoout_frame* d3d12_presenter_frame(d3d12_presenter_t* presenter) {
    struct videoout_frame* const frame = &presenter->frames[presenter->frame_next];
    presenter->frame_next = (presenter->frame_next + 1u) % D3D12_OUTPUT_IMAGES_MAX;
    frame->has_picture = 0;
    frame->has_depth = 0;
    frame->has_motion = 0;
    return frame;
}

/* Images replaced long enough ago are let go of */
static void d3d12_presenter_old_pictures(d3d12_presenter_t* presenter) {
    uint32_t gone = 0;
    uint32_t i;
    presenter->prepared_frames++;
    while (gone < presenter->old_picture_count &&
           presenter->prepared_frames - presenter->old_pictures[gone].frame >
               D3D12_PRESENTER_OLD_FRAMES &&
           d3d12_device_reached(&presenter->draws->device, presenter->old_pictures[gone].mark)) {
        ID3D12Resource_Release(presenter->old_pictures[gone].resource);
        gone++;
    }
    for (i = gone; gone != 0 && i < presenter->old_picture_count; i++) {
        presenter->old_pictures[i - gone] = presenter->old_pictures[i];
    }
    presenter->old_picture_count -= gone;
}

/* An image of a frame's own, of @format, @width by @height and with its view at @view_number, or
 * of the size it has when no more can be made. Returns 0 if there is none to be had. */
static int d3d12_presenter_image(d3d12_presenter_t* presenter, d3d12_image_t* image,
                                 uint32_t view_number, uint16_t format, uint32_t width,
                                 uint32_t height) {
    d3d12_image_desc_t desc;
    d3d12_image_view_desc_t view;
    if (image->resource) {
        if ((image->desc.width == width && image->desc.height == height) ||
            presenter->old_picture_count == D3D12_PRESENTER_OLD_PICTURES) {
            return 1;
        }
        presenter->old_pictures[presenter->old_picture_count].resource = image->resource;
        presenter->old_pictures[presenter->old_picture_count].mark =
            d3d12_draws_submit(presenter->draws);
        presenter->old_pictures[presenter->old_picture_count++].frame = presenter->prepared_frames;
        memset(image, 0, sizeof(*image));
    }
    memset(&desc, 0, sizeof(desc));
    desc.format = format;
    desc.dimensions = 2;
    desc.sample_count = 1;
    desc.mip_count = 1;
    desc.usage = D3D12_IMAGE_TARGET;
    desc.depth_or_layers = 1;
    desc.width = width;
    desc.height = height;
    if (!d3d12_image_create(image, &presenter->draws->device, &desc)) {
        memset(image, 0, sizeof(*image));
        return 0;
    }
    memset(&view, 0, sizeof(view));
    view.view_kind = D3D12_IMAGE_VIEW_2D;
    view.mip_count = 1;
    view.layer_count = 1;
    d3d12_image_view_target(image, &presenter->draws->device, &view,
                            d3d12_descriptor_pool_handle(&presenter->picture_views, view_number));
    return 1;
}

/* What the frontend's temporal upscaler gets beside the picture, made of the game's depth buffer
 * as the game left it and of its draws. Before the frame's draws are let go of. */
static void d3d12_presenter_inputs(d3d12_presenter_t* presenter, struct videoout_frame* frame,
                                   const struct BufferAttributeGroup* group) {
    static const uint16_t formats[D3D12_OUTPUT_INPUTS] = {D3D12_OUTPUT_DEPTH_FORMAT,
                                                          D3D12_OUTPUT_MOTION_FORMAT};
    d3d12_draws_t* const draws = presenter->draws;
    d3d12_drawn_target_t* const depth =
        d3d12_draws_motion_pick(draws, group->attrib.width, group->attrib.height);
    D3D12_CPU_DESCRIPTOR_HANDLE views[D3D12_OUTPUT_INPUTS];
    ID3D12GraphicsCommandList* list;
    uint32_t kind;
    frame->has_depth = 0;
    frame->has_motion = 0;
    if (!depth) {
        return;
    }
    for (kind = 0; kind < D3D12_OUTPUT_INPUTS; kind++) {
        if (!frame->has_input_views) {
            frame->input_views[kind] = d3d12_descriptor_pool_take(&presenter->picture_views);
        }
        views[kind] =
            d3d12_descriptor_pool_handle(&presenter->picture_views, frame->input_views[kind]);
    }
    frame->has_input_views = 1;
    for (kind = 0; kind < D3D12_OUTPUT_INPUTS; kind++) {
        d3d12_image_t* const image = &frame->inputs[kind];
        if (!d3d12_presenter_image(presenter, image, frame->input_views[kind], formats[kind],
                                   depth->image.desc.width, depth->image.desc.height) ||
            image->desc.width != depth->image.desc.width ||
            image->desc.height != depth->image.desc.height) {
            return;
        }
    }
    frame->has_motion = d3d12_draws_motion_make(draws, depth, &frame->inputs[D3D12_OUTPUT_MOTION],
                                                views[D3D12_OUTPUT_MOTION]);
    frame->has_depth = d3d12_draws_depth_make(draws, depth, &frame->inputs[D3D12_OUTPUT_DEPTH],
                                              views[D3D12_OUTPUT_DEPTH]);
    frame->is_depth_inverted = draws->motion.pick.inverted != 0;
    list = d3d12_draws_list(draws);
    if (!list) {
        frame->has_depth = 0;
        return;
    }
    for (kind = 0; kind < D3D12_OUTPUT_INPUTS; kind++) {
        d3d12_image_transition(&frame->inputs[kind], list, D3D12_RESOURCE_STATE_COPY_SOURCE);
    }
}

/* Whether the next frame is made for the upscaler, and which draws store their positions then */
static void d3d12_presenter_upscaler(d3d12_presenter_t* presenter) {
    const gpu_d3d12_host_t* const host = presenter->host;
    if (host->upscaler_picture) {
        const int is_wanted = host->upscaler_picture();
        if (!d3d12_draws_motion(presenter->draws, is_wanted) && is_wanted) {
            host->upscaler_ready(0); /* there is no room for what it takes */
        }
        host->positions_for(d3d12_draws_motion_depth(presenter->draws));
    }
}

static struct videoout_frame* gpu_d3d12_presenter_prepare_frame(
    gpu_presenter_t* p, const struct BufferAttributeGroup* group, uint64_t address, int game_hdr) {
    d3d12_presenter_t* const presenter = d3d12_presenter_of(p);
    struct videoout_frame* const frame = d3d12_presenter_frame(presenter);
    d3d12_drawn_target_t* target;
    ID3D12GraphicsCommandList* list;
    uint32_t width = group->attrib.width;
    uint32_t height = group->attrib.height;
    (void)game_hdr;
    if (!presenter->draws) {
        return frame;
    }
    d3d12_presenter_old_pictures(presenter);
    d3d12_presenter_inputs(presenter, frame, group);
    /* The game's buffer, as it was drawn into or as the game wrote it: copied now, before the game
     * makes the next frame there */
    target = d3d12_draws_picture_at(presenter->draws, address, group);
    frame->game_width = group->attrib.width ? group->attrib.width : 1u;
    frame->game_height = group->attrib.height ? group->attrib.height : 1u;
    if (target && target->image.desc.width != target->width) {
        /* A frame drawn smaller: shown from there at that size */
        width = target->image.desc.width;
        height = (uint32_t)((uint64_t)height * width / target->width); /* gpu_upscaler_size's */
        height = height ? height : 1u;
    }
    if (!frame->has_picture_view) {
        frame->picture_view = d3d12_descriptor_pool_take(&presenter->picture_views);
        frame->has_picture_view = 1;
    }
    if (target && d3d12_presenter_image(presenter, &frame->picture, frame->picture_view,
                                        D3D12_PRESENTER_PICTURE_FORMAT, width, height)) {
        list = d3d12_draws_list(presenter->draws);
        if (list) {
            d3d12_image_transition(&frame->picture, list, D3D12_RESOURCE_STATE_RENDER_TARGET);
            frame->has_picture = d3d12_draws_show(
                presenter->draws, target,
                d3d12_descriptor_pool_handle(&presenter->picture_views, frame->picture_view),
                frame->picture.desc.width, frame->picture.desc.height, frame->game_height,
                group->attrib.pixel_format != VIDEO_OUT_PIXEL_FORMAT_A8B8G8R8_SRGB);
        }
        list = d3d12_draws_list(presenter->draws);
        if (list) {
            d3d12_image_transition(&frame->picture, list, D3D12_PRESENTER_PICTURE_READ);
        }
    }
    presenter->drew = 0;
    d3d12_draws_submit(presenter->draws);
    d3d12_draws_frame(presenter->draws);
    if (presenter->host->render_width) {
        d3d12_draws_render_size(presenter->draws,
                                presenter->host->render_width(group->attrib.width),
                                group->attrib.width, group->attrib.height);
    }
    d3d12_presenter_upscaler(presenter);
    d3d12_presenter_tell(presenter);
    return frame;
}

static struct videoout_frame* gpu_d3d12_presenter_prepare_blank_frame(gpu_presenter_t* p,
                                                                      int present_thread) {
    (void)present_thread;
    return d3d12_presenter_frame(d3d12_presenter_of(p));
}

static struct videoout_frame* gpu_d3d12_presenter_prepare_last_frame(gpu_presenter_t* p) {
    return d3d12_presenter_of(p)->frame_last;
}

/* Nothing can be handed over for an upscaler: no frames are to be made for one */
static void d3d12_presenter_not_ready(d3d12_presenter_t* presenter) {
    if (presenter->host->upscaler_ready) {
        presenter->host->upscaler_ready(0);
    }
}

/* Makes the images as ones the frontend's device opens, and sends it their handles. Returns
 * 0 when that cannot be done: frames are read back from then on. */
static int d3d12_presenter_share(d3d12_presenter_t* presenter, uint32_t width, uint32_t height) {
    const gpu_d3d12_host_t* const host = presenter->host;
    uint64_t handles[D3D12_OUTPUT_IMAGES_ALL];
    uint32_t count = host->frame_images();
    int has_inputs = 0;
    uint32_t i;
    if (count > D3D12_OUTPUT_IMAGES_MAX) {
        count = D3D12_OUTPUT_IMAGES_MAX;
    }
    if (!d3d12_output_images_create(&presenter->images, &presenter->device, width, height, count,
                                    DXGI_FORMAT_B8G8R8A8_UNORM, 1)) {
        presenter->share_state = D3D12_PRESENTER_NOT_SHARED;
        presenter->why_not_shared = "the Direct3D 12 device makes no images to share";
        d3d12_presenter_not_ready(presenter);
        return 0;
    }
    if (host->upscaler_picture && host->upscaler_picture()) {
        has_inputs = d3d12_output_images_inputs(&presenter->images, &presenter->device, 1);
        if (!has_inputs) {
            d3d12_presenter_not_ready(presenter);
        }
    }
    for (i = 0; i < count; i++) {
        handles[i] = (uint64_t)(size_t)presenter->images.shared_handles[i];
        if (has_inputs) {
            handles[count + i] =
                (uint64_t)(size_t)presenter->images.input_handles[D3D12_OUTPUT_DEPTH][i];
            handles[2u * count + i] =
                (uint64_t)(size_t)presenter->images.input_handles[D3D12_OUTPUT_MOTION][i];
        }
    }
    if (!host->share_images(handles, count, width, height, (uint32_t)DXGI_FORMAT_B8G8R8A8_UNORM,
                            has_inputs ? (uint32_t)D3D12_OUTPUT_DEPTH_FORMAT : 0u,
                            has_inputs ? (uint32_t)D3D12_OUTPUT_MOTION_FORMAT : 0u,
                            presenter->device.adapter_luid)) {
        /* The images made are good for reading back from: no others are made */
        presenter->share_state = D3D12_PRESENTER_NOT_SHARED;
        presenter->why_not_shared = "the images could not be sent to the frontend";
        d3d12_presenter_not_ready(presenter);
        return 1;
    }
    presenter->share_state = D3D12_PRESENTER_SHARED;
    return 1;
}

/* Makes the output images @width by @height if they are not that already. */
static int d3d12_presenter_size(d3d12_presenter_t* presenter, uint32_t width, uint32_t height) {
    size_t bytes;
    if (width == 0) {
        width = 1;
    }
    if (height == 0) {
        height = 1;
    }
    /* The images the frontend has opened stay as they are, as the Vulkan renderer's do, unless
     * its upscaler asks for another size, or for what they do not have beside them */
    if (presenter->share_state == D3D12_PRESENTER_SHARED) {
        const gpu_d3d12_host_t* const host = presenter->host;
        int restart = 0;
        if (host->frames_restart &&
            (presenter->images.width != width || presenter->images.height != height ||
             (host->upscaler_picture() && !presenter->images.has_inputs))) {
            restart = host->frames_restart();
        }
        if (restart <= 0) {
            if (restart < 0) {
                host->retry_game_size();
            }
            return 1;
        }
        presenter->share_state = D3D12_PRESENTER_SHARE_PENDING;
    }
    if (presenter->share_state == D3D12_PRESENTER_SHARE_PENDING &&
        !presenter->host->game_size_pending()) {
        if (d3d12_presenter_share(presenter, width, height)) {
            return 1;
        }
    }
    if (presenter->images.count != 0 && presenter->images.width == width &&
        presenter->images.height == height) {
        return 1;
    }
    /* The buffer a frame is read back into may still be the GPU's: every frame is waited
     * for before the next (present), so it is not */
    if (!d3d12_output_images_create(&presenter->images, &presenter->device, width, height,
                                    D3D12_OUTPUT_IMAGES_OFFSCREEN, DXGI_FORMAT_B8G8R8A8_UNORM, 0)) {
        return 0;
    }
    bytes = (size_t)width * height * 4u;
    if (bytes > presenter->packed_bytes) {
        uint8_t* const grown = (uint8_t*)realloc(presenter->packed_pixels, bytes);
        if (grown) {
            presenter->packed_pixels = grown;
            presenter->packed_bytes = bytes;
        }
    }
    return 1;
}

/* What goes beside the picture in the image taken, and what is said of it in @said. A frame whose
 * motion is not known says so, and the upscaler starts over at it; one shown again has not
 * moved. */
static void d3d12_presenter_put_inputs(d3d12_presenter_t* presenter,
                                       ID3D12GraphicsCommandList* list,
                                       const struct videoout_frame* frame, int is_reusing_frame,
                                       gpu_d3d12_frame_inputs_t* said) {
    const d3d12_output_images_t* const images = &presenter->images;
    /* Pixel for pixel, or not at all: neither is to be mixed */
    const int is_there = frame && frame->has_picture && frame->has_depth &&
                         frame->picture.desc.width == images->width &&
                         frame->picture.desc.height == images->height &&
                         frame->inputs[D3D12_OUTPUT_DEPTH].desc.width == images->width &&
                         frame->inputs[D3D12_OUTPUT_DEPTH].desc.height >= images->height;
    const int is_known = is_there && frame->has_motion;
    const int is_inverted = is_there && frame->is_depth_inverted;
    d3d12_output_images_put_inputs(
        images, list, is_there ? frame->inputs[D3D12_OUTPUT_DEPTH].resource : NULL,
        is_known && !is_reusing_frame ? frame->inputs[D3D12_OUTPUT_MOTION].resource : NULL,
        is_inverted ? 0.0f : 1.0f);
    said->written = 1u | (is_known ? 0u : 2u) | (is_inverted ? 4u : 0u);
    said->motion_scale_x = 1.0f;
    said->motion_scale_y = 1.0f;
}

static void gpu_d3d12_presenter_present(gpu_presenter_t* p, struct videoout_frame* frame,
                                        int is_reusing_frame, int is_game_frame) {
    static const float black[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    d3d12_presenter_t* const presenter = d3d12_presenter_of(p);
    const gpu_d3d12_host_t* const host = presenter->host;
    ID3D12GraphicsCommandList* list;
    const uint8_t* pixels;
    uint32_t width = 0;
    uint32_t height = 0;
    uint64_t mark;
    int shared;
    int generation = 0;
    gpu_d3d12_frame_inputs_t inputs;
    (void)is_game_frame;
    if (host->take_game_size(&width, &height)) {
        d3d12_presenter_size(presenter, width, height);
    }
    if (presenter->images.count == 0) {
        host->default_size(&width, &height);
        if (!d3d12_presenter_size(presenter, width, height)) {
            return;
        }
    }
    width = presenter->images.width;
    height = presenter->images.height;
    if (presenter->share_state == D3D12_PRESENTER_NOT_SHARED && !presenter->told_not_shared) {
        /* Said once, so that the frontend shows the frames in the shared memory */
        presenter->told_not_shared = 1;
        host->frames_not_shared(presenter->why_not_shared);
    }
    /* Either side may find later that it cannot be done (the frontend's device was made
     * again on another adapter, say): frames are read back from then on */
    shared = presenter->share_state == D3D12_PRESENTER_SHARED && host->frames_shared();

    if (shared) {
        /* An image the frontend is not drawing from */
        d3d12_output_images_take(&presenter->images, &presenter->device,
                                 host->acquire_image(&generation));
    } else {
        d3d12_output_images_acquire(&presenter->images, &presenter->device);
    }
    list = d3d12_commands_begin(&presenter->commands, &presenter->device);
    if (!list) {
        return;
    }
    if (frame && frame->has_picture) {
        d3d12_presenter_put(presenter, list, frame, black);
    } else {
        d3d12_output_images_blank(&presenter->images, list, black);
    }
    memset(&inputs, 0, sizeof(inputs));
    if (shared && presenter->images.has_inputs) {
        d3d12_presenter_put_inputs(presenter, list, frame, is_reusing_frame, &inputs);
    }
    if (shared) {
        /* No copy and nothing read back: the frame is the frontend's where it was drawn.
         * It is the frontend's once the GPU has drawn it, which is waited for on the
         * fence's event; when frames are the game's the fence itself is handed over
         * (libretro_d3d12.h, version 2) and nothing waits. */
        mark = d3d12_commands_submit(&presenter->commands, &presenter->device);
        if (presenter->commands.refused_lists != 0 && !presenter->told_refused) {
            presenter->told_refused = 1;
            if (host->trouble) {
                host->trouble("the device refused the list that shows a frame");
            }
        }
        d3d12_device_wait(&presenter->device, mark);
        host->push_image(presenter->images.index, generation, width, height, &inputs);
        if (!is_reusing_frame) {
            presenter->frame_last = frame;
        }
        return;
    }
    if (!d3d12_readback_record(&presenter->readback, &presenter->device, &presenter->images,
                               presenter->images.index, list)) {
        d3d12_commands_submit(&presenter->commands, &presenter->device);
        return;
    }
    mark = d3d12_commands_submit(&presenter->commands, &presenter->device);
    /* A frame is the frontend's when the GPU has drawn it: waited for here, on the fence's
     * event. One clear and one copy; when frames are the game's this wait goes, and the
     * frame is published from where the GPU's progress is watched. */
    d3d12_device_wait(&presenter->device, mark);

    pixels = d3d12_readback_map(&presenter->readback);
    if (pixels) {
        const uint32_t row_bytes = width * 4u;
        uint32_t slot = 0;
        uint8_t* const place = host->acquire_frame_slot(&slot);
        uint32_t y;
        if (place) {
            /* Straight into the frontend's memory: one copy, the rows closed up on the way */
            for (y = 0; y < height; y++) {
                memcpy(place + (size_t)y * row_bytes,
                       pixels + (size_t)y * presenter->readback.row_pitch, row_bytes);
            }
            host->publish_frame_slot(slot, width, height);
        } else if (presenter->readback.row_pitch == row_bytes) {
            host->push_frame(pixels, width, height);
        } else if (presenter->packed_bytes >= (size_t)row_bytes * height) {
            for (y = 0; y < height; y++) {
                memcpy(presenter->packed_pixels + (size_t)y * row_bytes,
                       pixels + (size_t)y * presenter->readback.row_pitch, row_bytes);
            }
            host->push_frame(presenter->packed_pixels, width, height);
        }
        d3d12_readback_unmap(&presenter->readback);
    }
    if (!is_reusing_frame) {
        presenter->frame_last = frame;
    }
}

static void gpu_d3d12_presenter_set_gamma(gpu_presenter_t* p, float gamma) {
    (void)p;
    (void)gamma;
}

/* HDR output is the output pass's, which is not written yet */
static int gpu_d3d12_presenter_is_hdr_supported(const gpu_presenter_t* p) {
    (void)p;
    return 0;
}

#define GPU_D3D12_PRESENTER_ENTRY_VOID(name, parameters, arguments) gpu_d3d12_presenter_##name,
#define GPU_D3D12_PRESENTER_ENTRY(result, name, parameters, arguments) gpu_d3d12_presenter_##name,
static const gpu_presenter_ops_t gpu_d3d12_presenter_ops = {GPU_PRESENTER_VOID_ENTRIES(
    GPU_D3D12_PRESENTER_ENTRY_VOID) GPU_PRESENTER_VALUE_ENTRIES(GPU_D3D12_PRESENTER_ENTRY)};
#undef GPU_D3D12_PRESENTER_ENTRY_VOID
#undef GPU_D3D12_PRESENTER_ENTRY

/* What the game's draws are made with, when the core can describe them; without it the picture
 * is black */
static void d3d12_presenter_start_draws(d3d12_presenter_t* presenter) {
    const gpu_d3d12_host_t* const host = presenter->host;
    if (!host->draws_start || !host->draws_start(&presenter->device)) {
        return;
    }
    presenter->draws = (d3d12_draws_t*)malloc(sizeof(*presenter->draws));
    if (presenter->draws &&
        d3d12_draws_create(presenter->draws, &presenter->device, D3D12_PRESENTER_PICTURE_FORMAT)) {
        if (d3d12_descriptor_pool_create(&presenter->picture_views, &presenter->device,
                                         D3D12_DESCRIPTOR_HEAP_TYPE_RTV, D3D12_OUTPUT_IMAGES_ALL)) {
            d3d12_presenter_scale_create(presenter);
            retro_atomic_int_init(&presenter->rasterizer.occlusion_pending, 0);
            retro_atomic_int_init(&presenter->rasterizer.occlusion_done, 0);
            presenter->draws->counting.told = d3d12_presenter_counted;
            presenter->draws->counting.told_ctx = presenter;
            presenter->draws->copy = host->read_memory;
            presenter->draws->waits_for_pipelines = host->waits_for_shaders();
            if (host->textures) {
                /* Without room for them they read as nought, and the rest is drawn */
                d3d12_draws_textures(presenter->draws, host->textures);
            }
            d3d12_draws_gds(presenter->draws, presenter->gds, D3D12_PRESENTER_GDS_BYTES);
            if (host->textures && host->readbacks && host->readbacks()) {
                d3d12_draws_readbacks(presenter->draws, host->readbacks());
            }
            if (host->textures && host->write_result) {
                /* Without room for them the game reads what its memory had */
                d3d12_draws_results(presenter->draws, host->write_result,
                                    host->results_are_all && host->results_are_all());
            }
            if (host->keeps_pipelines && host->keeps_pipelines()) {
                d3d12_kept_counts_t counts;
                d3d12_draws_keep(presenter->draws, host->keeps_pipelines(), &counts);
                host->pipelines_ready(counts.records, counts.made, counts.from_driver);
            }
            return;
        }
        d3d12_draws_destroy(presenter->draws);
    }
    free(presenter->draws);
    presenter->draws = NULL;
    host->draws_stop();
}

gpu_presenter_t* gpu_d3d12_presenter_create(const gpu_d3d12_host_t* host, char* why,
                                            size_t why_size) {
    d3d12_presenter_t* const presenter = (d3d12_presenter_t*)calloc(1, sizeof(*presenter));
    uint32_t i;
    if (!presenter) {
        return NULL;
    }
    presenter->gpu.ops = &gpu_d3d12_presenter_ops;
    presenter->rasterizer.ops = &gpu_d3d12_rasterizer_ops;
    presenter->host = host;
    for (i = 0; i < D3D12_OUTPUT_IMAGES_MAX; i++) {
        presenter->frames[i].presenter_frame_id = i;
    }
    /* The adapter: the frontend's, when frames are handed over on the GPU (an image is
     * not shared from one adapter to another); else the system's first that will do. */
    presenter->share_state = D3D12_PRESENTER_NOT_SHARED;
    presenter->why_not_shared = "the frontend gave no Direct3D 12 device to hand them to";
    if (host->frames_wanted()) {
        uint8_t luid[8];
        if (!host->frontend_adapter(luid)) {
            presenter->why_not_shared = "the frontend's adapter is not known";
        } else if (d3d12_device_create(&presenter->device, luid, why, why_size)) {
            presenter->share_state = D3D12_PRESENTER_SHARE_PENDING;
            presenter->why_not_shared = NULL;
        } else {
            presenter->why_not_shared = "the frontend's adapter gives no device for this renderer";
        }
    }
    if (!presenter->device.device &&
        !d3d12_device_create(&presenter->device, NULL, why, why_size)) {
        free(presenter);
        return NULL;
    }
    if (!d3d12_commands_create(&presenter->commands, &presenter->device) ||
        !d3d12_output_images_init(&presenter->images, &presenter->device)) {
        static const char reason[] = "the Direct3D 12 device gives no command lists or heaps";
        if (why && why_size != 0) {
            const size_t length =
                sizeof(reason) - 1 < why_size - 1 ? sizeof(reason) - 1 : why_size - 1;
            memcpy(why, reason, length);
            why[length] = 0;
        }
        gpu_d3d12_presenter_destroy(&presenter->gpu);
        return NULL;
    }
    d3d12_presenter_start_draws(presenter);
    if (presenter->draws && presenter->share_state == D3D12_PRESENTER_SHARE_PENDING &&
        host->upscaler_ready) {
        host->upscaler_ready(1);
    }
    return &presenter->gpu;
}

int gpu_d3d12_presenter_draws(gpu_presenter_t* p) {
    return d3d12_presenter_of(p)->draws != NULL;
}

void gpu_d3d12_presenter_stop_queries(gpu_presenter_t* p) {
    d3d12_presenter_t* const presenter = d3d12_presenter_of(p);
    if (presenter->draws) {
        d3d12_counting_stop(&presenter->draws->counting);
    }
}

void gpu_d3d12_presenter_adapter(gpu_presenter_t* p, uint8_t* adapter_luid) {
    memcpy(adapter_luid, d3d12_presenter_of(p)->device.adapter_luid, 8);
}

gpu_rasterizer_t* gpu_d3d12_presenter_rasterizer(gpu_presenter_t* p) {
    return &d3d12_presenter_of(p)->rasterizer;
}
