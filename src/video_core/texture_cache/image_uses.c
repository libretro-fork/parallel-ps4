/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "video_core/texture_cache/image_uses.h"

int image_uses_meet(const view_shape_range_t* a, const view_shape_range_t* b, int is_volume) {
    if ((uint32_t)a->base.level + a->extent.levels <= b->base.level ||
        (uint32_t)b->base.level + b->extent.levels <= a->base.level) {
        return 0;
    }
    return is_volume || ((uint32_t)a->base.layer + a->extent.layers > b->base.layer &&
                         (uint32_t)b->base.layer + b->extent.layers > a->base.layer);
}

VkImageAspectFlags image_uses_loop(const image_uses_t* uses) {
    VkImageAspectFlags aspects = 0;
    if (!uses->meets_target) {
        return 0;
    }
    if (!uses->is_depth) {
        return VK_IMAGE_ASPECT_COLOR_BIT;
    }
    if (uses->reads_depth && uses->writes_depth) {
        aspects |= VK_IMAGE_ASPECT_DEPTH_BIT;
    }
    if (uses->reads_stencil && uses->writes_stencil) {
        aspects |= VK_IMAGE_ASPECT_STENCIL_BIT;
    }
    return aspects;
}

static void image_uses_of_colour(const image_uses_t* uses, image_state_t* state) {
    state->pl_stage = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
    state->access_mask =
        VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT;
    state->layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    if (!uses->meets_target) {
        return;
    }
    state->pl_stage = VK_PIPELINE_STAGE_2_ALL_GRAPHICS_BIT;
    state->access_mask |= VK_ACCESS_2_SHADER_READ_BIT;
    state->layout = uses->has_loop_layout ? VK_IMAGE_LAYOUT_ATTACHMENT_FEEDBACK_LOOP_OPTIMAL_EXT
                                          : VK_IMAGE_LAYOUT_GENERAL;
    if (uses->is_stored) {
        state->access_mask |= VK_ACCESS_2_SHADER_WRITE_BIT;
        state->layout = VK_IMAGE_LAYOUT_GENERAL;
    }
}

static void image_uses_of_depth(const image_uses_t* uses, image_state_t* state) {
    const int is_read = uses->meets_target;
    state->access_mask = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT;
    if (!uses->writes_depth && !uses->writes_stencil) {
        /* Sampled or not: such draws often come in turns, and all of them can do with the same */
        state->pl_stage = VK_PIPELINE_STAGE_2_ALL_GRAPHICS_BIT;
        state->access_mask |= VK_ACCESS_2_SHADER_READ_BIT;
        state->layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
        return;
    }
    state->pl_stage =
        VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
    state->access_mask |= VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    if (is_read) {
        state->pl_stage = VK_PIPELINE_STAGE_2_ALL_GRAPHICS_BIT;
        state->access_mask |= VK_ACCESS_2_SHADER_READ_BIT;
    }
    if (image_uses_loop(uses)) {
        state->layout = VK_IMAGE_LAYOUT_GENERAL;
    } else if (!uses->writes_depth) {
        state->layout = VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_STENCIL_ATTACHMENT_OPTIMAL;
    } else if (!uses->has_stencil) {
        state->layout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
    } else if (is_read) {
        state->layout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_STENCIL_READ_ONLY_OPTIMAL;
    } else {
        state->layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    }
}

void image_uses_target(const image_uses_t* uses, image_state_t* state) {
    if (uses->is_depth) {
        image_uses_of_depth(uses, state);
    } else {
        image_uses_of_colour(uses, state);
    }
}

int image_uses_texture(const image_uses_t* uses, int is_written, image_state_t* state) {
    if (uses->meets_target) {
        image_uses_target(uses, state);
        return 1;
    }
    state->pl_stage = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    state->access_mask = VK_ACCESS_2_SHADER_READ_BIT;
    if (is_written || uses->is_stored) {
        state->access_mask |= VK_ACCESS_2_SHADER_WRITE_BIT;
        state->layout = VK_IMAGE_LAYOUT_GENERAL;
        return uses->is_shared;
    }
    state->layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    if (uses->is_depth) {
        /* And ready to be tested against by a draw that follows */
        state->access_mask |= VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT;
        state->layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
    }
    return 0;
}
