/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The Vulkan renderer's own passes (vk_helpers.c) on a device, called as the renderer calls them:
 * the usual pipelines are all made, and made once; images are tiled and untiled as the CPU's
 * untiler (amdgpu/detile.h) has them, into a buffer and into each level of an image; depth comes
 * out as a colour, a colour as the samples of depth, and one goes between one sample and four. A
 * colour and depth, layers and slices, blocks and texels are copied to each other as they are and
 * through a buffer (image_copies.c), and nothing is lost. A
 * note of a pipeline makes it again, and one that is another GPU's, cut short or of nonsense does
 * nothing. Skipped (exit 0) with no device.
 *
 *   VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/lvp_icd.json build-tests/vk_helpers_device_test */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <dlfcn.h>

#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include <vulkan/vulkan_symbol_wrapper.h>

#include "video_core/amdgpu/detile.h"
#include "video_core/amdgpu/tiling.h"
#include "video_core/renderer_vulkan/vk_helpers.h"
#include "video_core/texture_cache/image_copies.h"

static int failures = 0;

#define CHECK(cond, what)                                                                          \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            printf("FAIL %s (line %d)\n", what, __LINE__);                                         \
            ++failures;                                                                            \
        }                                                                                          \
    } while (0)

#define BYTES (4u << 20)
#define SIDE 16u /* of the images drawn */

static VkDevice device;
static VkQueue queue;
static VkCommandBuffer cb;
static VkPhysicalDeviceMemoryProperties mem;
static vk_helpers_t helpers;
static int has_maintenance_8;
static VkBuffer buffers[3]; /* tiled, rows, what the shader reads of the image */
static uint8_t* mapped[3];

static VkDeviceMemory alloc(const VkMemoryRequirements* req, VkMemoryPropertyFlags want) {
    VkMemoryAllocateInfo ai;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    uint32_t i;
    memset(&ai, 0, sizeof(ai));
    ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    ai.allocationSize = req->size;
    for (i = 0; i < mem.memoryTypeCount; i++)
        if ((req->memoryTypeBits & (1u << i)) && (mem.memoryTypes[i].propertyFlags & want) == want)
            break;
    ai.memoryTypeIndex = i;
    if (i == mem.memoryTypeCount || vkAllocateMemory(device, &ai, NULL, &memory) != VK_SUCCESS)
        return VK_NULL_HANDLE;
    return memory;
}

static int make_buffer(uint32_t number) {
    VkBufferCreateInfo bi;
    VkMemoryRequirements req;
    VkDeviceMemory memory;
    void* data = NULL;
    memset(&bi, 0, sizeof(bi));
    bi.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bi.size = BYTES;
    bi.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT |
               VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    if (vkCreateBuffer(device, &bi, NULL, &buffers[number]) != VK_SUCCESS)
        return 0;
    vkGetBufferMemoryRequirements(device, buffers[number], &req);
    memory =
        alloc(&req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (!memory)
        return 0;
    vkBindBufferMemory(device, buffers[number], memory, 0);
    vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, &data);
    mapped[number] = (uint8_t*)data;
    return 1;
}

typedef struct host_image {
    VkImage image;
    VkDeviceMemory memory;
    VkImageAspectFlags aspect;
    VkImageLayout layout;
} host_image_t;

static host_image_t make_image(VkFormat format, VkImageUsageFlags usage, VkImageAspectFlags aspect,
                               uint32_t width, uint32_t height, uint32_t depth, uint32_t levels,
                               uint32_t layers, uint32_t samples) {
    VkImageCreateInfo ii;
    VkMemoryRequirements req;
    host_image_t out;
    memset(&out, 0, sizeof(out));
    memset(&ii, 0, sizeof(ii));
    ii.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ii.imageType = depth > 1 ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
    ii.format = format;
    ii.extent.width = width;
    ii.extent.height = height;
    ii.extent.depth = depth;
    ii.mipLevels = levels;
    ii.arrayLayers = layers;
    ii.samples = (VkSampleCountFlagBits)samples;
    ii.usage = usage | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    out.aspect = aspect;
    if (vkCreateImage(device, &ii, NULL, &out.image) != VK_SUCCESS) {
        CHECK(0, "an image");
        return out;
    }
    vkGetImageMemoryRequirements(device, out.image, &req);
    out.memory = alloc(&req, 0);
    vkBindImageMemory(device, out.image, out.memory, 0);
    return out;
}

static void drop_image(host_image_t* image) {
    vkDestroyImage(device, image->image, NULL);
    vkFreeMemory(device, image->memory, NULL);
}

static void begin(void) {
    VkCommandBufferBeginInfo bi;
    memset(&bi, 0, sizeof(bi));
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    vkBeginCommandBuffer(cb, &bi);
}

static void run(void) {
    VkSubmitInfo si;
    vkEndCommandBuffer(cb);
    memset(&si, 0, sizeof(si));
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cb;
    vkQueueSubmit(queue, 1, &si, VK_NULL_HANDLE);
    vkQueueWaitIdle(queue);
}

/* After all there was, before all there will be */
static void to(host_image_t* image, VkImageLayout layout) {
    VkImageMemoryBarrier b;
    memset(&b, 0, sizeof(b));
    b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    b.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    b.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    b.oldLayout = image->layout;
    b.newLayout = layout;
    b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = image->image;
    b.subresourceRange.aspectMask = image->aspect;
    b.subresourceRange.levelCount = VK_REMAINING_MIP_LEVELS;
    b.subresourceRange.layerCount = VK_REMAINING_ARRAY_LAYERS;
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                         0, 0, NULL, 0, NULL, 1, &b);
    image->layout = layout;
}

static VkPipeline pipeline_of(uint64_t name) {
    int is_made;
    const VkPipeline pipeline = vk_helpers_get(&helpers, name, &is_made);
    CHECK(pipeline != VK_NULL_HANDLE, "a pipeline");
    return pipeline;
}

/* --- Tiling --- */

/* The texels of level @level's slice @slice as the CPU untiles them */
static void cpu_rows(const image_shape_t* shape, uint32_t level, uint32_t slice, uint32_t width,
                     uint32_t height, uint8_t* rows) {
    const uint32_t bytes = shape->num_bits / 8;
    uint32_t params[12];
    detile_t detile;
    detile_level_t at;
    memset(params, 0, sizeof(params));
    image_layout_tiling(shape->tile_mode, shape->num_bits, 1, 0, params);
    CHECK(detile_init(&detile, shape->num_bits, amdgpu_tile_mode(shape->tile_mode)->is_macro,
                      params, shape->bank_swizzle),
          "the CPU's untiler");
    at.pitch = shape->mips_layout[level].pitch;
    at.height = shape->mips_layout[level].height;
    if (shape->props.is_block) {
        at.pitch = (at.pitch + 3) / 4;
        at.height = (at.height + 3) / 4;
    }
    at.offset = shape->mips_layout[level].offset;
    at.is_micro = (int)(shape->micro_tiled_mips >> level & 1u);
    detile_slice(&detile, &at, slice, mapped[0], shape->guest_size, width, height, rows,
                 (size_t)width * bytes);
}

static uint32_t at_least_1(uint32_t v) {
    return v ? v : 1u;
}

static uint8_t rows[BYTES];

static void tiling(uint32_t mode, uint32_t bits, uint32_t width, uint32_t height, uint32_t depth,
                   uint32_t levels, uint32_t layers, int is_block, uint32_t swizzle) {
    static uint8_t first[BYTES];
    const uint32_t bytes = bits / 8;
    const int is_volume = depth > 1;
    const uint32_t way = is_volume ? VK_HELPERS_UNTILE_VOLUME : VK_HELPERS_UNTILE_IMAGE;
    const vk_helpers_bytes_t tiled = {buffers[0], 0}, linear = {buffers[1], 0};
    const vk_helpers_bytes_t tiles = {buffers[2], 0};
    image_shape_t shape;
    uint32_t i, level, slice, y, bad = 0;
    memset(&shape, 0, sizeof(shape));
    shape.size.width = width;
    shape.size.height = height;
    shape.size.depth = depth;
    shape.resources.levels = levels;
    shape.resources.layers = layers;
    shape.image_type = is_volume ? IMAGE_SHAPE_3D : IMAGE_SHAPE_2D;
    shape.props.is_tiled = 1;
    shape.props.is_volume = is_volume != 0;
    shape.props.is_block = is_block != 0;
    shape.props.is_pow2 = levels > 1;
    shape.num_bits = bits;
    shape.num_samples = 1;
    shape.pitch = width;
    shape.tile_mode = mode;
    shape.array_mode = amdgpu_tile_mode(mode)->array_mode;
    shape.bank_swizzle = (uint8_t)swizzle;
    image_shape_lay_out(&shape);
    if (shape.guest_size > BYTES) {
        CHECK(0, "room for the image");
        return;
    }
    for (i = 0; i < shape.guest_size / 4; i++)
        ((uint32_t*)mapped[0])[i] = i * 2654435761u ^ 0x5a5a5a5au;
    memcpy(first, mapped[0], shape.guest_size);
    memset(mapped[1], 0xCD, shape.guest_size);
    memset(mapped[2], 0xCD, sizeof(vk_helpers_tiles_t));
    vk_helpers_tiles_of(&shape, levels, (vk_helpers_tiles_t*)mapped[2]);

    /* Into rows, and from them into other memory again */
    begin();
    vk_helpers_tile(&helpers, cb,
                    pipeline_of(vk_helpers_tiling_name(VK_HELPERS_UNTILE, mode, bits, 1)), &shape,
                    &tiled, &linear, &tiles);
    run();
    for (level = 0; level < levels; level++) {
        const uint32_t part = is_block ? 4 : 1;
        const uint32_t w = (at_least_1(width >> level) + part - 1) / part;
        const uint32_t h = (at_least_1(height >> level) + part - 1) / part;
        const uint32_t pitch = ((vk_helpers_tiles_t*)mapped[2])->mips[level].pitch;
        const uint32_t lines = ((vk_helpers_tiles_t*)mapped[2])->mips[level].height;
        const uint32_t slices = is_volume ? at_least_1(depth >> level) : layers;
        for (slice = 0; slice < slices; slice++) {
            const uint8_t* const got =
                mapped[1] + shape.mips_layout[level].offset + (size_t)slice * pitch * lines * bytes;
            cpu_rows(&shape, level, slice, w, h, rows);
            for (y = 0; y < h; y++)
                bad += memcmp(got + (size_t)y * pitch * bytes, rows + (size_t)y * w * bytes,
                              (size_t)w * bytes) != 0;
        }
    }
    if (bad)
        printf("  mode %u bits %u %ux%ux%u levels %u: %u rows\n", mode, bits, width, height, depth,
               levels, bad);
    CHECK(bad == 0, "untiled as the CPU does it");
    memset(mapped[0], 0xEE, shape.guest_size);
    begin();
    vk_helpers_tile(&helpers, cb,
                    pipeline_of(vk_helpers_tiling_name(VK_HELPERS_TILE, mode, bits, 1)), &shape,
                    &tiled, &linear, &tiles);
    run();
    bad = 0;
    for (level = 0; level < levels; level++)
        bad +=
            memcmp(first + shape.mips_layout[level].offset,
                   mapped[0] + shape.mips_layout[level].offset, shape.mips_layout[level].size) != 0;
    CHECK(bad == 0, "tiled again");
    memcpy(mapped[0], first, shape.guest_size);
    if (is_block || !(helpers.made_on.image_texels & VK_HELPERS_TEXELS(bits)))
        return;

    /* Into the levels of an image */
    {
        host_image_t image =
            make_image(vk_helpers_texels(bits), VK_IMAGE_USAGE_STORAGE_BIT,
                       VK_IMAGE_ASPECT_COLOR_BIT, width, height, depth, levels, layers, 1);
        VkImageView views[IMAGE_LAYOUT_LEVELS];
        VkBufferImageCopy copies[IMAGE_LAYOUT_LEVELS];
        uint32_t offset = 0;
        memset(copies, 0, sizeof(copies));
        for (level = 0; level < levels; level++) {
            VkImageViewCreateInfo vi;
            memset(&vi, 0, sizeof(vi));
            vi.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
            vi.image = image.image;
            vi.viewType = is_volume ? VK_IMAGE_VIEW_TYPE_3D : VK_IMAGE_VIEW_TYPE_2D_ARRAY;
            vi.format = vk_helpers_texels(bits);
            vi.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            vi.subresourceRange.baseMipLevel = level;
            vi.subresourceRange.levelCount = 1;
            vi.subresourceRange.layerCount = layers;
            vkCreateImageView(device, &vi, NULL, &views[level]);
            copies[level].bufferOffset = offset;
            copies[level].imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            copies[level].imageSubresource.mipLevel = level;
            copies[level].imageSubresource.layerCount = layers;
            copies[level].imageExtent.width = at_least_1(width >> level);
            copies[level].imageExtent.height = at_least_1(height >> level);
            copies[level].imageExtent.depth = at_least_1(depth >> level);
            offset += copies[level].imageExtent.width * copies[level].imageExtent.height *
                      copies[level].imageExtent.depth * layers * bytes;
            offset = (offset + 15u) & ~15u;
        }
        memset(mapped[1], 0xCD, offset);
        begin();
        to(&image, VK_IMAGE_LAYOUT_GENERAL);
        vk_helpers_untile_into(&helpers, cb,
                               pipeline_of(vk_helpers_tiling_name(way, mode, bits, 1)), &shape,
                               views, &tiled, &tiles);
        to(&image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        vkCmdCopyImageToBuffer(cb, image.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buffers[1],
                               levels, copies);
        run();
        bad = 0;
        for (level = 0; level < levels; level++) {
            const VkExtent3D* const e = &copies[level].imageExtent;
            for (slice = 0; slice < e->depth * layers; slice++) {
                const size_t size = (size_t)e->width * e->height * bytes;
                cpu_rows(&shape, level, slice, e->width, e->height, rows);
                bad +=
                    memcmp(mapped[1] + copies[level].bufferOffset + slice * size, rows, size) != 0;
            }
            vkDestroyImageView(device, views[level], NULL);
        }
        if (bad)
            printf("  mode %u bits %u %ux%ux%u levels %u: %u slices\n", mode, bits, width, height,
                   depth, levels, bad);
        CHECK(bad == 0, "untiled into an image as the CPU does it");
        drop_image(&image);
    }
}

/* --- Draws --- */

#define SAMPLED VK_IMAGE_USAGE_SAMPLED_BIT
#define TARGET VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT
#define DEPTH VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT

static VkImageView views_made[64];
static uint32_t view_count;

static VkImageView view_of(const host_image_t* image, VkFormat format, VkImageUsageFlags usage,
                           uint32_t layer) {
    VkImageView view;
    CHECK(vk_helpers_view(&helpers, image->image, format, image->aspect, usage, layer, &view) ==
              VK_SUCCESS,
          "a view");
    views_made[view_count++] = view;
    return view;
}

static void draw(VkPipeline pipeline, const host_image_t* target, VkImageView from,
                 VkImageView into) {
    VkRenderingAttachmentInfo attachment;
    VkRenderingInfo ri;
    const int is_depth = target->aspect == VK_IMAGE_ASPECT_DEPTH_BIT;
    memset(&attachment, 0, sizeof(attachment));
    attachment.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
    attachment.imageView = into;
    attachment.imageLayout = target->layout;
    attachment.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    memset(&ri, 0, sizeof(ri));
    ri.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
    ri.renderArea.extent.width = SIDE;
    ri.renderArea.extent.height = SIDE;
    ri.layerCount = 1;
    ri.colorAttachmentCount = is_depth ? 0 : 1;
    ri.pColorAttachments = &attachment;
    ri.pDepthAttachment = is_depth ? &attachment : NULL;
    vkCmdBeginRendering(cb, &ri);
    vk_helpers_draw(&helpers, cb, pipeline, from, SIDE, SIDE);
    vkCmdEndRendering(cb);
}

static void read_back(host_image_t* image, uint32_t layer, uint32_t offset) {
    VkBufferImageCopy copy;
    memset(&copy, 0, sizeof(copy));
    copy.bufferOffset = offset;
    copy.imageSubresource.aspectMask = image->aspect;
    copy.imageSubresource.layerCount = 1;
    copy.imageSubresource.baseArrayLayer = layer;
    copy.imageExtent.width = SIDE;
    copy.imageExtent.height = SIDE;
    copy.imageExtent.depth = 1;
    to(image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    vkCmdCopyImageToBuffer(cb, image->image, image->layout, buffers[1], 1, &copy);
}

static void upload(host_image_t* image, uint32_t layer) {
    VkBufferImageCopy copy;
    memset(&copy, 0, sizeof(copy));
    copy.imageSubresource.aspectMask = image->aspect;
    copy.imageSubresource.layerCount = 1;
    copy.imageSubresource.baseArrayLayer = layer;
    copy.imageExtent.width = SIDE;
    copy.imageExtent.height = SIDE;
    copy.imageExtent.depth = 1;
    to(image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    vkCmdCopyBufferToImage(cb, buffers[0], image->image, image->layout, 1, &copy);
}

static void draws(void) {
    const VkImageLayout read = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    const VkImageLayout target = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    const VkFormat rgba = VK_FORMAT_R8G8B8A8_UNORM, r32 = VK_FORMAT_R32_SFLOAT;
    const VkFormat d32 = VK_FORMAT_D32_SFLOAT;
    host_image_t depth =
        make_image(d32, DEPTH | SAMPLED, VK_IMAGE_ASPECT_DEPTH_BIT, SIDE, SIDE, 1, 1, 2, 1);
    host_image_t plane = make_image(r32, TARGET, VK_IMAGE_ASPECT_COLOR_BIT, SIDE, SIDE, 1, 1, 2, 1);
    host_image_t masked =
        make_image(rgba, TARGET, VK_IMAGE_ASPECT_COLOR_BIT, SIDE, SIDE, 1, 1, 1, 1);
    host_image_t colour =
        make_image(rgba, TARGET | SAMPLED, VK_IMAGE_ASPECT_COLOR_BIT, SIDE, SIDE, 1, 1, 1, 1);
    host_image_t several =
        make_image(rgba, TARGET | SAMPLED, VK_IMAGE_ASPECT_COLOR_BIT, SIDE, SIDE, 1, 1, 1, 4);
    host_image_t back = make_image(rgba, TARGET, VK_IMAGE_ASPECT_COLOR_BIT, SIDE, SIDE, 1, 1, 1, 1);
    host_image_t ms_depth =
        make_image(d32, DEPTH | SAMPLED, VK_IMAGE_ASPECT_DEPTH_BIT, SIDE, SIDE, 1, 1, 1, 4);
    float* const depths = (float*)mapped[0];
    vk_helpers_plane_t what;
    uint32_t i, sample, bad;

    /* Depth, of the second layer, into the second layer of a float image, and into green alone */
    for (i = 0; i < SIDE * SIDE; i++)
        depths[i] = (float)(i * 7 % 256) / 255.0f;
    begin();
    upload(&depth, 1);
    to(&depth, read);
    to(&plane, target);
    memset(&what, 0, sizeof(what));
    what.format = r32;
    what.samples = 1;
    what.write_mask = VK_COLOR_COMPONENT_R_BIT;
    draw(pipeline_of(vk_helpers_plane_name(&what)), &plane, view_of(&depth, d32, SAMPLED, 1),
         view_of(&plane, r32, TARGET, 1));
    read_back(&plane, 1, 0);
    {
        VkClearColorValue clear;
        VkImageSubresourceRange all;
        memset(&all, 0, sizeof(all));
        all.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        all.levelCount = 1;
        all.layerCount = 1;
        clear.float32[0] = clear.float32[1] = clear.float32[2] = clear.float32[3] = 1.0f;
        to(&masked, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        vkCmdClearColorImage(cb, masked.image, masked.layout, &clear, 1, &all);
    }
    to(&masked, target);
    what.format = rgba;
    what.write_mask = VK_COLOR_COMPONENT_G_BIT;
    draw(pipeline_of(vk_helpers_plane_name(&what)), &masked, view_of(&depth, d32, SAMPLED, 1),
         view_of(&masked, rgba, TARGET, 0));
    read_back(&masked, 0, 4096);
    run();
    CHECK(memcmp(mapped[1], depths, SIDE * SIDE * 4) == 0, "depth as a colour");
    for (i = bad = 0; i < SIDE * SIDE; i++) {
        const uint8_t* const texel = mapped[1] + 4096 + i * 4;
        bad += texel[0] != 255 || texel[1] != i * 7 % 256 || texel[2] != 255 || texel[3] != 255;
    }
    CHECK(bad == 0, "depth in the component asked for, and the others left alone");

    /* A colour to four samples and back; its components as four samples' depth */
    for (i = 0; i < SIDE * SIDE * 4; i++)
        mapped[0][i] = (uint8_t)(i * 31 + i / 7);
    begin();
    upload(&colour, 0);
    to(&colour, read);
    to(&several, target);
    draw(pipeline_of(vk_helpers_samples_name(rgba, 4, 0)), &several,
         view_of(&colour, rgba, SAMPLED, 0), view_of(&several, rgba, TARGET, 0));
    to(&several, read);
    to(&back, target);
    draw(pipeline_of(vk_helpers_samples_name(rgba, 1, 1)), &back,
         view_of(&several, rgba, SAMPLED, 0), view_of(&back, rgba, TARGET, 0));
    read_back(&back, 0, 0);
    to(&ms_depth, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
    draw(pipeline_of(vk_helpers_to_depth_name(d32, 4)), &ms_depth,
         view_of(&colour, rgba, SAMPLED, 0), view_of(&ms_depth, d32, DEPTH, 0));
    to(&ms_depth, read);
    what.format = r32;
    what.write_mask = VK_COLOR_COMPONENT_R_BIT;
    what.from_several = 1;
    for (sample = 0; sample < 4; sample++) {
        what.from_sample = sample;
        to(&plane, target);
        draw(pipeline_of(vk_helpers_plane_name(&what)), &plane, view_of(&ms_depth, d32, SAMPLED, 0),
             view_of(&plane, r32, TARGET, 0));
        read_back(&plane, 0, 4096 * (1 + sample));
    }
    run();
    CHECK(memcmp(mapped[1], mapped[0], SIDE * SIDE * 4) == 0, "to several samples and back");
    for (sample = bad = 0; sample < 4; sample++)
        for (i = 0; i < SIDE * SIDE; i++) {
            const float want = (float)mapped[0][i * 4 + sample] / 255.0f;
            const float got = ((const float*)(mapped[1] + 4096 * (1 + sample)))[i];
            bad += !(got - want < 1e-6f && want - got < 1e-6f);
        }
    CHECK(bad == 0, "a colour's components as the samples of depth");
    while (view_count)
        vkDestroyImageView(device, views_made[--view_count], NULL);
    drop_image(&depth);
    drop_image(&plane);
    drop_image(&masked);
    drop_image(&colour);
    drop_image(&several);
    drop_image(&back);
    drop_image(&ms_depth);
}

/* --- Copies --- */

/* Two images of @levels levels, of @layers layers or slices: what the first is given is in the
 * second after a copy, and is read back from there */
static void copied(VkFormat from_format, int from_volume, VkFormat to_format, int to_volume,
                   uint32_t to_scale, uint32_t levels, uint32_t layers) {
    const VkFormat formats[2] = {from_format, to_format};
    const int is_volume[2] = {from_volume, to_volume};
    image_shape_t shapes[2];
    image_copies_side_t sides[2];
    host_image_t images[2];
    VkImageCopy regions[IMAGE_LAYOUT_LEVELS];
    VkBufferImageCopy out[IMAGE_LAYOUT_LEVELS], in[IMAGE_LAYOUT_LEVELS];
    uint32_t i, way, count;
    uint64_t bytes;
    for (i = 0; i < 2; i++) {
        const int is_depth =
            formats[i] == VK_FORMAT_D32_SFLOAT || formats[i] == VK_FORMAT_D16_UNORM;
        memset(&shapes[i], 0, sizeof(shapes[i]));
        shapes[i].image_type = is_volume[i] ? IMAGE_SHAPE_3D : IMAGE_SHAPE_2D;
        shapes[i].size.width = shapes[i].size.height = SIDE * (i ? to_scale : 1);
        shapes[i].size.depth = is_volume[i] ? layers : 1;
        shapes[i].resources.levels = (uint16_t)levels;
        shapes[i].resources.layers = (uint16_t)(is_volume[i] ? 1 : layers);
        sides[i].shape = &shapes[i];
        sides[i].gpu_size = shapes[i].size;
        sides[i].gpu_format = formats[i];
        sides[i].aspect = is_depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
    }
    count = image_copies_whole(&sides[0], &sides[1], regions);
    bytes = image_copies_through(&sides[0], &sides[1], regions, count, 0, out, in);
    CHECK(count == levels && bytes != 0 && bytes < BYTES, "the regions");
    for (way = 0; way < 2; way++) {
        if (way == 0 && !image_copies_is_direct(&sides[0], &sides[1], has_maintenance_8)) {
            printf("vk_helpers_device: no copy between %d and %d as they are, skipped\n",
                   (int)from_format, (int)to_format);
            continue;
        }
        for (i = 0; i < 2; i++) {
            images[i] = make_image(formats[i], VK_IMAGE_USAGE_SAMPLED_BIT, sides[i].aspect,
                                   shapes[i].size.width, shapes[i].size.height,
                                   shapes[i].size.depth, levels, shapes[i].resources.layers, 1);
        }
        /* Numbers from nought to one, as depth has to be */
        for (i = 0; i < bytes / 4; i++) {
            ((float*)mapped[0])[i] = (float)((i * 2654435761u) >> 12) / 1048576.0f;
        }
        memset(mapped[1], 0xCD, (size_t)bytes);
        memset(mapped[2], 0xCD, (size_t)bytes);
        begin();
        to(&images[0], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        vkCmdCopyBufferToImage(cb, buffers[0], images[0].image, images[0].layout, count, out);
        to(&images[0], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        to(&images[1], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        if (way == 0) {
            vkCmdCopyImage(cb, images[0].image, images[0].layout, images[1].image, images[1].layout,
                           count, regions);
        } else {
            vkCmdCopyImageToBuffer(cb, images[0].image, images[0].layout, buffers[2], count, out);
            to(&images[0], VK_IMAGE_LAYOUT_GENERAL); /* a wait for all */
            vkCmdCopyBufferToImage(cb, buffers[2], images[1].image, images[1].layout, count, in);
        }
        to(&images[1], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        vkCmdCopyImageToBuffer(cb, images[1].image, images[1].layout, buffers[1], count, in);
        run();
        for (i = 0; i < count; i++) {
            CHECK(memcmp(mapped[0] + out[i].bufferOffset, mapped[1] + out[i].bufferOffset,
                         (size_t)image_copies_bytes(&out[i], from_format)) == 0,
                  way ? "copied through a buffer" : "copied as it is");
        }
        drop_image(&images[0]);
        drop_image(&images[1]);
    }
}

static void copies(void) {
    copied(VK_FORMAT_D32_SFLOAT, 0, VK_FORMAT_R32_SFLOAT, 0, 1, 3, 2);
    copied(VK_FORMAT_R32_UINT, 0, VK_FORMAT_D32_SFLOAT, 0, 1, 1, 1);
    copied(VK_FORMAT_D16_UNORM, 0, VK_FORMAT_R16_UNORM, 0, 1, 1, 3);
    copied(VK_FORMAT_R16_UINT, 0, VK_FORMAT_D16_UNORM, 0, 1, 2, 1);
    copied(VK_FORMAT_R8G8B8A8_UNORM, 0, VK_FORMAT_D32_SFLOAT, 0, 1, 1, 1);
    copied(VK_FORMAT_R32_UINT, 0, VK_FORMAT_R32_SFLOAT, 1, 1, 3, 8);
    copied(VK_FORMAT_R32_UINT, 1, VK_FORMAT_R8G8B8A8_UINT, 0, 1, 1, 5);
    copied(VK_FORMAT_R32G32_UINT, 0, VK_FORMAT_BC1_RGBA_UNORM_BLOCK, 0, 4, 1, 2);
}

/* --- Names and notes --- */

static void notes(void) {
    const uint64_t name =
        vk_helpers_tiling_name(VK_HELPERS_UNTILE, AMDGPU_TILE_THIN_3D_THIN, 32, 2);
    uint32_t note[VK_HELPERS_NOTE_WORDS], other[VK_HELPERS_NOTE_WORDS], i;
    const size_t before = helpers.pipelines.count;
    vk_helpers_note(&helpers, name, note);
    memcpy(other, note, sizeof(note));
    other[3] ^= 1;
    CHECK(!vk_helpers_make_noted(&helpers, other, sizeof(other)), "another GPU's");
    memcpy(other, note, sizeof(note));
    other[2] ^= 1;
    CHECK(!vk_helpers_make_noted(&helpers, other, sizeof(other)), "another maker's");
    CHECK(!vk_helpers_make_noted(&helpers, note, sizeof(note) - 1), "one cut short");
    CHECK(helpers.pipelines.count == before, "nothing made of those");
    CHECK(vk_helpers_make_noted(&helpers, note, sizeof(note)), "a note's pipeline is made");
    CHECK(!vk_helpers_make_noted(&helpers, note, sizeof(note)), "once");
    CHECK(helpers.pipelines.count == before + 1, "and is there");
    /* One bit of a good name turned, and what no name has */
    {
        static const uint64_t bad[] = {0, (uint64_t)15 << 60 | (uint64_t)1 << 52 | 37,
                                       (uint64_t)8 << 60 | (uint64_t)1 << 52 | 37};
        uint64_t names[9];
        for (i = 0; i < 3; i++)
            names[i] = bad[i];
        names[3] = vk_helpers_tiling_name(VK_HELPERS_UNTILE, 14, 33, 1);
        names[4] = vk_helpers_tiling_name(VK_HELPERS_UNTILE, 32, 32, 1);
        names[5] = vk_helpers_tiling_name(VK_HELPERS_UNTILE, 14, 32, 3);
        names[6] = vk_helpers_tiling_name(VK_HELPERS_UNTILE_IMAGE, 14, 96, 1);
        names[7] = vk_helpers_tiling_name(VK_HELPERS_UNTILE, 14, 32, 1) | (uint64_t)1 << 45;
        names[8] = vk_helpers_samples_name((VkFormat)0x7fff0000, 4, 0);
        for (i = 0; i < 9; i++) {
            vk_helpers_note(&helpers, names[i], note);
            if (vk_helpers_make_noted(&helpers, note, sizeof(note)))
                printf("FAIL a pipeline of no name (%u)\n", i), ++failures;
        }
    }
    CHECK(helpers.pipelines.count == before + 1, "nothing made of nonsense");
}

int main(void) {
    void* lib = dlopen("libvulkan.so.1", RTLD_NOW);
    PFN_vkGetInstanceProcAddr get_instance_proc = NULL;
    static const char* const extensions[2] = {"VK_KHR_push_descriptor", "VK_KHR_maintenance8"};
    static VkExtensionProperties found[512];
    VkPhysicalDeviceMaintenance8FeaturesKHR maintenance_8;
    VkApplicationInfo app;
    VkInstanceCreateInfo instance_info;
    VkInstance instance;
    VkPhysicalDevice physical;
    VkPhysicalDeviceProperties props;
    VkPhysicalDeviceFeatures supported, enabled;
    VkPhysicalDeviceVulkan12Features vulkan12;
    VkPhysicalDeviceVulkan13Features vulkan13;
    VkDeviceQueueCreateInfo queue_info;
    VkDeviceCreateInfo device_info;
    VkCommandPoolCreateInfo pool_info;
    VkCommandPool pool;
    VkCommandBufferAllocateInfo cb_info;
    vk_helpers_device_t made_on;
    float priority = 1.0f;
    uint32_t count = 1, usual, i;

    if (lib)
        *(void**)&get_instance_proc = dlsym(lib, "vkGetInstanceProcAddr");
    if (!lib || !get_instance_proc) {
        printf("vk_helpers_device: no Vulkan loader, skipped\n");
        return 0;
    }
    vulkan_symbol_wrapper_init(get_instance_proc);
    vulkan_symbol_wrapper_load_global_symbols();
    memset(&app, 0, sizeof(app));
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.apiVersion = VK_API_VERSION_1_3;
    memset(&instance_info, 0, sizeof(instance_info));
    instance_info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    instance_info.pApplicationInfo = &app;
    if (vkCreateInstance(&instance_info, NULL, &instance) != VK_SUCCESS) {
        printf("vk_helpers_device: no Vulkan instance, skipped\n");
        return 0;
    }
    vulkan_symbol_wrapper_load_core_instance_symbols(instance);
    vulkan_symbol_wrapper_load_extended_symbols(instance, VK_NULL_HANDLE);
    if (vkEnumeratePhysicalDevices(instance, &count, &physical) < 0 || !count) {
        printf("vk_helpers_device: no device, skipped\n");
        return 0;
    }
    vkGetPhysicalDeviceProperties(physical, &props);
    vkGetPhysicalDeviceFeatures(physical, &supported);
    vkGetPhysicalDeviceMemoryProperties(physical, &mem);
    memset(&enabled, 0, sizeof(enabled));
    enabled.shaderStorageImageExtendedFormats = supported.shaderStorageImageExtendedFormats;
    enabled.sampleRateShading = supported.sampleRateShading;
    enabled.textureCompressionBC = supported.textureCompressionBC;
    memset(&vulkan13, 0, sizeof(vulkan13));
    vulkan13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
    vulkan13.dynamicRendering = VK_TRUE;
    /* What the shaders that tile read of the image is packed */
    memset(&vulkan12, 0, sizeof(vulkan12));
    vulkan12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
    vulkan12.uniformBufferStandardLayout = VK_TRUE;
    vulkan13.pNext = &vulkan12;
    memset(&queue_info, 0, sizeof(queue_info));
    queue_info.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    queue_info.queueCount = 1;
    queue_info.pQueuePriorities = &priority;
    memset(&device_info, 0, sizeof(device_info));
    device_info.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    device_info.pNext = &vulkan13;
    device_info.queueCreateInfoCount = 1;
    device_info.pQueueCreateInfos = &queue_info;
    count = 512;
    vkEnumerateDeviceExtensionProperties(physical, NULL, &count, found);
    while (count--) {
        has_maintenance_8 |= strcmp(found[count].extensionName, extensions[1]) == 0;
    }
    memset(&maintenance_8, 0, sizeof(maintenance_8));
    maintenance_8.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_8_FEATURES_KHR;
    maintenance_8.maintenance8 = VK_TRUE;
    vulkan12.pNext = has_maintenance_8 ? &maintenance_8 : NULL;
    device_info.enabledExtensionCount = has_maintenance_8 ? 2 : 1;
    device_info.ppEnabledExtensionNames = extensions;
    device_info.pEnabledFeatures = &enabled;
    if (props.apiVersion < VK_API_VERSION_1_3 ||
        vkCreateDevice(physical, &device_info, NULL, &device) != VK_SUCCESS) {
        printf("vk_helpers_device: no device, skipped\n");
        return 0;
    }
    vulkan_symbol_wrapper_load_core_device_symbols(device);
    vulkan_symbol_wrapper_load_extended_symbols(instance, device);
    vkGetDeviceQueue(device, 0, 0, &queue);
    memset(&pool_info, 0, sizeof(pool_info));
    pool_info.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    pool_info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    vkCreateCommandPool(device, &pool_info, NULL, &pool);
    memset(&cb_info, 0, sizeof(cb_info));
    cb_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cb_info.commandPool = pool;
    cb_info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cb_info.commandBufferCount = 1;
    vkAllocateCommandBuffers(device, &cb_info, &cb);
    if (!make_buffer(0) || !make_buffer(1) || !make_buffer(2)) {
        printf("FAIL the buffers\n");
        return 1;
    }

    memset(&made_on, 0, sizeof(made_on));
    made_on.device = device;
    made_on.identity[0] = props.vendorID;
    made_on.identity[1] = props.deviceID;
    made_on.image_texels = supported.shaderStorageImageExtendedFormats ? 31u : 20u;
    if (!vk_helpers_create(&helpers, &made_on)) {
        printf("FAIL what all of them share\n");
        return 1;
    }
    usual = vk_helpers_make_usual(&helpers);
    CHECK(usual == (made_on.image_texels == 31u ? 50u : usual) && usual > 20, "the usual ones");
    CHECK(helpers.pipelines.count == usual && vk_helpers_make_usual(&helpers) == 0, "made once");

    for (i = 8; i <= 128; i *= 2) {
        tiling(AMDGPU_TILE_THIN_1D_THIN, i, 77, 35, 1, 1, 3, 0, 0);
        tiling(AMDGPU_TILE_THIN_1D_THIN, i, 64, 64, 1, 5, 1, 0, 0);
        tiling(AMDGPU_TILE_THIN_2D_THIN, i, 256, 256, 1, 6, 2, 0, 5);
        tiling(AMDGPU_TILE_THICK_1D_THICK, i, 24, 40, 9, 1, 1, 0, 0);
        tiling(AMDGPU_TILE_THICK_1D_THICK, i, 32, 32, 16, 3, 1, 0, 0);
    }
    tiling(AMDGPU_TILE_DISPLAY_2D_THIN, 32, 320, 180, 1, 1, 1, 0, 3);
    tiling(AMDGPU_TILE_THIN_2D_THIN, 64, 256, 256, 1, 5, 1, 1, 0);
    tiling(AMDGPU_TILE_THIN_1D_THIN, 128, 100, 60, 1, 1, 1, 1, 0);
    draws();
    copies();
    notes();

    vk_helpers_destroy(&helpers);
    vk_helpers_destroy(&helpers);
    if (failures) {
        printf("vk_helpers_device: %d failed\n", failures);
        return 1;
    }
    printf("vk_helpers_device: all passed (%s, %u usual pipelines)\n", props.deviceName, usual);
    return 0;
}
