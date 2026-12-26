/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The tiling compute shader (host_spirv_tiling_comp) run on a device: texels
 * tiled and detiled again are the texels they were, and a texel that has no
 * place in the image (past the last mip, or past the end of the tiled data
 * that is bound) is neither read nor written. Detiled straight into an image
 * (host_spirv_detile_image_comp), texels are those the linear path gives,
 * those past the image's width left out. The CPU's untiling (amdgpu/detile.h) gives what the
 * shader gives, for macro tiled images of every kind too. Skipped (exit 0) with no device.
 *
 *   VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/lvp_icd.json build-tests/tiling_device_test */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <dlfcn.h>

#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include <vulkan/vulkan.h>

#include "../../src/video_core/amdgpu/detile.h"
#include "../../src/video_core/host_shaders/host_spirv.h"

static int failures = 0;

#define CHECK(cond, what)                                                                          \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            printf("FAIL %s (line %d)\n", what, __LINE__);                                         \
            ++failures;                                                                            \
        }                                                                                          \
    } while (0)

static PFN_vkGetInstanceProcAddr get_instance_proc;
static PFN_vkGetDeviceProcAddr get_device_proc;
#define FN(name) static PFN_##name p_##name
FN(vkCreateInstance);
FN(vkEnumeratePhysicalDevices);
FN(vkGetPhysicalDeviceMemoryProperties);
FN(vkCreateDevice);
FN(vkGetDeviceQueue);
FN(vkAllocateMemory);
FN(vkMapMemory);
FN(vkCreateBuffer);
FN(vkGetBufferMemoryRequirements);
FN(vkBindBufferMemory);
FN(vkCreateShaderModule);
FN(vkDestroyShaderModule);
FN(vkCreateDescriptorSetLayout);
FN(vkCreatePipelineLayout);
FN(vkCreateComputePipelines);
FN(vkDestroyPipeline);
FN(vkCreateDescriptorPool);
FN(vkAllocateDescriptorSets);
FN(vkUpdateDescriptorSets);
FN(vkCreateCommandPool);
FN(vkAllocateCommandBuffers);
FN(vkBeginCommandBuffer);
FN(vkEndCommandBuffer);
FN(vkCmdBindPipeline);
FN(vkCmdBindDescriptorSets);
FN(vkCmdDispatch);
FN(vkQueueSubmit);
FN(vkQueueWaitIdle);
FN(vkGetPhysicalDeviceFeatures);
FN(vkGetPhysicalDeviceFormatProperties);
FN(vkCreateImage);
FN(vkDestroyImage);
FN(vkGetImageMemoryRequirements);
FN(vkBindImageMemory);
FN(vkCreateImageView);
FN(vkDestroyImageView);
FN(vkFreeMemory);
FN(vkCmdPipelineBarrier);
FN(vkCmdCopyImageToBuffer);
FN(vkCmdPushConstants);

#define TEXELS 256u /* of the image: 16 by 16, or 8 by 8 by 4 */
#define GUARD 256u  /* words past it that nothing may touch */
#define SENTINEL 0xdeadbeefu
#define WORDS (1u << 20) /* the buffers': room for a few macro tiles */

static VkDevice device;
static VkQueue queue;
static VkCommandBuffer cb;
static VkPipelineLayout layout;
static VkDescriptorSetLayout set_layout;
static VkDescriptorSet set;
static VkPipelineLayout image_layout;
static VkDescriptorSetLayout image_set_layout;
static VkDescriptorSet image_set;
static VkPhysicalDevice physical;
static VkPhysicalDeviceMemoryProperties mem;
static int extended_formats;
static VkBuffer tiled_buf, linear_buf, info_buf;
static uint32_t *tiled, *linear, *info;

static void* make_buffer(VkBuffer* buffer, VkDeviceSize size, VkBufferUsageFlags usage,
                         const VkPhysicalDeviceMemoryProperties* mem) {
    VkBufferCreateInfo bi;
    VkMemoryRequirements req;
    VkMemoryAllocateInfo ai;
    VkDeviceMemory memory;
    void* mapped = NULL;
    uint32_t i;
    memset(&bi, 0, sizeof(bi));
    bi.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bi.size = size;
    bi.usage = usage;
    p_vkCreateBuffer(device, &bi, NULL, buffer);
    p_vkGetBufferMemoryRequirements(device, *buffer, &req);
    memset(&ai, 0, sizeof(ai));
    ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    ai.allocationSize = req.size;
    for (i = 0; i < mem->memoryTypeCount; i++)
        if ((req.memoryTypeBits & (1u << i)) &&
            (mem->memoryTypes[i].propertyFlags &
             (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) ==
                (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT))
            break;
    ai.memoryTypeIndex = i;
    if (i == mem->memoryTypeCount || p_vkAllocateMemory(device, &ai, NULL, &memory) != VK_SUCCESS)
        return NULL;
    p_vkBindBufferMemory(device, *buffer, memory, 0);
    p_vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, &mapped);
    return mapped;
}

/* Runs the shader for @bits per texel and @params over @groups groups of 64 texels, with
 * @tiled_words of the tiled data bound */
static int run_params(unsigned bits, int is_macro, int word_access, const uint32_t* params,
                      uint32_t groups, uint32_t tiled_words) {
    static uint32_t words[32768];
    VkShaderModuleCreateInfo mi;
    VkShaderModule module;
    VkComputePipelineCreateInfo pi;
    VkPipeline pipeline;
    VkDescriptorBufferInfo bufs[3];
    VkWriteDescriptorSet writes[3];
    VkCommandBufferBeginInfo begin;
    VkSubmitInfo submit;
    size_t n;
    uint32_t i;
    n = host_spirv_tiling_comp(words, 32768, bits, is_macro, word_access, params,
                               is_macro ? 12 : 4);
    if (!n)
        return 0;
    memset(&mi, 0, sizeof(mi));
    mi.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    mi.codeSize = n * 4;
    mi.pCode = words;
    if (p_vkCreateShaderModule(device, &mi, NULL, &module) != VK_SUCCESS)
        return 0;
    memset(&pi, 0, sizeof(pi));
    pi.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    pi.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    pi.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    pi.stage.module = module;
    pi.stage.pName = "main";
    pi.layout = layout;
    if (p_vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &pi, NULL, &pipeline) != VK_SUCCESS)
        return 0;
    memset(bufs, 0, sizeof(bufs));
    bufs[0].buffer = tiled_buf;
    bufs[0].range = (VkDeviceSize)tiled_words * 4;
    bufs[1].buffer = linear_buf;
    bufs[1].range = VK_WHOLE_SIZE;
    bufs[2].buffer = info_buf;
    bufs[2].range = VK_WHOLE_SIZE;
    memset(writes, 0, sizeof(writes));
    for (i = 0; i < 3; i++) {
        writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[i].dstSet = set;
        writes[i].dstBinding = i;
        writes[i].descriptorCount = 1;
        writes[i].descriptorType =
            i == 2 ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        writes[i].pBufferInfo = &bufs[i];
    }
    p_vkUpdateDescriptorSets(device, 3, writes, 0, NULL);
    memset(&begin, 0, sizeof(begin));
    begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    p_vkBeginCommandBuffer(cb, &begin);
    p_vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
    p_vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &set, 0, NULL);
    p_vkCmdDispatch(cb, groups, 1, 1);
    p_vkEndCommandBuffer(cb);
    memset(&submit, 0, sizeof(submit));
    submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &cb;
    p_vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE);
    p_vkQueueWaitIdle(queue);
    p_vkDestroyPipeline(device, pipeline, NULL);
    p_vkDestroyShaderModule(device, module, NULL);
    return 1;
}

static int run_bits(int is_tiler, unsigned bits, int word_access, uint32_t thickness,
                    uint32_t groups, uint32_t tiled_words) {
    uint32_t params[4];
    params[0] = 1;                     /* samples */
    params[1] = thickness > 1 ? 4 : 1; /* micro tile mode: thick, thin */
    params[2] = thickness;
    params[3] = (uint32_t)is_tiler;
    return run_params(bits, 0, word_access, params, groups, tiled_words);
}

static int run(int is_tiler, uint32_t thickness, uint32_t groups, uint32_t tiled_words) {
    return run_bits(is_tiler, 32, 0, thickness, groups, tiled_words);
}

/* One mip of @bytes, @pitch by @height */
static void set_info_bytes(uint32_t num_mips, uint32_t pitch, uint32_t height, uint32_t bytes) {
    memset(info, 0, 64 * 4);
    info[2] = num_mips;
    info[3] = bytes;
    info[4] = pitch | height << 16;
    info[5] = 0;
}

/* One mip of TEXELS texels of @pitch by @height */
static void set_info(uint32_t num_mips, uint32_t pitch, uint32_t height) {
    set_info_bytes(num_mips, pitch, height, TEXELS * 4);
}

static VkFormat uint_format(unsigned bits) {
    switch (bits) {
    case 8:
        return VK_FORMAT_R8_UINT;
    case 16:
        return VK_FORMAT_R16_UINT;
    case 32:
        return VK_FORMAT_R32_UINT;
    case 64:
        return VK_FORMAT_R32G32_UINT;
    default:
        return VK_FORMAT_R32G32B32A32_UINT;
    }
}

static void image_barrier(VkImage image, VkImageLayout from, VkImageLayout to,
                          VkPipelineStageFlags src_stage, VkAccessFlags src_access,
                          VkPipelineStageFlags dst_stage, VkAccessFlags dst_access) {
    VkImageMemoryBarrier b;
    memset(&b, 0, sizeof(b));
    b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    b.srcAccessMask = src_access;
    b.dstAccessMask = dst_access;
    b.oldLayout = from;
    b.newLayout = to;
    b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = image;
    b.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    b.subresourceRange.levelCount = 1;
    b.subresourceRange.layerCount = VK_REMAINING_ARRAY_LAYERS;
    p_vkCmdPipelineBarrier(cb, src_stage, dst_stage, 0, 0, NULL, 0, NULL, 1, &b);
}

/* A mip of @pitch by @height by @slices texels of @bits, @thickness thick,
 * detiled into a @width by @img_height image (3D for @volume, else that many
 * layers) is what the linear path gives where the image has the texel */
static void into_image(unsigned bits, int volume, uint32_t thickness, uint32_t pitch,
                       uint32_t height, uint32_t slices, uint32_t width, uint32_t img_height,
                       const char* what) {
    static uint32_t words[32768];
    static unsigned char reference[TEXELS * 16];
    const uint32_t texels = pitch * height * slices, bytes = texels * bits / 8;
    const uint32_t texel_bytes = bits / 8, groups = (texels + 63) / 64;
    const VkFormat format = uint_format(bits);
    const unsigned char* got;
    VkFormatProperties props;
    VkImageCreateInfo ici;
    VkImageViewCreateInfo vci;
    VkMemoryRequirements req;
    VkMemoryAllocateInfo ai;
    VkDeviceMemory memory;
    VkImage image;
    VkImageView view;
    VkShaderModuleCreateInfo mi;
    VkShaderModule module;
    VkComputePipelineCreateInfo pi;
    VkPipeline pipeline;
    VkDescriptorBufferInfo bufs[2];
    VkDescriptorImageInfo image_info;
    VkWriteDescriptorSet writes[3];
    VkCommandBufferBeginInfo begin;
    VkSubmitInfo submit;
    VkBufferImageCopy copy;
    uint32_t params[4], pc[4], i, x, y, z, bad = 0;
    size_t n;

    p_vkGetPhysicalDeviceFormatProperties(physical, format, &props);
    if ((bits != 32 && bits != 128 && !extended_formats) ||
        !(props.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT)) {
        printf("tiling_device: no %u-bit storage image, %s skipped\n", bits, what);
        return;
    }

    /* The linear path's texels, from tiled data that is all different */
    set_info_bytes(1, pitch, height, bytes);
    for (i = 0; i < TEXELS + GUARD; i++) {
        tiled[i] = i * 2654435761u ^ 0x5a5a5a5au;
        linear[i] = SENTINEL;
    }
    CHECK(run_bits(0, bits, bits < 32, thickness, groups, bytes / 4), what);
    memcpy(reference, linear, bytes);

    memset(&ici, 0, sizeof(ici));
    ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ici.imageType = volume ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
    ici.format = format;
    ici.extent.width = width;
    ici.extent.height = img_height;
    ici.extent.depth = volume ? slices : 1;
    ici.mipLevels = 1;
    ici.arrayLayers = volume ? 1 : slices;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (p_vkCreateImage(device, &ici, NULL, &image) != VK_SUCCESS) {
        CHECK(0, what);
        return;
    }
    p_vkGetImageMemoryRequirements(device, image, &req);
    memset(&ai, 0, sizeof(ai));
    ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    ai.allocationSize = req.size;
    for (i = 0; i < mem.memoryTypeCount; i++)
        if (req.memoryTypeBits & (1u << i))
            break;
    ai.memoryTypeIndex = i;
    CHECK(p_vkAllocateMemory(device, &ai, NULL, &memory) == VK_SUCCESS, what);
    p_vkBindImageMemory(device, image, memory, 0);
    memset(&vci, 0, sizeof(vci));
    vci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    vci.image = image;
    vci.viewType = volume ? VK_IMAGE_VIEW_TYPE_3D : VK_IMAGE_VIEW_TYPE_2D_ARRAY;
    vci.format = format;
    vci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    vci.subresourceRange.levelCount = 1;
    vci.subresourceRange.layerCount = ici.arrayLayers;
    CHECK(p_vkCreateImageView(device, &vci, NULL, &view) == VK_SUCCESS, what);

    params[0] = 1;
    params[1] = thickness > 1 ? 4 : 1;
    params[2] = thickness;
    params[3] = 0;
    n = host_spirv_detile_image_comp(words, 32768, bits, 0, volume, params, 4);
    CHECK(n != 0, what);
    memset(&mi, 0, sizeof(mi));
    mi.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    mi.codeSize = n * 4;
    mi.pCode = words;
    CHECK(p_vkCreateShaderModule(device, &mi, NULL, &module) == VK_SUCCESS, what);
    memset(&pi, 0, sizeof(pi));
    pi.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    pi.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    pi.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    pi.stage.module = module;
    pi.stage.pName = "main";
    pi.layout = image_layout;
    CHECK(p_vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &pi, NULL, &pipeline) == VK_SUCCESS,
          what);

    memset(bufs, 0, sizeof(bufs));
    bufs[0].buffer = tiled_buf;
    bufs[0].range = bytes;
    bufs[1].buffer = info_buf;
    bufs[1].range = VK_WHOLE_SIZE;
    memset(&image_info, 0, sizeof(image_info));
    image_info.imageView = view;
    image_info.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
    memset(writes, 0, sizeof(writes));
    for (i = 0; i < 3; i++) {
        writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[i].dstSet = image_set;
        writes[i].dstBinding = i;
        writes[i].descriptorCount = 1;
    }
    writes[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    writes[0].pBufferInfo = &bufs[0];
    writes[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    writes[1].pImageInfo = &image_info;
    writes[2].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    writes[2].pBufferInfo = &bufs[1];
    p_vkUpdateDescriptorSets(device, 3, writes, 0, NULL);

    for (i = 0; i < TEXELS + GUARD; i++)
        linear[i] = SENTINEL;
    pc[0] = 0;
    pc[1] = width;
    pc[2] = img_height;
    pc[3] = slices;
    memset(&begin, 0, sizeof(begin));
    begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    p_vkBeginCommandBuffer(cb, &begin);
    image_barrier(image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL,
                  VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                  VK_ACCESS_SHADER_WRITE_BIT);
    p_vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
    p_vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, image_layout, 0, 1, &image_set, 0,
                              NULL);
    p_vkCmdPushConstants(cb, image_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), pc);
    p_vkCmdDispatch(cb, groups, 1, 1);
    image_barrier(image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                  VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                  VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
    memset(&copy, 0, sizeof(copy));
    copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    copy.imageSubresource.layerCount = ici.arrayLayers;
    copy.imageExtent = ici.extent;
    p_vkCmdCopyImageToBuffer(cb, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, linear_buf, 1, &copy);
    p_vkEndCommandBuffer(cb);
    memset(&submit, 0, sizeof(submit));
    submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &cb;
    p_vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE);
    p_vkQueueWaitIdle(queue);

    got = (const unsigned char*)linear;
    for (z = 0; z < slices; z++)
        for (y = 0; y < img_height; y++)
            for (x = 0; x < width; x++)
                if (memcmp(got + ((z * img_height + y) * width + x) * texel_bytes,
                           reference + ((z * height + y) * pitch + x) * texel_bytes,
                           texel_bytes) != 0)
                    ++bad;
    CHECK(bad == 0, what);
    /* Nothing past the tiled data bound was read: the reference is not all one value */
    for (i = 1; i < bytes && reference[i] == reference[0]; i++)
        ;
    CHECK(i < bytes, what);

    p_vkDestroyPipeline(device, pipeline, NULL);
    p_vkDestroyShaderModule(device, module, NULL);
    p_vkDestroyImageView(device, view, NULL);
    p_vkDestroyImage(device, image, NULL);
    p_vkFreeMemory(device, memory, NULL);
}

static void round_trip(uint32_t thickness, uint32_t pitch, uint32_t height, const char* what) {
    uint32_t i, same = 0, sum = 0;
    set_info(1, pitch, height);
    for (i = 0; i < TEXELS + GUARD; i++) {
        linear[i] = i < TEXELS ? i + 1u : SENTINEL;
        tiled[i] = SENTINEL;
    }
    CHECK(run(1, thickness, TEXELS / 64, TEXELS), what);
    for (i = 0; i < TEXELS; i++) {
        same += tiled[i] == i + 1u;
        sum += tiled[i];
    }
    /* Every texel is there once, and not where it was */
    CHECK(sum == TEXELS * (TEXELS + 1u) / 2u && same < TEXELS / 2, what);
    for (i = 0; i < TEXELS; i++)
        linear[i] = 0;
    CHECK(run(0, thickness, TEXELS / 64, TEXELS), what);
    for (i = 0; i < TEXELS; i++)
        if (linear[i] != i + 1u)
            break;
    CHECK(i == TEXELS, what);
    for (i = TEXELS; i < TEXELS + GUARD; i++)
        if (linear[i] != SENTINEL || tiled[i] != SENTINEL)
            break;
    CHECK(i == TEXELS + GUARD, what);
}

static unsigned seed = 7;
static uint32_t pick(uint32_t n) {
    seed = seed * 1103515245u + 12345u;
    return (seed >> 12) % n;
}

/* The CPU's texels of a level of random size and tiling are the shader's */
static int same_as_shader(int is_macro) {
    static const uint32_t widths[] = {8, 16, 32, 64, 128};
    static const uint32_t macro_modes[] = {4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
    static const uint32_t pipes[] = {0, 10, 12};
    static unsigned char rows[WORDS * 4];
    const uint32_t bits = widths[pick(5)];
    uint32_t params[12];
    uint32_t pitch, height, slices, bytes, groups, i, slice, texel_bytes = bits / 8;
    uint32_t swizzle = pick(16);
    detile_t detile;
    detile_level_t level;
    int ok = 1;
    memset(params, 0, sizeof(params));
    params[0] = 1;
    memset(&level, 0, sizeof(level));
    if (is_macro) {
        const uint32_t mode = macro_modes[pick(12)];
        const uint32_t xthick = mode == 8 || mode == 14;
        const uint32_t thick = mode == 7 || mode == 9 || mode == 10 || mode == 13 || mode == 15;
        params[2] = xthick ? 8 : thick ? 4 : 1;
        params[1] = params[2] > 1 ? 4 : pick(3);
        params[4] = mode;
        params[5] = pipes[pick(3)];
        params[6] = 1u << pick(4);
        params[7] = 1u << pick(4);
        params[9] = 1 + pick(4);
        params[8] = 1u << params[9];
        params[10] = 64u << pick(7);
        params[11] = 1u << pick(3);
    } else {
        params[2] = pick(2) ? 4 : 1;
        params[1] = params[2] > 1 ? 4 : pick(3);
    }
    if (!detile_init(&detile, bits, is_macro, params, swizzle)) {
        return 0;
    }
    level.is_micro = is_macro && pick(4) == 0;
    if (is_macro && !level.is_micro) {
        pitch = detile.macro_pitch * (1 + pick(3));
        height = detile.macro_height * (1 + pick(2));
    } else {
        pitch = 8 * (1 + pick(20));
        height = 8 * (1 + pick(6));
    }
    slices = params[2] * (1 + pick(3));
    level.pitch = pitch;
    level.height = height;
    level.offset = 256 * pick(5);
    bytes = pitch * height * slices * texel_bytes;
    if (bytes + level.offset > WORDS * 2) {
        return 0;
    }
    set_info_bytes(1, pitch, height, bytes);
    info[0] = swizzle;
    info[1] = (uint32_t)level.is_micro;
    info[5] = (uint32_t)level.offset;
    memset(linear, 0xCD, bytes);
    groups = (pitch * height * slices + 63) / 64;
    if (!run_params(bits, is_macro, bits < 32, params, groups, WORDS)) {
        CHECK(0, "the shader for a random tiling");
        return 1;
    }
    for (slice = 0; slice < slices && ok; ++slice) {
        const unsigned char* const want =
            (const unsigned char*)linear + (size_t)slice * pitch * height * texel_bytes;
        const uint32_t width = pitch - pick(8);
        const uint32_t lines = height - pick(8);
        const size_t stride = (size_t)width * texel_bytes + 4;
        memset(rows, 0xEE, stride * lines);
        detile_slice(&detile, &level, slice, tiled, WORDS * 4, width, lines, rows, stride);
        for (i = 0; i < lines && ok; ++i) {
            ok = memcmp(rows + i * stride, want + (size_t)i * pitch * texel_bytes,
                        (size_t)width * texel_bytes) == 0 &&
                 rows[i * stride + stride - 1] == 0xEE;
        }
        if (texel_bytes == 2 && ok) {
            /* And with each texel turned */
            static unsigned char turned[sizeof(rows)];
            memset(turned, 0xEE, stride * lines);
            detile.is_turned = 1;
            detile_slice(&detile, &level, slice, tiled, WORDS * 4, width, lines, turned, stride);
            detile.is_turned = 0;
            for (i = 0; i < width * lines && ok; ++i) {
                const size_t at = (size_t)(i / width) * stride + (size_t)(i % width) * 2;
                const uint32_t was = rows[at] | (uint32_t)rows[at + 1] << 8;
                const uint32_t is = turned[at] | (uint32_t)turned[at + 1] << 8;
                ok = is == (was >> 1 | (was & 1u) << 15);
            }
            ok = ok && turned[stride - 1] == 0xEE;
        }
        {
            /* And read by the table a shader is given */
            static uint32_t pieces[WORDS];
            uint16_t order[64];
            uint32_t shift;
            const uint32_t count = detile_table_order(&detile, &level, slice, order, &shift);
            const uint32_t across = (width + 7) / 8;
            ok = ok && across * ((lines + 7) / 8) * count <= WORDS;
            if (ok) {
                detile_table_pieces(&detile, &level, slice, across, (lines + 7) / 8, 0, pieces);
            }
            for (i = 0; i < width * lines && ok; ++i) {
                const uint32_t x = i % width;
                const uint32_t y = i / width;
                const uint32_t in = order[(y & 7) * 8 + (x & 7)];
                const uint32_t from = pieces[(y / 8 * across + x / 8) * count + (in >> shift)] +
                                      (in & ((1u << shift) - 1));
                ok = memcmp((const unsigned char*)tiled + from,
                            want + ((size_t)y * pitch + x) * texel_bytes, texel_bytes) == 0 &&
                     detile_texel(&detile, &level, slice, x, y) == from;
            }
        }
    }
    if (!ok) {
        printf("bits %u macro %d micro level %d %ux%ux%u mode %u swizzle %u:", bits, is_macro,
               level.is_micro, pitch, height, slices, params[1], swizzle);
        for (i = 2; i < 12; ++i) {
            printf(" %u", params[i]);
        }
        puts("");
    }
    CHECK(ok, "the CPU's texels are the shader's");
    return 1;
}

static void cpu_detile(void) {
    static unsigned char rows[64 * 64 * 4];
    detile_t detile;
    detile_level_t level;
    uint32_t params[12];
    uint32_t i;
    int tried = 0;
    for (i = 0; i < WORDS; ++i) {
        tiled[i] = i * 2654435761u ^ 0x5a5a5a5au;
    }
    for (i = 0; i < 40; ++i) {
        tried += same_as_shader(0);
    }
    for (i = 0; i < 260; ++i) {
        tried += same_as_shader(1);
    }
    printf("tiling_device: %d tilings untiled by the CPU as by the shader\n", tried);
    CHECK(tried > 150, "tilings tried");

    /* Data that ends in the middle: what is there, and noughts */
    memset(params, 0, sizeof(params));
    params[0] = params[1] = params[2] = 1;
    memset(&level, 0, sizeof(level));
    level.pitch = level.height = 64;
    CHECK(detile_init(&detile, 32, 0, params, 0), "a plain tiling");
    memset(rows, 0xEE, sizeof(rows));
    detile_slice(&detile, &level, 0, tiled, 256 * 10 + 8, 64, 64, rows, 64 * 4);
    CHECK(memcmp(rows + 8, (const unsigned char*)tiled + 16, 8) == 0, "the data there is");
    {
        static const unsigned char none[4] = {0, 0, 0, 0};
        CHECK(memcmp(rows + 8 * 256 + 16 * 4, (const unsigned char*)tiled + 2560, 8) == 0 &&
                  memcmp(rows + 8 * 256 + 18 * 4, none, 4) == 0 &&
                  memcmp(rows + 63 * 256, none, 4) == 0,
              "noughts past its end");
        /* Of 16 bits, turned: two texels of the eleventh tile are there */
        CHECK(detile_init(&detile, 16, 0, params, 0), "a plain tiling of 16 bits");
        detile.is_turned = 1;
        memset(rows, 0xEE, sizeof(rows));
        detile_slice(&detile, &level, 0, tiled, 128 * 10 + 4, 64, 64, rows, 64 * 2);
        {
            unsigned char last[4];
            detile_turn(last, (const unsigned char*)tiled + 1280, 2);
            CHECK(memcmp(rows + 8 * 128 + 16 * 2, last, 4) == 0 &&
                      memcmp(rows + 8 * 128 + 18 * 2, none, 4) == 0 &&
                      memcmp(rows + 63 * 128, none, 4) == 0,
                  "turned as far as it goes, and noughts past its end");
        }
    }
    params[0] = 4;
    CHECK(!detile_init(&detile, 32, 0, params, 0), "more than one sample is refused");
}

int main(void) {
    void* lib = dlopen("libvulkan.so.1", RTLD_NOW);
    VkInstanceCreateInfo instance_info;
    VkApplicationInfo app;
    VkInstance instance;
    VkPhysicalDeviceFeatures supported, enabled;
    VkDeviceQueueCreateInfo queue_info;
    VkDeviceCreateInfo device_info;
    VkDescriptorSetLayoutBinding bindings[3];
    VkDescriptorSetLayoutCreateInfo sli;
    VkPipelineLayoutCreateInfo pli;
    VkDescriptorPoolSize sizes[3];
    VkPushConstantRange push_range;
    VkDescriptorPoolCreateInfo dpi;
    VkDescriptorSetAllocateInfo dai;
    VkDescriptorPool dpool;
    VkCommandPoolCreateInfo pool_info;
    VkCommandPool pool;
    VkCommandBufferAllocateInfo cb_info;
    float priority = 1.0f;
    uint32_t count = 1, i;

    if (lib)
        *(void**)&get_instance_proc = dlsym(lib, "vkGetInstanceProcAddr");
    if (!lib || !get_instance_proc) {
        printf("tiling_device: no Vulkan loader, skipped\n");
        return 0;
    }
    p_vkCreateInstance = (PFN_vkCreateInstance)get_instance_proc(NULL, "vkCreateInstance");
    memset(&app, 0, sizeof(app));
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.apiVersion = VK_API_VERSION_1_1;
    memset(&instance_info, 0, sizeof(instance_info));
    instance_info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    instance_info.pApplicationInfo = &app;
    if (p_vkCreateInstance(&instance_info, NULL, &instance) != VK_SUCCESS) {
        printf("tiling_device: no Vulkan instance, skipped\n");
        return 0;
    }
#define LOADI(name) p_##name = (PFN_##name)get_instance_proc(instance, #name)
    LOADI(vkEnumeratePhysicalDevices);
    LOADI(vkGetPhysicalDeviceMemoryProperties);
    LOADI(vkCreateDevice);
    LOADI(vkGetPhysicalDeviceFeatures);
    LOADI(vkGetPhysicalDeviceFormatProperties);
    get_device_proc = (PFN_vkGetDeviceProcAddr)get_instance_proc(instance, "vkGetDeviceProcAddr");
    if (p_vkEnumeratePhysicalDevices(instance, &count, &physical) < 0 || !count) {
        printf("tiling_device: no device, skipped\n");
        return 0;
    }
    p_vkGetPhysicalDeviceMemoryProperties(physical, &mem);
    p_vkGetPhysicalDeviceFeatures(physical, &supported);
    memset(&enabled, 0, sizeof(enabled));
    enabled.shaderStorageImageExtendedFormats = supported.shaderStorageImageExtendedFormats;
    extended_formats = supported.shaderStorageImageExtendedFormats != 0;
    memset(&queue_info, 0, sizeof(queue_info));
    queue_info.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    queue_info.queueCount = 1;
    queue_info.pQueuePriorities = &priority;
    memset(&device_info, 0, sizeof(device_info));
    device_info.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    device_info.queueCreateInfoCount = 1;
    device_info.pQueueCreateInfos = &queue_info;
    device_info.pEnabledFeatures = &enabled;
    if (p_vkCreateDevice(physical, &device_info, NULL, &device) != VK_SUCCESS) {
        printf("tiling_device: no device, skipped\n");
        return 0;
    }
#define LOADD(name) p_##name = (PFN_##name)get_device_proc(device, #name)
    LOADD(vkGetDeviceQueue);
    LOADD(vkAllocateMemory);
    LOADD(vkMapMemory);
    LOADD(vkCreateBuffer);
    LOADD(vkGetBufferMemoryRequirements);
    LOADD(vkBindBufferMemory);
    LOADD(vkCreateShaderModule);
    LOADD(vkDestroyShaderModule);
    LOADD(vkCreateDescriptorSetLayout);
    LOADD(vkCreatePipelineLayout);
    LOADD(vkCreateComputePipelines);
    LOADD(vkDestroyPipeline);
    LOADD(vkCreateDescriptorPool);
    LOADD(vkAllocateDescriptorSets);
    LOADD(vkUpdateDescriptorSets);
    LOADD(vkCreateCommandPool);
    LOADD(vkAllocateCommandBuffers);
    LOADD(vkBeginCommandBuffer);
    LOADD(vkEndCommandBuffer);
    LOADD(vkCmdBindPipeline);
    LOADD(vkCmdBindDescriptorSets);
    LOADD(vkCmdDispatch);
    LOADD(vkQueueSubmit);
    LOADD(vkQueueWaitIdle);
    LOADD(vkCreateImage);
    LOADD(vkDestroyImage);
    LOADD(vkGetImageMemoryRequirements);
    LOADD(vkBindImageMemory);
    LOADD(vkCreateImageView);
    LOADD(vkDestroyImageView);
    LOADD(vkFreeMemory);
    LOADD(vkCmdPipelineBarrier);
    LOADD(vkCmdCopyImageToBuffer);
    LOADD(vkCmdPushConstants);
    p_vkGetDeviceQueue(device, 0, 0, &queue);

    tiled = (uint32_t*)make_buffer(&tiled_buf, WORDS * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, &mem);
    linear = (uint32_t*)make_buffer(
        &linear_buf, WORDS * 4,
        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, &mem);
    info = (uint32_t*)make_buffer(&info_buf, 64 * 4, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, &mem);
    if (!tiled || !linear || !info) {
        printf("tiling_device: no memory the host can see, skipped\n");
        return 0;
    }
    memset(bindings, 0, sizeof(bindings));
    for (i = 0; i < 3; i++) {
        bindings[i].binding = i;
        bindings[i].descriptorCount = 1;
        bindings[i].descriptorType =
            i == 2 ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        bindings[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    }
    memset(&sli, 0, sizeof(sli));
    sli.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    sli.bindingCount = 3;
    sli.pBindings = bindings;
    p_vkCreateDescriptorSetLayout(device, &sli, NULL, &set_layout);
    memset(&pli, 0, sizeof(pli));
    pli.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    pli.setLayoutCount = 1;
    pli.pSetLayouts = &set_layout;
    p_vkCreatePipelineLayout(device, &pli, NULL, &layout);
    bindings[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    p_vkCreateDescriptorSetLayout(device, &sli, NULL, &image_set_layout);
    push_range.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    push_range.offset = 0;
    push_range.size = 16;
    pli.pSetLayouts = &image_set_layout;
    pli.pushConstantRangeCount = 1;
    pli.pPushConstantRanges = &push_range;
    p_vkCreatePipelineLayout(device, &pli, NULL, &image_layout);
    sizes[0].type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    sizes[0].descriptorCount = 3;
    sizes[1].type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    sizes[1].descriptorCount = 2;
    sizes[2].type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    sizes[2].descriptorCount = 1;
    memset(&dpi, 0, sizeof(dpi));
    dpi.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    dpi.maxSets = 2;
    dpi.poolSizeCount = 3;
    dpi.pPoolSizes = sizes;
    p_vkCreateDescriptorPool(device, &dpi, NULL, &dpool);
    memset(&dai, 0, sizeof(dai));
    dai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    dai.descriptorPool = dpool;
    dai.descriptorSetCount = 1;
    dai.pSetLayouts = &set_layout;
    p_vkAllocateDescriptorSets(device, &dai, &set);
    dai.pSetLayouts = &image_set_layout;
    p_vkAllocateDescriptorSets(device, &dai, &image_set);
    memset(&pool_info, 0, sizeof(pool_info));
    pool_info.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    pool_info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    p_vkCreateCommandPool(device, &pool_info, NULL, &pool);
    memset(&cb_info, 0, sizeof(cb_info));
    cb_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cb_info.commandPool = pool;
    cb_info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cb_info.commandBufferCount = 1;
    p_vkAllocateCommandBuffers(device, &cb_info, &cb);

    round_trip(1, 16, 16, "thin round trip");
    round_trip(4, 8, 8, "thick round trip");

    /* Twice the texels the one mip has: those past it leave everything alone */
    set_info(1, 16, 16);
    for (i = 0; i < TEXELS + GUARD; i++) {
        linear[i] = i + 1u;
        tiled[i] = SENTINEL;
    }
    CHECK(run(1, 1, (TEXELS + GUARD) / 64, TEXELS + GUARD), "tiler past the last mip");
    for (i = TEXELS; i < TEXELS + GUARD; i++)
        if (tiled[i] != SENTINEL)
            break;
    CHECK(i == TEXELS + GUARD, "tiler past the last mip");
    for (i = 0; i < TEXELS; i++)
        if (tiled[i] == SENTINEL || tiled[i] > TEXELS)
            break;
    CHECK(i == TEXELS, "tiler past the last mip");
    for (i = 0; i < TEXELS + GUARD; i++)
        linear[i] = SENTINEL;
    CHECK(run(0, 1, (TEXELS + GUARD) / 64, TEXELS + GUARD), "detiler past the last mip");
    for (i = TEXELS; i < TEXELS + GUARD; i++)
        if (linear[i] != SENTINEL)
            break;
    CHECK(i == TEXELS + GUARD, "detiler past the last mip");

    /* Half of the tiled data bound: the half that is not is not written */
    for (i = 0; i < TEXELS + GUARD; i++) {
        linear[i] = i + 1u;
        tiled[i] = SENTINEL;
    }
    CHECK(run(1, 1, TEXELS / 64, TEXELS / 2), "tiler past the bound data");
    for (i = TEXELS / 2; i < TEXELS + GUARD; i++)
        if (tiled[i] != SENTINEL)
            break;
    CHECK(i == TEXELS + GUARD, "tiler past the bound data");

    into_image(32, 0, 1, 16, 16, 1, 16, 16, "32-bit into an image");
    into_image(32, 0, 1, 16, 16, 1, 12, 10, "32-bit into an image narrower than its pitch");
    into_image(8, 0, 1, 16, 16, 1, 13, 16, "8-bit into an image");
    into_image(16, 0, 1, 16, 16, 1, 16, 15, "16-bit into an image");
    into_image(64, 0, 1, 16, 16, 1, 16, 16, "64-bit into an image");
    into_image(128, 0, 1, 8, 8, 1, 7, 8, "128-bit into an image");
    into_image(32, 0, 1, 8, 8, 4, 8, 8, "32-bit into the layers of an image");
    into_image(32, 1, 4, 8, 8, 4, 8, 8, "thick 32-bit into a 3D image");

    cpu_detile();
    if (failures) {
        printf("tiling_device: %d failed\n", failures);
        return 1;
    }
    printf("tiling_device: all passed\n");
    return 0;
}
