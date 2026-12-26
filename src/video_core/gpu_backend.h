/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The seam between the emulated GPU and the renderer that draws for it. Everything outside a
 * renderer's own folder (the command processor, the memory manager, the page tracker) reaches
 * the rasterizer through this and through nothing else, so that a second renderer can stand
 * where the Vulkan one does. See docs/d3d12_renderer.md.
 *
 * A rasterizer is a gpu_rasterizer_t that the renderer keeps inside its own object: its entry
 * points, and the few words of state that callers read on their own without a call. On a
 * platform with one renderer the entry points are called by name, directly, as before the
 * seam; where there are two (Windows), through the rasterizer's table.
 *
 * The presenter, which shows the game's frames and owns the rasterizer, is a gpu_presenter_t
 * in the same way. Making one makes the whole renderer.
 *
 * Plain C89, usable from C and C++. */

#ifndef SHADPS4_VIDEO_CORE_GPU_BACKEND_H
#define SHADPS4_VIDEO_CORE_GPU_BACKEND_H

#include <stddef.h>
#include <stdint.h>

#include <retro_atomic.h>
#include <retro_common_api.h>
#include <retro_inline.h>

RETRO_BEGIN_DECLS

typedef struct gpu_rasterizer gpu_rasterizer_t;

/* What gpu_rasterizer_in_order runs, in order with the draws: *@data the @words words that
 * were given, kept for it */
typedef void (*gpu_in_order_fn)(void* ctx, const uint32_t* data, uint32_t words);

/* The entry points, each once: X(result, name, parameters, arguments). The ones that return
 * nothing are listed apart, C having no way to return the result of one. Addresses are the
 * game's. A flag is an int, 0 or 1. */
#define GPU_RASTERIZER_VOID_ENTRIES(X)                                                         \
    /* What it is doing, for the log when the GPU seems stuck */                              \
    X(describe_progress, (const gpu_rasterizer_t* r, char* text, size_t size),                \
      (r, text, size))                                                                         \
    /* The draws and dispatches of the registers as they stand */                             \
    X(draw, (gpu_rasterizer_t* r, int is_indexed, uint32_t index_offset),                     \
      (r, is_indexed, index_offset))                                                           \
    X(draw_indirect,                                                                           \
      (gpu_rasterizer_t* r, int is_indexed, uint64_t arg_address, uint32_t offset,            \
       uint32_t size, uint32_t max_count, uint64_t count_address,                             \
       uint16_t vertex_sgpr_offset, uint16_t instance_sgpr_offset),                           \
      (r, is_indexed, arg_address, offset, size, max_count, count_address,                    \
       vertex_sgpr_offset, instance_sgpr_offset))                                              \
    X(dispatch_direct, (gpu_rasterizer_t* r), (r))                                            \
    X(dispatch_indirect,                                                                       \
      (gpu_rasterizer_t* r, uint64_t address, uint32_t offset, uint32_t size),                \
      (r, address, offset, size))                                                              \
    /* Markers for a graphics debugger: only when r->host_markers */                          \
    X(marker_begin, (gpu_rasterizer_t* r, const char* text, int from_guest),                  \
      (r, text, from_guest))                                                                   \
    X(marker_end, (gpu_rasterizer_t* r, int from_guest), (r, from_guest))                     \
    X(marker_insert_color,                                                                     \
      (gpu_rasterizer_t* r, const char* text, uint32_t color, int from_guest),                \
      (r, text, color, from_guest))                                                            \
    /* The GPU's own writes to memory */                                                      \
    X(fill_buffer,                                                                             \
      (gpu_rasterizer_t* r, uint64_t address, uint32_t num_bytes, uint32_t value,             \
       int is_gds),                                                                            \
      (r, address, num_bytes, value, is_gds))                                                  \
    X(copy_buffer,                                                                             \
      (gpu_rasterizer_t* r, uint64_t dst, uint64_t src, uint32_t num_bytes, int dst_gds,      \
       int src_gds),                                                                           \
      (r, dst, src, num_bytes, dst_gds, src_gds))                                              \
    /* The game's memory as it comes, is given to the GPU, and goes */                        \
    X(map_memory, (gpu_rasterizer_t* r, uint64_t address, uint64_t size), (r, address, size)) \
    X(register_memory, (gpu_rasterizer_t* r, uint64_t address, uint64_t size),                \
      (r, address, size))                                                                      \
    X(unmap_memory, (gpu_rasterizer_t* r, uint64_t address, uint64_t size),                   \
      (r, address, size))                                                                      \
    /* The command processor's steps */                                                       \
    X(finish, (gpu_rasterizer_t* r), (r))                                                     \
    X(on_submit, (gpu_rasterizer_t* r), (r))                                                  \
    X(on_fence, (gpu_rasterizer_t* r), (r))                                                   \
    X(before_memory_read, (gpu_rasterizer_t* r), (r))                                         \
    /* The draw pipe: a label written in order, and work done in order with the draws */      \
    X(pipe_note_label,                                                                         \
      (gpu_rasterizer_t* r, uint64_t address, uint64_t value, uint32_t bytes),                \
      (r, address, value, bytes))                                                              \
    X(in_order,                                                                                \
      (gpu_rasterizer_t* r, gpu_in_order_fn fn, void* ctx, const void* data, uint32_t words,  \
       uint64_t write_address, uint64_t write_size),                                           \
      (r, fn, ctx, data, words, write_address, write_size))

#define GPU_RASTERIZER_VALUE_ENTRIES(X)                                                        \
    X(uint32_t, read_data_from_gds, (gpu_rasterizer_t* r, uint32_t gds_offset),               \
      (r, gds_offset))                                                                         \
    /* Memory the CPU wrote, a write fault, a read fault: whether it was the GPU's */         \
    X(int, invalidate_memory,                                                                  \
      (gpu_rasterizer_t* r, uint64_t address, uint64_t size, int assume_locks),               \
      (r, address, size, assume_locks))                                                        \
    X(int, on_write_fault,                                                                     \
      (gpu_rasterizer_t* r, uint64_t address, uint64_t size, int assume_locks),               \
      (r, address, size, assume_locks))                                                        \
    X(int, read_memory,                                                                        \
      (gpu_rasterizer_t* r, uint64_t address, uint64_t size, int assume_locks),               \
      (r, address, size, assume_locks))                                                        \
    X(int, is_mapped, (gpu_rasterizer_t* r, uint64_t address, uint64_t size),                 \
      (r, address, size))                                                                      \
    X(int, touches_mapped, (gpu_rasterizer_t* r, uint64_t address, uint64_t size),            \
      (r, address, size))                                                                      \
    X(uint64_t, flush, (gpu_rasterizer_t* r), (r))                                            \
    X(int, pipe_label, (const gpu_rasterizer_t* r, uint64_t address, uint32_t* value),        \
      (r, address, value))                                                                     \
    X(int, pipe_on_stage_a, (const gpu_rasterizer_t* r), (r))                                 \
    X(int, occlusion_dump, (gpu_rasterizer_t* r, uint64_t address, uint32_t pairs),           \
      (r, address, pairs))                                                                     \
    /* The thread that processes the GPU's commands, and on Linux its id (0 elsewhere) */     \
    X(uintptr_t, gpu_thread, (gpu_rasterizer_t* r), (r))                                      \
    X(uint32_t, gpu_thread_id, (gpu_rasterizer_t* r), (r))

typedef struct gpu_rasterizer_ops {
#define GPU_RASTERIZER_MEMBER_VOID(name, parameters, arguments) void(*name) parameters;
#define GPU_RASTERIZER_MEMBER(result, name, parameters, arguments) result(*name) parameters;
    GPU_RASTERIZER_VOID_ENTRIES(GPU_RASTERIZER_MEMBER_VOID)
    GPU_RASTERIZER_VALUE_ENTRIES(GPU_RASTERIZER_MEMBER)
#undef GPU_RASTERIZER_MEMBER_VOID
#undef GPU_RASTERIZER_MEMBER
} gpu_rasterizer_ops_t;

struct gpu_rasterizer {
    const gpu_rasterizer_ops_t* ops;
    /* Occlusion results the game waits on that are not written yet, and how many have been:
     * read by any thread */
    retro_atomic_int_t occlusion_pending;
    retro_atomic_int_t occlusion_done;
    uint32_t pipe_on;      /* the draw pipe runs: draws are recorded on a second thread */
    uint32_t pipe_frame;   /* the frame being decoded, counted from 1: the GPU thread's */
    uint32_t host_markers; /* markers are wanted */
};

/* The Vulkan renderer's entry points, by name */
#define GPU_RASTERIZER_DECLARE_VOID(name, parameters, arguments)                              \
    void gpu_vk_rasterizer_##name parameters;
#define GPU_RASTERIZER_DECLARE(result, name, parameters, arguments)                           \
    result gpu_vk_rasterizer_##name parameters;
GPU_RASTERIZER_VOID_ENTRIES(GPU_RASTERIZER_DECLARE_VOID)
GPU_RASTERIZER_VALUE_ENTRIES(GPU_RASTERIZER_DECLARE)
#undef GPU_RASTERIZER_DECLARE_VOID
#undef GPU_RASTERIZER_DECLARE
/* And as a table, which the Vulkan rasterizer's ops points at */
extern const gpu_rasterizer_ops_t gpu_vk_rasterizer_ops;

/* gpu_rasterizer_<name>(r, ...): what callers use. Windows is where a second renderer can be
 * chosen, so there the call goes through the rasterizer's table; elsewhere it is the Vulkan
 * renderer's function itself. (GPU_BACKEND_DISPATCH asks for the table anywhere: the test of
 * this header does.) */
#if defined(_WIN32) || defined(GPU_BACKEND_DISPATCH)
#define GPU_RASTERIZER_TARGET(name) r->ops->name
#else
#define GPU_RASTERIZER_TARGET(name) gpu_vk_rasterizer_##name
#endif
#define GPU_RASTERIZER_CALL_VOID(name, parameters, arguments)                                 \
    static INLINE void gpu_rasterizer_##name parameters {                                     \
        GPU_RASTERIZER_TARGET(name) arguments;                                                \
    }
#define GPU_RASTERIZER_CALL(result, name, parameters, arguments)                              \
    static INLINE result gpu_rasterizer_##name parameters {                                   \
        return GPU_RASTERIZER_TARGET(name) arguments;                                         \
    }
GPU_RASTERIZER_VOID_ENTRIES(GPU_RASTERIZER_CALL_VOID)
GPU_RASTERIZER_VALUE_ENTRIES(GPU_RASTERIZER_CALL)
#undef GPU_RASTERIZER_CALL_VOID
#undef GPU_RASTERIZER_CALL

/* What needs no call */
static INLINE int gpu_rasterizer_pipe_on(const gpu_rasterizer_t* r) {
    return r->pipe_on != 0;
}

static INLINE int gpu_rasterizer_occlusion_pending(const gpu_rasterizer_t* r) {
    return retro_atomic_load_acquire_int(&r->occlusion_pending);
}

static INLINE uint32_t gpu_rasterizer_occlusion_done(const gpu_rasterizer_t* r) {
    return (uint32_t)retro_atomic_load_acquire_int(&r->occlusion_done);
}

/* A flip has been sent: the next frame's commands follow */
static INLINE void gpu_rasterizer_on_flip_sent(gpu_rasterizer_t* r) {
    ++r->pipe_frame;
}

/* The presenter */

typedef struct gpu_presenter gpu_presenter_t;
struct BufferAttributeGroup; /* core/libraries/videoout/buffer.h */
struct videoout_frame;       /* a frame of the renderer's, to its users a handle */

#define GPU_PRESENTER_VOID_ENTRIES(X)                                                          \
    /* The renderer and everything it holds, gone */                                           \
    X(destroy, (gpu_presenter_t* p), (p))                                                      \
    /* A buffer the game registered to show its frames from */                                 \
    X(register_surface,                                                                        \
      (gpu_presenter_t* p, const struct BufferAttributeGroup* group, uint64_t address),       \
      (p, group, address))                                                                     \
    X(present,                                                                                 \
      (gpu_presenter_t* p, struct videoout_frame* frame, int is_reusing_frame,                \
       int is_game_frame),                                                                     \
      (p, frame, is_reusing_frame, is_game_frame))                                             \
    X(set_gamma, (gpu_presenter_t* p, float gamma), (p, gamma))

#define GPU_PRESENTER_VALUE_ENTRIES(X)                                                         \
    /* The frame to show: of the game's buffer, a blank one, the last one again (NULL: none) */\
    X(struct videoout_frame*, prepare_frame,                                                   \
      (gpu_presenter_t* p, const struct BufferAttributeGroup* group, uint64_t address,        \
       int game_hdr),                                                                          \
      (p, group, address, game_hdr))                                                           \
    X(struct videoout_frame*, prepare_blank_frame, (gpu_presenter_t* p, int present_thread),   \
      (p, present_thread))                                                                     \
    X(struct videoout_frame*, prepare_last_frame, (gpu_presenter_t* p), (p))                   \
    X(int, is_hdr_supported, (const gpu_presenter_t* p), (p))

typedef struct gpu_presenter_ops {
#define GPU_PRESENTER_MEMBER_VOID(name, parameters, arguments) void(*name) parameters;
#define GPU_PRESENTER_MEMBER(result, name, parameters, arguments) result(*name) parameters;
    GPU_PRESENTER_VOID_ENTRIES(GPU_PRESENTER_MEMBER_VOID)
    GPU_PRESENTER_VALUE_ENTRIES(GPU_PRESENTER_MEMBER)
#undef GPU_PRESENTER_MEMBER_VOID
#undef GPU_PRESENTER_MEMBER
} gpu_presenter_ops_t;

struct gpu_presenter {
    const gpu_presenter_ops_t* ops;
};

/* The Vulkan renderer's, by name and as a table */
#define GPU_PRESENTER_DECLARE_VOID(name, parameters, arguments)                               \
    void gpu_vk_presenter_##name parameters;
#define GPU_PRESENTER_DECLARE(result, name, parameters, arguments)                            \
    result gpu_vk_presenter_##name parameters;
GPU_PRESENTER_VOID_ENTRIES(GPU_PRESENTER_DECLARE_VOID)
GPU_PRESENTER_VALUE_ENTRIES(GPU_PRESENTER_DECLARE)
#undef GPU_PRESENTER_DECLARE_VOID
#undef GPU_PRESENTER_DECLARE
extern const gpu_presenter_ops_t gpu_vk_presenter_ops;

/* The Vulkan renderer made for the emulated GPU @liverpool (an AmdGpu::Liverpool): its
 * presenter, which makes the rasterizer and binds it to the GPU and to the memory manager.
 * Until gpu_presenter_destroy. */
gpu_presenter_t* gpu_vk_presenter_create(void* liverpool);

/* The Direct3D 12 renderer (video_core/renderer_d3d12, Windows): what it needs of the rest
 * of the core, given to it as functions so that its C names nothing of the core's C++. Any
 * may be called from the thread that presents. */
struct d3d12_device; /* video_core/renderer_d3d12/d3d12_device.h */
struct d3d12_draw;   /* video_core/renderer_d3d12/d3d12_draws.h */
struct d3d12_dispatch;
struct d3d12_textures_host; /* video_core/renderer_d3d12/d3d12_textures.h */

/* What becomes of a stretch of the game's memory (gpu_d3d12_host_t's memory_changes) */
#define GPU_D3D12_MEMORY_REGISTERED 0 /* it is mapped: its pages can be watched */
#define GPU_D3D12_MEMORY_MAPPED 1     /* and the GPU can read it */
#define GPU_D3D12_MEMORY_UNMAPPED 2   /* it is about to go */

/* What a frame handed over brings beside its picture, for the frontend's temporal upscaler
 * (Libretro::FrameInputs) */
typedef struct gpu_d3d12_frame_inputs {
    uint32_t written; /* bit 0: anything; 1: its motion is not known; 2: its depth is 1 near by */
    float motion_scale_x;
    float motion_scale_y;
} gpu_d3d12_frame_inputs_t;

typedef struct gpu_d3d12_host {
    /* The size the game said its picture is, once after it said so (0: nothing new), and
     * the size to show at until it does */
    int (*take_game_size)(uint32_t* width, uint32_t* height);
    void (*default_size)(uint32_t* width, uint32_t* height);
    /* A buffer the game registered to show frames from is this big */
    void (*set_game_size)(uint32_t width, uint32_t height);
    /* A place in the memory shared with the frontend to put a finished frame's pixels
     * (4 bytes each: B, G, R, X; rows top to bottom with nothing between them), NULL when
     * none is free; then the frame is there, or the place is not wanted after all */
    uint8_t* (*acquire_frame_slot)(uint32_t* slot);
    void (*publish_frame_slot)(uint32_t slot, uint32_t width, uint32_t height);
    void (*release_frame_slot)(uint32_t slot);
    /* A finished frame that had no such place, copied from @pixels */
    void (*push_frame)(const void* pixels, uint32_t width, uint32_t height);
    /* The frontend asked for the picture on the GPU and this renderer cannot give it so:
     * said once, with why. Frames then go through the shared memory. */
    void (*frames_not_shared)(const char* why);
    /* Frames handed over on the GPU. frames_wanted: the frontend gave the core a Direct3D
     * 12 device and wants its frames in it. frontend_adapter: the adapter that device is on
     * (8 bytes), waited for a little while the core learns it; 0 when it is not known.
     * game_size_pending: the images wait for the game's size. share_images: a handle to
     * each image, for the core to open in the frontend's device; 0 when they could not be
     * sent. With a @depth_format and a @motion_format (0: none) there are as many depth images
     * and then images of motion vectors after them. frames_shared: they were, and neither side has
     * found since that it cannot be done. acquire_image, push_image: the image the frontend is not
     * drawing from, and the frame finished in it (the GPU's work done). */
    int (*frames_wanted)(void);
    int (*frontend_adapter)(uint8_t* luid);
    int (*game_size_pending)(void);
    uint32_t (*frame_images)(void);
    int (*share_images)(const uint64_t* handles, uint32_t count, uint32_t width, uint32_t height,
                        uint32_t format, uint32_t depth_format, uint32_t motion_format,
                        const uint8_t* adapter_luid);
    int (*frames_shared)(void);
    uint32_t (*acquire_image)(int* generation);
    void (*push_image)(uint32_t image, int generation, uint32_t width, uint32_t height,
                       const gpu_d3d12_frame_inputs_t* inputs);
    /* The game's draws. All NULL: none are made. draws_start: there is a device to make them
     * on, before the first; 0 when they cannot be described. draws_stop: none is made any
     * more and no shader handed over is in use. The rest are called on the thread that
     * processes the GPU's commands. */
    int (*draws_start)(const struct d3d12_device* device);
    void (*draws_stop)(void);
    /* The draw of the registers as they stand, into @draw (all nought): D3D12_DRAWN, or why
     * it cannot be made (a D3D12_DRAW_*). What it points at stays until the next. */
    int (*describe_draw)(struct d3d12_draw* draw, int is_indexed, uint32_t index_offset,
                         int is_indirect, uint16_t vertex_sgpr_offset,
                         uint16_t instance_sgpr_offset);
    /* The dispatch of the registers, the same, into @dispatch */
    int (*describe_dispatch)(struct d3d12_dispatch* dispatch);
    /* The addresses of the buffers the dispatch of the registers writes, up to @room, when it
     * does no more than fill them and reads none @is_meta(@ctx) knows; else none */
    uint32_t (*describe_fill)(uint64_t* addresses, uint32_t room,
                              int (*is_meta)(void* ctx, uint64_t address), void* ctx);
    /* @size bytes of the game's memory from @address; what is not there as nought */
    void (*read_memory)(void* to, uint64_t address, uint64_t size);
    /* Whether a draw waits for what it needs compiled, instead of being left out */
    int (*waits_for_shaders)(void);
    /* How textures are read from the game's memory; NULL: none are */
    const struct d3d12_textures_host* textures;
    /* The game's memory as it comes and goes, from the threads that do that; and whether all
     * of a stretch of it is the GPU's, or any, from any thread, one that has just written to
     * it and faulted among them */
    void (*memory_changes)(gpu_rasterizer_t* r, uint64_t address, uint64_t size, int what);
    int (*memory_is_mapped)(uint64_t address, uint64_t size);
    int (*memory_touches_mapped)(uint64_t address, uint64_t size);
    /* How what the GPU writes is brought back to the game's memory; NULL: it is not */
    const struct d3d12_landing_host* (*readbacks)(void);
    /* Runs @fn(@ctx) on the thread that processes the GPU's commands, between two of them, and
     * returns once it has; from that thread itself, at once */
    void (*run_with_draws)(void (*fn)(void* ctx), void* ctx);
    /* Where pipelines are kept between runs, once draws_start has been called; NULL, or
     * giving NULL: nowhere. And how many of those kept were made: all there were, those that
     * could be, and those the driver compiled nothing for. */
    const struct d3d12_kept_host* (*keeps_pipelines)(void);
    void (*pipelines_ready)(uint32_t records, uint32_t made, uint32_t from_driver);
    /* Something is wrong on the device, said a few times at most: what, and with which draw.
     * Either thread. NULL: nobody is told. */
    void (*trouble)(const char* text);
    /* How wide the game's next frame is to be drawn, which is @frame_width wide to it, once for
     * each it has finished; 0: as wide as it is. The shaders described from then on are ones
     * that know. NULL: always as wide. */
    uint32_t (*render_width)(uint32_t frame_width);
    /* The frontend's temporal upscaler (docs/temporal_upscaler.md); all NULL: none is fed.
     * upscaler_picture: whether frames are being made for it, from any thread. upscaler_ready:
     * the renderer can hand over what it needs, or finds that it cannot. frames_restart: the
     * images are shared and are to be made again: 1 when they may be now, 0 when not, -1 when
     * the core has yet to take the last, for which retry_game_size has the size taken once
     * more. positions_for: the depth target whose draws are to store their positions, 0 for
     * none (d3d12_draw_t's stores_positions). */
    int (*upscaler_picture)(void);
    void (*upscaler_ready)(int is_ready);
    int (*frames_restart)(void);
    void (*retry_game_size)(void);
    void (*positions_for)(uint64_t depth_address);
    /* The result of an occlusion query was written into the game's memory: a thread of the
     * game's may wait for that. From a thread of the renderer's own. NULL: nobody is told. */
    void (*query_answered)(void);
    /* Writes what the GPU drew into the game's memory, for the game to read with the CPU, whatever
     * watches the pages (d3d12_results.h); and whether all that is in rows there, or no wider
     * than a tile, is to be there each time (Readback Linear Images). NULL: none is. */
    void (*write_result)(uint64_t address, const void* from, uint64_t size);
    int (*results_are_all)(void);
} gpu_d3d12_host_t;

/* The Direct3D 12 renderer made: its presenter, and with it the device. @host is kept. NULL,
 * with the reason in @why (may be NULL), when there is no device to make it on.
 * Until gpu_presenter_destroy. Its rasterizer is for the caller to bind to the emulated GPU
 * and the memory manager, which this C does not name. */
gpu_presenter_t* gpu_d3d12_presenter_create(const gpu_d3d12_host_t* host, char* why,
                                            size_t why_size);
gpu_rasterizer_t* gpu_d3d12_presenter_rasterizer(gpu_presenter_t* p);
/* Whether the game's draws are made; without what they need the picture is black */
int gpu_d3d12_presenter_draws(gpu_presenter_t* p);
/* No draw comes after: occlusion queries are answered no more, and query_answered is not called
 * again once this returns */
void gpu_d3d12_presenter_stop_queries(gpu_presenter_t* p);
/* The adapter its device is on, 8 bytes (a LUID; zeros where there is no telling) */
void gpu_d3d12_presenter_adapter(gpu_presenter_t* p, uint8_t* adapter_luid);

/* gpu_presenter_<name>(p, ...) */
#if defined(_WIN32) || defined(GPU_BACKEND_DISPATCH)
#define GPU_PRESENTER_TARGET(name) p->ops->name
#else
#define GPU_PRESENTER_TARGET(name) gpu_vk_presenter_##name
#endif
#define GPU_PRESENTER_CALL_VOID(name, parameters, arguments)                                  \
    static INLINE void gpu_presenter_##name parameters {                                      \
        GPU_PRESENTER_TARGET(name) arguments;                                                 \
    }
#define GPU_PRESENTER_CALL(result, name, parameters, arguments)                               \
    static INLINE result gpu_presenter_##name parameters {                                    \
        return GPU_PRESENTER_TARGET(name) arguments;                                          \
    }
GPU_PRESENTER_VOID_ENTRIES(GPU_PRESENTER_CALL_VOID)
GPU_PRESENTER_VALUE_ENTRIES(GPU_PRESENTER_CALL)
#undef GPU_PRESENTER_CALL_VOID
#undef GPU_PRESENTER_CALL

RETRO_END_DECLS

#endif
