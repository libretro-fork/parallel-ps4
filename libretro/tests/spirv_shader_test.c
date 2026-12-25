/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Whole shaders as SPIR-V (spirv_shader.c and what is around it): one of each stage that reads
 * and writes all there is to it, for hosts made up at random, looked at by spirv-val where it is
 * installed; every output has to be written. And the shaders that stand in for the console's
 * rectangles, quads and clip distances (spirv_stand_ins.c), run by a small interpreter. */

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common/c_bridge.h"
#include "shader_recompiler/backend/dxil/dxil_ir.h"
#include "shader_recompiler/backend/spirv/spirv_shader.h"
#include "shader_recompiler/backend/spirv/spv_ops.h"
#include "shader_recompiler/frontend/translate/gcn_translate.h"
#include "shader_recompiler/ir/ir_make.h"
#include "shader_recompiler/ir/passes/resources.h"
#include "shader_recompiler/ir/passes/stages.h"

#define IDS_MAX 4096

static spv_module_t module;
static ir_inst_pool_t pool;
static ir_block_t* block;
static ir_place_t place;
static const char* folder;
static uint32_t random_state = 7;
static int failures;

void c_unreachable(const char* file, int line, const char* func, const char* msg) {
    printf("spirv_shader_test: %s:%d: %s: %s\n", file, line, func, msg);
    exit(1);
}

void c_assert_fail(const char* file, int line, const char* func, const char* msg) {
    c_unreachable(file, line, func, msg);
}

void c_log(enum c_log_class log_class, enum c_log_level level, const char* func, const char* fmt,
           ...) {
    (void)log_class;
    (void)level;
    (void)func;
    (void)fmt;
}

static uint32_t next_random(uint32_t below) {
    random_state ^= random_state << 13;
    random_state ^= random_state >> 17;
    random_state ^= random_state << 5;
    return (random_state * 0x9E3779B1u >> 8) % below;
}

static void check(const uint32_t* words, size_t count, const char* name) {
    char text[512];
    FILE* file;

    sprintf(text, "%.200s/%s.spv", folder, name);
    file = fopen(text, "wb");
    if (!file || fwrite(words, 4, count, file) != count) {
        printf("spirv_shader_test: %s could not be written\n", text);
        exit(1);
    }
    fclose(file);
    sprintf(text,
            "! command -v spirv-val >/dev/null || spirv-val --target-env vulkan1.3 "
            "--scalar-block-layout --workgroup-scalar-block-layout %.200s/%s.spv",
            folder, name);
    if (system(text)) {
        printf("spirv_shader_test: %s is not valid\n", name);
        failures++;
    }
}

/* --- Of each stage --- */

static shader_profile_t host;
static spirv_shader_t shader;
static uint8_t loads[IR_ATTRIBUTE_COUNT];
static uint8_t stores[IR_ATTRIBUTE_COUNT];
static uint16_t inputs[SPIRV_INPUTS];
static uint8_t qualifiers[SPIRV_INPUTS][2];
static ir_value_t sum; /* of all that was read */

static void begin(uint32_t shader_stage, uint32_t hardware_stage) {
    bool* const flags[] = {&host.supports_denorm_behavior_independence,
                           &host.supports_rounding_mode_independence,
                           &host.support_fp16_denorm_preserve,
                           &host.support_fp32_denorm_flush,
                           &host.support_fp32_round_to_zero,
                           &host.support_fp64_denorm_flush,
                           &host.support_fp32_signed_zero_inf_nan_preserve,
                           &host.supports_workgroup_explicit_memory_layout,
                           &host.needs_buffer_offsets,
                           &host.needs_clip_distance_emulation,
                           &host.supports_shader_stencil_export,
                           &host.fast_shader_math};
    const uint32_t weights = next_random(3);
    uint32_t i;

    memset(&host, 0, sizeof(host));
    memset(&shader, 0, sizeof(shader));
    memset(loads, 0, sizeof(loads));
    memset(stores, 0, sizeof(stores));
    for (i = 0; i < sizeof(flags) / sizeof(flags[0]); i++) {
        *flags[i] = next_random(2);
    }
    host.supports_amd_shader_explicit_vertex_parameter = weights == 1;
    host.supports_fragment_shader_barycentric = weights == 2;
    host.max_viewport_width = host.max_viewport_height = 16384;
    host.sparse_page_shift = 14;
    host.supported_spirv = 0x00010600;
    shader.shader_stage = shader_stage;
    shader.hardware_stage = hardware_stage;
    shader.first_binding = next_random(9);
    shader.first_buffer = next_random(48);
    shader.knows_scale = (int)next_random(2);
    shader.denorm_modes[0] = (uint8_t)(next_random(2) * 3);
    shader.denorm_modes[1] = (uint8_t)(next_random(2) * 3);
    shader.round_modes[0] = (uint8_t)(next_random(2) * 3);
    shader.round_modes[1] = (uint8_t)(next_random(2) * 3);
    ir_inst_pool_reset(&pool);
    block = ir_block_new(&pool);
    place.block = block;
    place.before = &block->inst_list;
    ir_make_0(place, DXIL_IR_OP_Prologue);
    sum = ir_value(IR_VALUE_F32, 0x3F800000u);
}

static void add(ir_value_t value) {
    if (ir_value_type_of(value) == IR_VALUE_U32) {
        value = ir_make_1(place, DXIL_IR_OP_BitCastF32U32, value);
    } else if (ir_value_type_of(value) == IR_VALUE_U1) {
        value = ir_make_select(place, value, sum, ir_value(IR_VALUE_F32, 0));
    }
    sum = ir_make_2(place, DXIL_IR_OP_FPAdd32, sum, value);
}

static void get_floats(uint32_t attribute, uint32_t count, uint32_t vertex) {
    uint32_t i;

    for (i = 0; i < count; i++) {
        add(ir_make_3(place, DXIL_IR_OP_GetAttribute, ir_value(IR_VALUE_ATTRIBUTE, attribute),
                      ir_value_u32(i), ir_value_u32(vertex)));
    }
}

static void get_word(uint32_t attribute, uint32_t component) {
    add(ir_make_attribute_u32(place, attribute, component));
}

static void get_condition(uint32_t attribute) {
    add(ir_make_2(place, DXIL_IR_OP_GetAttributeU1, ir_value(IR_VALUE_ATTRIBUTE, attribute),
                  ir_value_u32(0)));
}

static void set(uint32_t attribute, uint32_t count) {
    uint32_t i;

    for (i = 0; i < count; i++) {
        ir_make_3(place, DXIL_IR_OP_SetAttribute, ir_value(IR_VALUE_ATTRIBUTE, attribute), sum,
                  ir_value_u32(i));
    }
}

/* Every variable at a location, or that the hardware reads, is written, and of the clip distances
 * handed on none but the four there are; both targets of dual source blending are the first; and
 * the last binding is where it should be */
static void check_outputs(const uint32_t* words, size_t count, const char* name) {
    static uint8_t is_output[IDS_MAX];
    static uint8_t is_written[IDS_MAX];
    static uint8_t is_located[IDS_MAX];
    static uint32_t numbers[IDS_MAX];
    uint32_t last_binding = shader.first_binding + shader.buffer_count + shader.sampler_count;
    uint32_t found_binding = 0;
    size_t at;
    uint32_t i;

    memset(is_output, 0, sizeof(is_output));
    memset(is_written, 0, sizeof(is_written));
    memset(is_located, 0, sizeof(is_located));
    for (i = 0; i < shader.image_count; i++) {
        last_binding += shader.images[i].binding_count;
    }
    for (at = 5; at < count; at += words[at] >> 16) {
        const uint32_t op = words[at] & 0xFFFF;

        if (op == SpvOpDecorate && words[at + 2] == SpvDecorationBinding) {
            found_binding = words[at + 3] + 1 > found_binding ? words[at + 3] + 1 : found_binding;
        } else if (op == SpvOpDecorate && words[at + 2] == SpvDecorationLocation) {
            is_located[words[at + 1]] = (uint8_t)(1 + words[at + 3]);
        } else if (op == SpvOpConstant) {
            numbers[words[at + 2]] = words[at + 3];
        } else if (op == SpvOpVariable && words[at + 3] == SpvStorageClassOutput) {
            is_output[words[at + 2]] = 1;
            if (shader.has_dual_source && is_located[words[at + 2]] > 1) {
                printf("spirv_shader_test: %s: a second source at a location of its own\n", name);
                failures++;
            }
        } else if (op == SpvOpAccessChain) {
            is_written[words[at + 3]] = 1;
            if (shader.shader_stage != GCN_STAGE_HULL && is_output[words[at + 3]] &&
                is_located[words[at + 3]] && words[at] >> 16 == 5 && numbers[words[at + 4]] > 3) {
                printf("spirv_shader_test: %s: component %u of four\n", name,
                       numbers[words[at + 4]]);
                failures++;
            }
        } else if (op == SpvOpStore) {
            is_written[words[at + 1]] = 1;
        }
    }
    if (found_binding && found_binding + (shader.sampler_count ? 0 : 1) < last_binding) {
        printf("spirv_shader_test: %s: %u bindings, not %u\n", name, found_binding, last_binding);
        failures++;
    }
    for (i = 0; i < IDS_MAX; i++) {
        if (is_output[i] && !is_written[i]) {
            printf("spirv_shader_test: %s: output %u is never written\n", name, i);
            failures++;
        }
    }
}

static void finish(const char* name) {
    static ir_syntax_node_t nodes[2];
    spirv_program_t program;
    ir_usage_t usage;
    size_t count = 0;
    const uint32_t* words;

    ir_make_0(place, DXIL_IR_OP_Epilogue);
    memset(&usage, 0, sizeof(usage));
    usage.loads = loads;
    usage.stores = stores;
    ir_collect_usage(&block, 1, &usage);
    shader.usage_bits = usage.bits;
    shader.shared_types = usage.shared_types;
    shader.patches_used = usage.patches;
    shader.reads_game_memory = (usage.bits & IR_USES_GAME_MEMORY) != 0;
    shader.loads = loads;
    shader.stores = stores;
    nodes[0].type = DXIL_IR_NODE_BLOCK;
    nodes[0].data.block = block;
    nodes[1].type = DXIL_IR_NODE_RETURN;
    program.nodes = nodes;
    program.blocks = &block;
    program.node_count = 2;
    program.block_count = 1;
    module.names = next_random(2);
    words = spirv_write_shader(&module, &host, &shader, &program, &count);
    check(words, count, name);
    check_outputs(words, count, name);
}

static void test_vertices(int is_local) {
    static const uint8_t parameters[3] = {0, 2, 5};
    uint32_t i;

    begin(GCN_STAGE_VERTEX, is_local ? SPIRV_HARDWARE_LOCAL : SPIRV_HARDWARE_VERTEX);
    shader.input_count = 3;
    shader.input_formats[0] = IR_NUMBER_UINT;
    shader.input_formats[1] = IR_NUMBER_SINT;
    shader.is_input_by_instance[1] = 1;
    get_word(IR_ATTRIBUTE_VERTEX_ID, 0);
    get_word(IR_ATTRIBUTE_INSTANCE_ID, 0);
    get_word(IR_ATTRIBUTE_BASE_VERTEX, 0);
    get_word(IR_ATTRIBUTE_BASE_INSTANCE, 0);
    for (i = 0; i < 3; i++) {
        get_floats(IR_ATTRIBUTE_PARAMETER_0 + i, 4, 0);
        set(IR_ATTRIBUTE_PARAMETER_0 + parameters[i], 4);
    }
    set(IR_ATTRIBUTE_POSITION_0, 4);
    if (is_local) {
        shader.vertex_outputs = 6;
    } else {
        set(IR_ATTRIBUTE_CLIP_DISTANCE, 6);
        set(IR_ATTRIBUTE_POINT_SIZE, 1);
        set(IR_ATTRIBUTE_RENDER_TARGET_INDEX, 1);
        shader.has_wide_depth = next_random(2);
        shader.has_window_places = next_random(2);
        shader.stores_positions = next_random(2);
        if (!shader.has_window_places) {
            set(IR_ATTRIBUTE_VIEWPORT_INDEX, 1);
        }
    }
    finish(is_local ? "stage_local" : "stage_vertex");
}

static void test_pixels(void) {
    static const uint8_t formats[5] = {IR_NUMBER_UNORM, IR_NUMBER_UINT, IR_NUMBER_SINT,
                                       IR_NUMBER_FLOAT, IR_NUMBER_SNORM};
    int has_weights;
    uint32_t i;

    begin(GCN_STAGE_PIXEL, SPIRV_HARDWARE_PIXEL);
    has_weights = host.supports_amd_shader_explicit_vertex_parameter ||
                  host.supports_fragment_shader_barycentric;
    shader.reads_clip_distances = next_random(2);
    shader.input_count = 6 + (shader.reads_clip_distances ? 1 : 0);
    shader.inputs = inputs;
    shader.input_qualifiers = (const uint8_t(*)[2])qualifiers;
    shader.may_be_tested_before = 1;
    memset(qualifiers, 0, sizeof(qualifiers));
    for (i = 0; i < 6; i++) {
        inputs[i] = (uint16_t)(5 - i);
        qualifiers[i][0] = GCN_QUALIFIER_SMOOTH;
    }
    qualifiers[1][0] = GCN_QUALIFIER_NO_PERSPECTIVE;
    qualifiers[1][1] = GCN_QUALIFIER_CENTROID;
    qualifiers[2][0] = GCN_QUALIFIER_FLAT;
    qualifiers[3][1] = GCN_QUALIFIER_SAMPLE;
    if (has_weights) {
        qualifiers[4][0] = GCN_QUALIFIER_PER_VERTEX;
        for (i = 0; i < 7; i++) {
            if (next_random(2)) {
                get_floats(IR_ATTRIBUTE_BARYCENTRIC_NO_PERSPECTIVE + i, i == 6 ? 3 : 2, 0);
            }
        }
        get_floats(IR_ATTRIBUTE_PARAMETER_0 + 4, 4, 2);
    }
    inputs[5] = GCN_INPUT_IS_DEFAULT;
    shader.pixel_registers = 0x11;
    for (i = 0; i < shader.input_count; i++) {
        if (i != 4 && i != 5) {
            get_floats(IR_ATTRIBUTE_PARAMETER_0 + i, 4, 0);
        }
    }
    get_floats(IR_ATTRIBUTE_PIXEL_PLACE, 4, 0);
    get_condition(IR_ATTRIBUTE_IS_FRONT_FACE);
    get_condition(IR_ATTRIBUTE_IS_HELPER);
    if (next_random(4) == 0) {
        get_word(IR_ATTRIBUTE_SAMPLE_INDEX, 0);
    }
    get_word(IR_ATTRIBUTE_SAMPLE_MASK, 0);
    get_word(IR_ATTRIBUTE_RENDER_TARGET_INDEX, 0);
    get_word(IR_ATTRIBUTE_SUBGROUP_LT_MASK, 1);
    ir_make_1(place, DXIL_IR_OP_DiscardCond,
              ir_make_2(place, DXIL_IR_OP_FPOrdLessThan32, sum, ir_value(IR_VALUE_F32, 0)));
    shader.has_dual_source = next_random(4) == 0;
    shader.squared_targets = 1;
    for (i = 0; i < (shader.has_dual_source ? 2u : 5u); i++) {
        shader.target_formats[i] = shader.has_dual_source ? IR_NUMBER_UNORM : formats[i];
        set(IR_ATTRIBUTE_RENDER_TARGET_0 + i, 4);
    }
    set(IR_ATTRIBUTE_DEPTH, 1);
    set(IR_ATTRIBUTE_SAMPLE_MASK, 1);
    set(IR_ATTRIBUTE_STENCIL_REFERENCE, 1);
    finish("stage_pixel");
}

static void test_hull(void) {
    ir_value_t point;
    uint32_t i;

    begin(GCN_STAGE_HULL, SPIRV_HARDWARE_HULL);
    shader.vertex_inputs = 3;
    shader.vertex_outputs = 2;
    shader.point_count = 4;
    shader.is_one_thread = next_random(2);
    get_word(IR_ATTRIBUTE_PRIMITIVE_ID, 0);
    get_word(IR_ATTRIBUTE_PACKED_HULL_INVOCATION, 0);
    get_word(IR_ATTRIBUTE_PATCH_VERTICES, 0);
    point = ir_make_attribute_u32(place, IR_ATTRIBUTE_INVOCATION_ID, 0);
    add(ir_make_3(place, DXIL_IR_OP_GetTessGenericAttribute, point, ir_value_u32(2),
                  ir_value_u32(3)));
    ir_make_3(place, DXIL_IR_OP_SetTcsGenericAttribute, sum, ir_value_u32(1), ir_value_u32(2));
    add(ir_make_3(place, DXIL_IR_OP_ReadTcsGenericOuputAttribute, ir_value_u32(0), ir_value_u32(1),
                  ir_value_u32(2)));
    for (i = 0; i < 6; i++) {
        ir_make_2(place, DXIL_IR_OP_SetPatch, ir_value(IR_VALUE_PATCH, i), sum);
    }
    ir_make_2(place, DXIL_IR_OP_SetPatch, ir_value(IR_VALUE_PATCH, IR_PATCH_COMPONENT_0 + 9), sum);
    add(ir_make_1(place, DXIL_IR_OP_GetPatch, ir_value(IR_VALUE_PATCH, IR_PATCH_COMPONENT_0 + 9)));
    ir_make_2(place, DXIL_IR_OP_SetPatch, ir_value(IR_VALUE_PATCH, IR_PATCH_COMPONENT_0 + 30), sum);
    finish("stage_hull");
}

static void test_domain(void) {
    begin(GCN_STAGE_DOMAIN, SPIRV_HARDWARE_VERTEX);
    shader.vertex_inputs = 2;
    shader.tess_type = (uint8_t)next_random(3);
    shader.tess_partitioning = (uint8_t)next_random(4);
    shader.tess_topology = (uint8_t)next_random(4);
    shader.has_wide_depth = 1;
    get_floats(IR_ATTRIBUTE_TESS_POINT_U, 1, 0);
    get_floats(IR_ATTRIBUTE_TESS_POINT_V, 1, 0);
    get_word(IR_ATTRIBUTE_PRIMITIVE_ID, 0);
    add(ir_make_3(place, DXIL_IR_OP_GetTessGenericAttribute, ir_value_u32(3), ir_value_u32(1),
                  ir_value_u32(0)));
    add(ir_make_1(place, DXIL_IR_OP_GetPatch, ir_value(IR_VALUE_PATCH, IR_PATCH_COMPONENT_0 + 5)));
    set(IR_ATTRIBUTE_POSITION_0, 4);
    set(IR_ATTRIBUTE_CLIP_DISTANCE, 6);
    set(IR_ATTRIBUTE_PARAMETER_0 + 3, 4);
    finish("stage_domain");
}

static void test_geometry(void) {
    static const uint8_t types[9] = {1, 2, 3, 4, 6, 10, 11, 12, 13};

    begin(GCN_STAGE_GEOMETRY, SPIRV_HARDWARE_GEOMETRY);
    shader.vertex_inputs = 2;
    shader.vertex_outputs = 1;
    shader.point_count = 3;
    shader.run_count = 2;
    shader.input_primitive = types[next_random(9)];
    shader.output_primitive = (uint8_t)next_random(3);
    get_word(IR_ATTRIBUTE_PRIMITIVE_ID, 0);
    get_floats(IR_ATTRIBUTE_POSITION_0, 4, 0);
    get_floats(IR_ATTRIBUTE_PARAMETER_0 + 1, 4, 0);
    set(IR_ATTRIBUTE_POSITION_0, 4);
    set(IR_ATTRIBUTE_PARAMETER_0, 4);
    set(IR_ATTRIBUTE_RENDER_TARGET_INDEX, 1);
    set(IR_ATTRIBUTE_VIEWPORT_INDEX, 1);
    ir_make_0(place, DXIL_IR_OP_EmitVertex);
    ir_make_0(place, DXIL_IR_OP_EmitPrimitive);
    finish("stage_geometry");
}

static void test_compute(void) {
    static spirv_buffer_use_t buffers[5];
    static spirv_image_use_t images[4];
    uint32_t i;

    begin(GCN_STAGE_COMPUTE, SPIRV_HARDWARE_COMPUTE);
    for (i = 0; i < 3; i++) {
        shader.group_size[i] = 4;
        get_word(IR_ATTRIBUTE_WORKGROUP_ID, i);
        get_word(IR_ATTRIBUTE_LOCAL_INVOCATION_ID, i);
    }
    get_word(IR_ATTRIBUTE_WORKGROUP_INDEX, 0);
    get_word(IR_ATTRIBUTE_LOCAL_INVOCATION_INDEX, 0);
    shader.shared_bytes = 1021;
    add(ir_make_1(place, DXIL_IR_OP_LoadSharedU32, ir_value_u32(8)));
    if (host.supports_workgroup_explicit_memory_layout) {
        ir_make_2(place, DXIL_IR_OP_WriteSharedU16, ir_value_u32(6), ir_value(IR_VALUE_U16, 3));
    }
    memset(buffers, 0, sizeof(buffers));
    buffers[0].used_types = IR_VALUE_U32 | IR_VALUE_F32 | IR_VALUE_U8 | IR_VALUE_U16 | IR_VALUE_U64;
    buffers[0].is_written = buffers[0].is_coherent = 1;
    buffers[1].used_types = IR_VALUE_F32;
    buffers[2].used_types = IR_VALUE_U32;
    buffers[2].buffer_kind = GCN_BUFFER_USER_DATA;
    buffers[3].used_types = IR_VALUE_U64;
    buffers[3].buffer_kind = GCN_BUFFER_PAGE_TABLE;
    buffers[4].used_types = IR_VALUE_U32;
    buffers[4].buffer_kind = GCN_BUFFER_FAULTS;
    buffers[4].is_written = 1;
    shader.buffers = buffers;
    shader.buffer_count = 5;
    add(ir_make_2(place, DXIL_IR_OP_LoadBufferF32, ir_value_u32(0), ir_value_u32(3)));
    add(ir_make_2(place, DXIL_IR_OP_LoadBufferF32, ir_value_u32(1), ir_value_u32(3)));
    ir_make_3(place, DXIL_IR_OP_StoreBufferF32, ir_value_u32(0), ir_value_u32(5), sum);
    add(ir_make_2(place, DXIL_IR_OP_ReadConst, ir_make_0(place, DXIL_IR_OP_UndefU32x2),
                  ir_make_attribute_u32(place, IR_ATTRIBUTE_LOCAL_INVOCATION_INDEX, 0)));
    memset(images, 0, sizeof(images));
    for (i = 0; i < 4; i++) {
        images[i].view_type = i == 3 ? IR_IMAGE_3D : IR_IMAGE_2D_ARRAY;
        images[i].data_format = IR_FORMAT_32;
        images[i].number_format = i == 1 ? IR_NUMBER_SINT : IR_NUMBER_FLOAT;
        images[i].is_storage = i != 0;
        images[i].is_atomic = i == 2;
        images[i].is_raw = i == 2;
        images[i].has_level_views = i == 3;
        images[i].binding_count = i == 3 ? 5 : 1;
    }
    shader.images = images;
    shader.image_count = 4;
    shader.sampler_count = 2;
    finish("stage_compute");
}

/* --- The stand-ins, run --- */

#define CELLS 8192

typedef struct cell_value {
    uint32_t v[4];
} cell_value_t;

static const uint32_t* made_at[IDS_MAX]; /* where each type and constant is made */
static cell_value_t values[IDS_MAX];     /* a variable's, or a pointer's, is its first cell */
static uint32_t cells[CELLS];
static uint32_t is_dropped;

static float as_float(uint32_t bits) {
    float number;

    memcpy(&number, &bits, 4);
    return number;
}

static uint32_t as_bits(float number) {
    uint32_t bits;

    memcpy(&bits, &number, 4);
    return bits;
}

static uint32_t cells_of(uint32_t type) {
    const uint32_t* const words = made_at[type];
    uint32_t count = 0;
    uint32_t i;

    switch (words[0] & 0xFFFF) {
    case SpvOpTypeVector:
        return words[3];
    case SpvOpTypeArray:
        return cells_of(words[2]) * values[words[3]].v[0];
    case SpvOpTypeRuntimeArray:
        return cells_of(words[2]) * 64;
    case SpvOpTypeStruct:
        for (i = 2; i < words[0] >> 16; i++) {
            count += cells_of(words[i]);
        }
        return count;
    default:
        return 1;
    }
}

static uint32_t run_part(uint32_t op, uint32_t a, uint32_t b, uint32_t c) {
    switch (op) {
    case SpvOpBitcast:
        return a;
    case SpvOpIAdd:
        return a + b;
    case SpvOpIMul:
        return a * b;
    case SpvOpBitFieldUExtract:
        return a >> b & ((1u << c) - 1);
    case SpvOpUMod:
        return a % b;
    case SpvOpIEqual:
        return a == b;
    case SpvOpShiftLeftLogical:
        return a << b;
    case SpvOpShiftRightLogical:
        return a >> b;
    case SpvOpBitwiseAnd:
    case SpvOpLogicalAnd:
        return a & b;
    case SpvOpLogicalOr:
        return a | b;
    case SpvOpFAdd:
        return as_bits(as_float(a) + as_float(b));
    case SpvOpFOrdEqual:
        return as_float(a) == as_float(b);
    case SpvOpFOrdLessThan:
        return as_float(a) < as_float(b);
    case SpvOpConvertFToU:
        return (uint32_t)as_float(a);
    case SpvOpSelect:
        return a ? b : c;
    default:
        printf("spirv_shader_test: opcode %u was written\n", op);
        exit(1);
    }
}

/* Where each variable is: by its location, or behind those by the built-in it is */
static uint32_t variable_at[2][256];

static void run(const uint32_t* words, size_t count) {
    uint32_t next_cell = 0;
    uint32_t skip_to = 0;
    size_t at;
    uint32_t i;
    uint32_t k;

    is_dropped = 0;
    for (at = 5; at < count; at += words[at] >> 16) {
        const uint32_t* const inst = &words[at];
        const uint32_t length = inst[0] >> 16;
        const uint32_t op = inst[0] & 0xFFFF;
        cell_value_t out;

        if (skip_to && !(op == SpvOpLabel && inst[1] == skip_to)) {
            continue;
        }
        memset(&out, 0, sizeof(out));
        switch (op) {
        case SpvOpTypeVoid:
        case SpvOpTypeBool:
        case SpvOpTypeInt:
        case SpvOpTypeFloat:
        case SpvOpTypeVector:
        case SpvOpTypeArray:
        case SpvOpTypeRuntimeArray:
        case SpvOpTypeStruct:
        case SpvOpTypePointer:
        case SpvOpTypeFunction:
            made_at[inst[1]] = inst;
            continue;
        case SpvOpConstant:
            values[inst[2]].v[0] = inst[3];
            continue;
        case SpvOpConstantComposite:
            for (i = 3; i < length; i++) {
                values[inst[2]].v[i - 3] = values[inst[i]].v[0];
            }
            continue;
        case SpvOpVariable:
            values[inst[2]].v[0] = next_cell;
            next_cell += cells_of(made_at[inst[1]][3]);
            made_at[inst[2]] = made_at[inst[1]];
            continue;
        case SpvOpLabel:
            skip_to = 0;
            continue;
        case SpvOpBranchConditional:
            skip_to = values[inst[1]].v[0] ? inst[2] : inst[3];
            continue;
        case SpvOpDemoteToHelperInvocation:
            is_dropped = 1;
            continue;
        case SpvOpStore:
            for (k = 0; k < 4 && k < cells_of(made_at[inst[1]][3]); k++) {
                cells[values[inst[1]].v[0] + k] = values[inst[2]].v[k];
            }
            continue;
        case SpvOpLoad:
            memcpy(&out, &cells[values[inst[3]].v[0]], cells_of(inst[1]) * 4);
            break;
        case SpvOpAccessChain: {
            uint32_t type = made_at[inst[3]][3];

            out.v[0] = values[inst[3]].v[0];
            for (i = 4; i < length; i++) {
                type = made_at[type][2];
                out.v[0] += values[inst[i]].v[0] * cells_of(type);
            }
            made_at[inst[2]] = made_at[inst[1]];
            break;
        }
        case SpvOpCompositeExtract:
            out.v[0] = values[inst[3]].v[inst[4]];
            break;
        case SpvOpVectorTimesScalar:
            for (k = 0; k < 4; k++) {
                out.v[k] = as_bits(as_float(values[inst[3]].v[k]) * as_float(values[inst[4]].v[0]));
            }
            break;
        case SpvOpAny:
            out.v[0] = values[inst[3]].v[0] | values[inst[3]].v[1] | values[inst[3]].v[2] |
                       values[inst[3]].v[3];
            break;
        default:
            if (op < SpvOpVectorExtractDynamic || op == SpvOpDecorate ||
                op == SpvOpMemberDecorate || op == SpvOpFunction || op == SpvOpFunctionEnd ||
                op == SpvOpReturn || op == SpvOpSelectionMerge || op == SpvOpBranch) {
                continue;
            }
            for (k = 0; k < cells_of(inst[1]); k++) {
                /* (one condition for all of a vector) */
                const uint32_t first = op == SpvOpSelect ? 0 : k;

                out.v[k] =
                    run_part(op, values[inst[3]].v[first], length > 4 ? values[inst[4]].v[k] : 0,
                             length > 5 ? values[inst[5]].v[k] : 0);
            }
            break;
        }
        values[inst[2]] = out;
    }
}

/* Finds the variables, before anything is run: their cells are given in order */
static void find_variables(const uint32_t* words, size_t count) {
    static uint8_t mark[IDS_MAX];
    size_t at;

    memset(cells, 0, sizeof(cells));
    run(words, count); /* (for the places alone) */
    memset(mark, 0, sizeof(mark));
    memset(variable_at, 0xFF, sizeof(variable_at));
    for (at = 5; at < count; at += words[at] >> 16) {
        const uint32_t* const inst = &words[at];

        if ((inst[0] & 0xFFFF) == SpvOpDecorate && inst[0] >> 16 == 4 &&
            (inst[2] == SpvDecorationLocation || inst[2] == SpvDecorationBuiltIn)) {
            mark[inst[1]] = (uint8_t)(1 + inst[3] + (inst[2] == SpvDecorationBuiltIn ? 100 : 0));
        }
        if ((inst[0] & 0xFFFF) == SpvOpVariable) {
            const uint32_t is_output = inst[3] == SpvStorageClassOutput;

            /* The positions are the one that is neither */
            variable_at[is_output][mark[inst[2]] ? mark[inst[2]] - 1 : 255] = values[inst[2]].v[0];
        }
    }
}

#define BUILTIN(name) (100 + SpvBuiltIn##name)
#define POSITIONS 255

static float cell_float(uint32_t cell) {
    return as_float(cells[cell]);
}

/* A patch of @point_count points, at @corners, goes through both shaders: what comes out has to
 * be the four of @want, in rows, with the parameters that go with them */
static void check_patch(enum spirv_patch_shader which, float (*corners)[2], uint32_t point_count,
                        int has_clip_distances) {
    static const uint16_t given[5] = {3, 0, 3, GCN_INPUT_IS_DEFAULT | 7,
                                      GCN_INPUT_IS_DEFAULT | GCN_INPUT_IS_FLAT | 9};
    static const uint8_t locations[5] = {0, 0, 3, 9, 0};
    static uint32_t hull[8192];
    static uint32_t domain[8192];
    size_t hull_count = 0;
    size_t domain_count = 0;
    float out[4][4][4]; /* by point: the position and three parameters */
    uint32_t wheres[5];
    uint32_t place_count = 0;
    const uint32_t* words;
    uint32_t i;
    uint32_t k;
    uint32_t c;

    words = spirv_write_patch_shader(&module, which, given, 5, has_clip_distances, &hull_count);
    memcpy(hull, words, hull_count * 4);
    check(hull, hull_count, which == SPIRV_PATCH_QUAD_HULL ? "patch_quad" : "patch_rectangle");
    words = spirv_write_patch_shader(&module, SPIRV_PATCH_DOMAIN, given, 5, has_clip_distances,
                                     &domain_count);
    memcpy(domain, words, domain_count * 4);
    check(domain, domain_count, "patch_domain");

    wheres[place_count++] = POSITIONS;
    if (has_clip_distances) {
        wheres[place_count++] = 0;
    }
    for (i = 1; i < 4; i++) {
        wheres[place_count++] = locations[i] + (has_clip_distances ? 1u : 0u);
    }
    find_variables(hull, hull_count);
    for (k = 0; k < place_count; k++) {
        C_ASSERT(variable_at[0][wheres[k]] != 0xFFFFFFFFu, "check_patch");
        for (i = 0; i < point_count; i++) {
            for (c = 0; c < 4; c++) {
                const float number = k ? corners[i][0] * (float)k + corners[i][1] * (float)c + 1
                                     : c < 2 ? corners[i][c]
                                             : (float)c;

                cells[variable_at[0][wheres[k]] + i * 4 + c] = as_bits(number);
            }
        }
    }
    for (i = 0; i < 4; i++) {
        cells[variable_at[0][BUILTIN(InvocationId)]] = i;
        run(hull, hull_count);
    }
    for (i = 0; i < 6; i++) {
        const uint32_t level = i < 4 ? variable_at[1][BUILTIN(TessLevelOuter)] + i
                                     : variable_at[1][BUILTIN(TessLevelInner)] + i - 4;

        failures += cell_float(level) != 1.0f;
    }
    {
        static float points[5][16];

        for (k = 0; k < place_count; k++) {
            memcpy(points[k], &cells[variable_at[1][wheres[k]]], sizeof(points[k]));
        }
        find_variables(domain, domain_count);
        for (k = 0; k < place_count; k++) {
            memcpy(&cells[variable_at[0][wheres[k]]], points[k], sizeof(points[k]));
        }
    }
    for (i = 0; i < 4; i++) {
        const float x = (float)(i & 1);
        const float y = (float)(i >> 1);

        cells[variable_at[0][BUILTIN(TessCoord)]] = as_bits(x);
        cells[variable_at[0][BUILTIN(TessCoord)] + 1] = as_bits(y);
        run(domain, domain_count);
        for (k = 0; k < place_count && k < 4; k++) {
            memcpy(out[i][k], &cells[variable_at[1][wheres[k]]], sizeof(out[i][k]));
        }
    }
    /* The four are a parallelogram in rows, each corner given is one of them, and the parameters
     * are where they were given for the corner */
    for (c = 0; c < 2; c++) {
        if (fabs(out[1][0][c] - out[0][0][c] - (out[3][0][c] - out[2][0][c])) > 1e-4) {
            printf("spirv_shader_test: the corners are not in rows\n");
            failures++;
        }
    }
    for (i = 0; i < point_count; i++) {
        for (k = 0; k < 4 && (fabs(out[k][0][0] - corners[i][0]) > 1e-4 ||
                              fabs(out[k][0][1] - corners[i][1]) > 1e-4);
             k++) {
        }
        if (k == 4) {
            printf("spirv_shader_test: corner %u is not there\n", i);
            failures++;
        }
    }
    for (i = 0; i < 4; i++) {
        for (k = 1; k < 4 && k < place_count; k++) {
            for (c = 0; c < 4; c++) {
                const float want = out[i][0][0] * (float)k + out[i][0][1] * (float)c + 1;

                if (fabs(out[i][k][c] - want) > 1e-3) {
                    printf("spirv_shader_test: parameter %u.%u of corner %u is %f, not %f\n", k, c,
                           i, out[i][k][c], want);
                    failures++;
                    return;
                }
            }
        }
        failures += out[i][0][2] != 2.0f || out[i][0][3] != 3.0f;
    }
}

static void test_patches(void) {
    uint32_t round;
    uint32_t i;

    for (round = 0; round < 12; round++) {
        const float left = -0.5f - (float)round / 16;
        const float right = 0.25f + (float)round / 8;
        const float top = -0.75f;
        const float bottom = 0.5f + (float)round / 32;
        float around[4][2];
        float corners[4][2];

        around[0][0] = around[3][0] = left;
        around[1][0] = around[2][0] = right;
        around[0][1] = around[1][1] = top;
        around[2][1] = around[3][1] = bottom;
        for (i = 0; i < 4; i++) {
            /* From any corner on, either way around */
            const uint32_t from = (round + (round & 4 ? 4 - i : i)) % 4;

            corners[i][0] = around[from][0];
            corners[i][1] = around[from][1];
        }
        check_patch(SPIRV_PATCH_QUAD_HULL, corners, 4, round & 1);
        /* The right angle first, second or last of the three */
        if (round % 3) {
            float corner[2];

            memcpy(corner, corners[1], sizeof(corner));
            memcpy(corners[1], corners[round % 3 == 1 ? 0 : 2], sizeof(corner));
            memcpy(corners[round % 3 == 1 ? 0 : 2], corner, sizeof(corner));
        }
        check_patch(SPIRV_PATCH_RECTANGLE_HULL, corners, 3, round & 1);
    }
}

/* A shader that keeps the number of its group among all of them, behind a buffer's offset, with
 * shared memory of a size that is no whole number of words */
static void test_group(void) {
    static uint32_t kept[8192];
    static spirv_buffer_use_t buffer;
    size_t at;
    size_t count;
    uint32_t round;
    uint32_t group;
    uint32_t dispatch;
    uint32_t push = 0;
    uint32_t buffer_cell = 0;
    uint32_t lengths = 0;

    begin(GCN_STAGE_COMPUTE, SPIRV_HARDWARE_COMPUTE);
    host.needs_buffer_offsets = 1;
    shader.first_binding = 3;
    shader.first_buffer = 0;
    shader.group_size[0] = shader.group_size[1] = shader.group_size[2] = 1;
    shader.shared_bytes = 1021;
    buffer.used_types = IR_VALUE_U32;
    buffer.is_written = 1;
    shader.buffers = &buffer;
    shader.buffer_count = 1;
    add(ir_make_1(place, DXIL_IR_OP_LoadSharedU32, ir_value_u32(8)));
    ir_make_3(place, DXIL_IR_OP_StoreBufferU32, ir_value_u32(0), ir_value_u32(5),
              ir_make_attribute_u32(place, IR_ATTRIBUTE_WORKGROUP_INDEX, 0));
    finish("group_number");
    /* As it was written for spirv-val */
    {
        char text[512];
        FILE* file;

        sprintf(text, "%.200s/group_number.spv", folder);
        file = fopen(text, "rb");
        count = file ? fread(kept, 4, 8192, file) : 0;
        if (file) {
            fclose(file);
        }
    }
    find_variables(kept, count);
    for (at = 5; at < count; at += kept[at] >> 16) {
        if ((kept[at] & 0xFFFF) == SpvOpVariable) {
            if (kept[at + 3] == SpvStorageClassPushConstant) {
                push = values[kept[at + 2]].v[0];
            } else if (kept[at + 3] == SpvStorageClassStorageBuffer) {
                buffer_cell = values[kept[at + 2]].v[0];
            } else if (kept[at + 3] == SpvStorageClassWorkgroup) {
                lengths = cells_of(made_at[kept[at + 1]][3]);
            }
        }
    }
    group = variable_at[0][BUILTIN(WorkgroupId)];
    dispatch = variable_at[0][BUILTIN(NumWorkgroups)];
    for (round = 0; round < 8; round++) {
        uint32_t i;
        uint32_t want;

        memset(cells, 0, sizeof(cells));
        for (i = 0; i < 3; i++) {
            cells[dispatch + i] = 3 + next_random(9);
            cells[group + i] = next_random(cells[dispatch + i]);
        }
        cells[push + 4] = 12; /* bytes */
        want = cells[group] +
               cells[dispatch] * (cells[group + 1] + cells[dispatch + 1] * cells[group + 2]);
        run(kept, count);
        if (cells[buffer_cell + 5 + 3] != want || lengths != 256) {
            printf("spirv_shader_test: group %u at its place, not %u, and %u words shared\n",
                   cells[buffer_cell + 5 + 3], want, lengths);
            failures++;
            return;
        }
    }
}

static void test_clip_shader(void) {
    size_t count = 0;
    const uint32_t* const words = spirv_write_clip_shader(&module, &count);
    uint32_t i;

    check(words, count, "clip_distances");
    find_variables(words, count);
    for (i = 0; i < 16; i++) {
        uint32_t k;

        for (k = 0; k < 4; k++) {
            cells[variable_at[0][0] + k] = as_bits(i >> k & 1 ? -0.5f : (float)k);
        }
        run(words, count);
        if (is_dropped != (i != 0)) {
            printf("spirv_shader_test: clip distances %u: %s\n", i,
                   is_dropped ? "dropped" : "kept");
            failures++;
        }
    }
}

int main(int argc, char** argv) {
    uint32_t round;

    folder = argc > 1 ? argv[1] : ".";
    spv_module_init(&module, spv_module_heap_grow, NULL);
    for (round = 0; round < 60 && !failures; round++) {
        test_pixels(); /* (there is the most to them) */
    }
    for (round = 0; round < 12 && !failures; round++) {
        test_vertices(0);
        test_vertices(1);
        test_hull();
        test_domain();
        test_geometry();
        test_compute();
    }
    test_patches();
    test_group();
    test_clip_shader();
    spv_module_free(&module);
    ir_inst_pool_free(&pool);
    if (failures) {
        printf("spirv_shader_test: %d failed\n", failures);
        return 1;
    }
    printf("spirv_shader_test: ok\n");
    return 0;
}
