/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The targets of a render pass, and the pass as Vulkan is told it. */

#ifndef SHADPS4_RENDERER_VULKAN_VK_PASS_H
#define SHADPS4_RENDERER_VULKAN_VK_PASS_H

#include <retro_common_api.h>
#include <stdint.h>
#include <vulkan/vulkan.h>

RETRO_BEGIN_DECLS

#define VK_PASS_COLOURS 8u

typedef struct vk_pass_target {
    VkImageView view; /* none: nothing is in this place */
    VkImageLayout layout;
    uint32_t
        clear_value[4]; /* a colour's; or the depth's bits and the stencil. 0 without a clear */
    uint8_t clears;     /* the colour, or the depth */
    uint8_t clears_stencil;
    uint8_t has_depth; /* of the depth target: which of the two it has */
    uint8_t has_stencil;
} vk_pass_target_t;

/* All of its bytes are said, so that two are the same where those are */
typedef struct vk_pass {
    vk_pass_target_t colours[VK_PASS_COLOURS]; /* those past colour_count are nought */
    vk_pass_target_t depth;
    uint16_t width;
    uint16_t height;
    uint16_t layer_count;
    uint16_t colour_count;
} vk_pass_t;

/* Whether what is drawn into @wanted can go on in @open */
int vk_pass_same(const vk_pass_t* open, const vk_pass_t* wanted);

/* What a pass that was begun as @pass is to the draws that follow: what it clears was cleared, and
 * they go on in it if they clear nothing */
void vk_pass_begun(vk_pass_t* pass);
int vk_pass_clears(const vk_pass_t* pass);

/* Filled in as one that has to stay where it is: the first names the others */
typedef struct vk_pass_info {
    VkRenderingInfo info;
    VkRenderingAttachmentInfo colours[VK_PASS_COLOURS];
    VkRenderingAttachmentInfo depth;
    VkRenderingAttachmentInfo stencil;
} vk_pass_info_t;

void vk_pass_describe(const vk_pass_t* pass, vk_pass_info_t* info);

RETRO_END_DECLS

#endif
