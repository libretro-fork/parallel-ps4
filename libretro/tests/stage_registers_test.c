/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* What the registers say of a shader's stage: a few by hand, and of many random ones a sum of all
 * that came out, which is that of the C++ this was before (compared with it byte for byte) */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "shader_recompiler/frontend/translate/gcn_translate.h"
#include "shader_recompiler/ir/passes/resources.h"
#include "shader_recompiler/ir/passes/stages.h"
#include "video_core/amdgpu/liverpool_values.h"
#include "video_core/amdgpu/registers.h"
#include "video_core/amdgpu/stage_registers.h"

#define REGISTERS 0xD000u
#define STAGES 6

static int failures;
static void check(int ok, const char* what) {
    if (!ok) {
        failures++;
        fprintf(stderr, "stage_registers_test: FAILED: %s\n", what);
    }
}

static uint32_t* regs;
static gcn_info_t infos[STAGES];
static gcn_runtime_info_t runtimes[STAGES];
static const gcn_info_t* bound[STAGES];
static gcn_target_info_t targets[GCN_RUNTIME_TARGETS];
static gcn_tess_constants_t tess;
static amdgpu_stage_host_t host;
static amdgpu_stage_draw_t draw;

static void begin(void) {
    memset(regs, 0, REGISTERS * sizeof(*regs));
    memset(infos, 0, sizeof(infos));
    memset(runtimes, 0, sizeof(runtimes));
    memset(bound, 0, sizeof(bound));
    memset(targets, 0, sizeof(targets));
    memset(&tess, 0, sizeof(tess));
    memset(&host, 0, sizeof(host));
    memset(&draw, 0, sizeof(draw));
    draw.targets = targets;
    draw.infos = bound;
    draw.runtimes = runtimes;
    draw.tess = &tess;
}

static gcn_runtime_info_t of(uint32_t hw_stage, uint32_t sw_stage) {
    gcn_runtime_info_t runtime;
    memset(&runtime, 0xA5, sizeof(runtime)); /* all of it is given */
    amdgpu_stage_runtime(regs, hw_stage, sw_stage, &host, &draw, &runtime);
    return runtime;
}

static void set_float(uint32_t at, float value) {
    memcpy(&regs[at], &value, sizeof(value));
}

static void vertex(void) {
    gcn_runtime_info_t is;
    begin();
    regs[AMDGPU_REG_VS_PROGRAM + AMDGPU_PROGRAM_RESOURCES_1] = 9u | 3u << 24 | 1u << 21;
    regs[AMDGPU_REG_VS_PROGRAM + AMDGPU_PROGRAM_RESOURCES_2] = 12u << 1;
    regs[AMDGPU_REG_PRIMITIVE_TYPE] = LIVERPOOL_PRIMITIVE_TRIANGLE_LIST;
    /* The layer and the viewport, and the second four of distances: the first of them clips */
    regs[AMDGPU_REG_VS_OUTPUT_CONTROL] = 1u << 21 | 1u << 18 | 1u << 19 | 1u << 23 | 1u << 4;
    regs[AMDGPU_REG_VIEWPORT_CONTROL] = 1u << 2;
    set_float(AMDGPU_REG_VIEWPORTS + 2, -540.0f);
    host.has_viewport_y_up = 1;
    is = of(GCN_HARDWARE_VERTEX, GCN_STAGE_VERTEX);
    check(is.props.num_allocated_vgprs == 40 && is.props.num_user_data == 12 &&
              is.props.num_input_vgprs == 3 && is.props.dx10_clamp == 1,
          "a program's registers");
    check(is.hw.vs.num_outputs == 2 && is.hw.vs.outputs[0][0] == IR_OUTPUT_NONE &&
              is.hw.vs.outputs[0][2] == IR_OUTPUT_RENDER_TARGET_INDEX &&
              is.hw.vs.outputs[0][3] == IR_OUTPUT_VIEWPORT_INDEX &&
              is.hw.vs.outputs[1][0] == IR_OUTPUT_CLIP_DISTANCE_0 + 4 &&
              is.hw.vs.outputs[1][1] == IR_OUTPUT_NONE,
          "what is beside the position");
    check(!is.hw.vs.turn_y && !is.hw.vs.clip_disable && is.hw.vs.emulate_depth_negative_one_to_one,
          "a viewport with y running up");
    set_float(AMDGPU_REG_VIEWPORTS + 2, 540.0f);
    check(of(GCN_HARDWARE_VERTEX, GCN_STAGE_VERTEX).hw.vs.turn_y, "and one that has it down");
    set_float(AMDGPU_REG_VIEWPORTS + 2, -540.0f);
    regs[AMDGPU_REG_PRIMITIVE_TYPE] = LIVERPOOL_PRIMITIVE_RECT_LIST;
    host.tessellates_rects = 1;
    is = of(GCN_HARDWARE_VERTEX, GCN_STAGE_VERTEX);
    check(is.hw.vs.clip_disable && is.hw.vs.turn_y && is.sw.vs.tess_emulated_primitive,
          "rectangles are not clipped");
}

static void pixel(void) {
    gcn_runtime_info_t is;
    begin();
    regs[AMDGPU_REG_NUM_INTERP] = 63; /* the registers of inputs are 32 */
    regs[AMDGPU_REG_PS_INPUTS + 1] = 5u | 1u << 10;
    regs[AMDGPU_REG_PS_INPUTS + 2] = 1u << 5 | 3u << 8;
    regs[AMDGPU_REG_DEPTH_SHADER_CONTROL] = 1u << 4;
    is = of(GCN_HARDWARE_PIXEL, GCN_STAGE_PIXEL);
    check(is.hw.fs.num_inputs == GCN_RUNTIME_INPUTS && is.hw.fs.early_z &&
              is.hw.fs.inputs[1] == GCN_MAKE_INPUT(5, 0, 1, 0) &&
              is.hw.fs.inputs[2] == GCN_MAKE_INPUT(0, 1, 0, 3),
          "a pixel shader's inputs");
    regs[AMDGPU_REG_DEPTH_SHADER_CONTROL] |= 1u;
    is = of(GCN_HARDWARE_PIXEL, GCN_STAGE_PIXEL);
    check(!is.hw.fs.early_z && is.hw.fs.mrtz_mask == 1, "one that gives a depth is not early");
    regs[AMDGPU_REG_BLEND_CONTROL] =
        1u << 30 | (uint32_t)LIVERPOOL_BLEND_ONE | (uint32_t)LIVERPOOL_BLEND_INV_SRC1_COLOR << 8;
    check(of(GCN_HARDWARE_PIXEL, GCN_STAGE_PIXEL).hw.fs.dual_source_blending, "two colors");
    regs[AMDGPU_REG_BLEND_CONTROL] &= ~((uint32_t)1 << 30);
    check(!of(GCN_HARDWARE_PIXEL, GCN_STAGE_PIXEL).hw.fs.dual_source_blending,
          "not with the blend off");
}

static void compute(void) {
    uint32_t program[32];
    gcn_runtime_info_t is;
    gcn_runtime_info_t kept;
    memset(program, 0, sizeof(program));
    program[AMDGPU_COMPUTE_THREADS_X] = 8u | 5u << 16;
    program[AMDGPU_COMPUTE_THREADS_X + 1] = 4;
    program[AMDGPU_COMPUTE_THREADS_X + 2] = 1;
    program[AMDGPU_COMPUTE_RESOURCES_1] = 2;
    program[AMDGPU_COMPUTE_RESOURCES_2] = 1u << 8 | 3u << 15;
    memset(&is, 0xA5, sizeof(is));
    amdgpu_compute_runtime(program, 1, &is);
    check(is.props.num_allocated_vgprs == 12 && is.props.knows_scale == 1 &&
              is.hw.cs.workgroup_size[0] == 8 && is.hw.cs.workgroup_size[1] == 4 &&
              !is.hw.cs.tgid_enable[0] && is.hw.cs.tgid_enable[1] &&
              is.hw.cs.shared_memory_size == 1536,
          "a compute program's");
    /* What is kept from before it was four more is the same shader */
    kept = is;
    kept.props.num_allocated_vgprs = 8;
    check(gcn_runtime_is_equal(&is, &kept), "a compute shader kept with fewer registers");
    kept.props.dx10_clamp ^= 1;
    check(!gcn_runtime_is_equal(&is, &kept), "and one that is another");
}

/* What the stage before the pixels has to write for it: the parameters the game says the pixel
 * shader's are, not their numbers there */
static void meet(void) {
    gcn_runtime_info_t is;
    begin();
    host.has_stages_meet = 1;
    bound[GCN_STAGE_VERTEX] = &infos[GCN_STAGE_VERTEX];
    bound[GCN_STAGE_HULL] = &infos[GCN_STAGE_HULL];
    bound[GCN_STAGE_PIXEL] = &infos[GCN_STAGE_PIXEL];
    infos[GCN_STAGE_PIXEL].loads[IR_ATTRIBUTE_PARAMETER_0] = 1;
    infos[GCN_STAGE_PIXEL].loads[IR_ATTRIBUTE_PARAMETER_0 + 2] = 1;
    regs[AMDGPU_REG_PS_INPUTS] = 6;
    regs[AMDGPU_REG_PS_INPUTS + 1] = 9;
    regs[AMDGPU_REG_PS_INPUTS + 2] = 3u | 1u << 10;
    is = of(GCN_HARDWARE_GEOMETRY, GCN_STAGE_GEOMETRY);
    check(is.hw.gs.extra_parameters == (1u << 6 | 1u << 3), "a geometry shader's for the pixels");
    is = of(GCN_HARDWARE_VERTEX, GCN_STAGE_DOMAIN);
    check(is.sw.tes.extra_parameters == (1u << 6 | 1u << 3), "a domain shader's for the pixels");
    check(is.hw.vs.extra_parameters == 0, "which are not said twice");
    is = of(GCN_HARDWARE_VERTEX, GCN_STAGE_VERTEX);
    check(is.hw.vs.extra_parameters == (1u << 6 | 1u << 3), "a vertex shader's for the pixels");
    host.has_stages_meet = 0;
    is = of(GCN_HARDWARE_VERTEX, GCN_STAGE_VERTEX);
    check(is.hw.vs.extra_parameters == 0, "and none where the stages need not meet");
}

/* The stages a draw has, and the order they are bound in */
static void plans(void) {
    static const struct {
        uint32_t enabled;
        uint8_t count;
        uint8_t hw_stages[4];
        uint8_t sw_stages[4];
    } known[4] = {
        {0x00u, 1, {GCN_HARDWARE_VERTEX}, {GCN_STAGE_VERTEX}},
        {0xB0u,
         2,
         {GCN_HARDWARE_EXPORT, GCN_HARDWARE_GEOMETRY},
         {GCN_STAGE_VERTEX, GCN_STAGE_GEOMETRY}},
        {0x45u,
         3,
         {GCN_HARDWARE_HULL, GCN_HARDWARE_VERTEX, GCN_HARDWARE_LOCAL},
         {GCN_STAGE_HULL, GCN_STAGE_DOMAIN, GCN_STAGE_VERTEX}},
        {0xADu,
         4,
         {GCN_HARDWARE_HULL, GCN_HARDWARE_EXPORT, GCN_HARDWARE_LOCAL, GCN_HARDWARE_GEOMETRY},
         {GCN_STAGE_HULL, GCN_STAGE_DOMAIN, GCN_STAGE_VERTEX, GCN_STAGE_GEOMETRY}}};
    amdgpu_stage_plan_t plan;
    unsigned i;
    begin();
    for (i = 0; i < 4; i++) {
        regs[AMDGPU_REG_STAGE_ENABLE] = known[i].enabled;
        check(amdgpu_stage_plan(regs, 1, 1, &plan) == AMDGPU_STAGE_PLAN_MADE &&
                  plan.stage_count == known[i].count && plan.needs_all == (i != 0) &&
                  memcmp(plan.hw_stages, known[i].hw_stages, 4) == 0 &&
                  memcmp(plan.sw_stages, known[i].sw_stages, 4) == 0,
              "the stages of a draw");
        if (i & 1u) {
            check(amdgpu_stage_plan(regs, 0, 1, &plan) == AMDGPU_STAGE_PLAN_NO_GEOMETRY &&
                      plan.stage_count == 0,
                  "none without geometry shaders");
            regs[AMDGPU_REG_GS_MODE] = 1u << 21;
            check(amdgpu_stage_plan(regs, 1, 1, &plan) == AMDGPU_STAGE_PLAN_GEOMETRY_FEATURES,
                  "none of a geometry shader on the chip");
            regs[AMDGPU_REG_GS_MODE] = 0x1FFFFFu;
            regs[AMDGPU_REG_STREAM_OUT_CONFIG] = 1;
            check(amdgpu_stage_plan(regs, 1, 1, &plan) == AMDGPU_STAGE_PLAN_GEOMETRY_FEATURES,
                  "nor of one streamed out");
            regs[AMDGPU_REG_STREAM_OUT_CONFIG] = 0;
            check(amdgpu_stage_plan(regs, 1, 1, &plan) == AMDGPU_STAGE_PLAN_MADE,
                  "the rest of its mode is nothing to it");
            regs[AMDGPU_REG_GS_MODE] = 0;
        }
        if (i >= 2) {
            check(amdgpu_stage_plan(regs, 0, 0, &plan) == AMDGPU_STAGE_PLAN_NO_TESSELLATION,
                  "none without tessellation, said first");
        }
    }
    regs[AMDGPU_REG_STAGE_ENABLE] = 0x44u;
    check(amdgpu_stage_plan(regs, 1, 1, &plan) == AMDGPU_STAGE_PLAN_UNKNOWN &&
              plan.stage_count == 0,
          "none of stages not known");
}

/* The program a stage runs: where its code is, how long it says it is, and what it is given */
static void programs(void) {
    static uint32_t space[0x4100 + 64];
    static uint32_t bare[0x4100];
    /* (a program's address is in units of 256 bytes) */
    uint32_t* const code = (uint32_t*)(((size_t)space + 255u) & ~(size_t)255u);
    static const uint8_t says[8] = {0x4f, 0x72, 0x62, 0x53, 0x68, 0x64, 0x72, 7};
    static const uint16_t at[6] = {AMDGPU_REG_PS_PROGRAM, AMDGPU_REG_VS_PROGRAM,
                                   AMDGPU_REG_GS_PROGRAM, AMDGPU_REG_ES_PROGRAM,
                                   AMDGPU_REG_HS_PROGRAM, AMDGPU_REG_LS_PROGRAM};
    static const uint32_t enables[6] = {0, 0, 1u << 5, 1u << 4, 1u << 2, 1u << 1};
    const uint64_t hash = 0x1122334455667788ull;
    amdgpu_stage_program_t program;
    uint8_t* binary;
    unsigned stage;
    /* Code that says how many words follow, and the header after them */
    code[0] = 0xBEEB03FFu;
    code[1] = 5;
    binary = (uint8_t*)(code + 12);
    memcpy(binary, says, 8);
    code[14] = 48u << 8 | 0x5au;
    memcpy(binary + 16, &hash, 8);
    code[18] = 0xCAFEF00Du;
    check(amdgpu_shader_binary_find(code) == binary && amdgpu_shader_binary_length(binary) == 48 &&
              amdgpu_shader_binary_hash(binary) == hash &&
              amdgpu_shader_binary_crc(binary) == 0xCAFEF00Du,
          "the header after the code");
    /* Found where it is, without that; and not past where it is looked for */
    memset(bare, 0, sizeof(bare));
    memcpy(bare + 0x3fff, says, 8);
    check(amdgpu_shader_binary_find(bare) == (const uint8_t*)(bare + 0x3fff),
          "the header found in the code");
    memset(bare + 0x3fff, 0, 8);
    memcpy(bare + 0x4000, says, 8);
    check(amdgpu_shader_binary_find(bare) == NULL, "none past where it is looked for");
    if ((uint64_t)(size_t)code >> 48 != 0) {
        printf("stage_registers_test: programs not tried, the test is too high in memory\n");
        return;
    }
    for (stage = 0; stage < 6; stage++) {
        begin();
        regs[at[stage]] = (uint32_t)((uint64_t)(size_t)code >> 8);
        regs[at[stage] + 1] = (uint32_t)((uint64_t)(size_t)code >> 40) | 0xFFFFFF00u;
        regs[at[stage] + AMDGPU_PROGRAM_USER_DATA] = 77;
        if (enables[stage] != 0) {
            regs[AMDGPU_REG_STAGE_ENABLE] =
                ~enables[stage] & (stage == 3 ? ~(1u << 3) : ~0u) & (stage == 5 ? ~1u : ~0u);
            check(!amdgpu_stage_program(regs, stage, &program) && program.code == NULL,
                  "no program of a stage not enabled");
        }
        regs[AMDGPU_REG_STAGE_ENABLE] = enables[stage];
        check(amdgpu_stage_program(regs, stage, &program) && program.code == code &&
                  program.binary == binary && program.word_count == 12 && program.hash == hash &&
                  program.user_data[0] == 77,
              "the program of a stage");
        regs[at[stage]] = 0;
        regs[at[stage] + 1] = 0xFFFFFF00u;
        check(!amdgpu_stage_program(regs, stage, &program), "none where there is no code");
    }
    check(!amdgpu_stage_program(regs, GCN_HARDWARE_COMPUTE, &program), "none of compute");
    {
        /* A compute program's words are its own, apart from the registers */
        uint32_t compute[AMDGPU_COMPUTE_USER_DATA + 16];
        memset(compute, 0, sizeof(compute));
        check(!amdgpu_compute_program(compute, &program) && program.code == NULL,
              "no compute program without code");
        compute[AMDGPU_COMPUTE_ADDRESS] = (uint32_t)((uint64_t)(size_t)code >> 8);
        compute[AMDGPU_COMPUTE_ADDRESS + 1] =
            (uint32_t)((uint64_t)(size_t)code >> 40) | 0xFFFFFF00u;
        compute[AMDGPU_COMPUTE_ADDRESS - 1] = 0xFFFFFFFFu; /* (the most waves, beside it) */
        compute[AMDGPU_COMPUTE_USER_DATA] = 91;
        check(amdgpu_compute_program(compute, &program) && program.code == code &&
                  program.binary == binary && program.word_count == 12 && program.hash == hash &&
                  program.user_data[0] == 91,
              "a compute program");
    }
}

static uint32_t seed = 12345;
static uint32_t any(void) {
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    return seed;
}

static void many(void) {
    static const uint8_t pairs[8][2] = {
        {GCN_HARDWARE_LOCAL, GCN_STAGE_VERTEX},      {GCN_HARDWARE_EXPORT, GCN_STAGE_VERTEX},
        {GCN_HARDWARE_VERTEX, GCN_STAGE_VERTEX},     {GCN_HARDWARE_HULL, GCN_STAGE_HULL},
        {GCN_HARDWARE_EXPORT, GCN_STAGE_DOMAIN},     {GCN_HARDWARE_VERTEX, GCN_STAGE_DOMAIN},
        {GCN_HARDWARE_GEOMETRY, GCN_STAGE_GEOMETRY}, {GCN_HARDWARE_PIXEL, GCN_STAGE_PIXEL}};
    static const uint32_t stages[4] = {AMDGPU_STAGES_VS, AMDGPU_STAGES_LS_HS,
                                       AMDGPU_STAGES_LS_HS_ES_GS, AMDGPU_STAGES_ES_GS};
    uint32_t sum = 2166136261u;
    uint32_t round;
    begin();
    for (round = 0; round < 2000; round++) {
        const uint32_t flags = any();
        uint32_t i;
        for (i = AMDGPU_REG_PS_PROGRAM; i < AMDGPU_REG_LS_PROGRAM + 4u; i++) {
            regs[i] = any();
        }
        for (i = AMDGPU_REG_VIEWPORTS; i <= AMDGPU_REG_AA_CONFIG; i++) {
            regs[i] = any();
        }
        regs[AMDGPU_REG_PRIMITIVE_TYPE] = any() % 24u;
        regs[AMDGPU_REG_STAGE_ENABLE] = stages[any() % 4u];
        for (i = 0; i < STAGES; i++) {
            uint32_t k;
            for (k = 0; k < 32; k++) {
                infos[i].loads[IR_ATTRIBUTE_PARAMETER_0 + k] = any() & 1u;
                infos[i].stores[IR_ATTRIBUTE_PARAMETER_0 + k] = any() & 1u;
            }
            infos[i].uses_patches = any();
            bound[i] = &infos[i];
        }
        bound[GCN_STAGE_PIXEL] = flags & 1u ? bound[GCN_STAGE_PIXEL] : NULL;
        bound[GCN_STAGE_DOMAIN] = flags & 2u ? bound[GCN_STAGE_DOMAIN] : NULL;
        host.has_depth_clip_control = flags >> 2 & 1u;
        host.has_viewport_y_up = flags >> 3 & 1u;
        host.has_stages_meet = flags >> 4 & 1u;
        host.tessellates_rects = flags >> 5 & 1u;
        host.emulates_clip_distances = flags >> 6 & 1u;
        draw.is_indirect = flags >> 7 & 1u;
        draw.knows_scale = flags >> 8 & 1u;
        draw.stores_positions = flags >> 9 & 1u;
        draw.vertex_sgpr_offset = (uint16_t)any();
        draw.instance_sgpr_offset = (uint16_t)any();
        tess.ls_stride = any() % 256u;
        tess.hs_cp_stride = any() % 256u;
        for (i = 0; i < 8; i++) {
            const gcn_runtime_info_t is = of(pairs[i][0], pairs[i][1]);
            const uint8_t* const bytes = (const uint8_t*)&is;
            size_t at;
            for (at = 0; at < sizeof(is); at++) {
                sum = (sum ^ bytes[at]) * 16777619u;
            }
            runtimes[pairs[i][1]] = is;
        }
    }
    check(sum == 0x1e19bc1fu, "many as they were");
    if (sum != 0x1e19bc1fu) {
        fprintf(stderr, "stage_registers_test: the sum is 0x%08x\n", (unsigned)sum);
    }
}

int main(void) {
    regs = (uint32_t*)calloc(REGISTERS, sizeof(*regs));
    if (!regs) {
        return 1;
    }
    vertex();
    pixel();
    compute();
    meet();
    plans();
    programs();
    many();
    free(regs);
    if (!failures) {
        printf("stage_registers_test: ok\n");
    }
    return failures != 0;
}
