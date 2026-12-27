/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* A render pass as Vulkan is told it (vk_pass.h), and which draws go on in one */

#include <stdio.h>
#include <string.h>

#include "video_core/renderer_vulkan/vk_pass.h"

static int failures;

static void check(int ok, const char* what) {
    if (!ok) {
        printf("vk_pass_test: FAILED: %s\n", what);
        failures++;
    }
}

static int name;

static void usual(vk_pass_t* pass) {
    memset(pass, 0, sizeof(*pass));
    pass->width = 1920;
    pass->height = 1080;
    pass->layer_count = 1;
    pass->colour_count = 3; /* the second is none */
    pass->colours[0].view = (VkImageView)(void*)&name;
    pass->colours[0].layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    pass->colours[2] = pass->colours[0];
    pass->depth = pass->colours[0];
    pass->depth.layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    pass->depth.has_depth = 1;
    pass->depth.has_stencil = 1;
}

static void test_goes_on(void) {
    vk_pass_t open;
    vk_pass_t draw;
    usual(&draw);
    check(!vk_pass_clears(&draw), "nothing is cleared");
    open = draw;
    vk_pass_begun(&open);
    check(vk_pass_same(&open, &draw), "the same targets again");
    open.colours[2].clears = 1;
    open.colours[2].clear_value[3] = 5;
    open.depth.clears = 1;
    open.depth.clear_value[0] = 0x3f800000u;
    open.depth.clears_stencil = 1;
    open.depth.clear_value[1] = 7;
    check(vk_pass_clears(&open) && !vk_pass_same(&open, &draw), "a clear is another pass");
    vk_pass_begun(&open);
    check(!vk_pass_clears(&open) && vk_pass_same(&open, &draw),
          "what follows in one that began with a clear goes on in it");
    draw.depth.clears_stencil = 1;
    check(vk_pass_clears(&draw) && !vk_pass_same(&open, &draw), "and another clear does not");
    draw.depth.clears_stencil = 0;
    draw.depth.layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
    check(!vk_pass_same(&open, &draw), "nor another layout");
}

static void test_describe(void) {
    static const struct {
        VkImageLayout layout;
        int stores_depth;
        int stores_stencil;
    } layouts[5] = {{VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, 1, 1},
                    {VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL, 0, 0},
                    {VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_STENCIL_ATTACHMENT_OPTIMAL, 0, 1},
                    {VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_STENCIL_READ_ONLY_OPTIMAL, 1, 0},
                    {VK_IMAGE_LAYOUT_GENERAL, 1, 1}};
    vk_pass_t pass;
    vk_pass_info_t info;
    unsigned i;
    usual(&pass);
    pass.colours[2].clears = 1;
    pass.colours[2].clear_value[1] = 9;
    pass.depth.clears_stencil = 1;
    pass.depth.clear_value[1] = 7;
    vk_pass_describe(&pass, &info);
    check(info.info.colorAttachmentCount == 3 && info.info.pColorAttachments == info.colours &&
              info.info.renderArea.extent.width == 1920 &&
              info.info.renderArea.extent.height == 1080 && info.info.layerCount == 1,
          "the pass");
    check(info.colours[0].imageView == pass.colours[0].view &&
              info.colours[0].loadOp == VK_ATTACHMENT_LOAD_OP_LOAD &&
              info.colours[1].imageView == VK_NULL_HANDLE &&
              info.colours[2].loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR &&
              info.colours[2].clearValue.color.uint32[1] == 9,
          "its colours");
    check(info.info.pDepthAttachment == &info.depth &&
              info.info.pStencilAttachment == &info.stencil &&
              info.depth.loadOp == VK_ATTACHMENT_LOAD_OP_LOAD &&
              info.stencil.loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR &&
              info.stencil.clearValue.depthStencil.stencil == 7,
          "its depth and stencil");
    for (i = 0; i < 5u; i++) {
        pass.depth.layout = layouts[i].layout;
        vk_pass_describe(&pass, &info);
        check((info.depth.storeOp == VK_ATTACHMENT_STORE_OP_STORE) == layouts[i].stores_depth &&
                  (info.stencil.storeOp == VK_ATTACHMENT_STORE_OP_STORE) ==
                      layouts[i].stores_stencil,
              "what can be written is stored");
    }
    pass.depth.has_depth = 0;
    pass.depth.has_stencil = 0;
    vk_pass_describe(&pass, &info);
    check(!info.info.pDepthAttachment && !info.info.pStencilAttachment, "neither");
}

int main(void) {
    test_goes_on();
    test_describe();
    if (failures) {
        return 1;
    }
    printf("vk_pass_test: passed\n");
    return 0;
}
