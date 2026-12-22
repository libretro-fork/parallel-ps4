/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The Direct3D 12 renderer behind the seam (video_core/gpu_backend.h): its presenter, which
 * owns the device, and its rasterizer.
 *
 * So far it draws nothing. The rasterizer takes every draw and dispatch and does none of
 * them; what the emulated GPU does to the game's memory by itself (fills, copies, work kept
 * in order with the draws, occlusion counters) it still does, on the CPU, so that a game
 * runs. The presenter shows a black frame for each frame the game shows, read back into the
 * memory shared with the frontend. Guest draws, the overlays and frames handed over on the
 * GPU come with the next steps (docs/d3d12_renderer.md).
 *
 * The device is used by the thread that presents, and by no other. */

#include <stdlib.h>
#include <string.h>

#include "core/libraries/videoout/buffer.h"
#include "video_core/gpu_backend.h"
#include "video_core/renderer_d3d12/d3d12_commands.h"
#include "video_core/renderer_d3d12/d3d12_device.h"
#include "video_core/renderer_d3d12/d3d12_output_images.h"

/* The memory the emulated GPU keeps small results in (its global data store) */
#define D3D12_PRESENTER_GDS_BYTES 0x10000u
/* An occlusion counter that holds a result: the top bit, as the game's library reads it */
#define D3D12_PRESENTER_OCCLUSION_VALID ((uint64_t)1 << 63)

/* A frame as libSceVideoOut holds one between preparing and presenting it: to it a handle */
struct videoout_frame {
    uint32_t presenter_frame_id;
};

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
    uint8_t gds[D3D12_PRESENTER_GDS_BYTES];
} d3d12_presenter_t;

static d3d12_presenter_t* d3d12_presenter_of(gpu_presenter_t* p) {
    return (d3d12_presenter_t*)(void*)((char*)p - offsetof(d3d12_presenter_t, gpu));
}

static d3d12_presenter_t* d3d12_presenter_of_rasterizer(gpu_rasterizer_t* r) {
    return (d3d12_presenter_t*)(void*)((char*)r - offsetof(d3d12_presenter_t, rasterizer));
}

/* The rasterizer: nothing drawn */

static void gpu_d3d12_rasterizer_describe_progress(const gpu_rasterizer_t* r, char* text,
                                                   size_t size) {
    static const char progress[] = "Direct3D 12: draws nothing yet";
    (void)r;
    if (size != 0) {
        const size_t length = sizeof(progress) - 1 < size - 1 ? sizeof(progress) - 1 : size - 1;
        memcpy(text, progress, length);
        text[length] = 0;
    }
}

static void gpu_d3d12_rasterizer_draw(gpu_rasterizer_t* r, int is_indexed,
                                      uint32_t index_offset) {
    (void)r;
    (void)is_indexed;
    (void)index_offset;
}

static void gpu_d3d12_rasterizer_draw_indirect(gpu_rasterizer_t* r, int is_indexed,
                                               uint64_t arg_address, uint32_t offset,
                                               uint32_t size, uint32_t max_count,
                                               uint64_t count_address,
                                               uint16_t vertex_sgpr_offset,
                                               uint16_t instance_sgpr_offset) {
    (void)r;
    (void)is_indexed;
    (void)arg_address;
    (void)offset;
    (void)size;
    (void)max_count;
    (void)count_address;
    (void)vertex_sgpr_offset;
    (void)instance_sgpr_offset;
}

static void gpu_d3d12_rasterizer_dispatch_direct(gpu_rasterizer_t* r) {
    (void)r;
}

static void gpu_d3d12_rasterizer_dispatch_indirect(gpu_rasterizer_t* r, uint64_t address,
                                                   uint32_t offset, uint32_t size) {
    (void)r;
    (void)address;
    (void)offset;
    (void)size;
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
        for (i = 0; i + 4 <= num_bytes; i += 4) {
            memcpy(presenter->gds + address + i, &value, 4);
        }
        return;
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
    memmove(to, from, num_bytes);
}

static void gpu_d3d12_rasterizer_map_memory(gpu_rasterizer_t* r, uint64_t address,
                                            uint64_t size) {
    (void)r;
    (void)address;
    (void)size;
}

static void gpu_d3d12_rasterizer_register_memory(gpu_rasterizer_t* r, uint64_t address,
                                                 uint64_t size) {
    (void)r;
    (void)address;
    (void)size;
}

static void gpu_d3d12_rasterizer_unmap_memory(gpu_rasterizer_t* r, uint64_t address,
                                              uint64_t size) {
    (void)r;
    (void)address;
    (void)size;
}

static void gpu_d3d12_rasterizer_finish(gpu_rasterizer_t* r) {
    (void)r;
}

static void gpu_d3d12_rasterizer_on_submit(gpu_rasterizer_t* r) {
    (void)r;
}

static void gpu_d3d12_rasterizer_on_fence(gpu_rasterizer_t* r) {
    (void)r;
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
                                          const void* data, uint32_t words,
                                          uint64_t write_address, uint64_t write_size) {
    (void)r;
    (void)write_address;
    (void)write_size;
    fn(ctx, (const uint32_t*)data, words);
}

static uint32_t gpu_d3d12_rasterizer_read_data_from_gds(gpu_rasterizer_t* r,
                                                        uint32_t gds_offset) {
    d3d12_presenter_t* const presenter = d3d12_presenter_of_rasterizer(r);
    uint32_t value = 0;
    if (gds_offset <= D3D12_PRESENTER_GDS_BYTES - 4) {
        memcpy(&value, presenter->gds + gds_offset, 4);
    }
    return value;
}

/* None of the game's memory is the GPU's: no write to it is the renderer's to deal with */
static int gpu_d3d12_rasterizer_invalidate_memory(gpu_rasterizer_t* r, uint64_t address,
                                                  uint64_t size, int assume_locks) {
    (void)r;
    (void)address;
    (void)size;
    (void)assume_locks;
    return 0;
}

static int gpu_d3d12_rasterizer_on_write_fault(gpu_rasterizer_t* r, uint64_t address,
                                               uint64_t size, int assume_locks) {
    (void)r;
    (void)address;
    (void)size;
    (void)assume_locks;
    return 0;
}

static int gpu_d3d12_rasterizer_read_memory(gpu_rasterizer_t* r, uint64_t address,
                                            uint64_t size, int assume_locks) {
    (void)r;
    (void)address;
    (void)size;
    (void)assume_locks;
    return 0;
}

static int gpu_d3d12_rasterizer_is_mapped(gpu_rasterizer_t* r, uint64_t address,
                                          uint64_t size) {
    (void)r;
    (void)address;
    (void)size;
    return 0;
}

static int gpu_d3d12_rasterizer_touches_mapped(gpu_rasterizer_t* r, uint64_t address,
                                               uint64_t size) {
    (void)r;
    (void)address;
    (void)size;
    return 0;
}

static uint64_t gpu_d3d12_rasterizer_flush(gpu_rasterizer_t* r) {
    (void)r;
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

/* The counters of an occlusion query written out: nothing was drawn, so each holds a result
 * of no pixels, at once */
static int gpu_d3d12_rasterizer_occlusion_dump(gpu_rasterizer_t* r, uint64_t address,
                                               uint32_t pairs) {
    const uint64_t result = D3D12_PRESENTER_OCCLUSION_VALID;
    uint32_t i;
    (void)r;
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
#define GPU_D3D12_RASTERIZER_ENTRY(result, name, parameters, arguments)                       \
    gpu_d3d12_rasterizer_##name,
static const gpu_rasterizer_ops_t gpu_d3d12_rasterizer_ops = {
    GPU_RASTERIZER_VOID_ENTRIES(GPU_D3D12_RASTERIZER_ENTRY_VOID)
    GPU_RASTERIZER_VALUE_ENTRIES(GPU_D3D12_RASTERIZER_ENTRY)};
#undef GPU_D3D12_RASTERIZER_ENTRY_VOID
#undef GPU_D3D12_RASTERIZER_ENTRY

/* The presenter */

static void gpu_d3d12_presenter_destroy(gpu_presenter_t* p) {
    d3d12_presenter_t* const presenter = d3d12_presenter_of(p);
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
    return frame;
}

static struct videoout_frame* gpu_d3d12_presenter_prepare_frame(
    gpu_presenter_t* p, const struct BufferAttributeGroup* group, uint64_t address,
    int game_hdr) {
    (void)group;
    (void)address;
    (void)game_hdr;
    /* The game's buffer has nothing drawn into it by this renderer yet: black, as a blank */
    return d3d12_presenter_frame(d3d12_presenter_of(p));
}

static struct videoout_frame* gpu_d3d12_presenter_prepare_blank_frame(gpu_presenter_t* p,
                                                                      int present_thread) {
    (void)present_thread;
    return d3d12_presenter_frame(d3d12_presenter_of(p));
}

static struct videoout_frame* gpu_d3d12_presenter_prepare_last_frame(gpu_presenter_t* p) {
    return d3d12_presenter_of(p)->frame_last;
}

/* Makes the output images @width by @height if they are not that already. */
/* Makes the images as ones the frontend's device opens, and sends it their handles. Returns
 * 0 when that cannot be done: frames are read back from then on. */
static int d3d12_presenter_share(d3d12_presenter_t* presenter, uint32_t width,
                                 uint32_t height) {
    const gpu_d3d12_host_t* const host = presenter->host;
    uint64_t handles[D3D12_OUTPUT_IMAGES_MAX];
    uint32_t count = host->frame_images();
    uint32_t i;
    if (count > D3D12_OUTPUT_IMAGES_MAX) {
        count = D3D12_OUTPUT_IMAGES_MAX;
    }
    if (!d3d12_output_images_create(&presenter->images, &presenter->device, width, height,
                                    count, DXGI_FORMAT_B8G8R8A8_UNORM, 1)) {
        presenter->share_state = D3D12_PRESENTER_NOT_SHARED;
        presenter->why_not_shared = "the Direct3D 12 device makes no images to share";
        return 0;
    }
    for (i = 0; i < count; i++) {
        handles[i] = (uint64_t)(size_t)presenter->images.shared_handles[i];
    }
    if (!host->share_images(handles, count, width, height,
                            (uint32_t)DXGI_FORMAT_B8G8R8A8_UNORM,
                            presenter->device.adapter_luid)) {
        /* The images made are good for reading back from: no others are made */
        presenter->share_state = D3D12_PRESENTER_NOT_SHARED;
        presenter->why_not_shared = "the images could not be sent to the frontend";
        return 1;
    }
    presenter->share_state = D3D12_PRESENTER_SHARED;
    return 1;
}

static int d3d12_presenter_size(d3d12_presenter_t* presenter, uint32_t width, uint32_t height) {
    size_t bytes;
    if (width == 0) {
        width = 1;
    }
    if (height == 0) {
        height = 1;
    }
    /* The images the frontend has opened stay as they are, as the Vulkan renderer's do */
    if (presenter->share_state == D3D12_PRESENTER_SHARED) {
        return 1;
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
                                    D3D12_OUTPUT_IMAGES_OFFSCREEN, DXGI_FORMAT_B8G8R8A8_UNORM,
                                    0)) {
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
    d3d12_output_images_blank(&presenter->images, list, black);
    if (shared) {
        /* No copy and nothing read back: the frame is the frontend's where it was drawn.
         * It is the frontend's once the GPU has drawn it, which is waited for on the
         * fence's event; when frames are the game's the fence itself is handed over
         * (libretro_d3d12.h, version 2) and nothing waits. */
        mark = d3d12_commands_submit(&presenter->commands, &presenter->device);
        d3d12_device_wait(&presenter->device, mark);
        host->push_image(presenter->images.index, generation, width, height);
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
#define GPU_D3D12_PRESENTER_ENTRY(result, name, parameters, arguments)                        \
    gpu_d3d12_presenter_##name,
static const gpu_presenter_ops_t gpu_d3d12_presenter_ops = {
    GPU_PRESENTER_VOID_ENTRIES(GPU_D3D12_PRESENTER_ENTRY_VOID)
    GPU_PRESENTER_VALUE_ENTRIES(GPU_D3D12_PRESENTER_ENTRY)};
#undef GPU_D3D12_PRESENTER_ENTRY_VOID
#undef GPU_D3D12_PRESENTER_ENTRY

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
    return &presenter->gpu;
}

void gpu_d3d12_presenter_adapter(gpu_presenter_t* p, uint8_t* adapter_luid) {
    memcpy(adapter_luid, d3d12_presenter_of(p)->device.adapter_luid, 8);
}

gpu_rasterizer_t* gpu_d3d12_presenter_rasterizer(gpu_presenter_t* p) {
    return &d3d12_presenter_of(p)->rasterizer;
}
