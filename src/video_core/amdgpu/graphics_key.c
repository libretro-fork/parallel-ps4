/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "video_core/amdgpu/graphics_key.h"

#include <string.h>

#include "shader_recompiler/gcn_sharp.h"
#include "shader_recompiler/ir/passes/resources.h"
#include "video_core/amdgpu/blend.h"
#include "video_core/amdgpu/liverpool_values.h"
#include "video_core/amdgpu/registers.h"
#include "video_core/amdgpu/sample_locs.h"
#include "video_core/amdgpu/targets.h"
#include "video_core/renderer_vulkan/liverpool_vk.h"

#define BITS(word, shift, count) ((word) >> (shift) & (((uint32_t)1 << (count)) - 1u))
#define BIT(word, shift) ((word) >> (shift) & 1u)

static const uint32_t* key_target(const uint32_t* regs, uint32_t index) {
    return &regs[AMDGPU_REG_COLOR_BUFFERS + index * AMDGPU_COLOUR_WORDS];
}

/* Four bits for each target, in one register */
static uint32_t key_of_target(uint32_t word, uint32_t index) {
    return word >> (index * 4u) & 15u;
}

/* Whether anything is drawn into target @index: there is one, and some of it is written */
static int key_has_target(const uint32_t* regs, uint32_t index) {
    const uint32_t* const words = key_target(regs, index);
    return words[0] != 0 && AMDGPU_COLOUR_FORMAT(words) != 0 &&
           key_of_target(regs[AMDGPU_REG_COLOR_TARGET_MASK], index) != 0;
}

static int key_takes_colors(const uint32_t* regs) {
    return BITS(regs[AMDGPU_REG_COLOR_CONTROL], 4, 3) != 0;
}

static int key_has_blend(const uint32_t* regs, uint32_t index) {
    return AMDGPU_BLEND_IS_ON(regs[AMDGPU_REG_BLEND_CONTROL + index]) &&
           !AMDGPU_COLOUR_IS_BLEND_BYPASSED(key_target(regs, index));
}

uint32_t amdgpu_target_count(uint32_t written) {
    uint32_t count = 0;
    for (; written; written >>= 1) {
        count++;
    }
    return count;
}

uint32_t amdgpu_target_blend(const uint32_t* regs, uint32_t index, const gcn_target_info_t* target,
                             int* is_exact) {
    *is_exact = 1;
    if (!key_has_blend(regs, index)) {
        return 0;
    }
    /* (what the shader does not give the target is taken for one) */
    return amdgpu_blend_of(regs[AMDGPU_REG_BLEND_CONTROL + index],
                           key_of_target(regs[AMDGPU_REG_COLOR_SHADER_MASK], index) >> 3 != 0,
                           target->blend_self_scale, target->number_format, is_exact);
}

uint32_t amdgpu_target_writes(const uint32_t* regs, uint32_t index,
                              const gcn_target_info_t* target) {
    const uint32_t mask = key_of_target(regs[AMDGPU_REG_COLOR_TARGET_MASK], index);
    uint32_t writes = 0;
    uint32_t i;
    for (i = 0; i < 4u; i++) {
        const uint32_t selector = target->selectors[i];
        const uint32_t from = selector >= (uint32_t)LIVERPOOL_SWIZZLE_RED
                                  ? selector - (uint32_t)LIVERPOOL_SWIZZLE_RED
                                  : i;
        writes |= (mask >> from & 1u) << i;
    }
    return writes;
}

/* Of a target what the pixel shader is made for */
static void key_describe_target(const uint32_t* regs, uint32_t index, gcn_target_info_t* target) {
    const uint32_t* const words = key_target(regs, index);
    const uint32_t blend = regs[AMDGPU_REG_BLEND_CONTROL + index];
    const uint32_t format = AMDGPU_COLOUR_FORMAT(words);
    const uint32_t number = amdgpu_colour_number(words);
    const uint32_t selectors = amdgpu_colour_selectors(words);
    uint32_t i;
    target->data_format = gcn_map_data_format(format);
    target->number_format = gcn_map_number_format(number, format);
    target->number_conversion = gcn_map_conversion(number, format);
    target->export_format = key_of_target(regs[AMDGPU_REG_COLOR_EXPORT_FORMAT], index);
    for (i = 0; i < 4u; i++) {
        target->selectors[i] = (uint8_t)(selectors >> (3u * i) & 7u);
    }
    target->blend_self_scale = key_has_blend(regs, index) &&
                               (AMDGPU_BLEND_FUNC(blend) == (uint32_t)LIVERPOOL_BLEND_FUNC_MIN ||
                                AMDGPU_BLEND_FUNC(blend) == (uint32_t)LIVERPOOL_BLEND_FUNC_MAX) &&
                               AMDGPU_BLEND_SOURCE(blend) == (uint32_t)LIVERPOOL_BLEND_SRC_COLOR &&
                               AMDGPU_BLEND_TARGET(blend) == (uint32_t)LIVERPOOL_BLEND_DST_COLOR;
}

static int key_has_depth(const uint32_t* regs) {
    const uint32_t* const depth = &regs[AMDGPU_REG_DEPTH_BUFFER];
    return AMDGPU_DEPTH_ADDRESS(depth, 0) != 0 &&
           AMDGPU_DEPTH_FORMAT(depth) != (uint32_t)LIVERPOOL_Z_INVALID;
}

static int key_has_stencil(const uint32_t* regs) {
    const uint32_t* const depth = &regs[AMDGPU_REG_DEPTH_BUFFER];
    return AMDGPU_DEPTH_STENCIL(depth, 0) != 0 &&
           AMDGPU_DEPTH_STENCIL_FORMAT(depth) == (uint32_t)LIVERPOOL_STENCIL_FORMAT_8;
}

void amdgpu_graphics_key_begin(const uint32_t* regs, amdgpu_graphics_key_t* key) {
    const uint32_t* const depth = &regs[AMDGPU_REG_DEPTH_BUFFER];
    const uint32_t clipper = regs[AMDGPU_REG_CLIPPER_CONTROL];
    const uint32_t polygons = regs[AMDGPU_REG_POLYGON_CONTROL];
    const int has_depth = key_has_depth(regs);
    const int has_stencil = key_has_stencil(regs);
    uint32_t i;
    memset(key, 0, sizeof(*key));
    key->z_format = has_depth ? AMDGPU_DEPTH_FORMAT(depth) : (uint32_t)LIVERPOOL_Z_INVALID;
    key->stencil_format = has_stencil != 0;
    key->depth_clamp_enable = !BIT(regs[AMDGPU_REG_DEPTH_RENDER_OVERRIDE], 16);
    key->depth_clip_enable = BITS(clipper, 26, 2) == 0; /* neither the near nor the far is off */
    key->clip_space = BIT(clipper, 19);
    key->provoking_vtx_last = BIT(polygons, 19);
    key->prim_type = liverpool_vk_primitive_class(regs[AMDGPU_REG_PRIMITIVE_TYPE]);
    key->polygon_mode =
        BITS(polygons, 3, 2) ? BITS(polygons, 5, 3) : (uint32_t)LIVERPOOL_POLYGON_FILL;
    key->patch_control_points =
        BIT(regs[AMDGPU_REG_STAGE_ENABLE], 2) ? BITS(regs[AMDGPU_REG_LS_HS_CONFIG], 8, 6) : 0;
    key->logic_op = BITS(regs[AMDGPU_REG_COLOR_CONTROL], 16, 8);
    key->depth_samples = (uint8_t)(has_depth || has_stencil ? AMDGPU_DEPTH_SAMPLES(depth) : 1u);
    key->num_samples = key->depth_samples;
    for (i = 0; i < GCN_RUNTIME_TARGETS && key_takes_colors(regs); i++) {
        if (key_has_target(regs, i)) {
            key_describe_target(regs, i, &key->color_buffers[i]);
        }
    }
}

/* Whether the pixel shader runs for each sample: it reads the sample's number, or an input taken
 * at the sample */
static int key_runs_per_sample(const uint32_t* regs, const gcn_info_t* pixel) {
    const uint32_t inputs = regs[AMDGPU_REG_PS_INPUT_ADDR];
    return BIT(inputs, 0) || BIT(inputs, 4) ||
           (pixel && (pixel->loads[IR_ATTRIBUTE_SAMPLE_INDEX] ||
                      pixel->loads[IR_ATTRIBUTE_BARYCENTRIC_NO_PERSPECTIVE + 2] ||
                      pixel->loads[IR_ATTRIBUTE_BARYCENTRIC_SMOOTH + 2]));
}

static uint32_t key_sample_grid(const amdgpu_key_host_t* host, uint32_t samples) {
    return samples == 2   ? host->sample_grids[1]
           : samples == 4 ? host->sample_grids[2]
           : samples == 8 ? host->sample_grids[3]
                          : 0u;
}

uint32_t amdgpu_graphics_key_end(const uint32_t* regs, const amdgpu_key_host_t* host,
                                 const gcn_info_t* pixel, amdgpu_graphics_key_t* key) {
    uint32_t color_samples = 0;
    uint32_t inexact = 0;
    uint32_t grid;
    int is_one_number = 1;
    uint32_t i;
    key->mrt_mask = pixel ? pixel->mrt_mask : 0;
    key->num_color_attachments = amdgpu_target_count(key->mrt_mask);

    /* (those behind the last that is written too: they are nothing to the pipeline) */
    for (i = 0; i < GCN_RUNTIME_TARGETS && key_takes_colors(regs); i++) {
        gcn_target_info_t* const target = &key->color_buffers[i];
        const uint32_t before = color_samples;
        if (!key_has_target(regs, i)) {
            continue;
        }
        if (!BIT(key->mrt_mask, i)) {
            memset(target, 0, sizeof(*target));
            continue;
        }
        /* What is only the shader's: another one has another hash */
        target->number_conversion = 0;
        target->export_format = 0;
        if (!host->has_blends_dynamic) {
            int is_exact;
            key->blends[i] = amdgpu_target_blend(regs, i, target, &is_exact);
            inexact |= (uint32_t)!is_exact << i;
        }
        if (!host->has_write_masks_dynamic) {
            key->write_masks[i] = amdgpu_target_writes(regs, i, target);
        }
        color_samples = AMDGPU_COLOUR_SAMPLES(key_target(regs, i));
        is_one_number &= color_samples == before || before == 0;
        key->color_samples[i] = (uint8_t)color_samples;
        if (color_samples > key->num_samples) {
            key->num_samples = (uint8_t)color_samples;
        }
    }

    if (color_samples == 0) {
        key->logic_op = LIVERPOOL_LOGIC_COPY; /* of nothing */
    } else {
        /* All colours get as many samples as depth has where the device can not do otherwise.
         *
         * A pixel shader that runs once for each sample writes a colour for each. With fewer colour
         * samples than depth samples (what VK_NV_framebuffer_mixed_samples allows, and forbids
         * together with sample shading) the samples past the colour target's have nowhere to go:
         * Sekiro's checkerboard pass, one colour sample over two of depth, lost the GPU device that
         * way with a write to address nothing. */
        const int is_other =
            (key_has_depth(regs) || key_has_stencil(regs)) && color_samples != key->depth_samples;
        const int is_mixed_done =
            host->has_mixed_depth_samples &&
            !(color_samples < key->depth_samples && key_runs_per_sample(regs, pixel));
        if (is_one_number ? is_other && !is_mixed_done : !host->has_mixed_any_samples) {
            memset(key->color_samples, key->depth_samples, sizeof(key->color_samples));
            key->num_samples = key->depth_samples;
        }
    }

    key->alpha_to_coverage = key->num_samples > 1 && BIT(regs[AMDGPU_REG_ALPHA_TO_MASK], 0) &&
                             !BIT(regs[AMDGPU_REG_DEPTH_SHADER_CONTROL], 11);

    /* A pass whose samples the game has moved (a checkerboard does, from row to row and frame to
     * frame) gets them where the game put them, on a device that can */
    grid = key_sample_grid(host, key->num_samples);
    if (grid) {
        uint8_t locs[AMDGPU_SAMPLE_LOCS_MAX];
        key->sample_locations =
            amdgpu_sample_locs(&regs[AMDGPU_REG_AA_SAMPLE_LOCS], key->num_samples, grid, locs) != 0;
    }
    return inexact;
}
