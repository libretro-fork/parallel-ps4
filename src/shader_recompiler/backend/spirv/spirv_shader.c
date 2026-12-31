/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* A whole shader: what is around its code, and what it asks of the host. */

#include "shader_recompiler/backend/spirv/spirv_shader.h"

#include <stdio.h>

#include "common/c_bridge.h"
#include "common/run_once.h"
#include "shader_recompiler/backend/spirv/spirv_writer.h"
#include "shader_recompiler/backend/spirv/spv_positions.h"
#include "shader_recompiler/frontend/translate/gcn_translate.h"
#include "shader_recompiler/ir/passes/resources.h"

/* SPI_PS_INPUT_ADDR's bits of inputs taken at each sample */
#define PIXEL_REGISTERS_OF_SAMPLES 0x11u

static void warn(const char* text) {
    c_log(C_LOG_RENDER_RECOMPILER, C_LOG_LEVEL_WARNING, "spirv_write_shader", "%s", text);
}

/* --- What of the host's is used --- */

typedef struct usage_rule {
    uint32_t usage_bit;
    uint32_t capability;
} usage_rule_t;

static const usage_rule_t usage_rules[] = {
    {IR_USES_FP16, SpvCapabilityFloat16},
    {IR_USES_FP64, SpvCapabilityFloat64},
    {IR_USES_STORAGE_IMAGES, SpvCapabilityStorageImageExtendedFormats},
    {IR_USES_STORAGE_IMAGES, SpvCapabilityStorageImageReadWithoutFormat},
    {IR_USES_STORAGE_IMAGES, SpvCapabilityStorageImageWriteWithoutFormat},
    {IR_USES_GATHER, SpvCapabilityImageGatherExtended},
    {IR_USES_LANE_ID, SpvCapabilityGroupNonUniform},
    {IR_USES_QUAD, SpvCapabilityGroupNonUniformQuad},
    {IR_USES_SHUFFLE, SpvCapabilityGroupNonUniformShuffle},
    {IR_USES_BALLOT, SpvCapabilityGroupNonUniformBallot},
    {IR_USES_BUFFER_INT64_ATOMICS | IR_USES_SHARED_INT64_ATOMICS, SpvCapabilityInt64Atomics},
};

static void ask_for(spv_module_t* spv, uint32_t capability, const char* extension) {
    spv_AddExtension(spv, extension);
    spv_AddCapability(spv, capability);
}

static void ask_for_pixels(spirv_writer_t* writer) {
    const spirv_shader_t* const shader = writer->shader;
    const shader_profile_t* const host = writer->host;
    spv_module_t* const spv = writer->spv;

    if (host->supports_amd_shader_explicit_vertex_parameter) {
        spv_AddExtension(spv, "SPV_AMD_shader_explicit_vertex_parameter");
    } else if (host->supports_fragment_shader_barycentric) {
        ask_for(spv, SpvCapabilityFragmentBarycentricKHR, "SPV_KHR_fragment_shader_barycentric");
        spv_AddCapability(spv, SpvCapabilityInterpolationFunction);
    }
    if (writer->inputs[IR_ATTRIBUTE_SAMPLE_INDEX] ||
        shader->pixel_registers & PIXEL_REGISTERS_OF_SAMPLES) {
        spv_AddCapability(spv, SpvCapabilitySampleRateShading);
    }
    if (writer->inputs[IR_ATTRIBUTE_RENDER_TARGET_INDEX]) {
        spv_AddCapability(spv, SpvCapabilityGeometry);
    }
    if (writer->outputs[IR_ATTRIBUTE_STENCIL_REFERENCE]) {
        ask_for(spv, SpvCapabilityStencilExportEXT, "SPV_EXT_shader_stencil_export");
    }
    if (shader->usage_bits & IR_USES_DISCARD) {
        spv_AddCapability(spv, SpvCapabilityDemoteToHelperInvocation);
    }
}

static void ask_for_all(spirv_writer_t* writer) {
    const spirv_shader_t* const shader = writer->shader;
    const shader_profile_t* const host = writer->host;
    const uint32_t uses = shader->usage_bits;
    spv_module_t* const spv = writer->spv;
    uint32_t i;

    spv_AddCapability(spv, SpvCapabilityImage1D);
    spv_AddCapability(spv, SpvCapabilitySampled1D);
    spv_AddCapability(spv, SpvCapabilityImageQuery);
    spv_AddCapability(spv, SpvCapabilityInt8);
    spv_AddCapability(spv, SpvCapabilityInt16);
    spv_AddCapability(spv, SpvCapabilityInt64);
    spv_AddCapability(spv, SpvCapabilityStorageBuffer8BitAccess);
    spv_AddCapability(spv, SpvCapabilityStorageBuffer16BitAccess);
    for (i = 0; i < sizeof(usage_rules) / sizeof(usage_rules[0]); i++) {
        if (uses & usage_rules[i].usage_bit) {
            spv_AddCapability(spv, usage_rules[i].capability);
        }
    }
    C_ASSERT_MSG(!(uses & IR_USES_BUFFER_INT64_ATOMICS) || host->supports_buffer_int64_atomics,
                 "spirv_write_shader",
                 "Shader requires support for atomic Int64 buffer operations that your Vulkan "
                 "instance does not advertise");
    C_ASSERT_MSG(!(uses & IR_USES_SHARED_INT64_ATOMICS) || host->supports_shared_int64_atomics,
                 "spirv_write_shader",
                 "Shader requires support for atomic Int64 shared memory operations that your "
                 "Vulkan instance does not advertise");
    if (uses & IR_USES_STORAGE_IMAGES && host->supports_image_load_store_lod) {
        ask_for(spv, SpvCapabilityImageReadWriteLodAMD, "SPV_AMD_shader_image_load_store_lod");
    }
    for (i = 0; i < shader->image_count; i++) {
        if (writer->images[i].is_storage && writer->images[i].view_type == IR_IMAGE_2D_MSAA) {
            spv_AddCapability(spv, SpvCapabilityStorageImageMultisample);
        }
    }
    if ((uses & IR_USES_IMAGE_FLOAT_MIN_MAX && host->supports_image_fp32_atomic_min_max) ||
        (uses & IR_USES_BUFFER_FLOAT_MIN_MAX && host->supports_buffer_fp32_atomic_min_max)) {
        ask_for(spv, SpvCapabilityAtomicFloat32MinMaxEXT, "SPV_EXT_shader_atomic_float_min_max");
    }
    if (writer->inputs[IR_ATTRIBUTE_SUBGROUP_LT_MASK]) {
        spv_AddCapability(spv, SpvCapabilityGroupNonUniformBallot);
    }
    if (uses & IR_USES_CLOCK) {
        if (writer->has_clock) {
            ask_for(spv, SpvCapabilityShaderClockKHR, "SPV_KHR_shader_clock");
        } else {
            warn("Shader requires support for ShaderClockKHR capability that your Vulkan "
                 "instance does not advertise. Results may vary");
        }
    }
    if (shader->reads_game_memory) {
        ask_for(spv, SpvCapabilityPhysicalStorageBufferAddresses,
                "SPV_KHR_physical_storage_buffer");
    }
    if (shader->stores_positions) {
        spv_positions_enable(spv);
    }
    if (writer->is_shared_aliased && host->supports_workgroup_explicit_memory_layout) {
        ask_for(spv, SpvCapabilityWorkgroupMemoryExplicitLayoutKHR,
                "SPV_KHR_workgroup_memory_explicit_layout");
        spv_AddCapability(spv, SpvCapabilityWorkgroupMemoryExplicitLayout16BitAccessKHR);
    }

    switch (shader->shader_stage) {
    case GCN_STAGE_PIXEL:
        ask_for_pixels(writer);
        return;
    case GCN_STAGE_COMPUTE:
        return;
    case GCN_STAGE_GEOMETRY:
        spv_AddCapability(spv, SpvCapabilityGeometry);
        if (writer->outputs[IR_ATTRIBUTE_VIEWPORT_INDEX]) {
            spv_AddCapability(spv, SpvCapabilityMultiViewport);
        }
        return;
    case GCN_STAGE_VERTEX:
        ask_for(spv, SpvCapabilityDrawParameters, "SPV_KHR_shader_draw_parameters");
        break;
    default:
        spv_AddCapability(spv, SpvCapabilityTessellation);
        break;
    }
    if (writer->outputs[IR_ATTRIBUTE_RENDER_TARGET_INDEX]) {
        spv_AddCapability(spv, SpvCapabilityShaderLayer);
    }
    if (writer->outputs[IR_ATTRIBUTE_VIEWPORT_INDEX]) {
        spv_AddCapability(spv, SpvCapabilityShaderViewportIndex);
    }
}

/* --- What the shader is --- */

/* The primitives a geometry shader is given, by liverpool_primitive_type (liverpool_values.h) */
static uint32_t input_mode_of(uint32_t primitive_type) {
    switch (primitive_type) {
    case 1:
        return SpvExecutionModeInputPoints;
    case 2:
    case 3:
        return SpvExecutionModeInputLines;
    case 10:
    case 11:
        return SpvExecutionModeInputLinesAdjacency;
    case 12:
    case 13:
        return SpvExecutionModeInputTrianglesAdjacency;
    default: /* (spirv_define_interface has seen that it is one of them) */
        return SpvExecutionModeTriangles;
    }
}

static uint32_t mode_of(const uint32_t* modes, uint32_t count, uint32_t which, const char* what) {
    C_ASSERT_MSG(which < count, "spirv_write_shader", what);
    return modes[which];
}

static uint32_t set_modes(const spirv_writer_t* writer, uint32_t function) {
    static const uint32_t domains[3] = {SpvExecutionModeIsolines, SpvExecutionModeTriangles,
                                        SpvExecutionModeQuads};
    /* The second goes by powers of two, which the host has none of: whole numbers are nearest */
    static const uint32_t spacings[4] = {SpvExecutionModeSpacingEqual, SpvExecutionModeSpacingEqual,
                                         SpvExecutionModeSpacingFractionalOdd,
                                         SpvExecutionModeSpacingFractionalEven};
    static const uint32_t given[3] = {SpvExecutionModeOutputPoints, SpvExecutionModeOutputLineStrip,
                                      SpvExecutionModeOutputTriangleStrip};
    const spirv_shader_t* const shader = writer->shader;
    const uint8_t* const stores = shader->stores;
    spv_module_t* const spv = writer->spv;

    switch (shader->shader_stage) {
    case GCN_STAGE_COMPUTE:
        spv_AddExecutionMode3(spv, function, SpvExecutionModeLocalSize, shader->group_size[0],
                              shader->group_size[1], shader->group_size[2]);
        return SpvExecutionModelGLCompute;
    case GCN_STAGE_HULL:
        spv_AddExecutionMode1(spv, function, SpvExecutionModeOutputVertices, shader->point_count);
        return SpvExecutionModelTessellationControl;
    case GCN_STAGE_DOMAIN:
        if (shader->tess_partitioning == 1) {
            warn("Tessellation partitioning Pow2 has no Vulkan equivalent, falling back to "
                 "SpacingEqual");
        }
        spv_AddExecutionMode0(spv, function,
                              mode_of(domains, 3, shader->tess_type, "Tessellation primitive"));
        spv_AddExecutionMode0(
            spv, function, mode_of(spacings, 4, shader->tess_partitioning, "Tessellation spacing"));
        spv_AddExecutionMode0(spv, function,
                              shader->tess_topology == 3 ? SpvExecutionModeVertexOrderCcw
                                                         : SpvExecutionModeVertexOrderCw);
        return SpvExecutionModelTessellationEvaluation;
    case GCN_STAGE_GEOMETRY:
        spv_AddExecutionMode0(spv, function, input_mode_of(shader->input_primitive));
        spv_AddExecutionMode0(spv, function,
                              mode_of(given, 3, shader->output_primitive, "Output primitive type"));
        spv_AddExecutionMode1(spv, function, SpvExecutionModeOutputVertices, shader->point_count);
        spv_AddExecutionMode1(spv, function, SpvExecutionModeInvocations, shader->run_count);
        return SpvExecutionModelGeometry;
    case GCN_STAGE_VERTEX:
        return SpvExecutionModelVertex;
    default:
        break;
    }
    spv_AddExecutionMode0(spv, function,
                          writer->host->lower_left_origin_mode ? SpvExecutionModeOriginLowerLeft
                                                               : SpvExecutionModeOriginUpperLeft);
    if (stores[IR_ATTRIBUTE_DEPTH]) {
        spv_AddExecutionMode0(spv, function, SpvExecutionModeDepthReplacing);
    }
    C_ASSERT_MSG(!shader->is_tested_before || !stores[IR_ATTRIBUTE_DEPTH], "spirv_write_shader",
                 "DEPTH_BEFORE_SHADER enabled with depth exporting shader");
    /* Where the console may test before, only where what the shader does besides its colour
     * depends on it: storage writes, and nothing an early test would change */
    if (shader->is_tested_before ||
        (shader->may_be_tested_before && shader->usage_bits & IR_USES_STORAGE_IMAGES &&
         !(shader->usage_bits & IR_USES_DISCARD) && !stores[IR_ATTRIBUTE_DEPTH] &&
         !stores[IR_ATTRIBUTE_STENCIL_REFERENCE] && !stores[IR_ATTRIBUTE_SAMPLE_MASK])) {
        spv_AddExecutionMode0(spv, function, SpvExecutionModeEarlyFragmentTests);
    }
    return SpvExecutionModelFragment;
}

/* --- How it counts with floats --- */

enum { WIDTH_16, WIDTH_32, WIDTH_64, WIDTHS };

/* liverpool_fp_denorm and liverpool_fp_round (liverpool_values.h) */
#define DENORMS_FLUSHED 0
#define DENORMS_KEPT 3
#define ROUND_NEAREST 0
#define ROUND_TO_ZERO 3

typedef struct float_mode {
    uint32_t capability;
    uint32_t execution_mode;
    const char* wanting; /* said once of each width */
} float_mode_t;

enum { MODE_FLUSH, MODE_KEEP, MODE_TO_ZERO, MODE_EXACT, FLOAT_MODES };

static const float_mode_t float_modes[FLOAT_MODES] = {
    {SpvCapabilityDenormFlushToZero, SpvExecutionModeDenormFlushToZero,
     "Float%u denorm flushing is not supported by the GPU"},
    {SpvCapabilityDenormPreserve, SpvExecutionModeDenormPreserve,
     "Float%u denorm preserving is not supported by the GPU"},
    {SpvCapabilityRoundingModeRTZ, SpvExecutionModeRoundingModeRTZ,
     "Float%u rounding to zero is not supported by the GPU"},
    {SpvCapabilitySignedZeroInfNanPreserve, SpvExecutionModeSignedZeroInfNanPreserve,
     "Float%u signed zero/inf/nan preserve mode is not supported by the GPU"}};

static void set_float_mode(spv_module_t* spv, uint32_t function, uint32_t mode, uint32_t width,
                           int is_supported) {
    static run_once_t is_said[FLOAT_MODES][WIDTHS];
    const float_mode_t* const how = &float_modes[mode];

    if (is_supported) {
        spv_AddCapability(spv, how->capability);
        spv_AddExecutionMode1(spv, function, how->execution_mode, 16u << width);
    } else if (run_once_first(&is_said[mode][width])) {
        c_log(C_LOG_RENDER_RECOMPILER, C_LOG_LEVEL_WARNING, "set_float_mode", how->wanting,
              16u << width);
    }
}

static void warn_once(run_once_t* once, const char* text) {
    if (run_once_first(once)) {
        warn(text);
    }
}

static void set_float_modes(const spirv_writer_t* writer, uint32_t function) {
    static run_once_t is_said[4];
    const spirv_shader_t* const shader = writer->shader;
    const shader_profile_t* const host = writer->host;
    spv_module_t* const spv = writer->spv;
    const uint8_t* const denorms = shader->denorm_modes;
    const uint8_t* const rounds = shader->round_modes;
    int has[WIDTHS];
    uint32_t i;

    has[WIDTH_16] = (shader->usage_bits & IR_USES_FP16) != 0;
    has[WIDTH_32] = 1;
    has[WIDTH_64] = (shader->usage_bits & IR_USES_FP64) != 0;
    spv_AddExtension(spv, "SPV_KHR_float_controls");
    for (i = 0; i < WIDTHS; i++) {
        const int is_other = i != WIDTH_32; /* 16 and 64 bits have one setting */

        if (!has[i]) {
            continue;
        }
        if (is_other && denorms[1] != denorms[0] && !host->supports_denorm_behavior_independence) {
            warn_once(&is_said[0], "Float32 and Float16/64 denorm modes are different but the "
                                   "GPU does not support that");
        } else if (denorms[is_other] == DENORMS_FLUSHED) {
            set_float_mode(spv, function, MODE_FLUSH, i,
                           i == WIDTH_16   ? host->support_fp16_denorm_flush
                           : i == WIDTH_32 ? host->support_fp32_denorm_flush
                                           : host->support_fp64_denorm_flush);
        } else if (is_other && denorms[1] == DENORMS_KEPT) {
            set_float_mode(spv, function, MODE_KEEP, i,
                           i == WIDTH_16 ? host->support_fp16_denorm_preserve
                                         : host->support_fp64_denorm_preserve);
        } else {
            warn_once(&is_said[1], "Unknown FP denorm mode");
        }
        if (is_other && rounds[1] != rounds[0] && !host->supports_rounding_mode_independence) {
            warn_once(&is_said[2], "Float32 and Float16/64 rounding modes are different but the "
                                   "GPU does not support that");
        } else if (rounds[is_other] == ROUND_TO_ZERO) {
            set_float_mode(spv, function, MODE_TO_ZERO, i,
                           i == WIDTH_16   ? host->support_fp16_round_to_zero
                           : i == WIDTH_32 ? host->support_fp32_round_to_zero
                                           : host->support_fp64_round_to_zero);
        } else if (rounds[is_other] != ROUND_NEAREST) {
            warn_once(&is_said[3], "Unimplemented FP rounding mode");
        }
        if (!host->fast_shader_math) {
            set_float_mode(spv, function, MODE_EXACT, i,
                           i == WIDTH_16   ? host->support_fp16_signed_zero_inf_nan_preserve
                           : i == WIDTH_32 ? host->support_fp32_signed_zero_inf_nan_preserve
                                           : host->support_fp64_signed_zero_inf_nan_preserve);
        }
    }
}

/* --- */

static void describe_host(spirv_writer_t* writer) {
    const shader_profile_t* const host = writer->host;
    const uint32_t stage = writer->shader->shader_stage;

    writer->is_pixel = stage == GCN_STAGE_PIXEL;
    writer->is_hull = stage == GCN_STAGE_HULL;
    /* The stages before the rasterizer keep each step, so that a position comes out the same in
     * every pipeline it is worked out in */
    writer->is_contracted =
        host->fast_shader_math && (stage == GCN_STAGE_PIXEL || stage == GCN_STAGE_COMPUTE);
    writer->has_broken_clamp = host->has_broken_spirv_clamp;
    writer->has_three_operand = host->supports_trinary_minmax;
    writer->has_clock = host->supports_shader_subgroup_clock;
    writer->has_buffer_float_extremes = host->supports_buffer_fp32_atomic_min_max;
    writer->has_image_float_extremes = host->supports_image_fp32_atomic_min_max;
    writer->has_storage_levels = host->supports_image_load_store_lod;
    writer->has_cube_faces = host->supports_native_cube_calc;
}

const uint32_t* spirv_write_shader(spv_module_t* spv, const shader_profile_t* host,
                                   const spirv_shader_t* shader, const spirv_program_t* program,
                                   size_t* word_count) {
    ir_inst_pool_t* const pool = program->blocks[0]->pool;
    spirv_writer_t* const writer = (spirv_writer_t*)ir_scratch_take(pool, sizeof(spirv_writer_t));
    spirv_buffer_t* const buffers =
        (spirv_buffer_t*)ir_scratch_take(pool, shader->buffer_count * sizeof(spirv_buffer_t));
    spirv_image_t* const images =
        (spirv_image_t*)ir_scratch_take(pool, shader->image_count * sizeof(spirv_image_t));
    uint32_t* const samplers =
        (uint32_t*)ir_scratch_take(pool, shader->sampler_count * sizeof(uint32_t));
    const uint32_t* words;
    uint32_t function;
    uint32_t model;

    memset(writer, 0, offsetof(spirv_writer_t, interfaces));
    writer->spv = spv;
    writer->host = host;
    writer->shader = shader;
    describe_host(writer);
    C_ASSERT_MSG(spv_module_reset(spv, 4096), "spirv_write_shader", "SPIR-V module: out of memory");
    spv_SetMemoryModel(spv,
                       shader->reads_game_memory || shader->stores_positions
                           ? SpvAddressingModelPhysicalStorageBuffer64
                           : SpvAddressingModelLogical,
                       SpvMemoryModelGLSL450);
    if (spv->names) {
        char text[24];

        sprintf(text, "0x%08x%08x", (unsigned)(shader->shader_hash >> 32),
                (unsigned)shader->shader_hash);
        spv_String(spv, text);
    }
    spv_AddCapability(spv, SpvCapabilityShader);

    spirv_define_types(writer, (shader->usage_bits & IR_USES_FP16) != 0,
                       (shader->usage_bits & IR_USES_FP64) != 0);
    spirv_define_interface(writer);
    spirv_define_shared_memory(writer);
    spirv_define_buffers(writer, buffers);
    spirv_define_images(writer, images, samplers);
    spirv_define_functions(writer);

    function = spv_OpFunction(spv, writer->type_ids[SPIRV_TYPE_VOID], SpvFunctionControlMaskNone,
                              spv_TypeFunction0(spv, writer->type_ids[SPIRV_TYPE_VOID]));
    spirv_write_code(writer, program->nodes, program->node_count, program->blocks,
                     program->block_count);
    spv_OpFunctionEnd(spv);
    if (writer->loop_counter) {
        C_ASSERT(writer->interface_count < SPIRV_INTERFACES_MAX, "spirv_write_shader");
        writer->interfaces[writer->interface_count++] = writer->loop_counter;
    }

    model = set_modes(writer, function);
    spv_AddEntryPoint(spv, model, function, "main", writer->interfaces, writer->interface_count);
    ask_for_all(writer);
    set_float_modes(writer, function);
    words = spv_module_finish(spv, host->supported_spirv, 0, word_count);
    C_ASSERT_MSG(words, "spirv_write_shader", "SPIR-V module: out of memory");
    ir_scratch_reset(pool);
    return words;
}
