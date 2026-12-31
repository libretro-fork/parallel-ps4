/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "shader_recompiler/recompiler.h"

#include <stdio.h>
#include <string.h>

#include "common/c_bridge.h"
#include "core/emulator_settings.h"
#include "shader_recompiler/frontend/translate/gcn_translate.h"
#include "shader_recompiler/ir/passes/fold_constants.h"
#include "shader_recompiler/ir/passes/lower.h"
#include "shader_recompiler/ir/passes/resources.h"
#include "shader_recompiler/ir/passes/ssa.h"
#include "shader_recompiler/ir/passes/stages.h"

/* liverpool_tess_type's numbers (liverpool_values.h) */
#define TESS_ISOLINE 0u
#define TESS_QUAD 2u

void gcn_pools_init(gcn_pools_t* pools,
                    void (*read_game)(uint64_t address, void* out, size_t size)) {
    memset(pools, 0, sizeof(*pools));
    pools->read_game = read_game;
    spv_module_init(&pools->spv, spv_module_heap_grow, NULL);
}

void gcn_pools_free(gcn_pools_t* pools) {
    spv_module_free(&pools->spv);
    srt_program_free(&pools->srt);
    gcn_structure_free(&pools->gcn_structure);
    gcn_cfg_free(&pools->gcn_cfg);
    gcn_inst_list_free(&pools->gcn_insts);
    ir_inst_pool_free(&pools->inst_pool);
}

/* Stops the emulator if there is something @wrong with the shader */
static void check_shader(const gcn_info_t* info, const char* wrong) {
    if (wrong) {
        char text[256];

        sprintf(text, "%.180s (shader 0x%016llx)", wrong, (unsigned long long)info->pgm_hash);
        c_assert_fail(__FILE__, __LINE__, "gcn_translate_program", text);
    }
}

/* --- The code --- */

/* What the translation of a pixel shader goes by */
static void describe_pixel_stage(gcn_pixel_stage_t* pixel, gcn_info_t* info,
                                 const gcn_pixel_info_t* fs, const shader_profile_t* host) {
    uint32_t i;
    uint32_t k;

    memset(pixel, 0, sizeof(*pixel));
    for (i = 0; i < GCN_RUNTIME_TARGETS; i++) {
        const gcn_target_info_t* const target = &fs->color_buffers[i];
        gcn_color_target_t* const out = &pixel->targets[i];

        out->export_format = (uint8_t)target->export_format;
        out->number_conversion = (uint8_t)target->number_conversion;
        /* A host whose GPU rounds floats up on the way to such a target needs them a little
         * less */
        out->rounds_up =
            host->needs_unorm_fixup &&
            (target->number_format == IR_NUMBER_UNORM || target->number_format == IR_NUMBER_SNORM ||
             target->number_format == GCN_NUMBER_SRGB) &&
            (target->data_format == IR_FORMAT_8 || target->data_format == IR_FORMAT_8_8 ||
             target->data_format == IR_FORMAT_8_8_8_8);
        for (k = 0; k < 4; k++) {
            const uint8_t selector = target->selectors[k];

            out->component_from[k] = selector >= IR_SELECT_COMPONENT
                                         ? (uint8_t)(selector - IR_SELECT_COMPONENT)
                                         : (uint8_t)k;
        }
    }
    pixel->depth_format = fs->z_export_format;
    pixel->depth_mask = fs->mrtz_mask;
    pixel->has_dual_source = fs->dual_source_blending;
    pixel->reads_vertices = host->supports_amd_shader_explicit_vertex_parameter ||
                            host->supports_fragment_shader_barycentric;
    pixel->is_by_hand = host->needs_manual_interpolation;
    pixel->prefers_flat = host->prefers_flat_inputs;
    pixel->inputs = fs->inputs;
    pixel->input_qualifiers = info->fs_interpolation;
    pixel->target_mask = &info->mrt_mask;
    gcn_describe_pixel(pixel, fs->addressed_registers);
}

/* Which user data an indirect draw's first vertex or instance goes to, by the register of the
 * console's it is written to */
static uint32_t user_register(const gcn_info_t* info, uint32_t sgpr_offset) {
    static const uint16_t first[] = {0, 0x4c, 0, 0xcc, 0, 0x14c, 0};
    uint32_t number;

    if (!sgpr_offset) {
        return GCN_NO_REGISTER;
    }
    number = sgpr_offset - first[info->hw_stage];
    check_shader(info, number < GCN_USER_DATA_WORDS ? NULL : "Out of bounds indirect SGPR copy");
    return number;
}

/* What is in the registers as the program starts */
static void describe_start(gcn_start_t* start, const gcn_info_t* info,
                           const gcn_runtime_info_t* runtime, const shader_profile_t* host,
                           const gcn_fetch_t* fetch) {
    memset(start, 0, sizeof(*start));
    start->start_stage = info->sw_stage;
    start->user_data_count = runtime->props.num_user_data;
    start->input_count = runtime->props.num_input_vgprs;
    switch (info->sw_stage) {
    case GCN_STAGE_VERTEX: {
        const gcn_vertex_info_t* const vs = &runtime->sw.vs;

        start->is_local = info->hw_stage == GCN_HARDWARE_LOCAL;
        start->is_indirect = vs->is_indirect;
        start->counts_from_draw = host->numbers_from_draw_start;
        start->vertex_register = user_register(info, vs->vertex_sgpr_offset);
        start->instance_register = user_register(info, vs->instance_sgpr_offset);
        start->step_rates[0] = vs->step_rate_0;
        start->step_rates[1] = vs->step_rate_1;
        start->fetch = fetch;
        break;
    }
    case GCN_STAGE_PIXEL: {
        const gcn_pixel_info_t* const fs = &runtime->hw.fs;

        start->pixel_registers = fs->addressed_registers;
        start->pixel_enabled = fs->enabled_registers;
        start->sample_count = fs->num_samples;
        start->front_is_bits = fs->front_face_all_bits;
        break;
    }
    case GCN_STAGE_HULL:
        start->has_off_chip = runtime->sw.tcs.offchip_lds_enable != 0;
        break;
    case GCN_STAGE_GEOMETRY:
        start->primitive_type = runtime->hw.gs.in_primitive;
        break;
    case GCN_STAGE_COMPUTE:
        memcpy(start->group_registers, runtime->hw.cs.tgid_enable, sizeof(start->group_registers));
        break;
    default:
        break;
    }
}

/* The fetch shader's own code in place of its call, its loads as the shader's own: for finding
 * faults */
static void inline_fetch_shader(gcn_translator_t* translator, const uint32_t* code) {
    const uint32_t* const end = code + GCN_FETCH_WORDS_MAX;
    const uint32_t* next = code;
    gcn_inst_t inst;

    while (next != end) {
        next = gcn_decode(next, end, &inst);
        if (inst.opcode == GCN_S_SETPC_B64) {
            /* Back to the shader, it is assumed */
            break;
        }
        gcn_translate_inst(translator, &inst);
    }
}

/* A call of the fetch shader, whose address is in @sgpr_base. Gives what it does, where that is
 * known by itself: parsed into @storage, if a snapshot does not have it. */
static const gcn_fetch_t* translate_fetch_shader(gcn_translator_t* translator, gcn_info_t* info,
                                                 const gcn_pools_t* pools, uint32_t sgpr_base,
                                                 gcn_fetch_t* storage) {
    const int is_dumped = emu_settings_get_dump_shaders();
    const int is_inline = emu_settings_get_inline_fetch_shader();
    gcn_vertex_format_t formats[GCN_FETCH_ATTRIBUTES_MAX];
    uint32_t code[GCN_FETCH_WORDS_MAX];
    const gcn_fetch_t* fetch;
    uint32_t i;
    uint32_t k;

    C_ASSERT(info->hw_stage == GCN_HARDWARE_VERTEX || info->hw_stage == GCN_HARDWARE_EXPORT ||
                 info->hw_stage == GCN_HARDWARE_LOCAL,
             "translate_fetch_shader");
    if (is_dumped || is_inline) {
        pools->read_game(gcn_user_address(info->user_data, sgpr_base), code, sizeof(code));
    }
    if (is_inline) {
        inline_fetch_shader(translator, code);
        return NULL;
    }
    info->has_fetch_shader = 1;
    info->fetch_shader_sgpr_base = sgpr_base;
    if (info->snapshot && info->snapshot->discover_only) {
        /* Where the fetch shader is, for the drawing thread to parse: nothing more is wanted */
        return NULL;
    }
    fetch = gcn_info_find_fetch(info, info->user_data, storage);
    C_ASSERT(fetch != NULL, "translate_fetch_shader");
    if (is_dumped) {
        gcn_dump_file(info, "", "fetch.bin", code,
                      fetch->size < sizeof(code) ? fetch->size : sizeof(code));
    }

    /* The V# of each attribute says how many components it has, and of which kind */
    for (i = 0; i < fetch->num_attributes; i++) {
        uint32_t sharp[4];
        uint32_t data_format;
        uint32_t selectors;

        gcn_info_attribute_sharp(info, info->user_data, &fetch->attributes[i], sharp);
        data_format = GCN_BUFFER_DATA_FORMAT(sharp);
        selectors = gcn_map_selectors(data_format, GCN_BUFFER_SELECTORS(sharp));
        formats[i].number_conversion =
            gcn_map_conversion(GCN_BUFFER_NUMBER_FORMAT(sharp), data_format);
        for (k = 0; k < 4; k++) {
            formats[i].selectors[k] = (uint8_t)(selectors >> k * 3 & 7u);
        }
    }
    gcn_translate_fetch(translator, fetch, formats);
    return fetch;
}

/* The blocks @first leads to, each after those it leads to */
static void find_post_order(gcn_program_t* program, ir_block_t* first) {
    ir_scratch_list_t found;
    ir_block_t** blocks;
    size_t bytes;

    memset(&found, 0, sizeof(found));
    ir_post_order(first, &found);
    bytes = found.item_count * sizeof(*blocks);
    blocks = (ir_block_t**)ir_inst_pool_take(first->pool, bytes);
    memcpy(blocks, found.items, bytes);
    program->post_order = blocks;
    program->post_order_count = found.item_count;
    ir_scratch_reset(first->pool);
}

/* The code's blocks, and how they lead to each other */
static void translate_code(gcn_program_t* program, gcn_pools_t* pools, gcn_info_t* info,
                           const gcn_runtime_info_t* runtime, const shader_profile_t* host) {
    ir_inst_pool_t* const pool = &pools->inst_pool;
    ir_block_t** const blocks =
        (ir_block_t**)ir_inst_pool_take(pool, pools->gcn_cfg.num_blocks * sizeof(ir_block_t*));
    const gcn_fetch_t* fetch = NULL;
    gcn_block_t* block;
    gcn_fetch_t storage;
    gcn_pixel_stage_t pixel;
    gcn_spilled_t spilled;
    gcn_translator_t translator;
    gcn_start_t start;

    memset(&translator, 0, sizeof(translator));
    translator.clamps_nan = runtime->props.dx10_clamp;
    /* The field has 8 bits, and all 256 registers are 0 in it */
    translator.vector_count =
        runtime->props.num_allocated_vgprs ? runtime->props.num_allocated_vgprs : 256;
    translator.has_float16 = host->support_float16;
    translator.position_outputs = runtime->hw.vs.outputs[0];
    translator.is_before_tessellation =
        info->sw_stage == GCN_STAGE_VERTEX && runtime->sw.vs.tess_emulated_primitive;
    if (info->hw_stage == GCN_HARDWARE_PIXEL) {
        describe_pixel_stage(&pixel, info, &runtime->hw.fs, host);
        memset(&spilled, 0, sizeof(spilled));
        spilled.next_register = translator.vector_count;
        translator.pixel = &pixel;
        translator.spilled = &spilled;
    }

    program->blocks = blocks;
    for (block = pools->gcn_cfg.first; block; block = block->next) {
        const gcn_inst_t* const insts = pools->gcn_insts.insts + block->begin_index;
        const size_t count = (size_t)(block->end_index - block->begin_index + 1u);
        size_t done;

        block->ir_block = ir_block_new(pool);
        gcn_begin_block(&translator, block->ir_block, block->begin);
        for (done = 0; done < count; done++) {
            done += gcn_translate_code(&translator, insts + done, count - done);
            if (done < count) {
                translator.next_address += insts[done].length;
                fetch = translate_fetch_shader(&translator, info, pools, insts[done].src[0].code,
                                               &storage);
            }
        }
        gcn_end_block(&translator, block->cond);
        blocks[program->block_count++] = block->ir_block;
    }
    describe_start(&start, info, runtime, host, fetch);
    gcn_translate_start(&translator, blocks[0], &start);
    info->translation_failed |= translator.has_failed != 0;
    C_ASSERT_MSG(!info->translation_failed, "gcn_translate_program",
                 "Shader translation has failed");
    for (block = pools->gcn_cfg.first; block; block = block->next) {
        if (block->branch_true) {
            ir_block_add_next(block->ir_block, block->branch_true->ir_block);
        }
        if (block->branch_false) {
            ir_block_add_next(block->ir_block, block->branch_false->ir_block);
        }
    }
    find_post_order(program, blocks[0]);
}

/* --- What the stages are to each other --- */

/* Drops the pixels beyond the clip distances the vertex shader exports, where the host's
 * hardware interpolates them wrongly */
static void emulate_clip_distances(const gcn_program_t* program,
                                   const gcn_runtime_info_t* runtime) {
    if (program->info->sw_stage == GCN_STAGE_PIXEL && runtime->hw.fs.clip_distance_emulation) {
        /* How many the vertex shader has is not known yet: four are taken for the most there are
         * (of eight), so that they take one input, behind the shader's own */
        ir_discard_by_distances(program->blocks[0],
                                IR_ATTRIBUTE_PARAMETER_0 + runtime->hw.fs.num_inputs,
                                GCN_CLIP_DISTANCES_MAX);
    }
}

/* fold_constants.h, for every block, those that lead to others first */
static void fold_constants(const gcn_program_t* program) {
    uint32_t i;

    for (i = program->post_order_count; i-- > 0;) {
        ir_fold_constants(&program->post_order[i]->inst_list);
    }
}

/* Makes the host's inputs, outputs and tessellation levels of what a hull or domain shader does.
 * 0 for a discovery without the draw's tessellation constants: it has found where they are and
 * stopped (gcn_snapshot_t's tess_wanted), the program not changed. */
static int lower_tessellation(gcn_program_t* program, gcn_info_t* info,
                              gcn_runtime_info_t* runtime) {
    const gcn_snapshot_t* const snapshot = info->snapshot;
    gcn_tess_constants_t constants;
    ir_tess_sharp_t sharp;
    ir_tess_info_t tess;

    memset(&sharp, 0, sizeof(sharp));
    check_shader(info, ir_find_tess_constants(program->blocks, program->block_count, &sharp));
    info->tess_consts_ptr_base =
        sharp.pointer_register == IR_TESS_NO_POINTER ? GCN_NO_POINTER : sharp.pointer_register;
    info->tess_consts_dword_offset = (int32_t)sharp.word_offset;
    gcn_info_read_tess(info, info->user_data, &constants);
    gcn_runtime_add_tess(runtime, &constants);
    if (snapshot && snapshot->discover_only && !snapshot->tess) {
        /* Found where the constants are; their values are the next draw's */
        if (snapshot->tess_wanted) {
            *snapshot->tess_wanted = true;
        }
        return 0;
    }

    memset(&tess, 0, sizeof(tess));
    tess.input_stride = constants.ls_stride;
    tess.output_stride = constants.hs_cp_stride;
    tess.patch_words = constants.patch_const_size / 4;
    if (info->sw_stage == GCN_STAGE_HULL) {
        const gcn_tess_control_info_t* const tcs = &runtime->sw.tcs;
        const int is_quad = tcs->tess_type == TESS_QUAD;
        const int is_isoline = tcs->tess_type == TESS_ISOLINE;

        tess.is_hull = 1;
        tess.is_passthrough = gcn_is_passthrough(tcs);
        tess.outer_count = is_isoline ? 2 : is_quad ? 4 : 3;
        tess.inner_count = is_isoline ? 0 : is_quad ? 2 : 1;
    }
    check_shader(info,
                 ir_resolve_tess_constants(program->blocks, program->block_count, &sharp, &tess));
    fold_constants(program);
    check_shader(info, ir_lower_tessellation(program->blocks, program->block_count, &tess));
    return 1;
}

static const char* lower_geometry(const gcn_program_t* program, gcn_info_t* info,
                                  const gcn_geometry_info_t* gs) {
    gcn_copy_shader_t copy;
    ir_geometry_info_t geometry;

    if (!gcn_copy_shader_parse(&copy, gs->copy_code, gs->copy_word_count)) {
        c_log(C_LOG_RENDER_RECOMPILER, C_LOG_LEVEL_ERROR, "lower_geometry",
              "Geometry shader 0x%016llx draws nothing: 0x%016llx, %lu words from 0x%x on, is no "
              "copy shader",
              (unsigned long long)info->pgm_hash, (unsigned long long)gs->copy_hash,
              (unsigned long)gs->copy_word_count,
              (unsigned)(gs->copy_word_count ? gs->copy_code[0] : 0));
    } else if (copy.unknown_count) {
        c_log(C_LOG_RENDER_RECOMPILER, C_LOG_LEVEL_ERROR, "lower_geometry",
              "Geometry shader 0x%016llx lacks %u outputs: copy shader 0x%016llx loads them from "
              "an offset that is not known (0x%x)",
              (unsigned long long)info->pgm_hash, (unsigned)copy.unknown_count,
              (unsigned long long)gs->copy_hash, (unsigned)copy.unknown_code);
    }
    info->gs_num_params = copy.parameter_count;
    geometry.copy = &copy;
    geometry.outputs = gs->outputs[0];
    geometry.vertex_count = gs->output_vertices;
    geometry.vertex_words = gs->out_vertex_data_size;
    if (copy.load_count > geometry.vertex_words) {
        c_log(C_LOG_RENDER_RECOMPILER, C_LOG_LEVEL_WARNING, "lower_geometry",
              "VERT_ITEMSIZE %u is different than actual number of dwords per vertex %u",
              (unsigned)geometry.vertex_words, (unsigned)copy.load_count);
        geometry.vertex_words = copy.load_count;
    }
    return ir_lower_geometry_rings(program->blocks, program->block_count, &geometry);
}

/* Makes outputs and inputs of what the stages before the rasterizer hand on through memory */
static void lower_rings(const gcn_program_t* program, gcn_info_t* info,
                        const gcn_runtime_info_t* runtime) {
    const char* wrong = NULL;

    switch (info->hw_stage) {
    case GCN_HARDWARE_LOCAL:
        wrong = ir_lower_local_outputs(program->blocks, program->block_count);
        break;
    case GCN_HARDWARE_EXPORT:
        wrong = ir_lower_export_ring(program->blocks, program->block_count,
                                     runtime->hw.es.vertex_data_size);
        break;
    case GCN_HARDWARE_GEOMETRY:
        wrong = lower_geometry(program, info, &runtime->hw.gs);
        break;
    default:
        break;
    }
    check_shader(info, wrong);
}

/* Lowers the fixed-function user clip planes in PA_CL_UCP_*, enabled by the UCP_ENA bits of
 * PA_CL_CLIP_CNTL, to clip distances. Planes apply to the post-transform position and change per
 * draw, so they are supplied through a per-draw uniform buffer. */
static void lower_user_clip_planes(const gcn_program_t* program, gcn_info_t* info,
                                   const gcn_runtime_info_t* runtime) {
    const gcn_hw_vertex_info_t* const vs = &runtime->hw.vs;
    const uint32_t binding = info->buffer_count;
    uint32_t i;

    if (info->hw_stage != GCN_HARDWARE_VERTEX) {
        return;
    }
    gcn_info_add_buffer(info, gcn_own_buffer(GCN_BUFFER_CLIP_PLANES, IR_VALUE_F32, 0));
    if (vs->user_clip_plane_mask == 0) {
        return;
    }
    /* GCN clips against user planes and shader-exported distances independently, but both share
     * the eight ClipDistance slots here, and the guest's exports own their indices. Lowering is
     * skipped for such shaders, which restores the previous behavior of clipping by the exported
     * distances alone. */
    for (i = 0; i < vs->num_outputs * 4u; i++) {
        const uint32_t output = vs->outputs[i / 4u][i % 4u];

        if (output >= IR_OUTPUT_CLIP_DISTANCE_0 && output < IR_OUTPUT_END) {
            c_log(C_LOG_RENDER_RECOMPILER, C_LOG_LEVEL_WARNING, "lower_user_clip_planes",
                  "Skipping user clip planes: shader 0x%016llx exports its own clip distances",
                  (unsigned long long)info->pgm_hash);
            return;
        }
    }
    ir_lower_clip_planes(program->blocks, program->block_count, vs->user_clip_plane_mask, binding);
}

/* An indirect draw's first vertex and instance, read from the draw's own arguments where the
 * device does not tell the shader what they are */
static void lower_draw_start(const gcn_program_t* program, gcn_info_t* info,
                             const shader_profile_t* host) {
    if (host->numbers_from_draw_start && info->sw_stage == GCN_STAGE_VERTEX &&
        ir_lower_draw_start(program->blocks, program->block_count, info->buffer_count)) {
        gcn_info_add_buffer(info, gcn_own_buffer(GCN_BUFFER_DRAW_START, IR_VALUE_U32, 0));
    }
}

/* --- Shared memory and waves --- */

static int has_one_bit(uint32_t bits) {
    return bits != 0 && (bits & (bits - 1)) == 0;
}

/* What the host's shared memory cannot be used as is made of words, or put into a buffer */
static void lower_shared_memory(const gcn_program_t* program, gcn_info_t* info,
                                const gcn_runtime_info_t* runtime, const shader_profile_t* host) {
    const uint32_t shared_bytes = runtime->hw.cs.shared_memory_size;
    const int is_laid_over = host->supports_workgroup_explicit_memory_layout;
    const uint32_t binding = info->buffer_count;
    uint32_t types;

    if (info->hw_stage != GCN_HARDWARE_COMPUTE) {
        return;
    }
    if (!is_laid_over) {
        ir_simplify_shared_memory(program->blocks, program->block_count);
    }
    /* A buffer when there is more of it than the host has, or it is used as several types that
     * cannot be laid over each other */
    types = ir_shared_memory_types(program->blocks, program->block_count);
    if (types == 0 ||
        (shared_bytes <= host->max_shared_memory_size && (is_laid_over || has_one_bit(types)))) {
        return;
    }
    gcn_info_add_buffer(info, gcn_own_buffer(GCN_BUFFER_SHARED_MEMORY, types, 1));
    ir_shared_memory_to_buffer(program->blocks, program->block_count, binding, shared_bytes);
}

static uint32_t group_threads(const gcn_compute_info_t* cs) {
    return cs->workgroup_size[0] * cs->workgroup_size[1] * cs->workgroup_size[2];
}

static void insert_shared_barriers(const gcn_program_t* program, const gcn_runtime_info_t* runtime,
                                   const shader_profile_t* host) {
    const gcn_compute_info_t* const cs = &runtime->hw.cs;

    if (program->info->hw_stage != GCN_HARDWARE_COMPUTE || cs->shared_memory_size == 0) {
        return;
    }
    /* The compiler omits the barriers the shader's source asked for when the whole workgroup is
     * in one wave: its threads then run in step, and what one wrote to shared memory is there
     * when another reads it. (A group of 8x4 threads that fills shared memory per thread and
     * then sums over all of them, as UE4's exposure histogram does, has no S_BARRIER in its code
     * at all.) Only a workgroup of more than one wave has to carry its own. */
    ir_insert_shared_barriers(program->syntax_nodes, program->node_count, cs->workgroup_size,
                              group_threads(cs) <= IR_WAVE_LANES && host->needs_lds_barriers);
}

static void lower_waves(const gcn_program_t* program, gcn_info_t* info,
                        const gcn_runtime_info_t* runtime, const shader_profile_t* host) {
    ir_wave_info_t wave;

    if (info->hw_stage != GCN_HARDWARE_COMPUTE || host->subgroup_size >= IR_WAVE_LANES) {
        return;
    }
    wave.host_lanes = host->subgroup_size;
    wave.thread_count = group_threads(&runtime->hw.cs);
    wave.shared_memory_size = runtime->hw.cs.shared_memory_size;
    info->shared_memory_scratch_size = ir_lower_waves(
        program->blocks, program->block_count, program->syntax_nodes, program->node_count, &wave);
}

/* --- User data and resources --- */

/* What the shader reads through its user data, read ahead of it into the flat buffer */
static void flatten_user_data(const gcn_program_t* program, gcn_info_t* info, srt_program_t* srt) {
    check_shader(info, ir_flatten_user_data(program->post_order, program->post_order_count, srt,
                                            GCN_USER_DATA_WORDS, &info->walker, &info->flat_words));
    if (info->walker && emu_settings_get_dump_shaders()) {
        char path[GCN_DUMP_PATH_ROOM];

        if (gcn_dump_path(path, info, "", "srtprogram.txt")) {
            srt_walker_dump(info->walker, path);
        }
    }
    gcn_info_refresh(info);
}

/* Gives the resources ir_discover_resources found their bindings */
static void bind_resources(gcn_info_t* info, ir_resource_t* uses, const shader_profile_t* host) {
    gcn_resources_t resources = gcn_info_resources(info);
    gcn_binding_info_t binding;

    binding.flat = info->flat;
    binding.program_base = info->pgm_base;
    binding.is_pixel = info->hw_stage == GCN_HARDWARE_PIXEL;
    binding.is_compute = info->sw_stage == GCN_STAGE_COMPUTE;
    binding.has_buffer_float_extremes = host->supports_buffer_fp32_atomic_min_max;
    binding.has_image_float_extremes = host->supports_image_fp32_atomic_min_max;
    binding.has_storage_levels = host->supports_image_load_store_lod;
    gcn_bind_resources(&resources, uses, &binding);
    info->buffer_count = resources.buffer_count;
    info->image_count = resources.image_count;
    info->sampler_count = resources.sampler_count;
    info->fmask_count = resources.fmask_count;
}

/* What the program uses, for the back ends and the pipelines */
static void collect_usage(const gcn_program_t* program, gcn_info_t* info) {
    ir_usage_t usage;

    memset(&usage, 0, sizeof(usage));
    usage.loads = info->loads;
    usage.stores = info->stores;
    ir_collect_usage(program->post_order, program->post_order_count, &usage);
    info->usage_bits |= usage.bits;
    info->uses_patches |= usage.patches;
    info->shared_types |= usage.shared_types;
    info->has_bitwise_xor |= (usage.bits & IR_USES_XOR) != 0;
    if ((usage.bits & IR_USES_FLAT_BUFFER) && !info->has_flatbuf) {
        gcn_info_add_buffer(info, gcn_own_buffer(GCN_BUFFER_USER_DATA, IR_VALUE_U32, 0));
        info->has_flatbuf = 1;
    }
    info->uses_dma =
        (usage.bits & IR_USES_GAME_MEMORY) && emu_settings_get_direct_memory_access_enabled();
    if (info->uses_dma) {
        gcn_info_add_buffer(info, gcn_own_buffer(GCN_BUFFER_PAGE_TABLE, IR_VALUE_U64, 1));
        gcn_info_add_buffer(info, gcn_own_buffer(GCN_BUFFER_FAULTS, IR_VALUE_U32, 1));
        c_log(C_LOG_RENDER_RECOMPILER, C_LOG_LEVEL_ERROR, "collect_usage",
              "Enabling DMA for shader 0x%016llx", (unsigned long long)info->pgm_hash);
    }
}

/* --- */

/* Whether a discovery has all that a translation from a snapshot would: the shader reads nothing
 * of the game's beyond its user data, whichever draw it came from */
static int is_whole_discovery(const gcn_info_t* info) {
    return info->snapshot->finished && !info->walker && !info->has_fetch_shader &&
           info->sw_stage != GCN_STAGE_HULL && info->sw_stage != GCN_STAGE_DOMAIN &&
           info->tess_consts_dword_offset < 0;
}

/* The program's ifs and loops, and its blocks in their order */
static void build_syntax(gcn_program_t* program, gcn_pools_t* pools) {
    gcn_syntax_t syntax;
    uint32_t i;

    /* The edges are the structured program's from here on, and phis have none */
    for (i = 0; i < program->block_count; i++) {
        ir_block_clear_edges(program->blocks[i]);
    }
    ir_lower_phis(program->post_order, program->post_order_count, &program->next_register);
    gcn_syntax_build(&syntax, &pools->gcn_structure, &pools->gcn_cfg, &pools->inst_pool);
    program->syntax_nodes = syntax.syntax_nodes;
    program->node_count = syntax.node_count;
    program->blocks = syntax.syntax_blocks;
    program->block_count = syntax.block_count;
    find_post_order(program, syntax.syntax_blocks[0]);
}

void gcn_translate_program(gcn_program_t* program, gcn_pools_t* pools, const uint32_t* code,
                           size_t word_count, gcn_info_t* info, gcn_runtime_info_t* runtime,
                           const shader_profile_t* host) {
    ir_resource_t* resources;

    if (code[0] != 0xBEEB03FFu) { /* s_mov_b32 vcc_hi, #imm */
        c_log(C_LOG_RENDER_RECOMPILER, C_LOG_LEVEL_WARNING, "gcn_translate_program",
              "First instruction is not s_mov_b32 vcc_hi, #imm");
    }
    memset(program, 0, sizeof(*program));
    program->info = info;
    ir_inst_pool_reset(&pools->inst_pool);
    C_ASSERT_MSG(gcn_inst_list_decode(&pools->gcn_insts, code, word_count) &&
                     gcn_cfg_build(&pools->gcn_cfg, pools->gcn_insts.insts, pools->gcn_insts.count,
                                   word_count),
                 "gcn_translate_program", "No memory for a shader");
    translate_code(program, pools, info, runtime, host);
    emulate_clip_distances(program, runtime);

    if (!host->support_float64) {
        ir_lower_doubles(program->blocks, program->block_count);
    }
    ir_ssa_rewrite(program->post_order, program->post_order_count);
    fold_constants(program);
    ir_eliminate_lane_reads(program->blocks, program->block_count);
    if ((info->sw_stage == GCN_STAGE_HULL || info->sw_stage == GCN_STAGE_DOMAIN) &&
        !lower_tessellation(program, info, runtime)) {
        return;
    }
    lower_rings(program, info, runtime);
    gcn_dump_program(program, "pre-res-discover.", NULL);
    resources = ir_discover_resources(program->blocks, program->block_count);
    flatten_user_data(program, info, &pools->srt);
    if (info->snapshot && info->snapshot->discover_only) {
        /* The walker is made: all a discovery is for, unless it can as well go on */
        if (!is_whole_discovery(info)) {
            return;
        }
        *info->snapshot->finished = true;
    }
    gcn_dump_program(program, "pre-res-patch.", NULL);
    bind_resources(info, resources, host);
    lower_shared_memory(program, info, runtime, host);
    lower_user_clip_planes(program, info, runtime);
    lower_draw_start(program, info, host);
    ir_simplify_phis(program->blocks, program->block_count);
    ir_eliminate_inverse_ballots(program->blocks, program->block_count);
    gcn_dump_program(program, "pre-lower-phi.", NULL);

    build_syntax(program, pools);
    ir_ssa_repair(program->post_order, program->post_order_count, &program->next_register);
    ir_ssa_rewrite(program->post_order, program->post_order_count);
    insert_shared_barriers(program, runtime, host);
    ir_eliminate_dead_code(program->post_order, program->post_order_count);
    lower_waves(program, info, runtime, host);
    ir_lower_intrinsics(program->blocks, program->block_count);
    fold_constants(program);
    ir_eliminate_dead_code(program->post_order, program->post_order_count);
    collect_usage(program, info);
    gcn_dump_program(program, "", runtime);
}
