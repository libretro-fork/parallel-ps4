/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* What an image has to be in for one draw or dispatch, from all that this has it for: it can be
 * sampled, written to by a shader and drawn into at once, and is in one layout at a time. Nothing
 * here touches a device. */

#ifndef SHADPS4_TEXTURE_CACHE_IMAGE_USES_H
#define SHADPS4_TEXTURE_CACHE_IMAGE_USES_H

#include <retro_common_api.h>
#include <stdint.h>
#include <vulkan/vulkan.h>

#include "video_core/texture_cache/image_states.h"
#include "video_core/texture_cache/view_shape.h"

RETRO_BEGIN_DECLS

typedef struct image_uses {
    uint8_t is_depth;
    uint8_t has_stencil;
    uint8_t has_loop_layout; /* VK_EXT_attachment_feedback_loop_layout, for colours */
    uint8_t is_shared;       /* more than one binding of a shader has it */
    uint8_t is_stored;       /* one of them writes it */
    uint8_t meets_target;    /* one of them has levels and layers that are drawn into, or that depth
                              * is tested against */
    uint8_t reads_depth;     /* with meets_target: what of a depth buffer they read */
    uint8_t reads_stencil;
    uint8_t writes_depth; /* what of it the draw writes, a clear before it included */
    uint8_t writes_stencil;
} image_uses_t;

/* Whether two parts of an image have something in common. The layers of a volume are its slices,
 * which are not apart. */
int image_uses_meet(const view_shape_range_t* a, const view_shape_range_t* b, int is_volume);

/* What a binding needs. @is_written: the binding is one that writes. Returns 1 when all of the
 * image is to be in it, for all that have it, so that it is to be asked for once. */
int image_uses_texture(const image_uses_t* uses, int is_written, image_state_t* state);

/* What the target needs. With meets_target it is what image_uses_texture said */
void image_uses_target(const image_uses_t* uses, image_state_t* state);

/* The aspects the draw reads of what it writes itself: what the draws before it wrote is to be
 * waited for by each */
VkImageAspectFlags image_uses_loop(const image_uses_t* uses);

RETRO_END_DECLS

#endif
