/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "shader_recompiler/gcn_runtime_info.h"

#include <string.h>

#include "shader_recompiler/frontend/translate/gcn_translate.h"
#include "shader_recompiler/gcn_sharp.h"
#include "shader_recompiler/ir/passes/resources.h"
#include "shader_recompiler/ir/passes/stages.h"

const char* gcn_stage_name(uint32_t hw_stage) {
    static const char names[][3] = {"fs", "vs", "gs", "es", "hs", "ls", "cs"};

    return names[hw_stage];
}

void gcn_runtime_begin(gcn_runtime_info_t* runtime, uint32_t hw_stage, uint32_t sw_stage) {
    memset(runtime, 0, sizeof(*runtime));
    runtime->hw_stage = hw_stage;
    runtime->sw_stage = sw_stage;
    if (hw_stage == GCN_HARDWARE_PIXEL) {
        runtime->hw.fs.num_samples = 1;
    }
}

void gcn_runtime_add_tess(gcn_runtime_info_t* runtime, const gcn_tess_constants_t* constants) {
    if (runtime->sw_stage == GCN_STAGE_HULL) {
        runtime->sw.tcs.hs_output_cp_stride = constants->hs_cp_stride;
        runtime->sw.tcs.ls_stride = constants->ls_stride;
        runtime->sw.tcs.hs_output_base = constants->hs_output_base;
    } else if (runtime->sw_stage == GCN_STAGE_DOMAIN) {
        runtime->sw.tes.hs_output_cp_stride = constants->hs_cp_stride;
    }
}

int gcn_is_passthrough(const gcn_tess_control_info_t* tcs) {
    return tcs->hs_output_base == 0 && tcs->ls_stride == tcs->hs_output_cp_stride &&
           tcs->num_threads == 1;
}

uint32_t gcn_parameters_in(uint32_t bytes) {
    return (bytes + 15u) >> 4;
}

void gcn_runtime_meet(gcn_runtime_info_t* runtime, const uint8_t* loads, const uint8_t* stores,
                      uint32_t patches) {
    uint32_t i;

    if (runtime->sw_stage == GCN_STAGE_DOMAIN) {
        runtime->sw.tes.absent_patches &= patches;
        for (i = 0; i < 32; i++) {
            if (stores[IR_ATTRIBUTE_PARAMETER_0 + i]) {
                runtime->sw.tes.extra_parameters &= ~((uint32_t)1 << i);
            }
        }
    }

    for (i = 0; i < 32 && runtime->hw_stage == GCN_HARDWARE_VERTEX; i++) {
        if (stores[IR_ATTRIBUTE_PARAMETER_0 + i]) {
            runtime->hw.vs.extra_parameters &= ~((uint32_t)1 << i);
        }
    }
    for (i = 0; i < 32 && runtime->hw_stage == GCN_HARDWARE_GEOMETRY; i++) {
        if (!loads[IR_ATTRIBUTE_PARAMETER_0 + i]) {
            runtime->hw.gs.absent_parameters &= ~((uint32_t)1 << i);
        }
        if (stores[IR_ATTRIBUTE_PARAMETER_0 + i]) {
            runtime->hw.gs.extra_parameters &= ~((uint32_t)1 << i);
        }
    }
}

/* Whether the shader hands on what the last stage before the pixels has to say (export_position) */
static int gcn_says_last(const gcn_hw_vertex_info_t* vs) {
    uint32_t i;
    uint32_t k;

    for (i = 0; i < 3; i++) {
        for (k = 0; k < 4; k++) {
            if (vs->outputs[i][k] == IR_OUTPUT_POINT_SIZE ||
                vs->outputs[i][k] == IR_OUTPUT_RENDER_TARGET_INDEX ||
                vs->outputs[i][k] == IR_OUTPUT_VIEWPORT_INDEX) {
                return 1;
            }
        }
    }
    return 0;
}

void gcn_runtime_reach_vertex(gcn_runtime_info_t* runtime) {
    gcn_vertex_info_t* const vs = &runtime->sw.vs;
    const uint32_t given =
        runtime->hw_stage == GCN_HARDWARE_LOCAL ? 0 : runtime->props.num_input_vgprs;

    if (runtime->sw_stage != GCN_STAGE_VERTEX) {
        return;
    }
    if (given < 1u) {
        vs->step_rate_0 = 0;
    }
    if (given < 2u) {
        vs->step_rate_1 = 0;
    }
    if (runtime->hw_stage == GCN_HARDWARE_VERTEX && !gcn_says_last(&runtime->hw.vs)) {
        vs->tess_emulated_primitive = 0;
    }
}

/* Whether a host may have to round what goes there (gcn_color_target_t's rounds_up) */
static int gcn_is_rounded(const gcn_target_info_t* target) {
    return (target->number_format == IR_NUMBER_UNORM || target->number_format == IR_NUMBER_SNORM ||
            target->number_format == GCN_NUMBER_SRGB) &&
           (target->data_format == IR_FORMAT_8 || target->data_format == IR_FORMAT_8_8 ||
            target->data_format == IR_FORMAT_8_8_8_8);
}

void gcn_runtime_reach(gcn_runtime_info_t* runtime, uint32_t written) {
    gcn_pixel_info_t* const fs = &runtime->hw.fs;
    uint32_t i;

    if (runtime->hw_stage != GCN_HARDWARE_PIXEL) {
        return;
    }
    if (!(written & 2u)) {
        fs->dual_source_blending = 0; /* it has no second color */
    }
    if (fs->dual_source_blending) {
        written &= ~2u; /* it goes to the first target, as that one's do */
    }
    for (i = 0; i < GCN_RUNTIME_TARGETS; i++) {
        gcn_target_info_t* const target = &fs->color_buffers[i];

        if (!(written >> i & 1u) || target->export_format == 0) {
            memset(target, 0, sizeof(*target)); /* nothing is written */
        } else if (gcn_is_rounded(target)) {
            target->data_format = IR_FORMAT_8_8_8_8;
            target->number_format = IR_NUMBER_UNORM;
        } else {
            target->data_format = 0;
            if (target->number_format != IR_NUMBER_UINT &&
                target->number_format != IR_NUMBER_SINT) {
                target->number_format = IR_NUMBER_FLOAT;
            }
        }
    }
}

static int gcn_runtime_is_software_equal(const gcn_runtime_info_t* a, const gcn_runtime_info_t* b) {
    switch (a->sw_stage) {
    case GCN_STAGE_VERTEX:
        /* (up to its last member: there may be a gap behind that) */
        return memcmp(&a->sw.vs, &b->sw.vs,
                      offsetof(gcn_vertex_info_t, tess_emulated_primitive) + 1) == 0;
    case GCN_STAGE_HULL:
        return memcmp(&a->sw.tcs, &b->sw.tcs, sizeof(a->sw.tcs)) == 0;
    case GCN_STAGE_DOMAIN:
        return memcmp(&a->sw.tes, &b->sw.tes, sizeof(a->sw.tes)) == 0;
    default:
        return 1;
    }
}

static int gcn_runtime_is_geometry_equal(const gcn_geometry_info_t* a,
                                         const gcn_geometry_info_t* b) {
    return a->num_outputs == b->num_outputs &&
           memcmp(a->outputs, b->outputs, sizeof(a->outputs)) == 0 &&
           a->num_invocations == b->num_invocations && a->output_vertices == b->output_vertices &&
           a->in_primitive == b->in_primitive &&
           memcmp(a->out_primitive, b->out_primitive, sizeof(a->out_primitive)) == 0 &&
           a->copy_hash == b->copy_hash && a->absent_parameters == b->absent_parameters &&
           a->extra_parameters == b->extra_parameters &&
           a->emulate_depth_negative_one_to_one == b->emulate_depth_negative_one_to_one &&
           a->clip_disable == b->clip_disable && a->turn_y == b->turn_y;
}

/* Without the inputs the shader has not */
static int gcn_runtime_is_pixel_equal(const gcn_pixel_info_t* a, const gcn_pixel_info_t* b) {
    return a->enabled_registers == b->enabled_registers &&
           a->addressed_registers == b->addressed_registers && a->num_inputs == b->num_inputs &&
           memcmp(a->color_buffers, b->color_buffers,
                  sizeof(*a) - offsetof(gcn_pixel_info_t, color_buffers)) == 0 &&
           memcmp(a->inputs, b->inputs, a->num_inputs * sizeof(a->inputs[0])) == 0;
}

int gcn_runtime_is_equal(const gcn_runtime_info_t* runtime, const gcn_runtime_info_t* other) {
    gcn_stage_props_t props = other->props;
    if (runtime->hw_stage == GCN_HARDWARE_COMPUTE) {
        /* The code's own, as its shared memory. (Of shaders kept from before it is four less.) */
        props.num_allocated_vgprs = runtime->props.num_allocated_vgprs;
    }
    if (runtime->hw_stage != other->hw_stage || runtime->sw_stage != other->sw_stage ||
        memcmp(&runtime->props, &props, sizeof(props)) != 0 ||
        !gcn_runtime_is_software_equal(runtime, other)) {
        return 0;
    }
    switch (runtime->hw_stage) {
    case GCN_HARDWARE_LOCAL:
        return runtime->hw.ls.ls_stride == other->hw.ls.ls_stride;
    case GCN_HARDWARE_EXPORT:
        return runtime->hw.es.vertex_data_size == other->hw.es.vertex_data_size;
    case GCN_HARDWARE_GEOMETRY:
        return gcn_runtime_is_geometry_equal(&runtime->hw.gs, &other->hw.gs);
    case GCN_HARDWARE_VERTEX:
        return memcmp(&runtime->hw.vs, &other->hw.vs, sizeof(runtime->hw.vs)) == 0;
    case GCN_HARDWARE_PIXEL:
        return gcn_runtime_is_pixel_equal(&runtime->hw.fs, &other->hw.fs);
    case GCN_HARDWARE_COMPUTE:
        return memcmp(runtime->hw.cs.workgroup_size, other->hw.cs.workgroup_size,
                      sizeof(runtime->hw.cs.workgroup_size)) == 0 &&
               memcmp(runtime->hw.cs.tgid_enable, other->hw.cs.tgid_enable,
                      sizeof(runtime->hw.cs.tgid_enable)) == 0;
    default:
        return 1;
    }
}
