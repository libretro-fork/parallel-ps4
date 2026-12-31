/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "video_core/amdgpu/stage_registers.h"

#include <string.h>

#include "shader_recompiler/frontend/translate/gcn_translate.h"
#include "shader_recompiler/ir/passes/resources.h"
#include "shader_recompiler/ir/passes/stages.h"
#include "video_core/amdgpu/blend.h"
#include "video_core/amdgpu/liverpool_values.h"
#include "video_core/amdgpu/registers.h"

#define BITS(word, shift, count) ((word) >> (shift) & (((uint32_t)1 << (count)) - 1u))
#define BIT(word, shift) ((word) >> (shift) & 1u)

/* What a program's settings say of every stage's */
static void stage_props(gcn_stage_props_t* props, uint32_t resources_1, uint32_t resources_2) {
    /* They are given out by fours, and nought is the first four. (256 of them are 0 here.) */
    props->num_allocated_vgprs = (uint8_t)((BITS(resources_1, 0, 6) + 1u) * 4u);
    props->fp_round_mode32 = (uint8_t)BITS(resources_1, 12, 2);
    props->fp_round_mode16_64 = (uint8_t)BITS(resources_1, 14, 2);
    props->fp_denorm_mode32 = (uint8_t)BITS(resources_1, 16, 2);
    props->fp_denorm_mode16_64 = (uint8_t)BITS(resources_1, 18, 2);
    props->dx10_clamp = (uint8_t)BIT(resources_1, 21);
    props->num_user_data = (uint8_t)BITS(resources_2, 1, 5);
}

static uint32_t stage_program(uint32_t hw_stage) {
    static const uint16_t programs[6] = {AMDGPU_REG_PS_PROGRAM, AMDGPU_REG_VS_PROGRAM,
                                         AMDGPU_REG_GS_PROGRAM, AMDGPU_REG_ES_PROGRAM,
                                         AMDGPU_REG_HS_PROGRAM, AMDGPU_REG_LS_PROGRAM};
    return programs[hw_stage];
}

/* What the components of the positions after the first are (PA_CL_VS_OUT_CNTL): how many of those
 * there are */
static uint32_t stage_outputs(uint32_t control, uint8_t outputs[3][4]) {
    uint32_t count = 0;
    uint32_t i;
    if (BIT(control, 21)) {
        uint8_t* const misc = outputs[count++];
        misc[0] = BIT(control, 16) ? IR_OUTPUT_POINT_SIZE : IR_OUTPUT_NONE;
        misc[1] = BIT(control, 17)   ? IR_OUTPUT_EDGE_FLAG
                  : BIT(control, 25) ? IR_OUTPUT_GS_CUT_FLAG
                                     : IR_OUTPUT_NONE;
        misc[2] = BIT(control, 20)   ? IR_OUTPUT_KILL_FLAG
                  : BIT(control, 18) ? IR_OUTPUT_RENDER_TARGET_INDEX
                                     : IR_OUTPUT_NONE;
        misc[3] = BIT(control, 19) ? IR_OUTPUT_VIEWPORT_INDEX : IR_OUTPUT_NONE;
    }
    /* Then two of clip and cull distances */
    for (i = 0; i < 8u; i++) {
        if (!BIT(control, 22u + i / 4u)) {
            continue;
        }
        outputs[count][i % 4u] = (uint8_t)(BIT(control, i)        ? IR_OUTPUT_CLIP_DISTANCE_0 + i
                                           : BIT(control, 8u + i) ? IR_OUTPUT_CULL_DISTANCE_0 + i
                                                                  : (uint32_t)IR_OUTPUT_NONE);
        count += i % 4u == 3u;
    }
    return count;
}

/* What is done to the position by the last stage before the rasterizer */
typedef struct stage_position {
    uint8_t emulate_depth_negative_one_to_one;
    uint8_t clip_disable;
    uint8_t turn_y;
} stage_position_t;

static stage_position_t stage_position_of(const uint32_t* regs, const amdgpu_stage_host_t* host) {
    const uint32_t clipper = regs[AMDGPU_REG_CLIPPER_CONTROL];
    stage_position_t position;
    float scale = 1.0f;
    if (BIT(regs[AMDGPU_REG_VIEWPORT_CONTROL], 2)) {
        memcpy(&scale, &regs[AMDGPU_REG_VIEWPORTS + 2], sizeof(scale));
    }
    position.emulate_depth_negative_one_to_one = !host->has_depth_clip_control && !BIT(clipper, 19);
    position.clip_disable = BIT(clipper, 16) || regs[AMDGPU_REG_PRIMITIVE_TYPE] ==
                                                    (uint32_t)LIVERPOOL_PRIMITIVE_RECT_LIST;
    /* As amdgpu_viewports has them: with clipping off the viewport is the whole window */
    position.turn_y = host->has_viewport_y_up && (position.clip_disable || scale > 0.0f);
    return position;
}

/* The parameters among @attributes (gcn_info_t's loads or stores), a bit each */
static uint32_t stage_parameters(const uint8_t* attributes) {
    uint32_t bits = 0;
    uint32_t i;
    for (i = 0; i < 32u; i++) {
        bits |= (uint32_t)(attributes[IR_ATTRIBUTE_PARAMETER_0 + i] != 0) << i;
    }
    return bits;
}

/* The parameters of the stage before that a pixel shader with these loads reads: the game says
 * which each of its own is */
static uint32_t stage_pixel_parameters(const uint32_t* regs, const uint8_t* loads) {
    uint32_t bits = 0;
    uint32_t i;
    for (i = 0; i < 32u; i++) {
        if (loads[IR_ATTRIBUTE_PARAMETER_0 + i]) {
            bits |= (uint32_t)1 << BITS(regs[AMDGPU_REG_PS_INPUTS + i], 0, 5);
        }
    }
    return bits;
}

/* The primitive a tessellation's output reaches the geometry shader as */
static uint32_t stage_tessellated(uint32_t topology) {
    return topology == 0   ? LIVERPOOL_PRIMITIVE_POINT_LIST
           : topology == 1 ? LIVERPOOL_PRIMITIVE_LINE_LIST
                           : LIVERPOOL_PRIMITIVE_TRIANGLE_LIST;
}

static void stage_geometry(const uint32_t* regs, const amdgpu_stage_host_t* host,
                           const amdgpu_stage_draw_t* draw, gcn_geometry_info_t* gs) {
    const uint32_t out_primitives = regs[AMDGPU_REG_GS_OUT_PRIMITIVE];
    const uint32_t instances = regs[AMDGPU_REG_GS_INSTANCE_COUNT];
    uint32_t i;
    gs->num_outputs = stage_outputs(regs[AMDGPU_REG_VS_OUTPUT_CONTROL], gs->outputs);
    gs->output_vertices = BITS(regs[AMDGPU_REG_GS_MAX_VERT_OUT], 0, 11);
    gs->num_invocations =
        BITS(instances, 0, 2) && BITS(instances, 2, 6) ? BITS(instances, 2, 6) : 1u;
    gs->in_primitive = regs[AMDGPU_REG_STAGE_ENABLE] == AMDGPU_STAGES_LS_HS_ES_GS
                           ? stage_tessellated(BITS(regs[AMDGPU_REG_TESS_CONFIG], 5, 3))
                           : regs[AMDGPU_REG_PRIMITIVE_TYPE];
    for (i = 0; i < GCN_GEOMETRY_STREAMS; i++) {
        /* (the first's is all of theirs, unless each has its own) */
        gs->out_primitive[i] = BITS(out_primitives, BIT(out_primitives, 27) ? i * 6u : 0u, 6);
    }
    gs->in_vertex_data_size = regs[AMDGPU_REG_ESGS_RING_ITEMSIZE];
    gs->out_vertex_data_size = regs[AMDGPU_REG_GS_VERT_ITEMSIZE];
    gs->gs_scenario = BITS(regs[AMDGPU_REG_GS_MODE], 0, 3);
    if (host->has_stages_meet) {
        /* Both are bound before it. The vertex shader's own: of a tessellation's stages, the
         * last */
        const gcn_info_t* const before = draw->infos[GCN_STAGE_DOMAIN]
                                             ? draw->infos[GCN_STAGE_DOMAIN]
                                             : draw->infos[GCN_STAGE_VERTEX];
        const gcn_info_t* const pixel = draw->infos[GCN_STAGE_PIXEL];
        const stage_position_t position = stage_position_of(regs, host);
        gs->absent_parameters = ~stage_parameters(before->stores);
        gs->extra_parameters = pixel ? stage_pixel_parameters(regs, pixel->loads) : 0;
        gs->emulate_depth_negative_one_to_one = position.emulate_depth_negative_one_to_one;
        gs->clip_disable = position.clip_disable;
        gs->turn_y = position.turn_y;
    }
}

static void stage_hw_vertex(const uint32_t* regs, const amdgpu_stage_host_t* host,
                            gcn_hw_vertex_info_t* vs) {
    const stage_position_t position = stage_position_of(regs, host);
    vs->user_clip_plane_mask = BITS(regs[AMDGPU_REG_CLIPPER_CONTROL], 0, 6);
    vs->num_outputs = stage_outputs(regs[AMDGPU_REG_VS_OUTPUT_CONTROL], vs->outputs);
    vs->emulate_depth_negative_one_to_one = position.emulate_depth_negative_one_to_one;
    vs->clip_disable = position.clip_disable;
    vs->turn_y = position.turn_y;
}

static int stage_is_second_color(uint32_t factor) {
    return factor >= LIVERPOOL_BLEND_SRC1_COLOR && factor <= LIVERPOOL_BLEND_INV_SRC1_ALPHA;
}

static void stage_pixel(const uint32_t* regs, const amdgpu_stage_host_t* host,
                        const amdgpu_stage_draw_t* draw, gcn_pixel_info_t* fs) {
    const uint32_t enabled = regs[AMDGPU_REG_PS_INPUT_ENA];
    const uint32_t addressed = regs[AMDGPU_REG_PS_INPUT_ADDR];
    const uint32_t depth = regs[AMDGPU_REG_DEPTH_SHADER_CONTROL];
    const uint32_t blend = regs[AMDGPU_REG_BLEND_CONTROL];
    const uint32_t stages = regs[AMDGPU_REG_STAGE_ENABLE];
    const uint32_t inputs = BITS(regs[AMDGPU_REG_NUM_INTERP], 0, 6);
    uint32_t i;
    fs->enabled_registers = enabled;
    fs->addressed_registers = addressed;
    fs->num_inputs = inputs < GCN_RUNTIME_INPUTS ? inputs : GCN_RUNTIME_INPUTS;
    fs->front_face_all_bits = (uint8_t)BIT(regs[AMDGPU_REG_BARYCENTRIC_CONTROL], 24);
    fs->depth_before_shader = (uint8_t)BIT(depth, 12);
    /* (only for a shader that is told which of them are covered) */
    fs->num_samples =
        (uint8_t)(BIT(enabled & addressed, 14) ? 1u << BITS(regs[AMDGPU_REG_AA_CONFIG], 0, 3) : 1u);
    fs->z_export_format = (uint8_t)regs[AMDGPU_REG_Z_EXPORT_FORMAT];
    /* Depth, stencil of either kind, the sample mask, and the alpha as one */
    fs->mrtz_mask = (uint8_t)(BIT(depth, 0) | (BIT(depth, 1) | BIT(depth, 2)) << 1 |
                              BIT(depth, 8) << 2 | BIT(depth, 7) << 3);
    /* The console tests depth and stencil before the pixel shader when Z_ORDER asks for it, so
     * a fragment that fails never runs. A shader that writes storage needs to be told so
     * here, or the writes of failing fragments land too (the deferred decals of Shadow of the
     * Colossus painted their whole box into the G-buffer, as its PC port found). Not with a
     * depth, stencil reference or sample mask export, which the tests need. EXEC_ON_HIER_FAIL
     * and EXEC_ON_NOOP ask for the shader to run even where the tests reject the pixel, for what
     * it writes besides its colour: then it must. */
    fs->early_z = BIT(depth, 4) && (fs->mrtz_mask & 7u) == 0 && !BIT(depth, 9) && !BIT(depth, 10);
    fs->dual_source_blending =
        AMDGPU_BLEND_IS_ON(blend) && (stage_is_second_color(AMDGPU_BLEND_SOURCE(blend)) ||
                                      stage_is_second_color(AMDGPU_BLEND_TARGET(blend)) ||
                                      (AMDGPU_BLEND_IS_SEPARATE(blend) &&
                                       (stage_is_second_color(AMDGPU_BLEND_ALPHA_SOURCE(blend)) ||
                                        stage_is_second_color(AMDGPU_BLEND_ALPHA_TARGET(blend)))));
    for (i = 0; i < fs->num_inputs; i++) {
        const uint32_t input = regs[AMDGPU_REG_PS_INPUTS + i];
        fs->inputs[i] =
            GCN_MAKE_INPUT(BITS(input, 0, 5), BIT(input, 5), BIT(input, 10), BITS(input, 8, 2));
    }
    memcpy(fs->color_buffers, draw->targets, sizeof(fs->color_buffers));
    /* The game's clip planes made distances go the same way as the distances of its own, so the
     * pixel shader has them whenever the stage before the rasterizer does: its inputs are to be
     * where that puts them. */
    fs->clip_distance_emulation =
        host->emulates_clip_distances &&
        ((BITS(regs[AMDGPU_REG_VS_OUTPUT_CONTROL], 0, 8) && !BITS(stages, 0, 2)) ||
         (BITS(regs[AMDGPU_REG_CLIPPER_CONTROL], 0, 6) && !BIT(stages, 5)));
}

static void stage_domain(const uint32_t* regs, const amdgpu_stage_host_t* host,
                         const amdgpu_stage_draw_t* draw, uint32_t hw_stage,
                         gcn_tess_eval_info_t* tes) {
    const uint32_t config = regs[AMDGPU_REG_TESS_CONFIG];
    tes->tess_type = BITS(config, 0, 2);
    tes->tess_partitioning = BITS(config, 2, 3);
    tes->tess_topology = BITS(config, 5, 3);
    if (host->has_stages_meet) {
        /* The hull and the pixel shader are bound before it */
        const gcn_info_t* const hull = draw->infos[GCN_STAGE_HULL];
        const gcn_info_t* const pixel = draw->infos[GCN_STAGE_PIXEL];
        gcn_runtime_info_t runtime = draw->runtimes[GCN_STAGE_HULL];
        gcn_runtime_add_tess(&runtime, draw->tess);
        tes->num_control_points = gcn_is_passthrough(&runtime.sw.tcs)
                                      ? runtime.sw.tcs.num_input_control_points
                                      : runtime.sw.tcs.num_threads;
        tes->extra_parameters = pixel && hw_stage == GCN_HARDWARE_VERTEX
                                    ? stage_pixel_parameters(regs, pixel->loads)
                                    : 0;
        tes->absent_patches = ~hull->uses_patches;
    }
}

/* What a shader's header starts with: OrbShdr */
static const uint8_t stage_binary_says[7] = {0x4f, 0x72, 0x62, 0x53, 0x68, 0x64, 0x72};

int amdgpu_shader_binary_is(const uint8_t* binary) {
    return memcmp(binary, stage_binary_says, sizeof(stage_binary_says)) == 0;
}

const uint8_t* amdgpu_shader_binary_find(const uint32_t* code) {
    const uint8_t* const says = stage_binary_says;
    uint32_t i;
    if (code[0] == 0xBEEB03FFu) { /* s_mov_b32 vcc_hi, the words of code to come */
        const uint8_t* const after = (const uint8_t*)(code + ((size_t)code[1] + 1u) * 2u);
        if (memcmp(after, says, sizeof(stage_binary_says)) == 0) {
            return after;
        }
    }
    for (i = 0; i < 0x4000u; i++) {
        if (memcmp(code + i, says, sizeof(stage_binary_says)) == 0) {
            return (const uint8_t*)(code + i);
        }
    }
    return NULL;
}

uint32_t amdgpu_shader_binary_length(const uint8_t* binary) {
    uint32_t word;
    memcpy(&word, binary + 8, sizeof(word));
    return word >> 8;
}

uint64_t amdgpu_shader_binary_hash(const uint8_t* binary) {
    uint64_t hash;
    memcpy(&hash, binary + 16, sizeof(hash));
    return hash;
}

uint32_t amdgpu_shader_binary_crc(const uint8_t* binary) {
    uint32_t crc;
    memcpy(&crc, binary + 24, sizeof(crc));
    return crc;
}

/* The program whose address is in the two words at @words: forty bits, in units of 256 bytes */
static int stage_program_at(const uint32_t* words, const uint32_t* user_data,
                            amdgpu_stage_program_t* program) {
    const uint64_t address = ((uint64_t)words[0] | (uint64_t)(words[1] & 0xFFu) << 32) << 8;
    if (address == 0) {
        return 0;
    }
    program->code = (const uint32_t*)(size_t)address;
    program->user_data = user_data;
    program->binary = amdgpu_shader_binary_find(program->code);
    if (program->binary) {
        program->word_count = amdgpu_shader_binary_length(program->binary) / 4u;
        program->hash = amdgpu_shader_binary_hash(program->binary);
    }
    return 1;
}

int amdgpu_stage_program(const uint32_t* regs, uint32_t hw_stage, amdgpu_stage_program_t* program) {
    const uint32_t enabled = regs[AMDGPU_REG_STAGE_ENABLE];
    const uint32_t* words;
    int is_enabled;
    memset(program, 0, sizeof(*program));
    switch (hw_stage) {
    case GCN_HARDWARE_PIXEL:
    case GCN_HARDWARE_VERTEX:
        is_enabled = 1;
        break;
    case GCN_HARDWARE_GEOMETRY:
        is_enabled = BIT(enabled, 5);
        break;
    case GCN_HARDWARE_EXPORT:
        is_enabled = BITS(enabled, 3, 2) != 0;
        break;
    case GCN_HARDWARE_HULL:
        is_enabled = BIT(enabled, 2);
        break;
    case GCN_HARDWARE_LOCAL:
        is_enabled = BITS(enabled, 0, 2) != 0;
        break;
    default:
        return 0;
    }
    if (!is_enabled) {
        return 0;
    }
    words = regs + stage_program(hw_stage);
    return stage_program_at(words, words + AMDGPU_PROGRAM_USER_DATA, program);
}

int amdgpu_compute_program(const uint32_t* compute, amdgpu_stage_program_t* program) {
    memset(program, 0, sizeof(*program));
    return stage_program_at(compute + AMDGPU_COMPUTE_ADDRESS, compute + AMDGPU_COMPUTE_USER_DATA,
                            program);
}

static void stage_plan_add(amdgpu_stage_plan_t* plan, uint32_t hw_stage, uint32_t sw_stage) {
    plan->hw_stages[plan->stage_count] = (uint8_t)hw_stage;
    plan->sw_stages[plan->stage_count] = (uint8_t)sw_stage;
    plan->stage_count++;
}

int amdgpu_stage_plan(const uint32_t* regs, int has_geometry, int has_tessellation,
                      amdgpu_stage_plan_t* plan) {
    const uint32_t enabled = regs[AMDGPU_REG_STAGE_ENABLE];
    /* (a geometry shader on the chip, or one whose output is streamed out, is not emulated) */
    const int is_plain_geometry =
        BITS(regs[AMDGPU_REG_GS_MODE], 21, 2) == 0 && regs[AMDGPU_REG_STREAM_OUT_CONFIG] == 0;
    memset(plan, 0, sizeof(*plan));
    plan->needs_all = 1;
    switch (enabled) {
    case 0x00u: /* a vertex shader alone */
        plan->needs_all = 0;
        stage_plan_add(plan, GCN_HARDWARE_VERTEX, GCN_STAGE_VERTEX);
        return AMDGPU_STAGE_PLAN_MADE;
    case 0xB0u: /* a vertex shader that exports, and a geometry shader */
        if (!has_geometry) {
            return AMDGPU_STAGE_PLAN_NO_GEOMETRY;
        }
        if (!is_plain_geometry) {
            return AMDGPU_STAGE_PLAN_GEOMETRY_FEATURES;
        }
        stage_plan_add(plan, GCN_HARDWARE_EXPORT, GCN_STAGE_VERTEX);
        stage_plan_add(plan, GCN_HARDWARE_GEOMETRY, GCN_STAGE_GEOMETRY);
        return AMDGPU_STAGE_PLAN_MADE;
    case 0x45u: /* tessellation: the hull shader first, the domain shader is told of it */
        if (!has_tessellation) {
            return AMDGPU_STAGE_PLAN_NO_TESSELLATION;
        }
        stage_plan_add(plan, GCN_HARDWARE_HULL, GCN_STAGE_HULL);
        stage_plan_add(plan, GCN_HARDWARE_VERTEX, GCN_STAGE_DOMAIN);
        stage_plan_add(plan, GCN_HARDWARE_LOCAL, GCN_STAGE_VERTEX);
        return AMDGPU_STAGE_PLAN_MADE;
    case 0xADu: /* tessellation, and a geometry shader after */
        if (!has_tessellation) {
            return AMDGPU_STAGE_PLAN_NO_TESSELLATION;
        }
        if (!has_geometry) {
            return AMDGPU_STAGE_PLAN_NO_GEOMETRY;
        }
        if (!is_plain_geometry) {
            return AMDGPU_STAGE_PLAN_GEOMETRY_FEATURES;
        }
        stage_plan_add(plan, GCN_HARDWARE_HULL, GCN_STAGE_HULL);
        stage_plan_add(plan, GCN_HARDWARE_EXPORT, GCN_STAGE_DOMAIN);
        stage_plan_add(plan, GCN_HARDWARE_LOCAL, GCN_STAGE_VERTEX);
        stage_plan_add(plan, GCN_HARDWARE_GEOMETRY, GCN_STAGE_GEOMETRY);
        return AMDGPU_STAGE_PLAN_MADE;
    default:
        return AMDGPU_STAGE_PLAN_UNKNOWN;
    }
}

void amdgpu_stage_runtime(const uint32_t* regs, uint32_t hw_stage, uint32_t sw_stage,
                          const amdgpu_stage_host_t* host, const amdgpu_stage_draw_t* draw,
                          gcn_runtime_info_t* out) {
    const uint32_t* const program = &regs[stage_program(hw_stage)];
    const uint32_t resources_1 = program[AMDGPU_PROGRAM_RESOURCES_1];
    const uint32_t resources_2 = program[AMDGPU_PROGRAM_RESOURCES_2];
    gcn_runtime_begin(out, hw_stage, sw_stage);
    stage_props(&out->props, resources_1, resources_2);
    out->props.num_input_vgprs = (uint8_t)BITS(resources_1, 24, 2);
    out->props.knows_scale = draw->knows_scale;
    switch (hw_stage) {
    case GCN_HARDWARE_LOCAL:
        out->hw.ls.ls_stride = draw->tess->ls_stride;
        break;
    case GCN_HARDWARE_EXPORT:
        out->hw.es.vertex_data_size = regs[AMDGPU_REG_ESGS_RING_ITEMSIZE];
        break;
    case GCN_HARDWARE_GEOMETRY:
        stage_geometry(regs, host, draw, &out->hw.gs);
        break;
    case GCN_HARDWARE_VERTEX:
        stage_hw_vertex(regs, host, &out->hw.vs);
        out->hw.vs.store_positions = draw->stores_positions && sw_stage == GCN_STAGE_VERTEX;
        /* (the pixel shader is bound before it) */
        out->hw.vs.extra_parameters =
            host->has_stages_meet && sw_stage == GCN_STAGE_VERTEX && draw->infos[GCN_STAGE_PIXEL]
                ? stage_pixel_parameters(regs, draw->infos[GCN_STAGE_PIXEL]->loads)
                : 0;
        break;
    case GCN_HARDWARE_PIXEL:
        stage_pixel(regs, host, draw, &out->hw.fs);
        break;
    default:
        break;
    }
    switch (sw_stage) {
    case GCN_STAGE_VERTEX: {
        gcn_vertex_info_t* const vs = &out->sw.vs;
        const uint32_t primitive = regs[AMDGPU_REG_PRIMITIVE_TYPE];
        vs->step_rate_0 = regs[AMDGPU_REG_INSTANCE_STEP_RATE_0];
        vs->step_rate_1 = regs[AMDGPU_REG_INSTANCE_STEP_RATE_1];
        vs->vertex_sgpr_offset = draw->vertex_sgpr_offset;
        vs->instance_sgpr_offset = draw->instance_sgpr_offset;
        vs->is_indirect = draw->is_indirect;
        vs->tess_emulated_primitive =
            host->tessellates_rects && (primitive == (uint32_t)LIVERPOOL_PRIMITIVE_RECT_LIST ||
                                        primitive == (uint32_t)LIVERPOOL_PRIMITIVE_QUAD_LIST);
        break;
    }
    case GCN_STAGE_HULL: {
        gcn_tess_control_info_t* const tcs = &out->sw.tcs;
        const uint32_t config = regs[AMDGPU_REG_TESS_CONFIG];
        tcs->num_input_control_points = BITS(regs[AMDGPU_REG_LS_HS_CONFIG], 8, 6);
        tcs->num_threads = BITS(regs[AMDGPU_REG_LS_HS_CONFIG], 14, 6);
        tcs->tess_type = BITS(config, 0, 2);
        tcs->offchip_lds_enable = BIT(resources_2, 7);
        if (host->has_stages_meet) {
            tcs->tess_partitioning = BITS(config, 2, 3);
            tcs->tess_topology = BITS(config, 5, 3);
        }
        break;
    }
    case GCN_STAGE_DOMAIN:
        stage_domain(regs, host, draw, hw_stage, &out->sw.tes);
        break;
    default:
        break;
    }
}

void amdgpu_compute_runtime(const uint32_t* program, int knows_scale, gcn_runtime_info_t* out) {
    const uint32_t resources_2 = program[AMDGPU_COMPUTE_RESOURCES_2];
    uint32_t i;
    gcn_runtime_begin(out, GCN_HARDWARE_COMPUTE, GCN_STAGE_COMPUTE);
    stage_props(&out->props, program[AMDGPU_COMPUTE_RESOURCES_1], resources_2);
    out->props.knows_scale = knows_scale != 0;
    for (i = 0; i < 3u; i++) {
        out->hw.cs.workgroup_size[i] = BITS(program[AMDGPU_COMPUTE_THREADS_X + i], 0, 16);
        out->hw.cs.tgid_enable[i] = (uint8_t)BIT(resources_2, 7u + i);
    }
    out->hw.cs.shared_memory_size = BITS(resources_2, 15, 9) * 128u * 4u; /* 128 words each */
}
