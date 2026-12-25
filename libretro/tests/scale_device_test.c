/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* A game's passes over a frame that is drawn smaller than it takes it to be (spirv_scale.h), on
 * a device: a compute and a pixel shader as the recompiler writes them, which count in the
 * game's pixels, copy a picture of the smaller size texel by texel. Every pixel of the copy has
 * to be the one in its place: with shaders that do not know of the scale only a corner of the
 * picture came through, as large as it was. Skipped (exit 0) with no device.
 *
 *   VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/lvp_icd.json build-tests/scale_device_test */

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <dlfcn.h>

#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include <vulkan/vulkan_symbol_wrapper.h>

#include "common/c_bridge.h"
#include "shader_recompiler/backend/dxil/dxil_ir.h"
#include "shader_recompiler/backend/spirv/spirv_scale.h"
#include "shader_recompiler/backend/spirv/spirv_shader.h"
#include "shader_recompiler/backend/spirv/spv_ops.h"
#include "shader_recompiler/frontend/translate/gcn_translate.h"
#include "shader_recompiler/ir/ir_make.h"
#include "shader_recompiler/ir/passes/resources.h"
#include "shader_recompiler/ir/passes/stages.h"
#include "video_core/host_shaders/host_spirv.h"

#define GAME_WIDTH 96u
#define GAME_HEIGHT 54u
#define FORMAT VK_FORMAT_R32G32B32A32_SFLOAT
#define PUSH_SIZE (SPIRV_SCALE_PUSH_OFFSET + (uint32_t)sizeof(spirv_scale_push_t))

static int failures = 0;

void c_unreachable(const char* file, int line, const char* func, const char* msg) {
    printf("scale_device: %s:%d: %s: %s\n", file, line, func, msg);
    exit(1);
}

void c_assert_fail(const char* file, int line, const char* func, const char* msg) {
    c_unreachable(file, line, func, msg);
}

void c_log(enum c_log_class log_class, enum c_log_level level, const char* func, const char* fmt,
           ...) {
    (void)log_class;
    (void)level;
    (void)func;
    (void)fmt;
}

/* --- The shaders --- */

static spv_module_t module;
static ir_inst_pool_t pool;
static uint8_t loads[IR_ATTRIBUTE_COUNT];
static uint8_t stores[IR_ATTRIBUTE_COUNT];

static ir_value_t make_4(ir_place_t place, uint32_t op, ir_value_t a, ir_value_t b, ir_value_t c,
                         ir_value_t d) {
    ir_inst_t* const inst = ir_block_insert(place.block, place.before, op, 4);

    ir_arg_init(&inst->args[0], a.value_type, a.value_bits);
    ir_arg_init(&inst->args[1], b.value_type, b.value_bits);
    ir_arg_init(&inst->args[2], c.value_type, c.value_bits);
    ir_arg_init(&inst->args[3], d.value_type, d.value_bits);
    return ir_value_of(inst);
}

static ir_value_t as_float(ir_place_t place, ir_value_t word) {
    return ir_make_1(place, DXIL_IR_OP_ConvertF32U32, word);
}

/* Reads the texel at its own place from image 0, and gives it on with where it is and how large
 * the image is, to image 1 or the target */
static const uint32_t* write_shader(int is_pixel, int knows_scale, size_t* count) {
    static ir_syntax_node_t nodes[2];
    static spirv_image_use_t images[2];
    static ir_block_t* block;
    static shader_profile_t host;
    const ir_value_t none = ir_value(IR_VALUE_NONE, 0);
    const ir_value_t zero = ir_value_u32(0);
    spirv_shader_t shader;
    spirv_program_t program;
    ir_usage_t usage;
    ir_place_t place;
    ir_value_t at[2], texel, size, coords, parts[4];
    uint32_t i;

    memset(&host, 0, sizeof(host));
    memset(&shader, 0, sizeof(shader));
    memset(images, 0, sizeof(images));
    memset(loads, 0, sizeof(loads));
    memset(stores, 0, sizeof(stores));
    host.max_viewport_width = host.max_viewport_height = 16384;
    host.sparse_page_shift = 14;
    host.supported_spirv = 0x00010600;
    ir_inst_pool_reset(&pool);
    block = ir_block_new(&pool);
    place.block = block;
    place.before = &block->inst_list;
    ir_make_0(place, DXIL_IR_OP_Prologue);
    for (i = 0; i < 2; i++) {
        at[i] = is_pixel
                    ? ir_make_1(place, DXIL_IR_OP_ConvertU32F32,
                                ir_make_3(place, DXIL_IR_OP_GetAttribute,
                                          ir_value(IR_VALUE_ATTRIBUTE, IR_ATTRIBUTE_PIXEL_PLACE),
                                          ir_value_u32(i), zero))
                    : ir_make_attribute_u32(place, IR_ATTRIBUTE_WORKGROUP_ID, i);
    }
    coords = ir_make_2(place, DXIL_IR_OP_CompositeConstructU32x2, at[0], at[1]);
    texel = make_4(place, DXIL_IR_OP_ImageRead, zero, coords, zero, none);
    size = ir_make_3(place, DXIL_IR_OP_ImageQueryDimensions, zero, zero, ir_value(IR_VALUE_U1, 0));
    parts[0] = ir_make_2(place, DXIL_IR_OP_CompositeExtractF32x4, texel, zero);
    parts[1] = as_float(
        place, ir_make_2(place, DXIL_IR_OP_IAdd32, at[0],
                         ir_make_2(place, DXIL_IR_OP_IMul32, at[1], ir_value_u32(GAME_WIDTH))));
    for (i = 0; i < 2; i++) {
        parts[2 + i] = as_float(
            place, ir_make_2(place, DXIL_IR_OP_CompositeExtractU32x4, size, ir_value_u32(i)));
    }
    if (is_pixel) {
        for (i = 0; i < 4; i++) {
            ir_make_3(place, DXIL_IR_OP_SetAttribute,
                      ir_value(IR_VALUE_ATTRIBUTE, IR_ATTRIBUTE_RENDER_TARGET_0), parts[i],
                      ir_value_u32(i));
        }
    } else {
        const ir_value_t what = ir_make_vector(place, parts, 4);
        ir_inst_t* const write = ir_block_insert(block, place.before, DXIL_IR_OP_ImageWrite, 5);

        ir_arg_init(&write->args[0], IR_VALUE_U32, 1);
        ir_arg_init(&write->args[1], coords.value_type, coords.value_bits);
        ir_arg_init(&write->args[2], IR_VALUE_NONE, 0);
        ir_arg_init(&write->args[3], IR_VALUE_NONE, 0);
        ir_arg_init(&write->args[4], what.value_type, what.value_bits);
    }
    ir_make_0(place, DXIL_IR_OP_Epilogue);

    memset(&usage, 0, sizeof(usage));
    usage.loads = loads;
    usage.stores = stores;
    ir_collect_usage(&block, 1, &usage);
    if (!(usage.bits & IR_USES_TEXELS)) {
        printf("FAIL a shader that reads texels is not known to\n");
        ++failures;
    }
    shader.shader_stage = is_pixel ? GCN_STAGE_PIXEL : GCN_STAGE_COMPUTE;
    shader.hardware_stage = is_pixel ? SPIRV_HARDWARE_PIXEL : SPIRV_HARDWARE_COMPUTE;
    shader.usage_bits = usage.bits;
    shader.shared_types = usage.shared_types;
    shader.knows_scale = knows_scale;
    shader.loads = loads;
    shader.stores = stores;
    shader.group_size[0] = shader.group_size[1] = shader.group_size[2] = 1;
    shader.target_formats[0] = IR_NUMBER_FLOAT;
    for (i = 0; i < 2; i++) {
        images[i].view_type = IR_IMAGE_2D;
        images[i].data_format = IR_FORMAT_32;
        images[i].number_format = IR_NUMBER_FLOAT;
        images[i].is_storage = (uint8_t)(i == 1);
        images[i].binding_count = 1;
    }
    shader.images = images;
    shader.image_count = is_pixel ? 1 : 2;
    nodes[0].type = DXIL_IR_NODE_BLOCK;
    nodes[0].data.block = block;
    nodes[1].type = DXIL_IR_NODE_RETURN;
    program.nodes = nodes;
    program.blocks = &block;
    program.node_count = 2;
    program.block_count = 1;
    module.names = 0;
    return spirv_write_shader(&module, &host, &shader, &program, count);
}

/* --- The device --- */

static VkDevice device;
static VkQueue queue;
static VkCommandBuffer cb;
static VkPhysicalDeviceMemoryProperties mem;
static VkDescriptorSetLayout set_layout;
static VkDescriptorPool descriptor_pool;
static VkPipelineLayout layout;

typedef struct picture {
    VkImage image;
    VkImageView view;
    VkDeviceMemory memory;
    uint32_t width;
    uint32_t height;
} picture_t;

static VkBuffer staging;
static float* staged;

static VkDeviceMemory alloc(const VkMemoryRequirements* req, VkMemoryPropertyFlags want) {
    VkMemoryAllocateInfo ai;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    uint32_t i;

    memset(&ai, 0, sizeof(ai));
    ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    ai.allocationSize = req->size;
    for (i = 0; i < mem.memoryTypeCount; i++) {
        if ((req->memoryTypeBits & (1u << i)) && (mem.memoryTypes[i].propertyFlags & want) == want)
            break;
    }
    ai.memoryTypeIndex = i;
    if (i == mem.memoryTypeCount || vkAllocateMemory(device, &ai, NULL, &memory) != VK_SUCCESS)
        c_unreachable(__FILE__, __LINE__, "alloc", "no memory");
    return memory;
}

static void make_picture(picture_t* p, uint32_t width, uint32_t height) {
    VkImageCreateInfo ii;
    VkImageViewCreateInfo vi;
    VkMemoryRequirements req;

    p->width = width;
    p->height = height;
    memset(&ii, 0, sizeof(ii));
    ii.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ii.imageType = VK_IMAGE_TYPE_2D;
    ii.format = FORMAT;
    ii.extent.width = width;
    ii.extent.height = height;
    ii.extent.depth = 1;
    ii.mipLevels = 1;
    ii.arrayLayers = 1;
    ii.samples = VK_SAMPLE_COUNT_1_BIT;
    ii.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT |
               VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
               VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    vkCreateImage(device, &ii, NULL, &p->image);
    vkGetImageMemoryRequirements(device, p->image, &req);
    p->memory = alloc(&req, 0);
    vkBindImageMemory(device, p->image, p->memory, 0);
    memset(&vi, 0, sizeof(vi));
    vi.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    vi.image = p->image;
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vi.format = FORMAT;
    vi.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    vi.subresourceRange.levelCount = 1;
    vi.subresourceRange.layerCount = 1;
    vkCreateImageView(device, &vi, NULL, &p->view);
}

static void free_picture(picture_t* p) {
    vkDestroyImageView(device, p->view, NULL);
    vkDestroyImage(device, p->image, NULL);
    vkFreeMemory(device, p->memory, NULL);
}

/* Everything waits for everything. All images are in the general layout but at first. */
static void wait_for_all(const picture_t* fresh) {
    VkImageMemoryBarrier ib;
    VkMemoryBarrier mb;

    memset(&mb, 0, sizeof(mb));
    mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    mb.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    memset(&ib, 0, sizeof(ib));
    ib.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    ib.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    ib.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    ib.srcQueueFamilyIndex = ib.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    ib.image = fresh ? fresh->image : VK_NULL_HANDLE;
    ib.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    ib.subresourceRange.levelCount = 1;
    ib.subresourceRange.layerCount = 1;
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                         0, 1, &mb, 0, NULL, fresh ? 1 : 0, &ib);
}

static VkShaderModule make_module(const uint32_t* words, size_t count) {
    VkShaderModuleCreateInfo mi;
    VkShaderModule result = VK_NULL_HANDLE;

    memset(&mi, 0, sizeof(mi));
    mi.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    mi.codeSize = count * 4;
    mi.pCode = words;
    vkCreateShaderModule(device, &mi, NULL, &result);
    return result;
}

static VkPipeline make_pipeline(int is_pixel, int knows_scale) {
    static uint32_t vertex_words[1024];
    const VkFormat format = FORMAT;
    const VkDynamicState dynamic_states[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    size_t count = 0;
    const uint32_t* const words = write_shader(is_pixel, knows_scale, &count);
    VkPipelineShaderStageCreateInfo stages[2];
    VkPipeline pipeline = VK_NULL_HANDLE;

    memset(stages, 0, sizeof(stages));
    stages[0].sType = stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].pName = stages[1].pName = "main";
    stages[0].module = make_module(words, count);
    if (!is_pixel) {
        VkComputePipelineCreateInfo ci;

        memset(&ci, 0, sizeof(ci));
        ci.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
        stages[0].stage = VK_SHADER_STAGE_COMPUTE_BIT;
        ci.stage = stages[0];
        ci.layout = layout;
        vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &ci, NULL, &pipeline);
    } else {
        VkPipelineVertexInputStateCreateInfo vertices;
        VkPipelineInputAssemblyStateCreateInfo assembly;
        VkPipelineViewportStateCreateInfo viewport;
        VkPipelineRasterizationStateCreateInfo raster;
        VkPipelineMultisampleStateCreateInfo samples;
        VkPipelineColorBlendAttachmentState blend;
        VkPipelineColorBlendStateCreateInfo blends;
        VkPipelineDynamicStateCreateInfo dynamic;
        VkPipelineRenderingCreateInfo rendering;
        VkGraphicsPipelineCreateInfo gi;

        stages[0].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        stages[1].stage = VK_SHADER_STAGE_VERTEX_BIT;
        stages[1].module = make_module(vertex_words, host_spirv_fs_tri_vert(vertex_words, 1024));
        memset(&vertices, 0, sizeof(vertices));
        vertices.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
        memset(&assembly, 0, sizeof(assembly));
        assembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
        assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        memset(&viewport, 0, sizeof(viewport));
        viewport.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
        viewport.viewportCount = viewport.scissorCount = 1;
        memset(&raster, 0, sizeof(raster));
        raster.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
        raster.lineWidth = 1.0f;
        memset(&samples, 0, sizeof(samples));
        samples.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
        samples.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        memset(&blend, 0, sizeof(blend));
        blend.colorWriteMask = 15;
        memset(&blends, 0, sizeof(blends));
        blends.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
        blends.attachmentCount = 1;
        blends.pAttachments = &blend;
        memset(&dynamic, 0, sizeof(dynamic));
        dynamic.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
        dynamic.dynamicStateCount = 2;
        dynamic.pDynamicStates = dynamic_states;
        memset(&rendering, 0, sizeof(rendering));
        rendering.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
        rendering.colorAttachmentCount = 1;
        rendering.pColorAttachmentFormats = &format;
        memset(&gi, 0, sizeof(gi));
        gi.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
        gi.pNext = &rendering;
        gi.stageCount = 2;
        gi.pStages = stages;
        gi.pVertexInputState = &vertices;
        gi.pInputAssemblyState = &assembly;
        gi.pViewportState = &viewport;
        gi.pRasterizationState = &raster;
        gi.pMultisampleState = &samples;
        gi.pColorBlendState = &blends;
        gi.pDynamicState = &dynamic;
        gi.layout = layout;
        vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &gi, NULL, &pipeline);
    }
    if (!pipeline) {
        c_unreachable(__FILE__, __LINE__, "make_pipeline", "no pipeline");
    }
    return pipeline;
}

/* The picture of @from_width by @from_height drawn into one of @to_width by @to_height by the
 * game's pass over GAME_WIDTH by GAME_HEIGHT, into staged */
static void run_pass(VkPipeline pipeline, int is_pixel, uint32_t from_width, uint32_t from_height,
                     uint32_t to_width, uint32_t to_height) {
    const uint32_t smaller = from_width < to_width ? from_width : to_width;
    picture_t pictures[2];
    VkCommandBufferBeginInfo begin;
    VkSubmitInfo submit;
    VkBufferImageCopy copy;
    VkDescriptorSetAllocateInfo di;
    VkDescriptorSet set;
    VkDescriptorImageInfo infos[2];
    VkWriteDescriptorSet writes[2];
    uint8_t push[PUSH_SIZE];
    spirv_scale_push_t scale;
    uint32_t i;

    make_picture(&pictures[0], from_width, from_height);
    make_picture(&pictures[1], to_width, to_height);
    for (i = 0; i < from_width * from_height * 4; i++) {
        staged[i] = (float)(i / 4);
    }
    vkResetDescriptorPool(device, descriptor_pool, 0);
    memset(&di, 0, sizeof(di));
    di.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    di.descriptorPool = descriptor_pool;
    di.descriptorSetCount = 1;
    di.pSetLayouts = &set_layout;
    vkAllocateDescriptorSets(device, &di, &set);
    memset(infos, 0, sizeof(infos));
    memset(writes, 0, sizeof(writes));
    for (i = 0; i < 2; i++) {
        infos[i].imageView = pictures[i].view;
        infos[i].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[i].dstSet = set;
        writes[i].dstBinding = i;
        writes[i].descriptorCount = 1;
        writes[i].descriptorType =
            i ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
        writes[i].pImageInfo = &infos[i];
    }
    vkUpdateDescriptorSets(device, 2, writes, 0, NULL);

    /* As Rasterizer::BindTextures and PushScale do */
    memset(&scale, 0, sizeof(scale));
    scale.image_scale = (float)smaller / (float)GAME_WIDTH;
    scale.image_unscale = 1.0f / scale.image_scale;
    scale.pixel_unscale = (float)GAME_WIDTH / (float)to_width;
    if (from_width != GAME_WIDTH) {
        spirv_scale_note_image(&scale, 0);
    }
    if (to_width != GAME_WIDTH) {
        spirv_scale_note_image(&scale, 1);
    }
    memset(push, 0, sizeof(push));
    memcpy(push + SPIRV_SCALE_PUSH_OFFSET, &scale, sizeof(scale));

    memset(&begin, 0, sizeof(begin));
    begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    vkBeginCommandBuffer(cb, &begin);
    wait_for_all(&pictures[0]);
    wait_for_all(&pictures[1]);
    memset(&copy, 0, sizeof(copy));
    copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    copy.imageSubresource.layerCount = 1;
    copy.imageExtent.width = from_width;
    copy.imageExtent.height = from_height;
    copy.imageExtent.depth = 1;
    vkCmdCopyBufferToImage(cb, staging, pictures[0].image, VK_IMAGE_LAYOUT_GENERAL, 1, &copy);
    {
        VkClearColorValue nothing;
        VkImageSubresourceRange whole;

        memset(&whole, 0, sizeof(whole));
        whole.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        whole.levelCount = whole.layerCount = 1;
        nothing.float32[0] = nothing.float32[1] = nothing.float32[2] = nothing.float32[3] = -1.0f;
        vkCmdClearColorImage(cb, pictures[1].image, VK_IMAGE_LAYOUT_GENERAL, &nothing, 1, &whole);
    }
    wait_for_all(NULL);
    vkCmdPushConstants(cb, layout, VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                       sizeof(push), push);
    vkCmdBindDescriptorSets(
        cb, is_pixel ? VK_PIPELINE_BIND_POINT_GRAPHICS : VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0,
        1, &set, 0, NULL);
    vkCmdBindPipeline(
        cb, is_pixel ? VK_PIPELINE_BIND_POINT_GRAPHICS : VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
    if (is_pixel) {
        VkRenderingAttachmentInfo color;
        VkRenderingInfo rendering;
        VkViewport viewport;

        memset(&viewport, 0, sizeof(viewport));
        viewport.width = (float)to_width;
        viewport.height = (float)to_height;
        viewport.maxDepth = 1.0f;
        memset(&color, 0, sizeof(color));
        color.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
        color.imageView = pictures[1].view;
        color.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        color.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        memset(&rendering, 0, sizeof(rendering));
        rendering.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
        rendering.renderArea.extent.width = to_width;
        rendering.renderArea.extent.height = to_height;
        rendering.layerCount = 1;
        rendering.colorAttachmentCount = 1;
        rendering.pColorAttachments = &color;
        vkCmdBeginRendering(cb, &rendering);
        vkCmdSetViewport(cb, 0, 1, &viewport);
        vkCmdSetScissor(cb, 0, 1, &rendering.renderArea);
        vkCmdDraw(cb, 3, 1, 0, 0);
        vkCmdEndRendering(cb);
    } else {
        vkCmdDispatch(cb, GAME_WIDTH, GAME_HEIGHT, 1);
    }
    wait_for_all(NULL);
    copy.imageExtent.width = to_width;
    copy.imageExtent.height = to_height;
    vkCmdCopyImageToBuffer(cb, pictures[1].image, VK_IMAGE_LAYOUT_GENERAL, staging, 1, &copy);
    wait_for_all(NULL);
    vkEndCommandBuffer(cb);
    memset(&submit, 0, sizeof(submit));
    submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &cb;
    vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE);
    vkQueueWaitIdle(queue);
    free_picture(&pictures[0]);
    free_picture(&pictures[1]);
}

/* How many pixels of what came out are not the picture's in their place */
static uint32_t wrong_pixels(uint32_t from_width, uint32_t from_height, uint32_t to_width,
                             uint32_t to_height) {
    uint32_t wrong = 0;
    uint32_t x;
    uint32_t y;

    for (y = 0; y < to_height; y++) {
        for (x = 0; x < to_width; x++) {
            const uint32_t from_x = (2 * x + 1) * from_width / (2 * to_width);
            const uint32_t from_y = (2 * y + 1) * from_height / (2 * to_height);

            wrong += staged[(y * to_width + x) * 4] != (float)(from_y * from_width + from_x);
        }
    }
    return wrong;
}

static void check_pass(VkPipeline pipeline, int is_pixel, uint32_t width, uint32_t height,
                       int is_from_smaller, int is_to_smaller) {
    const char* const stage = is_pixel ? "pixel" : "compute";
    const uint32_t from_width = is_from_smaller ? width : GAME_WIDTH;
    const uint32_t from_height = is_from_smaller ? height : GAME_HEIGHT;
    const uint32_t to_width = is_to_smaller ? width : GAME_WIDTH;
    const uint32_t to_height = is_to_smaller ? height : GAME_HEIGHT;
    uint32_t wrong;
    uint32_t i;

    run_pass(pipeline, is_pixel, from_width, from_height, to_width, to_height);
    /* From the full size to the smaller, which pixel of those in one is taken is the shader's */
    if (is_from_smaller || !is_to_smaller) {
        wrong = wrong_pixels(from_width, from_height, to_width, to_height);
        /* (heights that are no whole number of pixels: a row beside, at the full size) */
        if (is_to_smaller || height * GAME_WIDTH == width * GAME_HEIGHT) {
            if (wrong) {
                printf("FAIL %s, %ux%u to %ux%u: %u pixels are not the ones in their place\n",
                       stage, from_width, from_height, to_width, to_height, wrong);
                ++failures;
            }
        }
    }
    wrong = 0;
    for (i = 0; i < to_width * to_height; i++) {
        const float* const pixel = &staged[i * 4];
        const uint32_t id = pixel[1] < 0.0f ? ~0u : (uint32_t)pixel[1];
        const uint32_t x = id % GAME_WIDTH;
        const uint32_t y = id / GAME_WIDTH;

        /* The size is the game's; and who wrote it is one of the game's pixels that are here */
        wrong += pixel[2] != (float)GAME_WIDTH ||
                 fabs(pixel[3] - (float)GAME_HEIGHT) > (is_from_smaller ? 2.0f : 0.0f) ||
                 (2 * x + 1) * to_width / (2 * GAME_WIDTH) != i % to_width ||
                 (2 * y + 1) * to_width / (2 * GAME_WIDTH) != i / to_width;
    }
    if (wrong) {
        printf("FAIL %s, %ux%u to %ux%u: %u pixels with another place or size\n", stage, from_width,
               from_height, to_width, to_height, wrong);
        ++failures;
    }
}

int main(void) {
    static const uint32_t widths[] = {95, 80, 71, 64, 48, 40, 32};
    void* lib = dlopen("libvulkan.so.1", RTLD_NOW);
    PFN_vkGetInstanceProcAddr get_instance_proc = NULL;
    VkApplicationInfo app;
    VkInstanceCreateInfo instance_info;
    VkInstance instance;
    VkPhysicalDevice physical;
    VkPhysicalDeviceProperties props;
    VkPhysicalDeviceFeatures2 features;
    VkPhysicalDeviceVulkan13Features vulkan13;
    VkDeviceQueueCreateInfo queue_info;
    VkDeviceCreateInfo device_info;
    VkPushConstantRange range;
    VkPipelineLayoutCreateInfo pli;
    VkCommandPoolCreateInfo pool_info;
    VkCommandPool pool_of_commands;
    VkCommandBufferAllocateInfo cb_info;
    VkDescriptorSetLayoutBinding bindings[2];
    VkDescriptorSetLayoutCreateInfo sli;
    VkDescriptorPoolSize sizes[2];
    VkDescriptorPoolCreateInfo dpi;
    VkBufferCreateInfo bi;
    VkMemoryRequirements req;
    VkDeviceMemory memory;
    uint32_t is_pixel;
    uint32_t i;
    float priority = 1.0f;
    uint32_t count = 1;

    if (lib)
        *(void**)&get_instance_proc = dlsym(lib, "vkGetInstanceProcAddr");
    if (!lib || !get_instance_proc) {
        printf("scale_device: no Vulkan loader, skipped\n");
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
        printf("scale_device: no Vulkan instance, skipped\n");
        return 0;
    }
    vulkan_symbol_wrapper_load_core_instance_symbols(instance);
    vulkan_symbol_wrapper_load_extended_symbols(instance, VK_NULL_HANDLE);
    if (vkEnumeratePhysicalDevices(instance, &count, &physical) < 0 || !count) {
        printf("scale_device: no device, skipped\n");
        return 0;
    }
    vkGetPhysicalDeviceProperties(physical, &props);
    memset(&vulkan13, 0, sizeof(vulkan13));
    vulkan13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
    memset(&features, 0, sizeof(features));
    features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    features.pNext = &vulkan13;
    if (props.apiVersion < VK_API_VERSION_1_3) {
        printf("scale_device: no Vulkan 1.3, skipped\n");
        return 0;
    }
    vkGetPhysicalDeviceFeatures2(physical, &features);
    vkGetPhysicalDeviceMemoryProperties(physical, &mem);
    memset(&queue_info, 0, sizeof(queue_info));
    queue_info.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    queue_info.queueCount = 1;
    queue_info.pQueuePriorities = &priority;
    memset(&device_info, 0, sizeof(device_info));
    device_info.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    device_info.pNext = &features;
    device_info.queueCreateInfoCount = 1;
    device_info.pQueueCreateInfos = &queue_info;
    if (vkCreateDevice(physical, &device_info, NULL, &device) != VK_SUCCESS) {
        printf("scale_device: no device, skipped\n");
        return 0;
    }
    vulkan_symbol_wrapper_load_core_device_symbols(device);
    vulkan_symbol_wrapper_load_extended_symbols(instance, device);
    vkGetDeviceQueue(device, 0, 0, &queue);

    memset(bindings, 0, sizeof(bindings));
    for (i = 0; i < 2; i++) {
        bindings[i].binding = i;
        bindings[i].descriptorType =
            i ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
        bindings[i].descriptorCount = 1;
        bindings[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
        sizes[i].type = bindings[i].descriptorType;
        sizes[i].descriptorCount = 1;
    }
    memset(&sli, 0, sizeof(sli));
    sli.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    sli.bindingCount = 2;
    sli.pBindings = bindings;
    vkCreateDescriptorSetLayout(device, &sli, NULL, &set_layout);
    memset(&dpi, 0, sizeof(dpi));
    dpi.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    dpi.maxSets = 1;
    dpi.poolSizeCount = 2;
    dpi.pPoolSizes = sizes;
    vkCreateDescriptorPool(device, &dpi, NULL, &descriptor_pool);
    memset(&range, 0, sizeof(range));
    range.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    range.size = PUSH_SIZE;
    memset(&pli, 0, sizeof(pli));
    pli.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    pli.setLayoutCount = 1;
    pli.pSetLayouts = &set_layout;
    pli.pushConstantRangeCount = 1;
    pli.pPushConstantRanges = &range;
    vkCreatePipelineLayout(device, &pli, NULL, &layout);
    memset(&pool_info, 0, sizeof(pool_info));
    pool_info.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    pool_info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    vkCreateCommandPool(device, &pool_info, NULL, &pool_of_commands);
    memset(&cb_info, 0, sizeof(cb_info));
    cb_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cb_info.commandPool = pool_of_commands;
    cb_info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cb_info.commandBufferCount = 1;
    vkAllocateCommandBuffers(device, &cb_info, &cb);
    memset(&bi, 0, sizeof(bi));
    bi.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bi.size = GAME_WIDTH * GAME_HEIGHT * 16;
    bi.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    vkCreateBuffer(device, &bi, NULL, &staging);
    vkGetBufferMemoryRequirements(device, staging, &req);
    memory =
        alloc(&req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    vkBindBufferMemory(device, staging, memory, 0);
    vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, (void**)&staged);

    if (PUSH_SIZE != 128) {
        printf("FAIL the push constants\n");
        return 1;
    }
    spv_module_init(&module, spv_module_heap_grow, NULL);
    for (is_pixel = 0; is_pixel < 2; is_pixel++) {
        const VkPipeline plain = make_pipeline((int)is_pixel, 0);
        const VkPipeline knows = make_pipeline((int)is_pixel, 1);

        /* At the game's own size either does */
        check_pass(plain, (int)is_pixel, GAME_WIDTH, GAME_HEIGHT, 0, 0);
        check_pass(knows, (int)is_pixel, GAME_WIDTH, GAME_HEIGHT, 0, 0);
        for (i = 0; i < sizeof(widths) / sizeof(widths[0]); i++) {
            const uint32_t height = GAME_HEIGHT * widths[i] / GAME_WIDTH;

            check_pass(knows, (int)is_pixel, widths[i], height, 1, 1);
            check_pass(knows, (int)is_pixel, widths[i], height, 1, 0);
            check_pass(knows, (int)is_pixel, widths[i], height, 0, 1);
        }
        /* And the test sees what was wrong */
        run_pass(plain, (int)is_pixel, 64, 36, 64, 36);
        if (is_pixel == 0 ? staged[(35 * 64 + 63) * 4 + 1] == 95.0f + 53.0f * 96.0f
                          : staged[(35 * 64 + 63) * 4 + 1] != 63.0f + 35.0f * 96.0f) {
            printf("FAIL a shader that does not know the scale is not told apart\n");
            ++failures;
        }
    }
    if (failures) {
        printf("scale_device: %d failed\n", failures);
        return 1;
    }
    printf("scale_device: all passed (%s)\n", props.deviceName);
    return 0;
}
