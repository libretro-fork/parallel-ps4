/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "video_core/renderer_vulkan/vk_pass.h"

#include <string.h>

int vk_pass_same(const vk_pass_t* open, const vk_pass_t* wanted) {
    return memcmp(open, wanted, sizeof(*open)) == 0;
}

int vk_pass_clears(const vk_pass_t* pass) {
    uint32_t i;
    for (i = 0; i < pass->colour_count; i++) {
        if (pass->colours[i].clears) {
            return 1;
        }
    }
    return pass->depth.clears || pass->depth.clears_stencil;
}

static void pass_target_begun(vk_pass_target_t* target) {
    target->clears = 0;
    target->clears_stencil = 0;
    memset(target->clear_value, 0, sizeof(target->clear_value));
}

void vk_pass_begun(vk_pass_t* pass) {
    uint32_t i;
    for (i = 0; i < pass->colour_count; i++) {
        pass_target_begun(&pass->colours[i]);
    }
    pass_target_begun(&pass->depth);
}

/* What is only read is not stored: that is a write, which those who read it too wait for */
static VkAttachmentStoreOp pass_store(VkImageLayout layout, VkImageLayout is_read) {
    return layout == VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL || layout == is_read
               ? VK_ATTACHMENT_STORE_OP_NONE
               : VK_ATTACHMENT_STORE_OP_STORE;
}

static void pass_attachment(VkRenderingAttachmentInfo* out, const vk_pass_target_t* target,
                            int clears) {
    out->sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
    out->imageView = target->view;
    out->imageLayout = target->layout;
    out->loadOp = clears ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
    out->storeOp = VK_ATTACHMENT_STORE_OP_STORE;
}

void vk_pass_describe(const vk_pass_t* pass, vk_pass_info_t* info) {
    const vk_pass_target_t* const depth = &pass->depth;
    uint32_t i;
    memset(info, 0, sizeof(*info));
    for (i = 0; i < pass->colour_count; i++) {
        const vk_pass_target_t* const colour = &pass->colours[i];
        pass_attachment(&info->colours[i], colour, colour->clears);
        memcpy(info->colours[i].clearValue.color.uint32, colour->clear_value,
               sizeof(colour->clear_value));
    }
    pass_attachment(&info->depth, depth, depth->clears);
    info->depth.storeOp =
        pass_store(depth->layout, VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_STENCIL_ATTACHMENT_OPTIMAL);
    memcpy(&info->depth.clearValue.depthStencil.depth, &depth->clear_value[0], sizeof(float));
    pass_attachment(&info->stencil, depth, depth->clears_stencil);
    info->stencil.storeOp =
        pass_store(depth->layout, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_STENCIL_READ_ONLY_OPTIMAL);
    info->stencil.clearValue.depthStencil.stencil = depth->clear_value[1];

    info->info.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
    info->info.renderArea.extent.width = pass->width;
    info->info.renderArea.extent.height = pass->height;
    info->info.layerCount = pass->layer_count;
    info->info.colorAttachmentCount = pass->colour_count;
    info->info.pColorAttachments = info->colours;
    info->info.pDepthAttachment = depth->has_depth ? &info->depth : NULL;
    info->info.pStencilAttachment = depth->has_stencil ? &info->stencil : NULL;
}
