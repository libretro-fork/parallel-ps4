/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Shaders of the console's from their words to SPIR-V, as the pipeline cache has them made
 * (recompiler.c, emit_spirv.c): what a translation says of a shader, what it leaves of what it was
 * given, one that only looks for what the shader reads, and one from what that found. Then what
 * there is to know of a stage beside its code (gcn_info.c, gcn_runtime_info.c). */

#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common/c_bridge.h"
#include "core/emulator_settings.h"
#include "shader_recompiler/backend/spirv/emit_spirv.h"
#include "shader_recompiler/frontend/translate/gcn_translate.h"
#include "shader_recompiler/recompiler.h"

#define CHECK(x)                                                                                   \
    do {                                                                                           \
        if (!(x)) {                                                                                \
            printf("recompiler_test: line %d: %s\n", __LINE__, #x);                                \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)

/* --- The core's side --- */

static const char* folder;
static int is_dumping;
static int is_wrong_wanted;
static jmp_buf wrong;

void c_assert_fail(const char* file, int line, const char* func, const char* msg) {
    if (is_wrong_wanted) {
        longjmp(wrong, 1);
    }
    printf("recompiler_test: %s:%d: %s: %s\n", file, line, func, msg);
    exit(1);
}

void c_unreachable(const char* file, int line, const char* func, const char* msg) {
    c_assert_fail(file, line, func, msg);
    exit(1);
}

void c_log(enum c_log_class log_class, enum c_log_level level, const char* func, const char* fmt,
           ...) {
    (void)log_class;
    (void)level;
    (void)func;
    (void)fmt;
}

size_t c_get_user_path(enum c_user_path type, char* s, size_t len) {
    (void)type;
    CHECK(strlen(folder) < len);
    strcpy(s, folder);
    return strlen(s);
}

bool emu_settings_get_dump_shaders(void) {
    return is_dumping != 0;
}

bool emu_settings_get_inline_fetch_shader(void) {
    return false;
}

bool emu_settings_get_direct_memory_access_enabled(void) {
    return false;
}

static void read_game(uint64_t address, void* out, size_t size) {
    memcpy(out, (const void*)(uintptr_t)address, size);
}

/* --- The shaders --- */

/* Stores the first word of its thread's number, and of a buffer it finds through a table, into
 * the buffer the table's second V# is of */
static const uint32_t table_code[] = {
    0xBEEB03FFu, 0x00000010u, /* s_mov_b32 vcc_hi, 16 */
    0xC0840100u,              /* s_load_dwordx4 s[8:11], s[0:1], 0 */
    0xC0860104u,              /* s_load_dwordx4 s[12:15], s[0:1], 4 */
    0xE0302000u, 0x80020100u, /* buffer_load_dword v1, v0, s[8:11], idxen */
    0x4A020300u,              /* v_add_i32 v1, vcc, v0, v1 */
    0xE0702000u, 0x80030100u, /* buffer_store_dword v1, v0, s[12:15], idxen */
    0xBF810000u               /* s_endpgm */
};

/* Writes its thread's number into shared memory: reads nothing */
static const uint32_t plain_code[] = {0xBEEB03FFu, 0x00000010u, 0xD8340000u,
                                      0x00000000u, /* ds_write_b32 v0, v0 */
                                      0xBF810000u};

/* A color out of an attribute */
static const uint32_t pixel_code[] = {
    0xBEEB03FFu, 0x00000010u, 0xBEFC0300u, /* s_mov_b32 m0, s0 */
    0xC8080000u, 0xC8090001u,              /* v_interp_p1_f32, v_interp_p2_f32 v2, attr0.x */
    0xC80C0100u, 0xC80D0101u,              /* v3, attr0.y */
    0xF800180Fu, 0x03020302u,              /* exp mrt0 v2, v3, v2, v3 done vm */
    0xBF810000u};

/* The table: two V#s of 16 words, of 32-bit whole numbers */
static uint32_t buffers[2][16];
static uint32_t table[8];
static uint32_t user_data[GCN_USER_DATA_WORDS];

static void set_buffer(uint32_t* words, const uint32_t* buffer) {
    const uint64_t address = (uint64_t)(uintptr_t)buffer;

    words[0] = (uint32_t)address;
    words[1] = ((uint32_t)(address >> 32) & 0xFFu) | 4u << 16;
    words[2] = 16;
    words[3] = 4u | 5u << 3 | 6u << 6 | 7u << 9 | 4u << 12 | 4u << 15;
}

static void set_tables(void) {
    const uint64_t address = (uint64_t)(uintptr_t)table;

    set_buffer(table, buffers[0]);
    set_buffer(table + 4, buffers[1]);
    memcpy(user_data, &address, sizeof(address));
}

static void set_host(shader_profile_t* host) {
    memset(host, 0, sizeof(*host));
    host->max_viewport_width = host->max_viewport_height = 16384;
    host->max_shared_memory_size = 32768;
    host->supported_spirv = 0x10600;
    host->subgroup_size = 64;
    host->sparse_page_shift = 14;
    host->support_int8 = host->support_int16 = host->support_int64 = true;
    host->support_float16 = host->support_float64 = true;
    host->supports_fragment_shader_barycentric = true;
}

static void start(gcn_info_t* info, uint32_t hw_stage, uint32_t sw_stage, const uint32_t* code) {
    gcn_info_init(info, hw_stage, sw_stage, 0x1234);
    info->user_data = user_data;
    info->user_data_count = GCN_USER_DATA_WORDS;
    info->pgm_base = (uint64_t)(uintptr_t)code;
}

static void start_compute(gcn_info_t* info, gcn_runtime_info_t* runtime, const uint32_t* code) {
    start(info, GCN_HARDWARE_COMPUTE, GCN_STAGE_COMPUTE, code);
    gcn_runtime_begin(runtime, GCN_HARDWARE_COMPUTE, GCN_STAGE_COMPUTE);
    runtime->props.num_user_data = GCN_USER_DATA_WORDS;
    runtime->hw.cs.workgroup_size[0] = 64;
    runtime->hw.cs.workgroup_size[1] = runtime->hw.cs.workgroup_size[2] = 1;
    runtime->hw.cs.shared_memory_size = 1024;
}

/* The words of the shader's SPIR-V, the caller's to free */
static uint32_t* emit(gcn_pools_t* pools, const gcn_program_t* program,
                      const gcn_runtime_info_t* runtime, const shader_profile_t* host,
                      const char* name, size_t* count) {
    gcn_bindings_t bindings;
    const uint32_t* words;
    uint32_t* copy;
    char text[1024];
    FILE* file;

    memset(&bindings, 0, sizeof(bindings));
    words = gcn_emit_spirv(&pools->spv, host, runtime, program, &bindings, count);
    CHECK(*count > 5 && words[0] == 0x07230203u);
    CHECK(bindings.buffer == program->info->buffer_count);
    CHECK(bindings.unified ==
          program->info->buffer_count + program->info->image_count + program->info->sampler_count);
    sprintf(text, "%.900s/recompiler_%s.spv", folder, name);
    file = fopen(text, "wb");
    CHECK(file && fwrite(words, 4, *count, file) == *count && fclose(file) == 0);
    sprintf(text,
            "! command -v spirv-val >/dev/null || spirv-val --target-env vulkan1.3 "
            "\"%.900s/recompiler_%s.spv\"",
            folder, name);
    CHECK(system(text) == 0);
    copy = (uint32_t*)malloc(*count * 4);
    CHECK(copy != NULL);
    memcpy(copy, words, *count * 4);
    return copy;
}

#define TRANSLATE(program, pools, code, info, runtime, host)                                       \
    gcn_translate_program(program, pools, code, sizeof(code) / 4, info, runtime, host)

/* --- */

/* What the table's shader reads and writes, and its flat buffer from a draw to the next */
static void check_table(gcn_pools_t* pools, const shader_profile_t* host) {
    gcn_runtime_info_t runtime;
    gcn_program_t program;
    gcn_info_t info;
    gcn_info_t other;
    size_t count;
    uint32_t sharp[4];
    const uint32_t* flat;

    start_compute(&info, &runtime, table_code);
    TRANSLATE(&program, pools, table_code, &info, &runtime, host);
    CHECK(info.walker != NULL && info.flat_words == GCN_USER_DATA_WORDS + 8);
    CHECK(info.buffer_count >= 2 && !info.buffers[0].is_written && info.buffers[1].is_written);
    CHECK(info.image_count == 0 && !info.has_fetch_shader && !info.uses_dma);
    CHECK(info.flat_count == info.flat_words && program.block_count != 0);
    free(emit(pools, &program, &runtime, host, "table", &count));
    gcn_buffer_sharp(&info.buffers[1], info.flat, info.pgm_base, sharp);
    CHECK(memcmp(sharp, table + 4, sizeof(sharp)) == 0);

    /* The next draw's tables, into the memory it has */
    flat = info.flat;
    set_buffer(table + 4, buffers[1] + 4);
    gcn_info_refresh(&info);
    CHECK(info.flat == flat);
    gcn_buffer_sharp(&info.buffers[1], info.flat, info.pgm_base, sharp);
    CHECK(memcmp(sharp, table + 4, sizeof(sharp)) == 0);
    set_tables();

    /* A copy has a flat buffer of its own, one that moved takes it along */
    gcn_info_init(&other, 0, 0, 0);
    gcn_info_copy(&other, &info);
    CHECK(memcmp(&other, &info, GCN_INFO_HEAD_SIZE) == 0 && other.flat != info.flat);
    CHECK(memcmp(other.buffers, info.buffers, info.buffer_count * sizeof(info.buffers[0])) == 0);
    CHECK(memcmp(other.flat, info.flat, info.flat_count * 4) == 0 && other.walker == info.walker);
    gcn_info_copy(&other, &other);
    CHECK(other.flat_count == info.flat_count);
    gcn_info_move(&other, &info);
    CHECK(other.flat == flat && info.flat == NULL && info.flat_count == 0);
    gcn_info_free(&info);
    gcn_info_free(&other);
}

/* The compiler thread's way: first what the shader reads is looked for, with nothing of the game's
 * read but its code; the draw then takes that, and the translation goes by it alone */
static void check_snapshot(gcn_pools_t* pools, const shader_profile_t* host) {
    gcn_runtime_info_t runtime;
    gcn_snapshot_t snapshot;
    gcn_program_t program;
    gcn_info_t found;
    gcn_info_t info;
    uint32_t kept[GCN_USER_DATA_WORDS + 8];
    uint32_t bad[GCN_USER_DATA_WORDS];
    bool finished = false;
    size_t counts[2];
    uint32_t* spv[2];

    start_compute(&info, &runtime, table_code);
    TRANSLATE(&program, pools, table_code, &info, &runtime, host);
    spv[0] = emit(pools, &program, &runtime, host, "read", &counts[0]);
    memcpy(kept, info.flat, sizeof(kept));

    /* Its table is nowhere by now */
    memset(bad, 0xEE, sizeof(bad));
    memset(&snapshot, 0, sizeof(snapshot));
    snapshot.discover_only = 1;
    snapshot.finished = &finished;
    start_compute(&found, &runtime, table_code);
    found.user_data = bad;
    found.snapshot = &snapshot;
    TRANSLATE(&program, pools, table_code, &found, &runtime, host);
    CHECK(!finished && found.walker == info.walker && found.flat_words == info.flat_words);
    gcn_info_free(&found);

    snapshot.discover_only = 0;
    snapshot.finished = NULL;
    snapshot.flat = kept;
    snapshot.flat_count = sizeof(kept) / 4;
    start_compute(&found, &runtime, table_code);
    found.user_data = bad;
    found.snapshot = &snapshot;
    TRANSLATE(&program, pools, table_code, &found, &runtime, host);
    spv[1] = emit(pools, &program, &runtime, host, "snapshot", &counts[1]);
    CHECK(counts[0] == counts[1] && memcmp(spv[0], spv[1], counts[0] * 4) == 0);
    CHECK(memcmp(&found, &info, GCN_INFO_HEAD_SIZE) == 0);
    gcn_info_free(&found);
    gcn_info_free(&info);
    free(spv[0]);
    free(spv[1]);

    /* And one that reads nothing is made at once */
    memset(&snapshot, 0, sizeof(snapshot));
    snapshot.discover_only = 1;
    snapshot.finished = &finished;
    start_compute(&info, &runtime, plain_code);
    info.snapshot = &snapshot;
    TRANSLATE(&program, pools, plain_code, &info, &runtime, host);
    CHECK(finished && info.walker == NULL && program.node_count != 0);
    free(emit(pools, &program, &runtime, host, "plain", &counts[0]));
    gcn_info_free(&info);
}

/* The code is the same for what gcn_runtime_reach leaves as for all that the registers say, over
 * many targets; and draws into others get the same often enough */
static void check_targets(gcn_pools_t* pools, shader_profile_t* host) {
    /* To targets 0 and 2, or to one and what it is blended by */
    static const uint32_t codes[2][12] = {
        {0xBEEB03FFu, 0x00000010u, 0xBEFC0300u, 0xC8080000u, 0xC8090001u, 0xC80C0100u, 0xC80D0101u,
         0xF800002Fu, 0x03020302u, 0xF800180Fu, 0x02030203u, 0xBF810000u},
        {0xBEEB03FFu, 0x00000010u, 0xBEFC0300u, 0xC8080000u, 0xC8090001u, 0xC80C0100u, 0xC80D0101u,
         0xF800001Fu, 0x03020302u, 0xF800180Fu, 0x02030203u, 0xBF810000u}};
    static const uint8_t numbers[6] = {IR_NUMBER_UNORM, IR_NUMBER_SNORM, IR_NUMBER_UINT,
                                       IR_NUMBER_SINT,  IR_NUMBER_FLOAT, GCN_NUMBER_SRGB};
    static const uint8_t formats[6] = {IR_FORMAT_8,          IR_FORMAT_8_8_8_8,
                                       IR_FORMAT_10_11_11,   IR_FORMAT_32_32_32_32,
                                       IR_FORMAT_2_10_10_10, IR_FORMAT_32};
    static const uint8_t exports[4] = {0, 1, 2, 9}; /* nothing, one, two, all */
    uint32_t seed = 11;
    uint32_t others = 0;
    uint32_t round;

    for (round = 0; round < 120u; round++) {
        gcn_runtime_info_t runtime[2];
        uint32_t* words[2];
        size_t counts[2];
        uint32_t types[2];
        uint32_t flat_counts[2];
        gcn_info_t info;
        uint32_t i;
        uint32_t k;
        const uint32_t which = round & 1u;

        host->needs_unorm_fixup = (round & 2u) != 0;
        for (k = 0; k < 2u; k++) {
            gcn_program_t program;
            dxil_ir_program_t flat;

            start(&info, GCN_HARDWARE_PIXEL, GCN_STAGE_PIXEL, codes[which]);
            if (k == 0) {
                gcn_runtime_begin(&runtime[0], GCN_HARDWARE_PIXEL, GCN_STAGE_PIXEL);
                runtime[0].props.num_user_data = 1;
                runtime[0].hw.fs.enabled_registers = runtime[0].hw.fs.addressed_registers = 2;
                runtime[0].hw.fs.num_inputs = 1;
                runtime[0].hw.fs.dual_source_blending = (round & 4u) != 0;
                for (i = 0; i < GCN_RUNTIME_TARGETS; i++) {
                    gcn_target_info_t* const target = &runtime[0].hw.fs.color_buffers[i];

                    seed = seed * 1664525u + 1013904223u;
                    target->number_format = numbers[(seed >> 8) % 6u];
                    target->data_format = formats[(seed >> 12) % 6u];
                    target->export_format = exports[(seed >> 16) & 3u];
                    target->blend_self_scale = seed >> 24 & 1u;
                    target->number_conversion =
                        (seed >> 25 & 3u) == 0 ? IR_CONVERT_UINT32_TO_UNORM : IR_CONVERT_NONE;
                    target->selectors[0] = target->selectors[3] = 4 + ((seed >> 20) & 3u);
                    target->selectors[1] = 5;
                    target->selectors[2] = 6;
                }
                runtime[1] = runtime[0];
            } else {
                gcn_runtime_reach(&runtime[1], which ? 3u : 5u);
                others += memcmp(&runtime[0], &runtime[1], sizeof(runtime[0])) != 0;
            }
            TRANSLATE(&program, pools, codes[which], &info, &runtime[k], host);
            CHECK(info.mrt_mask == (which ? 3u : 5u));
            words[k] = emit(pools, &program, &runtime[k], host, "targets", &counts[k]);
            gcn_flatten_program(&flat, &program, &runtime[k]);
            types[k] = 0;
            for (i = 0; i < GCN_RUNTIME_TARGETS; i++) {
                if (info.stores[IR_ATTRIBUTE_RENDER_TARGET_0 + i]) {
                    types[k] |= flat.target_types & 3u << i * 2u;
                }
            }
            flat_counts[k] = flat.inst_count;
            gcn_info_free(&info);
        }
        CHECK(counts[0] == counts[1] && memcmp(words[0], words[1], counts[0] * 4u) == 0);
        CHECK(types[0] == types[1] && flat_counts[0] == flat_counts[1]);
        /* And again it is what it was */
        runtime[0] = runtime[1];
        gcn_runtime_reach(&runtime[0], which ? 3u : 5u);
        CHECK(gcn_runtime_is_equal(&runtime[0], &runtime[1]));
        /* A target it does not write is nothing to it */
        runtime[0].hw.fs.color_buffers[5].export_format = 9;
        CHECK(!gcn_runtime_is_equal(&runtime[0], &runtime[1]));
        gcn_runtime_reach(&runtime[0], which ? 3u : 5u);
        CHECK(gcn_runtime_is_equal(&runtime[0], &runtime[1]));
        free(words[0]);
        free(words[1]);
    }
    host->needs_unorm_fixup = false;
    CHECK(others > 100u);
}

/* A vertex shader's code is the same for what gcn_runtime_reach_vertex leaves: over the ways it is
 * told of instances, and what it hands on */
static void check_vertices(gcn_pools_t* pools, const shader_profile_t* host) {
    static const uint32_t code[] = {0xBEEB03FFu, 0x00000010u,
                                    0x7E080D00u,              /* v_cvt_f32_u32 v4, v0 */
                                    0x7E0A0D01u, 0x7E0C0D02u, /* v5, v1; v6, v2 */
                                    0xF80008CFu, 0x04060504u, /* exp pos0 v4, v5, v6, v4 done */
                                    0xF80000DFu, 0x06060504u, /* exp pos1 v4, v5, v6, v6 */
                                    0xBF810000u};
    uint32_t others = 0;
    uint32_t round;

    for (round = 0; round < 64u; round++) {
        gcn_runtime_info_t runtime[2];
        uint32_t* words[2];
        size_t counts[2];
        uint32_t k;

        gcn_runtime_begin(&runtime[0], GCN_HARDWARE_VERTEX, GCN_STAGE_VERTEX);
        runtime[0].props.num_user_data = 1;
        runtime[0].props.num_input_vgprs = round & 3u;
        runtime[0].sw.vs.vertex_sgpr_offset = runtime[0].sw.vs.instance_sgpr_offset = 0;
        runtime[0].sw.vs.step_rate_0 = 2 + (round >> 2 & 1u);
        runtime[0].sw.vs.step_rate_1 = 4;
        runtime[0].sw.vs.tess_emulated_primitive = round >> 3 & 1u;
        runtime[0].hw.vs.num_outputs = 1;
        runtime[0].hw.vs.outputs[0][0] = round & 16u ? IR_OUTPUT_POINT_SIZE : IR_OUTPUT_NONE;
        runtime[0].hw.vs.outputs[0][2] =
            round & 32u ? IR_OUTPUT_RENDER_TARGET_INDEX : IR_OUTPUT_NONE;
        runtime[1] = runtime[0];
        gcn_runtime_reach_vertex(&runtime[1]);
        others += !gcn_runtime_is_equal(&runtime[0], &runtime[1]);
        for (k = 0; k < 2u; k++) {
            gcn_program_t program;
            gcn_info_t info;

            start(&info, GCN_HARDWARE_VERTEX, GCN_STAGE_VERTEX, code);
            TRANSLATE(&program, pools, code, &info, &runtime[k], host);
            words[k] = emit(pools, &program, &runtime[k], host, "vertices", &counts[k]);
            gcn_info_free(&info);
        }
        CHECK(counts[0] == counts[1] && memcmp(words[0], words[1], counts[0] * 4u) == 0);
        free(words[0]);
        free(words[1]);
    }
    CHECK(others > 30u);
    {
        /* What the pixel shader reads and this one does not write, it writes nought for where
         * the stages have to meet: of parameters 0, 1 and 5, all but the one it has */
        static const uint32_t writing[] = {0xBEEB03FFu, 0x00000010u,
                                           0x7E080D00u,              /* v_cvt_f32_u32 v4, v0 */
                                           0xF80008CFu, 0x04040404u, /* exp pos0 done */
                                           0xF800021Fu, 0x04040404u, /* exp param1 */
                                           0xBF810000u};
        gcn_runtime_info_t runtime;
        gcn_runtime_info_t met;
        dxil_ir_program_t flat;
        gcn_program_t program;
        gcn_info_t info;

        gcn_runtime_begin(&runtime, GCN_HARDWARE_VERTEX, GCN_STAGE_VERTEX);
        runtime.props.num_user_data = 1;
        runtime.props.num_input_vgprs = 1;
        runtime.hw.vs.extra_parameters = 1u | 2u | 32u;
        start(&info, GCN_HARDWARE_VERTEX, GCN_STAGE_VERTEX, writing);
        TRANSLATE(&program, pools, writing, &info, &runtime, host);
        gcn_flatten_program(&flat, &program, &runtime);
        CHECK(flat.extra_parameters == (1u | 32u));
        met = runtime;
        gcn_runtime_meet(&met, info.loads, info.stores, 0);
        CHECK(met.hw.vs.extra_parameters == (1u | 32u) && !gcn_runtime_is_equal(&met, &runtime));
        gcn_info_free(&info);
    }
}

/* Of a pixel shader's inputs, those that are only mixed are the host's to mix where it does that
 * (Direct3D 12), and nothing asks for the weights: a texture was looked up at its triangle's first
 * vertex all over where the device gave none. Each comes as the register it is mixed by says. */
static void check_ways(gcn_pools_t* pools, shader_profile_t* host) {
    static const uint32_t code[] = {
        0xC8200000u,              /* v_interp_p1_f32 v8, v0, attr0.x */
        0xC8210001u,              /* v_interp_p2_f32 v8, v1, attr0.x */
        0xC8240402u,              /* v_interp_p1_f32 v9, v2, attr1.x */
        0xC8250403u,              /* v_interp_p2_f32 v9, v3, attr1.x */
        0xC82A0802u,              /* v_interp_mov_f32 v10, p0, attr2.x */
        0xC82E0C00u,              /* v_interp_mov_f32 v11, p10, attr3.x */
        0xF800180Fu, 0x0B0A0908u, /* exp mrt0 v8, v9, v10, v11 done vm */
        0xBF810000u               /* s_endpgm */
    };
    int by_hand;

    for (by_hand = 0; by_hand < 2; by_hand++) {
        gcn_runtime_info_t runtime;
        dxil_ir_program_t flat;
        gcn_program_t program;
        gcn_info_t info;
        uint32_t weights = 0;
        uint32_t i;

        host->needs_manual_interpolation = by_hand != 0;
        host->prefers_flat_inputs = !by_hand;
        gcn_runtime_begin(&runtime, GCN_HARDWARE_PIXEL, GCN_STAGE_PIXEL);
        /* At the center, and in the middle of what is covered and flat on the screen */
        runtime.hw.fs.enabled_registers = runtime.hw.fs.addressed_registers = 2u | 64u;
        runtime.hw.fs.num_inputs = 4;
        for (i = 0; i < 4u; i++) {
            /* Each is another of the vertex shader's than its own number */
            runtime.hw.fs.inputs[i] = GCN_MAKE_INPUT(5u - i, 0, i == 2u, 0);
        }
        runtime.hw.fs.num_samples = 1;
        runtime.hw.fs.color_buffers[0].data_format = IR_FORMAT_8_8_8_8;
        runtime.hw.fs.color_buffers[0].export_format = 9;
        for (i = 0; i < 4u; i++) {
            runtime.hw.fs.color_buffers[0].selectors[i] = (uint8_t)(4u + i);
        }
        start(&info, GCN_HARDWARE_PIXEL, GCN_STAGE_PIXEL, code);
        TRANSLATE(&program, pools, code, &info, &runtime, host);
        gcn_flatten_program(&flat, &program, &runtime);
        for (i = 0; i < flat.inst_count; i++) {
            const dxil_ir_inst_t* const inst = &flat.insts[i];
            const uint64_t attribute = flat.args[inst->first_arg].payload;

            weights += inst->opcode == DXIL_IR_OP_GetAttribute &&
                       attribute >= IR_ATTRIBUTE_BARYCENTRIC_NO_PERSPECTIVE &&
                       attribute <= IR_ATTRIBUTE_BARYCENTRIC_PULL_MODEL;
        }
        for (i = 0; i < 32u; i++) {
            CHECK(flat.input_parameters[i] == (i < 4u ? 6u - i : 0u));
        }
        if (by_hand) {
            CHECK(weights == 4u);
            CHECK(flat.input_ways[0] == DXIL_IR_INPUT_PER_VERTEX &&
                  flat.input_ways[2] == DXIL_IR_INPUT_PER_VERTEX);
        } else {
            CHECK(weights == 0);
            CHECK(flat.input_ways[0] == DXIL_INTERPOLATION_LINEAR);
            CHECK(flat.input_ways[1] == DXIL_INTERPOLATION_LINEAR_NOPERSPECTIVE_CENTROID);
            CHECK(flat.input_ways[2] == DXIL_INTERPOLATION_CONSTANT);
            CHECK(flat.input_ways[3] == DXIL_IR_INPUT_PER_VERTEX);
        }
        gcn_info_free(&info);
    }
    host->needs_manual_interpolation = false;
    host->prefers_flat_inputs = false;
}

/* Where the bindings of a pipeline's stages begin */
static void check_begins(void) {
    uint32_t count;

    for (count = 0; count <= GCN_BUFFERS_MAX - 4u; count++) {
        const uint32_t buffer = count <= 16u ? 16u : (count <= 32u ? 32u : 48u);
        gcn_bindings_t bindings;

        bindings.unified = count * 2u;
        bindings.buffer = count;
        gcn_bindings_begin_stage(&bindings, GCN_HARDWARE_PIXEL, GCN_STAGE_PIXEL, 4);
        gcn_bindings_begin_stage(&bindings, GCN_HARDWARE_COMPUTE, GCN_STAGE_COMPUTE, 4);
        gcn_bindings_begin_stage(&bindings, GCN_HARDWARE_VERTEX, GCN_STAGE_DOMAIN, 4);
        gcn_bindings_begin_stage(&bindings, GCN_HARDWARE_EXPORT, GCN_STAGE_VERTEX, 4);
        CHECK(bindings.unified == count * 2u && bindings.buffer == count);
        gcn_bindings_begin_stage(&bindings, GCN_HARDWARE_VERTEX, GCN_STAGE_VERTEX, 4);
        CHECK(bindings.unified == (count <= 32u ? 64u : 128u));
        CHECK(bindings.buffer == (count <= 48u ? buffer : count));
        CHECK(bindings.buffer + 4u <= GCN_BUFFERS_MAX);
        /* All that there is room for has it */
        bindings.buffer = count;
        gcn_bindings_begin_stage(&bindings, GCN_HARDWARE_VERTEX, GCN_STAGE_VERTEX,
                                 GCN_BUFFERS_MAX - count);
        CHECK(bindings.buffer == count || bindings.buffer == buffer);
        CHECK(bindings.buffer + GCN_BUFFERS_MAX - count <= GCN_BUFFERS_MAX);
    }
}

/* A pixel shader's draw is looked up by what the registers said. A translation that changes that
 * files the shader where no draw finds it, and it is compiled again: with clip distances emulated
 * it was. */
static void check_pixel(gcn_pools_t* pools, shader_profile_t* host) {
    int emulated;

    for (emulated = 0; emulated < 2; emulated++) {
        gcn_runtime_info_t runtime;
        gcn_runtime_info_t before;
        gcn_program_t program;
        dxil_ir_program_t flat;
        gcn_info_t info;
        size_t count;

        host->needs_clip_distance_emulation = emulated != 0;
        start(&info, GCN_HARDWARE_PIXEL, GCN_STAGE_PIXEL, pixel_code);
        gcn_runtime_begin(&runtime, GCN_HARDWARE_PIXEL, GCN_STAGE_PIXEL);
        runtime.props.num_user_data = 1;
        runtime.hw.fs.enabled_registers = runtime.hw.fs.addressed_registers = 2; /* the center */
        runtime.hw.fs.num_inputs = 1;
        runtime.hw.fs.inputs[0] = GCN_MAKE_INPUT(0, 0, 0, 0);
        runtime.hw.fs.num_samples = 1;
        runtime.hw.fs.clip_distance_emulation = (uint8_t)emulated;
        for (count = 0; count < 4; count++) {
            runtime.hw.fs.color_buffers[0].selectors[count] = (uint8_t)(4 + count);
        }
        runtime.hw.fs.color_buffers[0].data_format = 10;
        runtime.hw.fs.color_buffers[0].export_format = 9;
        memcpy(&before, &runtime, sizeof(before));
        TRANSLATE(&program, pools, pixel_code, &info, &runtime, host);
        CHECK(memcmp(&before, &runtime, sizeof(before)) == 0);
        CHECK(gcn_runtime_is_equal(&before, &runtime));
        CHECK(info.mrt_mask == 1 && info.stores[IR_ATTRIBUTE_RENDER_TARGET_0] == 15);
        free(emit(pools, &program, &runtime, host, emulated ? "clipped" : "pixel", &count));
        CHECK(memcmp(&before, &runtime, sizeof(before)) == 0);
        gcn_flatten_program(&flat, &program, &runtime);
        CHECK(flat.stage == DXIL_SHADER_PIXEL && flat.user_data_buffer == DXIL_IR_NO_BUFFER);
        gcn_info_free(&info);
    }
    host->needs_clip_distance_emulation = false;
}

/* What was translated is there to be read, under the shader's name */
static void check_dump(gcn_pools_t* pools, const shader_profile_t* host) {
    static const char* const kinds[] = {
        "irprogram.txt", "asl.txt", "irflat.bin", "dxil", "pre-res-patch.irprogram.txt",
        "srtprogram.txt"};
    gcn_runtime_info_t runtime;
    gcn_program_t program;
    gcn_info_t info;
    size_t i;

    is_dumping = 1;
    start_compute(&info, &runtime, table_code);
    TRANSLATE(&program, pools, table_code, &info, &runtime, host);
    is_dumping = 0;
    for (i = 0; i < sizeof(kinds) / sizeof(kinds[0]); i++) {
        char path[1024];
        FILE* file;

        sprintf(path, "%.900s/dumps/cs_0x0000000000001234.%s", folder, kinds[i]);
        file = fopen(path, "rb");
        if (!file || fgetc(file) == EOF) {
            printf("recompiler_test: no %s\n", path);
            exit(1);
        }
        fclose(file);
    }
    gcn_info_free(&info);
}

/* Which draws have one shader */
static void check_runtime(void) {
    gcn_runtime_info_t one;
    gcn_runtime_info_t other;
    uint32_t words[1] = {0};

    gcn_runtime_begin(&one, GCN_HARDWARE_COMPUTE, GCN_STAGE_COMPUTE);
    other = one;
    other.hw.cs.shared_memory_size = 64;
    CHECK(gcn_runtime_is_equal(&one, &other));
    other.hw.cs.workgroup_size[1] = 8;
    CHECK(!gcn_runtime_is_equal(&one, &other));

    gcn_runtime_begin(&one, GCN_HARDWARE_GEOMETRY, GCN_STAGE_GEOMETRY);
    other = one;
    other.hw.gs.copy_code = words;
    other.hw.gs.copy_word_count = 1;
    CHECK(gcn_runtime_is_equal(&one, &other));
    other.hw.gs.copy_hash = 1;
    CHECK(!gcn_runtime_is_equal(&one, &other));

    {
        /* The stages beside a geometry shader that reads parameter 1 and writes 2: which has
         * nothing for it, and which wants something it has not */
        uint8_t loads[IR_ATTRIBUTE_COUNT];
        uint8_t stores[IR_ATTRIBUTE_COUNT];

        memset(loads, 0, sizeof(loads));
        memset(stores, 0, sizeof(stores));
        loads[IR_ATTRIBUTE_PARAMETER_0 + 1] = 1;
        stores[IR_ATTRIBUTE_PARAMETER_0 + 2] = 8;
        other = one;
        other.hw.gs.absent_parameters = 0xFFFFFFF0u;
        other.hw.gs.extra_parameters = 4;
        CHECK(!gcn_runtime_is_equal(&one, &other));
        gcn_runtime_meet(&other, loads, stores, 0);
        CHECK(gcn_runtime_is_equal(&one, &other));
        other.hw.gs.absent_parameters = 0xFFFFFFFFu;
        other.hw.gs.extra_parameters = 7;
        gcn_runtime_meet(&other, loads, stores, 0);
        CHECK(other.hw.gs.absent_parameters == 2 && other.hw.gs.extra_parameters == 3);
        CHECK(!gcn_runtime_is_equal(&one, &other));

        /* The same of a domain shader, which reads the second four of the patch's numbers */
        gcn_runtime_begin(&one, GCN_HARDWARE_VERTEX, GCN_STAGE_DOMAIN);
        other = one;
        other.sw.tes.absent_patches = ~2u;
        other.sw.tes.extra_parameters = 4;
        CHECK(!gcn_runtime_is_equal(&one, &other));
        gcn_runtime_meet(&other, loads, stores, 2);
        CHECK(gcn_runtime_is_equal(&one, &other));
        other.sw.tes.absent_patches = ~0u;
        other.sw.tes.extra_parameters = 7;
        gcn_runtime_meet(&other, loads, stores, 2);
        CHECK(other.sw.tes.absent_patches == 2 && other.sw.tes.extra_parameters == 3);
    }

    gcn_runtime_begin(&one, GCN_HARDWARE_PIXEL, GCN_STAGE_PIXEL);
    other = one;
    CHECK(gcn_runtime_is_equal(&one, &other));
    other.hw.fs.num_inputs = 1;
    CHECK(!gcn_runtime_is_equal(&one, &other));
    other = one;
    other.hw.fs.color_buffers[7].number_format = 4;
    CHECK(!gcn_runtime_is_equal(&one, &other));
    other = one;
    other.props.fp_round_mode32 = 1;
    CHECK(!gcn_runtime_is_equal(&one, &other));
}

/* The V#s and tessellation constants a draw has, by its registers and from a snapshot */
static void check_reads(void) {
    static gcn_tess_constants_t constants;
    gcn_tess_constants_t got;
    gcn_fetch_attribute_t attribute;
    gcn_snapshot_read_t read;
    gcn_snapshot_t snapshot;
    gcn_info_t info;
    uint32_t words[4];

    start(&info, GCN_HARDWARE_HULL, GCN_STAGE_HULL, plain_code);
    gcn_info_read_words(&info, user_data, 0, 4, words);
    CHECK(memcmp(words, table + 4, sizeof(words)) == 0);
    gcn_info_read_words(&info, user_data, GCN_NO_POINTER, 2, words);
    CHECK(memcmp(words, user_data + 2, sizeof(words)) == 0);

    memset(&constants, 0, sizeof(constants));
    constants.ls_stride = 48;
    constants.num_patches = 7;
    set_buffer(table, (const uint32_t*)&constants);
    info.tess_consts_ptr_base = 0;
    info.tess_consts_dword_offset = 0;
    gcn_info_read_tess(&info, user_data, &got);
    CHECK(memcmp(&got, &constants, sizeof(got)) == 0);
    set_tables();

    /* An attribute 8 bytes into the buffer, of a format of its own */
    memset(&attribute, 0, sizeof(attribute));
    attribute.dword_offset = 4;
    attribute.inst_offset = 8;
    attribute.data_format = 10;
    attribute.num_format = 0;
    gcn_info_attribute_sharp(&info, user_data, &attribute, words);
    CHECK(words[0] == table[4] + 8 && words[1] == table[5] && words[2] == table[6]);
    CHECK((words[3] & 0xFFF) == (table[7] & 0xFFF) && words[3] >> 12 == 10u << 3);

    memset(&snapshot, 0, sizeof(snapshot));
    memset(&read, 0x55, sizeof(read));
    read.ptr_index = 0;
    read.dword_offset = 4;
    snapshot.reads = &read;
    snapshot.read_count = 1;
    snapshot.tess = &constants;
    info.snapshot = &snapshot;
    gcn_info_read_words(&info, user_data, 0, 4, words);
    CHECK(memcmp(words, read.words, sizeof(words)) == 0);
    gcn_info_read_words(&info, user_data, 0, 0, words);
    CHECK((words[0] | words[1] | words[2] | words[3]) == 0);
    gcn_info_read_tess(&info, user_data, &got);
    CHECK(memcmp(&got, &constants, sizeof(got)) == 0);
    gcn_info_free(&info);
}

/* Code that is none ends the translation, and the next goes on in the same memory */
static void check_wrong(gcn_pools_t* pools, const shader_profile_t* host) {
    static const uint32_t bad_code[] = {0xBEEB03FFu, 0x00000010u, 0xFFFFFFFFu, 0xFFFFFFFFu,
                                        0xBF810000u};
    gcn_runtime_info_t runtime;
    gcn_program_t program;
    gcn_info_t info;

    start_compute(&info, &runtime, bad_code);
    is_wrong_wanted = 1;
    if (setjmp(wrong) == 0) {
        TRANSLATE(&program, pools, bad_code, &info, &runtime, host);
        CHECK(!"such code was translated");
    }
    is_wrong_wanted = 0;
    gcn_info_free(&info);
}

int main(int argc, char** argv) {
    static gcn_pools_t pools;
    shader_profile_t host;
    int round;

    folder = argc > 1 ? argv[1] : ".";
    set_host(&host);
    set_tables();
    gcn_pools_init(&pools, read_game);
    check_runtime();
    check_reads();
    check_begins();
    check_targets(&pools, &host);
    check_vertices(&pools, &host);
    for (round = 0; round < 3; round++) {
        check_table(&pools, &host);
        check_snapshot(&pools, &host);
        check_pixel(&pools, &host);
        check_ways(&pools, &host);
        check_dump(&pools, &host);
        check_wrong(&pools, &host);
    }
    gcn_pools_free(&pools);
    printf("recompiler_test: ok\n");
    return 0;
}
