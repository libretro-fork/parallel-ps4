/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "shader_recompiler/backend/spirv/emit_spirv.h"

#include <string.h>

#include "common/c_bridge.h"
#include "core/emulator_settings.h"
#include "shader_recompiler/backend/spirv/spirv_shader.h"
#include "shader_recompiler/frontend/translate/gcn_translate.h"

/* The parameters of four floats in so many bytes */
/* The descriptors the shader's buffers and images are given, into the program's scratch memory */
static void describe_resources(spirv_shader_t* shader, const gcn_info_t* info,
                               ir_inst_pool_t* pool) {
    spirv_buffer_use_t* const buffers = (spirv_buffer_use_t*)ir_scratch_take_zeroed(
        pool, info->buffer_count * sizeof(spirv_buffer_use_t));
    spirv_image_use_t* const images = (spirv_image_use_t*)ir_scratch_take_zeroed(
        pool, info->image_count * sizeof(spirv_image_use_t));
    uint32_t i;

    for (i = 0; i < info->buffer_count; i++) {
        const gcn_buffer_resource_t* const buffer = &info->buffers[i];

        buffers[i].used_types = buffer->used_types;
        buffers[i].buffer_kind = buffer->buffer_kind;
        buffers[i].is_written = buffer->is_written;
        /* The game's that all threads are to see the writes to, and shared memory that became a
         * buffer */
        if (buffer->is_written && buffer->buffer_kind == GCN_BUFFER_SHARED_MEMORY) {
            buffers[i].is_coherent = 1;
        } else if (buffer->is_written) {
            uint32_t words[4];

            gcn_buffer_sharp(buffer, info->flat, info->pgm_base, words);
            buffers[i].is_coherent = GCN_BUFFER_MEMORY_TYPE(words) == GCN_MEMORY_SHARED;
        }
    }
    for (i = 0; i < info->image_count; i++) {
        const gcn_image_resource_t* const image = &info->images[i];
        uint32_t words[8];
        uint32_t data_format;

        gcn_image_sharp(image, info->flat, words);
        data_format = GCN_IMAGE_DATA_FORMAT(words);
        images[i].view_type = (uint8_t)gcn_image_view(words, image->is_array);
        images[i].data_format = (uint8_t)gcn_map_data_format(data_format);
        images[i].number_format =
            (uint8_t)gcn_map_number_format(GCN_IMAGE_NUMBER_FORMAT(words), data_format);
        images[i].is_storage = image->is_written;
        images[i].is_atomic = image->is_atomic;
        images[i].is_raw = (uint8_t)gcn_image_is_raw(image, words);
        images[i].has_level_views = image->level_binding == GCN_LEVELS_ARRAY;
        images[i].binding_count = (uint8_t)gcn_image_bindings(image, words);
    }
    shader->buffers = buffers;
    shader->images = images;
    shader->buffer_count = info->buffer_count;
    shader->image_count = info->image_count;
    shader->sampler_count = info->sampler_count;
}

static void describe_vertex_inputs(spirv_shader_t* shader, const gcn_info_t* info) {
    gcn_fetch_t storage;
    const gcn_fetch_t* const fetch = gcn_info_find_fetch(info, info->user_data, &storage);
    uint32_t i;

    if (!fetch) {
        return;
    }
    shader->input_count = fetch->num_attributes;
    for (i = 0; i < fetch->num_attributes; i++) {
        uint32_t sharp[4];

        gcn_info_attribute_sharp(info, info->user_data, &fetch->attributes[i], sharp);
        shader->input_formats[i] = (uint8_t)gcn_map_number_format(GCN_BUFFER_NUMBER_FORMAT(sharp),
                                                                  GCN_BUFFER_DATA_FORMAT(sharp));
        shader->is_input_by_instance[i] = fetch->attributes[i].instance_data != 0;
    }
}

static void describe_pixels(spirv_shader_t* shader, const gcn_info_t* info,
                            const gcn_pixel_info_t* fs) {
    uint32_t i;

    shader->inputs = fs->inputs;
    shader->input_qualifiers = (const uint8_t(*)[2])info->fs_interpolation;
    shader->input_count = fs->num_inputs + (fs->clip_distance_emulation ? 1u : 0u);
    shader->pixel_registers = fs->addressed_registers;
    shader->reads_clip_distances = fs->clip_distance_emulation;
    shader->is_tested_before = fs->depth_before_shader;
    shader->may_be_tested_before = fs->early_z;
    /* Without a second color it is a shader as any other, whatever it is blended with */
    shader->has_dual_source =
        fs->dual_source_blending && info->stores[IR_ATTRIBUTE_RENDER_TARGET_0 + 1];
    for (i = 0; i < SPIRV_TARGETS; i++) {
        shader->target_formats[i] = (uint8_t)fs->color_buffers[i].number_format;
        shader->squared_targets |= (uint8_t)(fs->color_buffers[i].blend_self_scale << i);
    }
    if (shader->has_dual_source) {
        /* The second color is one of the first target's too, whatever the registers of a second
         * target say, and is not what is blended */
        shader->target_formats[1] = shader->target_formats[0];
        shader->squared_targets &= (uint8_t)~2u;
    }
}

/* What the stages before the rasterizer hand on, and the workgroups */
static void describe_stage(spirv_shader_t* shader, const gcn_info_t* info,
                           const gcn_runtime_info_t* runtime) {
    uint32_t i;

    switch (info->sw_stage) {
    case GCN_STAGE_VERTEX:
        describe_vertex_inputs(shader, info);
        if (info->hw_stage == GCN_HARDWARE_LOCAL) {
            shader->vertex_outputs = gcn_parameters_in(runtime->hw.ls.ls_stride);
        }
        break;
    case GCN_STAGE_HULL: {
        const gcn_tess_control_info_t* const tcs = &runtime->sw.tcs;

        shader->is_one_thread = gcn_is_passthrough(tcs);
        shader->vertex_inputs = gcn_parameters_in(tcs->ls_stride);
        shader->vertex_outputs = gcn_parameters_in(tcs->hs_output_cp_stride);
        /* The register has the number of threads. A shader that hands its control points on has
         * one, and as many points as come in. */
        shader->point_count =
            shader->is_one_thread ? tcs->num_input_control_points : tcs->num_threads;
        break;
    }
    case GCN_STAGE_DOMAIN: {
        const gcn_tess_eval_info_t* const tes = &runtime->sw.tes;

        shader->vertex_inputs = gcn_parameters_in(tes->hs_output_cp_stride);
        shader->tess_type = (uint8_t)tes->tess_type;
        shader->tess_partitioning = (uint8_t)tes->tess_partitioning;
        shader->tess_topology = (uint8_t)tes->tess_topology;
        break;
    }
    case GCN_STAGE_GEOMETRY: {
        const gcn_geometry_info_t* const gs = &runtime->hw.gs;

        shader->vertex_inputs = gs->in_vertex_data_size / 4 - 1; /* The position is one of them */
        shader->vertex_outputs = info->gs_num_params;
        shader->point_count = gs->output_vertices;
        shader->run_count = gs->num_invocations;
        shader->input_primitive = (uint8_t)gs->in_primitive;
        shader->output_primitive = (uint8_t)gs->out_primitive[0];
        break;
    }
    case GCN_STAGE_PIXEL:
        describe_pixels(shader, info, &runtime->hw.fs);
        break;
    case GCN_STAGE_COMPUTE:
        for (i = 0; i < 3; i++) {
            shader->group_size[i] = runtime->hw.cs.workgroup_size[i];
        }
        shader->shared_bytes = runtime->hw.cs.shared_memory_size + info->shared_memory_scratch_size;
        break;
    default:
        c_assert_fail(__FILE__, __LINE__, "describe_stage", "A stage there is none of");
    }
    if (info->hw_stage == GCN_HARDWARE_VERTEX) {
        const gcn_hw_vertex_info_t* const vs = &runtime->hw.vs;

        shader->has_wide_depth = vs->emulate_depth_negative_one_to_one;
        shader->has_window_places = vs->clip_disable;
        shader->stores_positions = vs->store_positions && info->sw_stage == GCN_STAGE_VERTEX;
    }
}

const uint32_t* gcn_emit_spirv(spv_module_t* spv, const shader_profile_t* host,
                               const gcn_runtime_info_t* runtime, const gcn_program_t* program,
                               gcn_bindings_t* bindings, size_t* word_count) {
    const gcn_info_t* const info = program->info;
    spirv_shader_t shader;
    spirv_program_t code;

    memset(&shader, 0, sizeof(shader));
    shader.shader_stage = info->sw_stage;
    shader.hardware_stage = info->hw_stage;
    shader.shader_hash = info->pgm_hash;
    shader.usage_bits = info->usage_bits;
    shader.shared_types = info->shared_types;
    shader.patches_used = info->uses_patches;
    shader.reads_game_memory = info->uses_dma;
    shader.loads = info->loads;
    shader.stores = info->stores;
    shader.first_binding = bindings->unified;
    shader.first_buffer = bindings->buffer;
    shader.denorm_modes[0] = runtime->props.fp_denorm_mode32;
    shader.denorm_modes[1] = runtime->props.fp_denorm_mode16_64;
    shader.round_modes[0] = runtime->props.fp_round_mode32;
    shader.round_modes[1] = runtime->props.fp_round_mode16_64;
    shader.knows_scale = runtime->props.knows_scale && gcn_info_counts_pixels(info);
    describe_resources(&shader, info, program->blocks[0]->pool);
    describe_stage(&shader, info, runtime);
    gcn_info_add_bindings(info, info->flat, bindings);

    code.nodes = program->syntax_nodes;
    code.blocks = program->blocks;
    code.node_count = program->node_count;
    code.block_count = program->block_count;
    /* Debug names only for a shader that is dumped, where they are read */
    spv->names = emu_settings_get_dump_shaders() ? 1 : 0;
    return spirv_write_shader(spv, host, &shader, &code, word_count);
}
