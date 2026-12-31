/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <stdio.h>
#include <string.h>

#include <file/file_path.h>
#include <streams/file_stream.h>

#include "common/c_bridge.h"
#include "core/emulator_settings.h"
#include "shader_recompiler/backend/dxil/dxil_emit.h"
#include "shader_recompiler/backend/dxil/dxil_flatten.h"
#include "shader_recompiler/backend/dxil/dxil_ir_file.h"
#include "shader_recompiler/frontend/translate/gcn_translate.h"
#include "shader_recompiler/ir/ir_text.h"
#include "shader_recompiler/recompiler.h"

/* --- Laid flat --- */

/* The stage as Direct3D has it. The console's export and local stages are vertex shaders whose
 * outputs go to the stage after them. */
static enum dxil_shader_kind flat_stage(uint32_t hw_stage, uint32_t sw_stage) {
    if (sw_stage == GCN_STAGE_DOMAIN) {
        return DXIL_SHADER_DOMAIN; /* the console runs it as a vertex or export shader */
    }
    switch (hw_stage) {
    case GCN_HARDWARE_PIXEL:
        return DXIL_SHADER_PIXEL;
    case GCN_HARDWARE_GEOMETRY:
        return DXIL_SHADER_GEOMETRY;
    case GCN_HARDWARE_HULL:
        return DXIL_SHADER_HULL;
    case GCN_HARDWARE_COMPUTE:
        return DXIL_SHADER_COMPUTE;
    default:
        return DXIL_SHADER_VERTEX;
    }
}

/* How a pixel shader's input is interpolated, by its two qualifiers; 0 for one it does not read */
static uint8_t flat_way(const uint8_t qualifiers[2]) {
    const int is_centroid = qualifiers[1] == GCN_QUALIFIER_CENTROID;
    const int is_sample = qualifiers[1] == GCN_QUALIFIER_SAMPLE;

    switch (qualifiers[0]) {
    case GCN_QUALIFIER_SMOOTH:
        return is_centroid ? DXIL_INTERPOLATION_LINEAR_CENTROID
               : is_sample ? DXIL_INTERPOLATION_LINEAR_SAMPLE
                           : DXIL_INTERPOLATION_LINEAR;
    case GCN_QUALIFIER_NO_PERSPECTIVE:
        return is_centroid ? DXIL_INTERPOLATION_LINEAR_NOPERSPECTIVE_CENTROID
               : is_sample ? DXIL_INTERPOLATION_LINEAR_NOPERSPECTIVE_SAMPLE
                           : DXIL_INTERPOLATION_LINEAR_NOPERSPECTIVE;
    case GCN_QUALIFIER_FLAT:
        return DXIL_INTERPOLATION_CONSTANT;
    case GCN_QUALIFIER_PER_VERTEX:
        return DXIL_IR_INPUT_PER_VERTEX;
    default:
        return 0;
    }
}

static uint32_t flat_component(uint32_t number_format) {
    return number_format == IR_NUMBER_UINT   ? DXIL_SIGNATURE_UINT32
           : number_format == IR_NUMBER_SINT ? DXIL_SIGNATURE_SINT32
                                             : DXIL_SIGNATURE_FLOAT32;
}

/* An image as the texture bound for it: the kinds the SPIR-V back end's image types have (a 1D
 * image is a 2D one a texel high, a cube a 2D array of its faces), and what it was */
static void flat_image(dxil_ir_image_t* flat, const gcn_image_resource_t* image,
                       const uint32_t* words) {
    memset(flat, 0, sizeof(*flat));
    flat->component = flat_component(
        gcn_map_number_format(GCN_IMAGE_NUMBER_FORMAT(words), GCN_IMAGE_DATA_FORMAT(words)));
    flat->written = image->is_written ? 1 : 0;
    flat->lowered = DXIL_IR_IMAGE_AS_IT_IS;
    switch (gcn_image_view(words, image->is_array)) {
    case IR_IMAGE_1D:
        flat->kind = DXIL_RESOURCE_KIND_TEXTURE_2D;
        flat->lowered = DXIL_IR_IMAGE_FROM_1D;
        break;
    case IR_IMAGE_1D_ARRAY:
        flat->kind = DXIL_RESOURCE_KIND_TEXTURE_2D_ARRAY;
        flat->lowered = DXIL_IR_IMAGE_FROM_1D_ARRAY;
        break;
    case IR_IMAGE_CUBE:
        flat->kind = DXIL_RESOURCE_KIND_TEXTURE_2D_ARRAY;
        flat->lowered = DXIL_IR_IMAGE_FROM_CUBE;
        break;
    case IR_IMAGE_2D_ARRAY:
        flat->kind = DXIL_RESOURCE_KIND_TEXTURE_2D_ARRAY;
        break;
    case IR_IMAGE_2D_MSAA:
        flat->kind = DXIL_RESOURCE_KIND_TEXTURE_2D_MS;
        break;
    case IR_IMAGE_2D_MSAA_ARRAY:
        flat->kind = DXIL_RESOURCE_KIND_TEXTURE_2D_MS_ARRAY;
        break;
    case IR_IMAGE_3D:
        flat->kind = DXIL_RESOURCE_KIND_TEXTURE_3D;
        break;
    default:
        flat->kind = DXIL_RESOURCE_KIND_TEXTURE_2D;
        break;
    }
}

/* What the SPIR-V back end does to the position as the shader ends; the window's scale is in a
 * buffer after the program's own */
static uint32_t flat_position(int wide_depth, int window_places, int turn_y) {
    return (wide_depth ? DXIL_IR_POSITION_DEPTH_FROM_MINUS_W : 0u) |
           (window_places ? DXIL_IR_POSITION_WINDOW : 0u) | (turn_y ? DXIL_IR_POSITION_TURN_Y : 0u);
}

/* The primitives, the same the SPIR-V back end's execution modes say. liverpool_primitive_type
 * (liverpool_values.h) and GsOutputPrimitiveType's numbers. */
static void flat_geometry(dxil_ir_program_t* flat, const gcn_geometry_info_t* gs) {
    switch (gs->in_primitive) {
    case 1: /* points */
        flat->geometry_input = DXIL_IR_GEOMETRY_INPUT_POINT;
        break;
    case 2: /* lines, a list and a strip */
    case 3:
        flat->geometry_input = DXIL_IR_GEOMETRY_INPUT_LINE;
        break;
    case 4: /* triangles, a list and a strip, and rectangles */
    case 6:
    case 17:
        flat->geometry_input = DXIL_IR_GEOMETRY_INPUT_TRIANGLE;
        break;
    case 10: /* and lists with what is beside each */
        flat->geometry_input = DXIL_IR_GEOMETRY_INPUT_LINE_ADJACENCY;
        break;
    case 12:
        flat->geometry_input = DXIL_IR_GEOMETRY_INPUT_TRIANGLE_ADJACENCY;
        break;
    default:
        break;
    }
    switch (gs->out_primitive[0]) {
    case 0:
        flat->geometry_output = DXIL_IR_GEOMETRY_OUTPUT_POINT_LIST;
        break;
    case 1:
        flat->geometry_output = DXIL_IR_GEOMETRY_OUTPUT_LINE_STRIP;
        break;
    case 2:
        flat->geometry_output = DXIL_IR_GEOMETRY_OUTPUT_TRIANGLE_STRIP;
        break;
    default:
        break;
    }
    flat->position_changes =
        flat_position(gs->emulate_depth_negative_one_to_one, gs->clip_disable, gs->turn_y);
    flat->geometry_max_vertices = gs->output_vertices;
    flat->geometry_instances = gs->num_invocations;
}

/* What a hull and a domain shader are told of the tessellator between them, in DXIL's numbers.
 * How an edge is divided into powers of two is Integer here as in Vulkan's. */
static void flat_hull(dxil_ir_program_t* flat, const gcn_tess_control_info_t* tcs) {
    static const uint32_t partitionings[4] = {
        DXIL_IR_TESS_PARTITIONING_INTEGER, DXIL_IR_TESS_PARTITIONING_INTEGER,
        DXIL_IR_TESS_PARTITIONING_ODD, DXIL_IR_TESS_PARTITIONING_EVEN};

    flat->tess_domain = tcs->tess_type + DXIL_IR_TESS_DOMAIN_ISOLINE;
    flat->tess_partitioning = partitionings[tcs->tess_partitioning & 3u];
    flat->tess_output = tcs->tess_topology + DXIL_IR_TESS_OUTPUT_POINT;
    flat->tess_one_thread = gcn_is_passthrough(tcs) ? 1 : 0;
    flat->tess_points_in = tcs->num_input_control_points;
    flat->tess_points_out =
        flat->tess_one_thread ? tcs->num_input_control_points : tcs->num_threads;
    flat->tess_parameters_in = gcn_parameters_in(tcs->ls_stride);
    flat->tess_parameters_out = gcn_parameters_in(tcs->hs_output_cp_stride);
}

static void flat_domain(dxil_ir_program_t* flat, const gcn_tess_eval_info_t* tes,
                        const gcn_info_t* info) {
    uint32_t i;

    flat->tess_domain = tes->tess_type + DXIL_IR_TESS_DOMAIN_ISOLINE;
    flat->tess_points_in = tes->num_control_points;
    flat->tess_parameters_in = gcn_parameters_in(tes->hs_output_cp_stride);
    flat->absent_patches = tes->absent_patches;
    flat->extra_parameters = tes->extra_parameters;
    for (i = 0; i < 32; i++) {
        if (info->stores[IR_ATTRIBUTE_PARAMETER_0 + i]) {
            flat->extra_parameters &= ~((uint32_t)1 << i);
        }
    }
}

/* The parameters a vertex shader before a hull shader has not, of those its size says the hull
 * shader may read */
static uint32_t flat_missing(const gcn_info_t* info, uint32_t parameters) {
    uint32_t missing = 0;
    uint32_t i;

    for (i = 0; i < 32 && i < parameters; i++) {
        if (!info->stores[IR_ATTRIBUTE_PARAMETER_0 + i]) {
            missing |= (uint32_t)1 << i;
        }
    }
    return missing;
}

void gcn_flatten_program(dxil_ir_program_t* flat, const gcn_program_t* program,
                         const gcn_runtime_info_t* runtime) {
    const gcn_info_t* const info = program->info;
    dxil_ir_image_t* images;
    uint32_t i;

    memset(flat, 0, sizeof(*flat));
    dxil_flatten(flat, program->blocks, program->block_count, program->syntax_nodes,
                 program->node_count);
    images = (dxil_ir_image_t*)ir_scratch_take(program->blocks[0]->pool,
                                               info->image_count * sizeof(*images));
    for (i = 0; i < info->image_count; i++) {
        uint32_t words[8];

        gcn_image_sharp(&info->images[i], info->flat, words);
        flat_image(&images[i], &info->images[i], words);
    }
    flat->images = images;
    flat->image_count = info->image_count;

    /* The buffer the recompiler gathers the user data registers and constants in: the same place
     * among the program's buffers as the SPIR-V back end's */
    flat->user_data_buffer = DXIL_IR_NO_BUFFER;
    for (i = 0; i < info->buffer_count; i++) {
        if (info->buffers[i].buffer_kind == GCN_BUFFER_USER_DATA) {
            flat->user_data_buffer = i;
        }
    }
    flat->stage = flat_stage(info->hw_stage, info->sw_stage);
    if (info->sw_stage == GCN_STAGE_DOMAIN) {
        flat_domain(flat, &runtime->sw.tes, info);
    }
    switch (info->hw_stage) {
    case GCN_HARDWARE_LOCAL:
        flat->extra_parameters = flat_missing(info, gcn_parameters_in(runtime->hw.ls.ls_stride));
        break;
    case GCN_HARDWARE_HULL:
        flat_hull(flat, &runtime->sw.tcs);
        break;
    case GCN_HARDWARE_GEOMETRY: {
        gcn_runtime_info_t meeting = *runtime;

        gcn_runtime_meet(&meeting, info->loads, info->stores, info->uses_patches);
        flat->absent_parameters = meeting.hw.gs.absent_parameters;
        flat->extra_parameters = meeting.hw.gs.extra_parameters;
        flat_geometry(flat, &runtime->hw.gs);
        break;
    }
    case GCN_HARDWARE_VERTEX: {
        const gcn_hw_vertex_info_t* const vs = &runtime->hw.vs;

        if (info->sw_stage == GCN_STAGE_VERTEX) {
            gcn_runtime_info_t meeting = *runtime;

            gcn_runtime_meet(&meeting, info->loads, info->stores, info->uses_patches);
            flat->extra_parameters = meeting.hw.vs.extra_parameters;
        }
        flat->position_changes =
            flat_position(vs->emulate_depth_negative_one_to_one, vs->clip_disable, vs->turn_y);
        if (vs->store_positions && info->sw_stage == GCN_STAGE_VERTEX) {
            /* Behind the two below, whether they are there or not. Without a register left for it
             * nothing is stored. */
            const uint32_t number = info->buffer_count + (vs->clip_disable ? 1u : 0u) + 1u;

            if (number < DXIL_EMIT_BUFFERS_MAX) {
                flat->position_changes |= DXIL_IR_POSITION_STORED;
                flat->position_run = number;
            }
        }
        break;
    }
    case GCN_HARDWARE_PIXEL:
        for (i = 0; i < GCN_RUNTIME_INPUTS; i++) {
            flat->input_ways[i] = flat_way(info->fs_interpolation[i]);
            /* The game says which of the stage before's parameters each is (SPIR-V: the input's
             * location) */
            flat->input_parameters[i] =
                (uint8_t)(i < runtime->hw.fs.num_inputs ? (runtime->hw.fs.inputs[i] & 0x1Fu) + 1u
                                                        : 0);
        }
        /* Whole numbers go to a target of them as they are (SPIR-V: the output's type) */
        for (i = 0; i < GCN_RUNTIME_TARGETS; i++) {
            /* A second color goes to the first target */
            const uint32_t target = i == 1 && runtime->hw.fs.dual_source_blending ? 0 : i;
            const uint32_t number_format = runtime->hw.fs.color_buffers[target].number_format;

            if (number_format == IR_NUMBER_UINT || number_format == IR_NUMBER_SINT) {
                flat->target_types |= flat_component(number_format) << i * 2u;
            }
        }
        /* As the SPIR-V back end's execution mode says it */
        if (runtime->hw.fs.depth_before_shader ||
            (runtime->hw.fs.early_z && (info->usage_bits & IR_USES_STORAGE_IMAGES) &&
             !(info->usage_bits & IR_USES_DISCARD) && !info->stores[IR_ATTRIBUTE_DEPTH] &&
             !info->stores[IR_ATTRIBUTE_STENCIL_REFERENCE] &&
             !info->stores[IR_ATTRIBUTE_SAMPLE_MASK])) {
            flat->pixel_ways |= DXIL_IR_PIXEL_TESTED_BEFORE;
        }
        break;
    case GCN_HARDWARE_COMPUTE:
        for (i = 0; i < 3; i++) {
            flat->group_size[i] = runtime->hw.cs.workgroup_size[i];
        }
        flat->shared_memory_size =
            runtime->hw.cs.shared_memory_size + info->shared_memory_scratch_size;
        break;
    default:
        break;
    }
    if (flat->position_changes & DXIL_IR_POSITION_WINDOW) {
        flat->position_buffer = info->buffer_count;
    }
    if (runtime->props.knows_scale && gcn_info_counts_pixels(info)) {
        /* Behind that. One with no register left for it draws as at the game's size. */
        const uint32_t number =
            info->buffer_count + (flat->position_changes & DXIL_IR_POSITION_WINDOW ? 1u : 0u);

        flat->scale_buffer = number < DXIL_EMIT_BUFFERS_MAX ? number + 1u : 0u;
    }
}

/* --- Dumps --- */

int gcn_dump_path(char* path, const gcn_info_t* info, const char* kind, const char* suffix) {
    const size_t length = c_get_user_path(C_USER_PATH_SHADER, path, GCN_DUMP_PATH_ROOM);

    if (length + 128 >= GCN_DUMP_PATH_ROOM) {
        return 0;
    }
    strcpy(path + length, "/dumps");
    path_mkdir(path);
    sprintf(path + length, "/dumps/%s_0x%016llx.%.40s%.40s", gcn_stage_name(info->hw_stage),
            (unsigned long long)info->pgm_hash, kind, suffix);
    return 1;
}

void gcn_dump_file(const gcn_info_t* info, const char* kind, const char* suffix, const void* bytes,
                   size_t size) {
    char path[GCN_DUMP_PATH_ROOM];

    if (gcn_dump_path(path, info, kind, suffix)) {
        filestream_write_file(path, bytes, (int64_t)size);
    }
}

/* A dump is where the DXIL translator meets a game's own programs on every renderer */
static void dump_flat(const gcn_program_t* program, const gcn_runtime_info_t* runtime) {
    ir_inst_pool_t* const pool = program->blocks[0]->pool;
    char reason[DXIL_REASON_ROOM + 1] = "refused NotAProgram";
    dxil_ir_program_t flat;
    void* bytes;
    size_t room;
    size_t size;

    gcn_flatten_program(&flat, program, runtime);
    room = dxil_ir_file_size(&flat);
    bytes = ir_scratch_take(pool, room);
    size = dxil_ir_file_write(&flat, bytes, room);
    if (size != 0) {
        gcn_dump_file(program->info, "", "irflat.bin", bytes, size);
    }
    /* One whose lists do not hold a value or a block it names is not the translator's to take */
    if (dxil_ir_file_check(&flat) != 0) {
        dxil_translation_t translation;

        if (dxil_translate(&translation, &flat, pool)) {
            gcn_dump_file(program->info, "", "dxil", translation.container,
                          translation.container_size);
            return;
        }
        dxil_translation_refusal(&translation, &flat, reason);
    }
    strcat(reason, "\n");
    gcn_dump_file(program->info, "", "dxil.refused.txt", reason, strlen(reason));
}

void gcn_dump_program(const gcn_program_t* program, const char* kind,
                      const gcn_runtime_info_t* runtime) {
    ir_inst_pool_t* pool;
    ir_text_t text;
    ir_text_t structure;

    if (!emu_settings_get_dump_shaders()) {
        return;
    }
    pool = program->blocks[0]->pool;
    memset(&text, 0, sizeof(text));
    text.pool = pool;
    structure = text;
    ir_write_program(&text, &structure, program->blocks, program->block_count,
                     program->syntax_nodes, program->node_count);
    gcn_dump_file(program->info, kind, "irprogram.txt", text.characters, text.text_size);
    gcn_dump_file(program->info, kind, "asl.txt", structure.characters, structure.text_size);
    /* (the earlier dumps are of a program whose scratch memory is still in use) */
    if (runtime) {
        dump_flat(program, runtime);
        ir_scratch_reset(pool);
    }
}
