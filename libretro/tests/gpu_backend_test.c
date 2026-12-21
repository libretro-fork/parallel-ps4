/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The seam between the emulated GPU and its renderer (video_core/gpu_backend.h): every entry
 * point called once through gpu_rasterizer_<name> has to reach that entry and no other, with
 * its arguments in the order given, and what it returns has to come back; the same for the
 * presenter's gpu_presenter_<name>. Built twice by
 * run.sh: as on a platform with one renderer, where the call is the Vulkan renderer's
 * function by name (stood in for here), and with GPU_BACKEND_DISPATCH, as on Windows, where
 * it goes through the rasterizer's table. The header is C89 and is compiled as that. */

#include <stdio.h>
#include <string.h>

#include "video_core/gpu_backend.h"

static int failures;

static void check(int ok, const char* what) {
    if (!ok) {
        printf("gpu_backend_test: %s\n", what);
        failures++;
    }
}

/* Each entry's number, in the list's order */
enum {
#define ENTRY_VOID(name, parameters, arguments) ENTRY_##name,
#define ENTRY(result, name, parameters, arguments) ENTRY_##name,
    GPU_RASTERIZER_VOID_ENTRIES(ENTRY_VOID) GPU_RASTERIZER_VALUE_ENTRIES(ENTRY)
#undef ENTRY_VOID
#undef ENTRY
    ENTRY_COUNT
};

static unsigned hits[ENTRY_COUNT];
static gpu_rasterizer_t rasterizer;
static const gpu_rasterizer_t* seen; /* the rasterizer the last entry was given */

/* What the entries with something to tell were given */
static uint64_t given[8];
static const void* given_pointer[3];

static void in_order(void* ctx, const uint32_t* data, uint32_t words) {
    (void)ctx;
    (void)data;
    (void)words;
}

/* The stand-ins. The ones whose arguments are checked are written out; the rest only count. */
#define STAND_IN(name) gpu_vk_rasterizer_##name

void STAND_IN(describe_progress)(const gpu_rasterizer_t* r, char* text, size_t size) {
    hits[ENTRY_describe_progress]++;
    seen = r;
    given_pointer[0] = text;
    given[0] = size;
}

void STAND_IN(draw)(gpu_rasterizer_t* r, int is_indexed, uint32_t index_offset) {
    hits[ENTRY_draw]++;
    seen = r;
    given[0] = (uint64_t)is_indexed;
    given[1] = index_offset;
}

void STAND_IN(draw_indirect)(gpu_rasterizer_t* r, int is_indexed, uint64_t arg_address,
                             uint32_t offset, uint32_t size, uint32_t max_count,
                             uint64_t count_address, uint16_t vertex_sgpr_offset,
                             uint16_t instance_sgpr_offset) {
    hits[ENTRY_draw_indirect]++;
    seen = r;
    given[0] = (uint64_t)is_indexed;
    given[1] = arg_address;
    given[2] = offset;
    given[3] = size;
    given[4] = max_count;
    given[5] = count_address;
    given[6] = vertex_sgpr_offset;
    given[7] = instance_sgpr_offset;
}

void STAND_IN(dispatch_direct)(gpu_rasterizer_t* r) {
    hits[ENTRY_dispatch_direct]++;
    seen = r;
}

void STAND_IN(dispatch_indirect)(gpu_rasterizer_t* r, uint64_t address, uint32_t offset,
                                 uint32_t size) {
    hits[ENTRY_dispatch_indirect]++;
    seen = r;
    given[0] = address;
    given[1] = offset;
    given[2] = size;
}

void STAND_IN(marker_begin)(gpu_rasterizer_t* r, const char* text, int from_guest) {
    hits[ENTRY_marker_begin]++;
    seen = r;
    given_pointer[0] = text;
    given[0] = (uint64_t)from_guest;
}

void STAND_IN(marker_end)(gpu_rasterizer_t* r, int from_guest) {
    hits[ENTRY_marker_end]++;
    seen = r;
    given[0] = (uint64_t)from_guest;
}

void STAND_IN(marker_insert_color)(gpu_rasterizer_t* r, const char* text, uint32_t color,
                                   int from_guest) {
    hits[ENTRY_marker_insert_color]++;
    seen = r;
    given_pointer[0] = text;
    given[0] = color;
    given[1] = (uint64_t)from_guest;
}

void STAND_IN(fill_buffer)(gpu_rasterizer_t* r, uint64_t address, uint32_t num_bytes,
                           uint32_t value, int is_gds) {
    hits[ENTRY_fill_buffer]++;
    seen = r;
    given[0] = address;
    given[1] = num_bytes;
    given[2] = value;
    given[3] = (uint64_t)is_gds;
}

void STAND_IN(copy_buffer)(gpu_rasterizer_t* r, uint64_t dst, uint64_t src, uint32_t num_bytes,
                           int dst_gds, int src_gds) {
    hits[ENTRY_copy_buffer]++;
    seen = r;
    given[0] = dst;
    given[1] = src;
    given[2] = num_bytes;
    given[3] = (uint64_t)dst_gds;
    given[4] = (uint64_t)src_gds;
}

#define STAND_IN_RANGE(name)                                                                   \
    void STAND_IN(name)(gpu_rasterizer_t* r, uint64_t address, uint64_t size) {                \
        hits[ENTRY_##name]++;                                                                  \
        seen = r;                                                                              \
        given[0] = address;                                                                    \
        given[1] = size;                                                                       \
    }
STAND_IN_RANGE(map_memory)
STAND_IN_RANGE(register_memory)
STAND_IN_RANGE(unmap_memory)

#define STAND_IN_PLAIN(name)                                                                   \
    void STAND_IN(name)(gpu_rasterizer_t* r) {                                                 \
        hits[ENTRY_##name]++;                                                                  \
        seen = r;                                                                              \
    }
STAND_IN_PLAIN(finish)
STAND_IN_PLAIN(on_submit)
STAND_IN_PLAIN(on_fence)
STAND_IN_PLAIN(before_memory_read)

void STAND_IN(pipe_note_label)(gpu_rasterizer_t* r, uint64_t address, uint64_t value,
                               uint32_t bytes) {
    hits[ENTRY_pipe_note_label]++;
    seen = r;
    given[0] = address;
    given[1] = value;
    given[2] = bytes;
}

void STAND_IN(in_order)(gpu_rasterizer_t* r, gpu_in_order_fn fn, void* ctx, const void* data,
                        uint32_t words, uint64_t write_address, uint64_t write_size) {
    hits[ENTRY_in_order]++;
    seen = r;
    given[0] = fn == in_order;
    given_pointer[0] = ctx;
    given_pointer[1] = data;
    given[1] = words;
    given[2] = write_address;
    given[3] = write_size;
}

uint32_t STAND_IN(read_data_from_gds)(gpu_rasterizer_t* r, uint32_t gds_offset) {
    hits[ENTRY_read_data_from_gds]++;
    seen = r;
    given[0] = gds_offset;
    return 0x12345678u;
}

#define STAND_IN_FAULT(name, result)                                                           \
    int STAND_IN(name)(gpu_rasterizer_t* r, uint64_t address, uint64_t size,                   \
                       int assume_locks) {                                                     \
        hits[ENTRY_##name]++;                                                                  \
        seen = r;                                                                              \
        given[0] = address;                                                                    \
        given[1] = size;                                                                       \
        given[2] = (uint64_t)assume_locks;                                                     \
        return result;                                                                         \
    }
STAND_IN_FAULT(invalidate_memory, 1)
STAND_IN_FAULT(on_write_fault, 0)
STAND_IN_FAULT(read_memory, 1)

#define STAND_IN_QUERY(name, result)                                                           \
    int STAND_IN(name)(gpu_rasterizer_t* r, uint64_t address, uint64_t size) {                 \
        hits[ENTRY_##name]++;                                                                  \
        seen = r;                                                                              \
        given[0] = address;                                                                    \
        given[1] = size;                                                                       \
        return result;                                                                         \
    }
STAND_IN_QUERY(is_mapped, 1)
STAND_IN_QUERY(touches_mapped, 0)

uint64_t STAND_IN(flush)(gpu_rasterizer_t* r) {
    hits[ENTRY_flush]++;
    seen = r;
    return ((uint64_t)0x89abcdefu << 32) | 0x01234567u;
}

int STAND_IN(pipe_label)(const gpu_rasterizer_t* r, uint64_t address, uint32_t* value) {
    hits[ENTRY_pipe_label]++;
    seen = r;
    given[0] = address;
    *value = 77;
    return 1;
}

int STAND_IN(pipe_on_stage_a)(const gpu_rasterizer_t* r) {
    hits[ENTRY_pipe_on_stage_a]++;
    seen = r;
    return 1;
}

int STAND_IN(occlusion_dump)(gpu_rasterizer_t* r, uint64_t address, uint32_t pairs) {
    hits[ENTRY_occlusion_dump]++;
    seen = r;
    given[0] = address;
    given[1] = pairs;
    return 1;
}

uintptr_t STAND_IN(gpu_thread)(gpu_rasterizer_t* r) {
    hits[ENTRY_gpu_thread]++;
    seen = r;
    return (uintptr_t)0x7001;
}

uint32_t STAND_IN(gpu_thread_id)(gpu_rasterizer_t* r) {
    hits[ENTRY_gpu_thread_id]++;
    seen = r;
    return 4242;
}

/* The presenter's stand-ins */
enum {
#define PRESENTER_VOID(name, parameters, arguments) PRESENTER_##name,
#define PRESENTER(result, name, parameters, arguments) PRESENTER_##name,
    GPU_PRESENTER_VOID_ENTRIES(PRESENTER_VOID) GPU_PRESENTER_VALUE_ENTRIES(PRESENTER)
#undef PRESENTER_VOID
#undef PRESENTER
    PRESENTER_COUNT
};

static unsigned presenter_hits[PRESENTER_COUNT];
static gpu_presenter_t presenter;
static const gpu_presenter_t* presenter_seen;
static float given_gamma;
/* Never looked into: only their addresses are passed along */
static const char group_bytes[4];
static char frame_bytes[4];
#define TEST_GROUP ((const struct BufferAttributeGroup*)(const void*)group_bytes)
#define TEST_FRAME ((struct videoout_frame*)(void*)frame_bytes)

void gpu_vk_presenter_destroy(gpu_presenter_t* p) {
    presenter_hits[PRESENTER_destroy]++;
    presenter_seen = p;
}

void gpu_vk_presenter_register_surface(gpu_presenter_t* p,
                                       const struct BufferAttributeGroup* group,
                                       uint64_t address) {
    presenter_hits[PRESENTER_register_surface]++;
    presenter_seen = p;
    given_pointer[0] = group;
    given[0] = address;
}

void gpu_vk_presenter_present(gpu_presenter_t* p, struct videoout_frame* frame,
                              int is_reusing_frame, int is_game_frame) {
    presenter_hits[PRESENTER_present]++;
    presenter_seen = p;
    given_pointer[0] = frame;
    given[0] = (uint64_t)is_reusing_frame;
    given[1] = (uint64_t)is_game_frame;
}

void gpu_vk_presenter_set_gamma(gpu_presenter_t* p, float gamma) {
    presenter_hits[PRESENTER_set_gamma]++;
    presenter_seen = p;
    given_gamma = gamma;
}

struct videoout_frame* gpu_vk_presenter_prepare_frame(gpu_presenter_t* p,
                                                      const struct BufferAttributeGroup* group,
                                                      uint64_t address, int game_hdr) {
    presenter_hits[PRESENTER_prepare_frame]++;
    presenter_seen = p;
    given_pointer[0] = group;
    given[0] = address;
    given[1] = (uint64_t)game_hdr;
    return TEST_FRAME;
}

struct videoout_frame* gpu_vk_presenter_prepare_blank_frame(gpu_presenter_t* p,
                                                            int present_thread) {
    presenter_hits[PRESENTER_prepare_blank_frame]++;
    presenter_seen = p;
    given[0] = (uint64_t)present_thread;
    return TEST_FRAME;
}

struct videoout_frame* gpu_vk_presenter_prepare_last_frame(gpu_presenter_t* p) {
    presenter_hits[PRESENTER_prepare_last_frame]++;
    presenter_seen = p;
    return NULL;
}

int gpu_vk_presenter_is_hdr_supported(const gpu_presenter_t* p) {
    presenter_hits[PRESENTER_is_hdr_supported]++;
    presenter_seen = p;
    return 1;
}

static const gpu_presenter_ops_t presenter_ops = {
#define OPS_VOID(name, parameters, arguments) gpu_vk_presenter_##name,
#define OPS(result, name, parameters, arguments) gpu_vk_presenter_##name,
    GPU_PRESENTER_VOID_ENTRIES(OPS_VOID) GPU_PRESENTER_VALUE_ENTRIES(OPS)
#undef OPS_VOID
#undef OPS
};

static void presenter_reached(unsigned entry, const char* what) {
    unsigned i;
    int ok = presenter_seen == &presenter;
    for (i = 0; i < PRESENTER_COUNT; i++) {
        if (presenter_hits[i] != (i == entry ? 1u : 0u)) {
            ok = 0;
        }
    }
    check(ok, what);
    memset(presenter_hits, 0, sizeof(presenter_hits));
    presenter_seen = NULL;
}

/* The table of them, as a renderer gives it */
static const gpu_rasterizer_ops_t ops = {
#define OPS_VOID(name, parameters, arguments) gpu_vk_rasterizer_##name,
#define OPS(result, name, parameters, arguments) gpu_vk_rasterizer_##name,
    GPU_RASTERIZER_VOID_ENTRIES(OPS_VOID) GPU_RASTERIZER_VALUE_ENTRIES(OPS)
#undef OPS_VOID
#undef OPS
};

/* The call just made reached entry @entry alone, with this rasterizer */
static void reached(unsigned entry, const char* what) {
    unsigned i;
    int ok = seen == &rasterizer;
    for (i = 0; i < ENTRY_COUNT; i++) {
        if (hits[i] != (i == entry ? 1u : 0u)) {
            ok = 0;
        }
    }
    check(ok, what);
    memset(hits, 0, sizeof(hits));
    seen = NULL;
}

int main(void) {
    static const uint64_t high = (uint64_t)0x12345678u << 32;
    char text[8];
    uint32_t value = 0;
    uint32_t words[2];

    memset(&rasterizer, 0, sizeof(rasterizer));
    rasterizer.ops = &ops;

    gpu_rasterizer_describe_progress(&rasterizer, text, sizeof(text));
    reached(ENTRY_describe_progress, "describe_progress");
    check(given_pointer[0] == text && given[0] == sizeof(text), "describe_progress: arguments");

    gpu_rasterizer_draw(&rasterizer, 1, 0x1234);
    reached(ENTRY_draw, "draw");
    check(given[0] == 1 && given[1] == 0x1234, "draw: arguments");

    gpu_rasterizer_draw_indirect(&rasterizer, 1, high | 2, 3, 4, 5, high | 6, 7, 8);
    reached(ENTRY_draw_indirect, "draw_indirect");
    check(given[0] == 1 && given[1] == (high | 2) && given[2] == 3 && given[3] == 4 &&
              given[4] == 5 && given[5] == (high | 6) && given[6] == 7 && given[7] == 8,
          "draw_indirect: arguments");

    gpu_rasterizer_dispatch_direct(&rasterizer);
    reached(ENTRY_dispatch_direct, "dispatch_direct");

    gpu_rasterizer_dispatch_indirect(&rasterizer, high | 9, 10, 11);
    reached(ENTRY_dispatch_indirect, "dispatch_indirect");
    check(given[0] == (high | 9) && given[1] == 10 && given[2] == 11,
          "dispatch_indirect: arguments");

    gpu_rasterizer_marker_begin(&rasterizer, text, 1);
    reached(ENTRY_marker_begin, "marker_begin");
    check(given_pointer[0] == text && given[0] == 1, "marker_begin: arguments");

    gpu_rasterizer_marker_end(&rasterizer, 1);
    reached(ENTRY_marker_end, "marker_end");
    check(given[0] == 1, "marker_end: arguments");

    gpu_rasterizer_marker_insert_color(&rasterizer, text, 0xff00ff00u, 0);
    reached(ENTRY_marker_insert_color, "marker_insert_color");
    check(given_pointer[0] == text && given[0] == 0xff00ff00u && given[1] == 0,
          "marker_insert_color: arguments");

    gpu_rasterizer_fill_buffer(&rasterizer, high | 12, 13, 14, 1);
    reached(ENTRY_fill_buffer, "fill_buffer");
    check(given[0] == (high | 12) && given[1] == 13 && given[2] == 14 && given[3] == 1,
          "fill_buffer: arguments");

    gpu_rasterizer_copy_buffer(&rasterizer, high | 15, high | 16, 17, 0, 1);
    reached(ENTRY_copy_buffer, "copy_buffer");
    check(given[0] == (high | 15) && given[1] == (high | 16) && given[2] == 17 &&
              given[3] == 0 && given[4] == 1,
          "copy_buffer: arguments");

    gpu_rasterizer_map_memory(&rasterizer, high | 18, high | 19);
    reached(ENTRY_map_memory, "map_memory");
    check(given[0] == (high | 18) && given[1] == (high | 19), "map_memory: arguments");
    gpu_rasterizer_register_memory(&rasterizer, high | 20, high | 21);
    reached(ENTRY_register_memory, "register_memory");
    check(given[0] == (high | 20) && given[1] == (high | 21), "register_memory: arguments");
    gpu_rasterizer_unmap_memory(&rasterizer, high | 22, high | 23);
    reached(ENTRY_unmap_memory, "unmap_memory");
    check(given[0] == (high | 22) && given[1] == (high | 23), "unmap_memory: arguments");

    gpu_rasterizer_finish(&rasterizer);
    reached(ENTRY_finish, "finish");
    gpu_rasterizer_on_submit(&rasterizer);
    reached(ENTRY_on_submit, "on_submit");
    gpu_rasterizer_on_fence(&rasterizer);
    reached(ENTRY_on_fence, "on_fence");
    gpu_rasterizer_before_memory_read(&rasterizer);
    reached(ENTRY_before_memory_read, "before_memory_read");

    gpu_rasterizer_pipe_note_label(&rasterizer, high | 24, high | 25, 8);
    reached(ENTRY_pipe_note_label, "pipe_note_label");
    check(given[0] == (high | 24) && given[1] == (high | 25) && given[2] == 8,
          "pipe_note_label: arguments");

    gpu_rasterizer_in_order(&rasterizer, in_order, text, words, 2, high | 26, high | 27);
    reached(ENTRY_in_order, "in_order");
    check(given[0] == 1 && given_pointer[0] == text && given_pointer[1] == words &&
              given[1] == 2 && given[2] == (high | 26) && given[3] == (high | 27),
          "in_order: arguments");

    check(gpu_rasterizer_read_data_from_gds(&rasterizer, 28) == 0x12345678u,
          "read_data_from_gds: what it returns");
    reached(ENTRY_read_data_from_gds, "read_data_from_gds");
    check(given[0] == 28, "read_data_from_gds: arguments");

    check(gpu_rasterizer_invalidate_memory(&rasterizer, high | 29, high | 30, 1) == 1,
          "invalidate_memory: what it returns");
    reached(ENTRY_invalidate_memory, "invalidate_memory");
    check(given[0] == (high | 29) && given[1] == (high | 30) && given[2] == 1,
          "invalidate_memory: arguments");
    check(gpu_rasterizer_on_write_fault(&rasterizer, high | 31, 32, 1) == 0,
          "on_write_fault: what it returns");
    reached(ENTRY_on_write_fault, "on_write_fault");
    check(given[0] == (high | 31) && given[1] == 32 && given[2] == 1,
          "on_write_fault: arguments");
    check(gpu_rasterizer_read_memory(&rasterizer, high | 33, 34, 0) == 1,
          "read_memory: what it returns");
    reached(ENTRY_read_memory, "read_memory");
    check(given[0] == (high | 33) && given[1] == 34 && given[2] == 0, "read_memory: arguments");

    check(gpu_rasterizer_is_mapped(&rasterizer, high | 35, 36) == 1, "is_mapped: what it returns");
    reached(ENTRY_is_mapped, "is_mapped");
    check(given[0] == (high | 35) && given[1] == 36, "is_mapped: arguments");
    check(gpu_rasterizer_touches_mapped(&rasterizer, high | 37, 38) == 0,
          "touches_mapped: what it returns");
    reached(ENTRY_touches_mapped, "touches_mapped");
    check(given[0] == (high | 37) && given[1] == 38, "touches_mapped: arguments");

    check(gpu_rasterizer_flush(&rasterizer) == (((uint64_t)0x89abcdefu << 32) | 0x01234567u),
          "flush: all 64 bits of what it returns");
    reached(ENTRY_flush, "flush");

    check(gpu_rasterizer_pipe_label(&rasterizer, high | 39, &value) == 1 && value == 77,
          "pipe_label: what it returns and writes");
    reached(ENTRY_pipe_label, "pipe_label");
    check(given[0] == (high | 39), "pipe_label: arguments");

    check(gpu_rasterizer_pipe_on_stage_a(&rasterizer) == 1, "pipe_on_stage_a: what it returns");
    reached(ENTRY_pipe_on_stage_a, "pipe_on_stage_a");

    check(gpu_rasterizer_occlusion_dump(&rasterizer, high | 40, 41) == 1,
          "occlusion_dump: what it returns");
    reached(ENTRY_occlusion_dump, "occlusion_dump");
    check(given[0] == (high | 40) && given[1] == 41, "occlusion_dump: arguments");

    check(gpu_rasterizer_gpu_thread(&rasterizer) == (uintptr_t)0x7001,
          "gpu_thread: what it returns");
    reached(ENTRY_gpu_thread, "gpu_thread");
    check(gpu_rasterizer_gpu_thread_id(&rasterizer) == 4242, "gpu_thread_id: what it returns");
    reached(ENTRY_gpu_thread_id, "gpu_thread_id");

    /* What is read without a call */
    check(!gpu_rasterizer_pipe_on(&rasterizer), "the pipe is off until the renderer says");
    rasterizer.pipe_on = 1;
    check(gpu_rasterizer_pipe_on(&rasterizer), "and on when it does");
    rasterizer.pipe_frame = 1;
    gpu_rasterizer_on_flip_sent(&rasterizer);
    check(rasterizer.pipe_frame == 2, "a flip sent counts a frame");
    retro_atomic_int_init(&rasterizer.occlusion_pending, 3);
    retro_atomic_int_init(&rasterizer.occlusion_done, 5);
    check(gpu_rasterizer_occlusion_pending(&rasterizer) == 3 &&
              gpu_rasterizer_occlusion_done(&rasterizer) == 5,
          "the occlusion counts");

    /* The presenter */
    presenter.ops = &presenter_ops;
    gpu_presenter_register_surface(&presenter, TEST_GROUP, high | 50);
    presenter_reached(PRESENTER_register_surface, "register_surface");
    check(given_pointer[0] == (const void*)group_bytes && given[0] == (high | 50),
          "register_surface: arguments");
    gpu_presenter_present(&presenter, TEST_FRAME, 0, 1);
    presenter_reached(PRESENTER_present, "present");
    check(given_pointer[0] == (const void*)frame_bytes && given[0] == 0 && given[1] == 1,
          "present: arguments");
    gpu_presenter_set_gamma(&presenter, 2.25f);
    presenter_reached(PRESENTER_set_gamma, "set_gamma");
    check(given_gamma == 2.25f, "set_gamma: arguments");
    check(gpu_presenter_prepare_frame(&presenter, TEST_GROUP, high | 51, 1) == TEST_FRAME,
          "prepare_frame: what it returns");
    presenter_reached(PRESENTER_prepare_frame, "prepare_frame");
    check(given_pointer[0] == (const void*)group_bytes && given[0] == (high | 51) &&
              given[1] == 1,
          "prepare_frame: arguments");
    check(gpu_presenter_prepare_blank_frame(&presenter, 1) == TEST_FRAME,
          "prepare_blank_frame: what it returns");
    presenter_reached(PRESENTER_prepare_blank_frame, "prepare_blank_frame");
    check(given[0] == 1, "prepare_blank_frame: arguments");
    check(gpu_presenter_prepare_last_frame(&presenter) == NULL,
          "prepare_last_frame: what it returns");
    presenter_reached(PRESENTER_prepare_last_frame, "prepare_last_frame");
    check(gpu_presenter_is_hdr_supported(&presenter) == 1, "is_hdr_supported: what it returns");
    presenter_reached(PRESENTER_is_hdr_supported, "is_hdr_supported");
    gpu_presenter_destroy(&presenter);
    presenter_reached(PRESENTER_destroy, "destroy");

    if (failures) {
        return 1;
    }
#ifdef GPU_BACKEND_DISPATCH
    printf("gpu_backend_test: ok (through the table)\n");
#else
    printf("gpu_backend_test: ok (by name)\n");
#endif
    return 0;
}
