/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The regions images are copied by (image_copies.c), over random pairs of images: each is inside
 * both, whatever they are; has all that both have; and is what the renderer's C++ asked for where
 * that was inside both. Through a buffer no two are in the same bytes. */

#include <stdio.h>
#include <string.h>

#include "video_core/renderer_vulkan/vk_format_traits.h"
#include "video_core/texture_cache/image_copies.h"

static unsigned seed = 5;
static int failures = 0;

static uint32_t pick(uint32_t n) {
    seed = seed * 1103515245u + 12345u;
    return (seed >> 12) % n;
}
static uint32_t at_least_1(uint32_t v) {
    return v ? v : 1u;
}
static uint32_t least(uint32_t a, uint32_t b) {
    return a < b ? a : b;
}
static void check(int is_right, const char* what) {
    if (!is_right && ++failures < 20) {
        printf("FAIL %s\n", what);
    }
}

static const VkFormat formats[] = {VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R32G32_UINT,
                                   VK_FORMAT_BC1_RGBA_UNORM_BLOCK, VK_FORMAT_R32_UINT};

static void random_image(image_shape_t* shape, image_copies_side_t* side) {
    uint32_t longest;
    memset(shape, 0, sizeof(*shape));
    side->shape = shape;
    side->gpu_format = formats[pick(4)];
    side->aspect = VK_IMAGE_ASPECT_COLOR_BIT;
    shape->image_type = pick(3) ? IMAGE_SHAPE_2D : IMAGE_SHAPE_3D;
    shape->size.width = 1 + pick(70);
    shape->size.height = 1 + pick(70);
    shape->size.depth = shape->image_type == IMAGE_SHAPE_3D ? 1 + pick(12) : 1;
    shape->resources.layers = (uint16_t)(shape->image_type == IMAGE_SHAPE_3D ? 1 : 1 + pick(12));
    longest = shape->size.width > shape->size.height ? shape->size.width : shape->size.height;
    shape->resources.levels = 1;
    while (longest >>= 1) {
        shape->resources.levels = (uint16_t)(shape->resources.levels + pick(2));
    }
    side->gpu_size = shape->size;
}

/* A region's texels, from one side, in blocks */
static int is_inside(const image_copies_side_t* side, const VkImageSubresourceLayers* part,
                     const VkOffset3D* offset, uint32_t across, uint32_t down, uint32_t depth) {
    const int is_volume = side->shape->image_type == IMAGE_SHAPE_3D;
    const uint32_t level = part->mipLevel;
    unsigned block[3];
    vk_format_block_extent(side->gpu_format, &block[0], &block[1], &block[2]);
    return level < side->shape->resources.levels && offset->x == 0 && offset->y == 0 &&
           across != 0 && down != 0 && part->layerCount != 0 && part->aspectMask == side->aspect &&
           across <= (at_least_1(side->gpu_size.width >> level) + block[0] - 1) / block[0] &&
           down <= (at_least_1(side->gpu_size.height >> level) + block[1] - 1) / block[1] &&
           part->baseArrayLayer + part->layerCount <= side->shape->resources.layers &&
           (is_volume ? (uint32_t)offset->z + depth <= at_least_1(side->gpu_size.depth >> level)
                      : offset->z == 0);
}

static int check_region(const image_copies_side_t* from, const image_copies_side_t* to,
                        const VkImageCopy* r) {
    unsigned a[3], b[3];
    uint32_t across, down, from_w, to_w, from_n, to_n;
    const int from_volume = from->shape->image_type == IMAGE_SHAPE_3D;
    const int to_volume = to->shape->image_type == IMAGE_SHAPE_3D;
    vk_format_block_extent(from->gpu_format, &a[0], &a[1], &a[2]);
    vk_format_block_extent(to->gpu_format, &b[0], &b[1], &b[2]);
    across = (r->extent.width + a[0] - 1) / a[0];
    down = (r->extent.height + a[1] - 1) / a[1];
    if (!is_inside(from, &r->srcSubresource, &r->srcOffset, across, down, r->extent.depth) ||
        !is_inside(to, &r->dstSubresource, &r->dstOffset, across, down, r->extent.depth)) {
        return 0;
    }
    /* As wide, and as many layers, as the lesser */
    from_w = (at_least_1(from->gpu_size.width >> r->srcSubresource.mipLevel) + a[0] - 1) / a[0];
    to_w = (at_least_1(to->gpu_size.width >> r->dstSubresource.mipLevel) + b[0] - 1) / b[0];
    from_n = from_volume ? r->extent.depth : r->srcSubresource.layerCount;
    to_n = to_volume ? r->extent.depth : r->dstSubresource.layerCount;
    return across == least(from_w, to_w) && from_n == to_n &&
           (from_volume || to_volume || r->extent.depth == 1);
}

/* As Runtime::CopyImage had it, for a level */
static void as_it_was(const image_copies_side_t* from, const image_copies_side_t* to,
                      uint32_t level, VkImageCopy* r) {
    const int from_volume = from->shape->image_type == IMAGE_SHAPE_3D;
    const int to_volume = to->shape->image_type == IMAGE_SHAPE_3D;
    const uint32_t depth =
        at_least_1((to_volume ? to->shape->size.depth : from->shape->size.depth) >> level);
    memset(r, 0, sizeof(*r));
    r->srcSubresource.aspectMask = from->aspect;
    r->dstSubresource.aspectMask = to->aspect;
    r->srcSubresource.mipLevel = level;
    r->dstSubresource.mipLevel = level;
    r->srcSubresource.layerCount = 1;
    r->dstSubresource.layerCount = 1;
    r->extent.width = at_least_1(from->gpu_size.width >> level);
    r->extent.height = at_least_1(from->gpu_size.height >> level);
    r->extent.depth = depth;
    if (!from_volume && !to_volume) {
        const uint32_t layers = least(from->shape->resources.layers, to->shape->resources.layers);
        r->srcSubresource.layerCount = layers;
        r->dstSubresource.layerCount = layers;
        r->extent.depth = 1;
    } else if (!from_volume) {
        r->srcSubresource.layerCount = depth;
    } else if (!to_volume) {
        r->dstSubresource.layerCount = depth;
    }
}

static void whole(void) {
    image_shape_t shapes[2];
    image_copies_side_t from, to;
    VkImageCopy regions[IMAGE_LAYOUT_LEVELS], was;
    VkBufferImageCopy out[IMAGE_LAYOUT_LEVELS], in[IMAGE_LAYOUT_LEVELS];
    uint32_t i, n, count, same = 0, through = 0;
    for (i = 0; i < 200000; i++) {
        uint64_t end = 0, bytes;
        random_image(&shapes[0], &from);
        random_image(&shapes[1], &to);
        if (pick(2)) {
            /* As most are: of one size */
            shapes[1] = shapes[0];
            to = from;
            to.shape = &shapes[1];
            if (pick(2)) {
                shapes[1].image_type =
                    shapes[0].image_type == IMAGE_SHAPE_3D ? IMAGE_SHAPE_2D : IMAGE_SHAPE_3D;
                shapes[1].size.depth = shapes[0].resources.layers;
                shapes[1].resources.layers = (uint16_t)shapes[0].size.depth;
                to.gpu_size = shapes[1].size;
            }
        }
        count = image_copies_whole(&from, &to, regions);
        check(count == least(shapes[0].resources.levels, shapes[1].resources.levels),
              "a region a level");
        for (n = 0; n < count; n++) {
            check(regions[n].srcSubresource.mipLevel == n && check_region(&from, &to, &regions[n]),
                  "what both have, and no more");
            as_it_was(&from, &to, n, &was);
            if (check_region(&from, &to, &was)) {
                ++same;
                check(memcmp(&was, &regions[n], sizeof(was)) == 0, "as it was");
            }
        }
        bytes = image_copies_through(&from, &to, regions, count, 32, out, in);
        check((bytes != 0) ==
                  (vk_format_block_size(from.gpu_format) == vk_format_block_size(to.gpu_format)),
              "through a buffer where the texels are of one size");
        for (n = 0; bytes && n < count; n++) {
            ++through;
            check(out[n].bufferOffset % 16 == 0 && out[n].bufferOffset >= (n ? end : 32) &&
                      in[n].bufferOffset == out[n].bufferOffset,
                  "each after the one before");
            end = out[n].bufferOffset + image_copies_bytes(&out[n], from.gpu_format);
            check(in[n].bufferOffset + image_copies_bytes(&in[n], to.gpu_format) == end,
                  "as many bytes in as out");
            check(out[n].imageExtent.depth * out[n].imageSubresource.layerCount ==
                          in[n].imageExtent.depth * in[n].imageSubresource.layerCount &&
                      in[n].imageExtent.depth * in[n].imageSubresource.layerCount ==
                          (regions[n].extent.depth > regions[n].srcSubresource.layerCount
                               ? regions[n].extent.depth
                               : regions[n].srcSubresource.layerCount),
                  "all the slices");
        }
        check(!bytes || end == 32 + bytes, "the buffer ends with the last");
    }
    printf("image_copies: %u levels as they were, %u through a buffer\n", same, through);
    check(same > 100000 && through > 100000, "enough of each");
}

static void levels(void) {
    image_shape_t shapes[2];
    image_copies_side_t from, to;
    VkImageCopy region;
    VkImageBlit blits[IMAGE_LAYOUT_LEVELS];
    uint32_t i, n, count, some = 0;
    for (i = 0; i < 200000; i++) {
        view_shape_base_t a, b;
        const uint32_t layers = pick(3) ? UINT32_MAX : 1 + pick(4);
        random_image(&shapes[0], &from);
        random_image(&shapes[1], &to);
        a.level = (uint16_t)pick(3);
        a.layer = (uint16_t)pick(5);
        b.level = (uint16_t)pick(4);
        b.layer = (uint16_t)pick(5);
        count = image_copies_level(&from, a, &to, b, layers, &region);
        if (count) {
            const int is_volume = shapes[1].image_type == IMAGE_SHAPE_3D;
            ++some;
            check(check_region(&from, &to, &region) && region.srcSubresource.mipLevel == a.level &&
                      region.dstSubresource.mipLevel == b.level &&
                      (is_volume ? (uint32_t)region.dstOffset.z
                                 : region.dstSubresource.baseArrayLayer) == b.layer &&
                      region.srcSubresource.layerCount <= layers && region.extent.depth <= layers,
                  "one level into another");
        } else {
            const uint32_t has = shapes[0].image_type == IMAGE_SHAPE_3D
                                     ? at_least_1(shapes[0].size.depth >> a.level)
                                     : shapes[0].resources.layers;
            const uint32_t takes = shapes[1].image_type == IMAGE_SHAPE_3D
                                       ? at_least_1(shapes[1].size.depth >> b.level)
                                       : shapes[1].resources.layers;
            check(a.level >= shapes[0].resources.levels || b.level >= shapes[1].resources.levels ||
                      a.layer >= has || b.layer >= takes,
                  "none only where there is none");
        }
        if (shapes[0].image_type == IMAGE_SHAPE_3D || shapes[1].image_type == IMAGE_SHAPE_3D) {
            continue;
        }
        count = image_copies_stretched(&from, &to, b.level, b.layer, blits);
        for (n = 0; n < count; n++) {
            const VkImageBlit* const r = &blits[n];
            check(r->srcSubresource.mipLevel == n && r->dstSubresource.mipLevel == b.level + n &&
                      r->dstSubresource.mipLevel < shapes[1].resources.levels &&
                      n < shapes[0].resources.levels &&
                      r->dstSubresource.baseArrayLayer == b.layer &&
                      b.layer + r->dstSubresource.layerCount <= shapes[1].resources.layers &&
                      r->srcSubresource.layerCount == r->dstSubresource.layerCount &&
                      r->srcSubresource.layerCount <= shapes[0].resources.layers &&
                      (uint32_t)r->srcOffsets[1].x == at_least_1(shapes[0].size.width >> n) &&
                      (uint32_t)r->dstOffsets[1].y ==
                          at_least_1(shapes[1].size.height >> (b.level + n)) &&
                      r->dstOffsets[1].z == 1,
                  "stretched, a level to a level");
        }
    }
    check(some > 50000, "enough of those");
}

static void colour_and_depth(void) {
    image_shape_t shape;
    image_copies_side_t depth, colour;
    VkBufferImageCopy copy;
    memset(&shape, 0, sizeof(shape));
    memset(&depth, 0, sizeof(depth));
    depth.shape = colour.shape = &shape;
    colour.gpu_size = depth.gpu_size;
    depth.gpu_format = VK_FORMAT_D32_SFLOAT_S8_UINT;
    depth.aspect = VK_IMAGE_ASPECT_DEPTH_BIT;
    colour.gpu_format = VK_FORMAT_R32_SFLOAT;
    colour.aspect = VK_IMAGE_ASPECT_COLOR_BIT;
    check(image_copies_is_direct(&depth, &colour, 1) && image_copies_is_direct(&colour, &depth, 1),
          "depth and the colour like it, with the extension");
    check(!image_copies_is_direct(&depth, &colour, 0) && image_copies_is_direct(&depth, &depth, 0),
          "and not without");
    colour.gpu_format = VK_FORMAT_R8G8B8A8_UNORM;
    check(!image_copies_is_direct(&depth, &colour, 1), "nor another colour");
    colour.gpu_format = VK_FORMAT_R16_UNORM;
    check(!image_copies_is_direct(&depth, &colour, 1), "nor one of half the bits");
    depth.gpu_format = VK_FORMAT_D16_UNORM_S8_UINT;
    check(image_copies_is_direct(&depth, &colour, 1), "of 16 bits");
    /* In a buffer depth is by itself, whatever the format has beside it */
    memset(&copy, 0, sizeof(copy));
    copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
    copy.imageSubresource.layerCount = 2;
    copy.bufferRowLength = 16;
    copy.imageExtent.width = 10;
    copy.imageExtent.height = 3;
    copy.imageExtent.depth = 1;
    check(image_copies_bytes(&copy, VK_FORMAT_D32_SFLOAT_S8_UINT) == (3 * 16 + 2 * 16 + 10) * 4 &&
              image_copies_bytes(&copy, VK_FORMAT_D16_UNORM_S8_UINT) == (3 * 16 + 2 * 16 + 10) * 2,
          "the bytes of depth");
}

/* An image's levels in its memory */
static void in_memory(void) {
    VkBufferImageCopy copies[IMAGE_LAYOUT_LEVELS];
    uint32_t round, i;
    for (round = 0; round < 5000; round++) {
        const VkImageAspectFlags both = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
        const int is_depth = pick(2) != 0;
        const uint64_t offset = (uint64_t)pick(99) << 34;
        image_copies_side_t side;
        image_shape_t shape;
        random_image(&shape, &side);
        shape.props.is_volume = shape.image_type == IMAGE_SHAPE_3D;
        for (i = 0; i < shape.resources.levels; i++) {
            shape.mips_layout[i].offset = i * 1000u + pick(900);
            /* Wider than the level, as a rule; not said, or less, for one that is not whole */
            shape.mips_layout[i].pitch = (uint16_t)pick(100);
            shape.mips_layout[i].height = (uint16_t)pick(100);
        }
        check(image_copies_levels(&shape, is_depth ? both : VK_IMAGE_ASPECT_COLOR_BIT, offset,
                                  copies) == shape.resources.levels,
              "each level");
        for (i = 0; i < shape.resources.levels; i++) {
            const image_layout_level_t* const at = &shape.mips_layout[i];
            const VkBufferImageCopy* const c = &copies[i];
            const uint32_t width = at_least_1(shape.size.width >> i);
            const uint32_t height = at_least_1(shape.size.height >> i);
            check(c->bufferOffset == offset + at->offset && c->bufferRowLength == at->pitch &&
                      c->bufferImageHeight == at->height && c->imageSubresource.mipLevel == i &&
                      c->imageSubresource.baseArrayLayer == 0 &&
                      c->imageSubresource.layerCount == shape.resources.layers &&
                      c->imageSubresource.aspectMask ==
                          (VkImageAspectFlags)(is_depth ? VK_IMAGE_ASPECT_DEPTH_BIT
                                                        : VK_IMAGE_ASPECT_COLOR_BIT),
                  "where it is");
            check(c->imageOffset.x == 0 && c->imageOffset.y == 0 && c->imageOffset.z == 0 &&
                      c->imageExtent.width == (at->pitch ? least(at->pitch, width) : width) &&
                      c->imageExtent.height == (at->height ? least(at->height, height) : height) &&
                      c->imageExtent.depth == at_least_1(shape.size.depth >> i),
                  "and how much of it");
        }
    }
}

int main(void) {
    in_memory();
    whole();
    levels();
    colour_and_depth();
    if (!failures) {
        printf("image_copies: all passed\n");
    }
    return failures != 0;
}
