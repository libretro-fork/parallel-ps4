/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* What an image is in for a draw (image_uses.h): every kind of use there is against what Vulkan
 * lets a layout be used for, and how many barriers draws one after another come to. */

#include <stdio.h>
#include <string.h>

#include "video_core/texture_cache/image_uses.h"

static int failures;

static void check(int ok, const char* what) {
    if (!ok) {
        if (failures < 20) {
            printf("image_uses_test: FAILED: %s\n", what);
        }
        failures++;
    }
}

#define CAN_READ 1u  /* by a shader */
#define CAN_WRITE 2u /* as a target */
#define CAN_BOTH 4u  /* at once */

/* What can be done with the depth and with the stencil of an image in a layout */
static void allowed(VkImageLayout layout, unsigned* depth, unsigned* stencil) {
    switch (layout) {
    case VK_IMAGE_LAYOUT_GENERAL:
        *depth = *stencil = CAN_READ | CAN_WRITE | CAN_BOTH;
        break;
    case VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL:
        *depth = *stencil = CAN_READ;
        break;
    case VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL:
        *depth = *stencil = CAN_WRITE;
        break;
    case VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL:
        *depth = CAN_WRITE;
        *stencil = 0;
        break;
    case VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_STENCIL_ATTACHMENT_OPTIMAL:
        *depth = CAN_READ;
        *stencil = CAN_WRITE;
        break;
    case VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_STENCIL_READ_ONLY_OPTIMAL:
        *depth = CAN_WRITE;
        *stencil = CAN_READ;
        break;
    default:
        *depth = *stencil = 0;
        break;
    }
}

static int enough(unsigned can, int reads, int writes) {
    return (!reads || (can & CAN_READ)) && (!writes || (can & CAN_WRITE)) &&
           (!(reads && writes) || (can & CAN_BOTH));
}

static void test_depth(void) {
    unsigned bits;
    for (bits = 0; bits < 64u; bits++) {
        image_uses_t uses;
        image_state_t target;
        image_state_t texture;
        unsigned depth;
        unsigned stencil;
        int is_loop;
        memset(&uses, 0, sizeof(uses));
        uses.is_depth = 1;
        uses.has_stencil = (uint8_t)(bits & 1u);
        uses.reads_depth = (uint8_t)(bits >> 1 & 1u);
        uses.reads_stencil = (uint8_t)(bits >> 2 & 1u);
        uses.writes_depth = (uint8_t)(bits >> 3 & 1u);
        uses.writes_stencil = (uint8_t)(bits >> 4 & 1u);
        uses.is_shared = (uint8_t)(bits >> 5 & 1u);
        uses.meets_target = uses.reads_depth | uses.reads_stencil;
        if (!uses.has_stencil && (uses.reads_stencil || uses.writes_stencil)) {
            continue;
        }
        image_uses_target(&uses, &target);
        allowed(target.layout, &depth, &stencil);
        check(enough(depth, uses.reads_depth, uses.writes_depth), "a layout for its depth");
        check(enough(stencil, uses.reads_stencil, uses.writes_stencil), "and for its stencil");
        check(((target.access_mask & VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT) != 0) ==
                  (uses.writes_depth || uses.writes_stencil),
              "written where it is");
        is_loop =
            (uses.reads_depth && uses.writes_depth) || (uses.reads_stencil && uses.writes_stencil);
        check((image_uses_loop(&uses) != 0) == is_loop, "a loop where what is read is written");
        check(is_loop == (target.layout == VK_IMAGE_LAYOUT_GENERAL), "general only for a loop");
        if (uses.meets_target) {
            check(image_uses_texture(&uses, 0, &texture) == 1, "all of it, once");
            check(texture.layout == target.layout && texture.access_mask == target.access_mask &&
                      texture.pl_stage == target.pl_stage,
                  "the texture and the target in one");
            check((texture.access_mask & VK_ACCESS_2_SHADER_READ_BIT) != 0, "for the shader too");
        }
    }
}

static void test_colour(void) {
    unsigned bits;
    for (bits = 0; bits < 32u; bits++) {
        image_uses_t uses;
        image_state_t target;
        image_state_t texture;
        const int is_written = (bits & 1u) != 0;
        int is_whole;
        memset(&uses, 0, sizeof(uses));
        uses.is_stored = (uint8_t)((bits & 3u) != 0);
        uses.is_shared = (uint8_t)(bits >> 2 & 1u);
        uses.meets_target = (uint8_t)(bits >> 3 & 1u);
        uses.has_loop_layout = (uint8_t)(bits >> 4 & 1u);
        is_whole = image_uses_texture(&uses, is_written, &texture);
        image_uses_target(&uses, &target);
        check(!uses.is_stored || texture.layout == VK_IMAGE_LAYOUT_GENERAL,
              "what a shader writes is in the general layout, for all who have it");
        check(!uses.is_stored || (texture.access_mask & VK_ACCESS_2_SHADER_WRITE_BIT),
              "and is waited for");
        if (uses.meets_target) {
            check(is_whole && texture.layout == target.layout, "one layout with the target");
            check(uses.is_stored || !uses.has_loop_layout ||
                      target.layout == VK_IMAGE_LAYOUT_ATTACHMENT_FEEDBACK_LOOP_OPTIMAL_EXT,
                  "the layout there is for it");
            check(image_uses_loop(&uses) == VK_IMAGE_ASPECT_COLOR_BIT, "a loop");
        } else {
            check(is_whole == (uses.is_stored && uses.is_shared), "each its part, or all once");
            check(target.layout == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL &&
                      image_uses_loop(&uses) == 0,
                  "a target by itself");
        }
    }
}

/* The barriers of a draw that samples it (if @is_read) and has it as a target (if @is_target) */
static uint32_t draw(image_states_t* states, const image_uses_t* uses, int is_read, int is_target) {
    static const image_shape_parts_t count = {1, 1};
    VkImageMemoryBarrier2 barriers[8];
    image_state_t state;
    uint32_t made = 0;
    int is_whole = 0;
    int is_cut;
    if (is_read) {
        is_whole = image_uses_texture(uses, 0, &state);
        made += image_states_next(states, &count, NULL, &state, barriers, &is_cut);
    }
    if (is_target && !is_whole) {
        image_uses_target(uses, &state);
        made += image_states_next(states, &count, NULL, &state, barriers, &is_cut);
    }
    return made;
}

static void test_draws(void) {
    image_states_t states;
    image_uses_t written;
    image_uses_t tested;
    image_uses_t sampled;
    image_uses_t loop;
    uint32_t made = 0;
    uint32_t i;
    memset(&written, 0, sizeof(written));
    written.is_depth = 1;
    tested = written; /* against only */
    written.writes_depth = 1;
    sampled = tested; /* and sampled by the same draw, as soft particles do */
    sampled.meets_target = 1;
    sampled.reads_depth = 1;
    loop = sampled;
    loop.writes_depth = 1;

    image_states_init(&states);
    check(draw(&states, &written, 0, 1) == 1, "a barrier to draw into it");
    check(draw(&states, &written, 0, 1) == 0, "none for the next draw into it");
    check(draw(&states, &tested, 0, 1) == 1, "one to have it only tested against");
    for (i = 0; i < 20u; i++) {
        made += draw(&states, &sampled, 1, 1);
        made += draw(&states, &tested, 0, 1);
    }
    check(made == 0, "none while it is only read, sampled or not");
    check(draw(&states, &tested, 1, 0) == 1, "one for the compute shaders");
    for (i = 0; i < 20u; i++) {
        made += draw(&states, &tested, 1, 0);
        made += draw(&states, &sampled, 1, 1);
    }
    check(made == 0, "and none after it");
    check(draw(&states, &written, 0, 1) == 1, "one before it is written again");
    for (i = 0; i < 5u; i++) {
        check(draw(&states, &loop, 1, 1) == 1, "one for each draw that reads what it writes");
    }
    image_states_free(&states);

    memset(&loop, 0, sizeof(loop));
    loop.meets_target = 1;
    for (i = 0; i < 2u; i++) {
        uint32_t k;
        loop.has_loop_layout = (uint8_t)i;
        image_states_init(&states);
        for (k = 0; k < 5u; k++) {
            check(draw(&states, &loop, 1, 1) == 1, "of a colour too");
        }
        image_states_free(&states);
    }
}

static view_shape_range_t range_of(unsigned level, unsigned levels, unsigned layer,
                                   unsigned layers) {
    view_shape_range_t range;
    range.base.level = (uint16_t)level;
    range.base.layer = (uint16_t)layer;
    range.extent.levels = (uint16_t)levels;
    range.extent.layers = (uint16_t)layers;
    return range;
}

static void test_meet(void) {
    unsigned n;
    for (n = 0; n < 6561u; n++) {
        const unsigned v[8] = {
            n % 3u,       n / 3u % 3u + 1u,   n / 9u % 3u,   n / 27u % 3u + 1u,
            n / 81u % 3u, n / 243u % 3u + 1u, n / 729u % 3u, n / 2187u % 3u + 1u};
        const view_shape_range_t a = range_of(v[0], v[1], v[2], v[3]);
        const view_shape_range_t b = range_of(v[4], v[5], v[6], v[7]);
        int levels = 0;
        int layers = 0;
        unsigned i;
        for (i = 0; i < 8u; i++) {
            levels |= i >= v[0] && i < v[0] + v[1] && i >= v[4] && i < v[4] + v[5];
            layers |= i >= v[2] && i < v[2] + v[3] && i >= v[6] && i < v[6] + v[7];
        }
        check(image_uses_meet(&a, &b, 0) == (levels && layers), "what two parts have in common");
        check(image_uses_meet(&a, &b, 1) == levels, "of a volume the levels only");
    }
}

int main(void) {
    test_depth();
    test_colour();
    test_draws();
    test_meet();
    if (failures) {
        printf("image_uses_test: %d failed\n", failures);
        return 1;
    }
    printf("image_uses_test: passed\n");
    return 0;
}
