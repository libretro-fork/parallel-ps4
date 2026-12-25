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
    for (round = 0; round < 3; round++) {
        check_table(&pools, &host);
        check_snapshot(&pools, &host);
        check_pixel(&pools, &host);
        check_dump(&pools, &host);
        check_wrong(&pools, &host);
    }
    gcn_pools_free(&pools);
    printf("recompiler_test: ok\n");
    return 0;
}
