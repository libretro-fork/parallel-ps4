/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Motion vectors from stored positions, on a device: a vertex shader made to keep where its
 * vertices landed (spv_positions.c), as the recompiler has a game's do it, draws two
 * instances of a tilted quad in two frames, the second further on; then the motion pass
 * (host_spirv_motion_vert, _frag) draws from the two runs over the second frame's depth.
 * Every pixel the quads show has how far they came, one behind something else has nothing,
 * and no store lands outside its run. Skipped (exit 0) with no device or no buffer addresses.
 *
 *   VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/lvp_icd.json build-tests/motion_device_test */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <dlfcn.h>

#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include <vulkan/vulkan.h>

#include <spirv/unified1/spirv.h>

#include "shader_recompiler/backend/spirv/spv_positions.h"
#include "video_core/host_shaders/host_spirv.h"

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
FN(vkGetPhysicalDeviceProperties);
FN(vkGetPhysicalDeviceFeatures2);
FN(vkGetPhysicalDeviceMemoryProperties);
FN(vkCreateDevice);
FN(vkGetDeviceQueue);
FN(vkAllocateMemory);
FN(vkMapMemory);
FN(vkCreateBuffer);
FN(vkGetBufferMemoryRequirements);
FN(vkBindBufferMemory);
FN(vkGetBufferDeviceAddress);
FN(vkCreateImage);
FN(vkGetImageMemoryRequirements);
FN(vkBindImageMemory);
FN(vkCreateImageView);
FN(vkCreateRenderPass);
FN(vkCreateFramebuffer);
FN(vkCreateShaderModule);
FN(vkCreatePipelineLayout);
FN(vkCreateGraphicsPipelines);
FN(vkCreateCommandPool);
FN(vkAllocateCommandBuffers);
FN(vkBeginCommandBuffer);
FN(vkEndCommandBuffer);
FN(vkCmdBeginRenderPass);
FN(vkCmdEndRenderPass);
FN(vkCmdBindPipeline);
FN(vkCmdBindIndexBuffer);
FN(vkCmdPushConstants);
FN(vkCmdPipelineBarrier);
FN(vkCmdDrawIndexed);
FN(vkCmdCopyImageToBuffer);
FN(vkQueueSubmit);
FN(vkQueueWaitIdle);

#define SIZE 64u
#define BASE_VERTEX 5
#define BASE_INSTANCE 3u
#define QUAD_VERTICES 4u
#define INSTANCES 2u
#define INDICES 6u
#define NEAR_QUAD 0.125f /* the depth of what covers part of the quads */
#define CANARY 0x7fa5a5a5u

/* The game's shader's own push constants: where the quads are this frame */
typedef struct game_push {
    float x;
    float y;
    float depth;
    float tilt;
    float unused[14];
    spv_positions_push_t positions;
} game_push_t;

static VkDevice device;
static VkQueue queue;
static VkCommandBuffer cb;
static VkPhysicalDeviceMemoryProperties mem;
static VkPipelineLayout layout;

typedef struct host_buffer {
    VkBuffer buffer;
    void* data;
    uint64_t address;
} host_buffer_t;

static VkDeviceMemory alloc(const VkMemoryRequirements* req, VkMemoryPropertyFlags want,
                            int addressed) {
    VkMemoryAllocateFlagsInfo flags;
    VkMemoryAllocateInfo ai;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    uint32_t i;
    memset(&flags, 0, sizeof(flags));
    flags.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO;
    flags.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
    memset(&ai, 0, sizeof(ai));
    ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    ai.pNext = addressed ? &flags : NULL;
    ai.allocationSize = req->size;
    for (i = 0; i < mem.memoryTypeCount; i++)
        if ((req->memoryTypeBits & (1u << i)) && (mem.memoryTypes[i].propertyFlags & want) == want)
            break;
    ai.memoryTypeIndex = i;
    if (i == mem.memoryTypeCount || p_vkAllocateMemory(device, &ai, NULL, &memory) != VK_SUCCESS)
        return VK_NULL_HANDLE;
    return memory;
}

static int make_buffer(host_buffer_t* b, VkDeviceSize size, VkBufferUsageFlags usage) {
    const int addressed = (usage & VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT) != 0;
    VkBufferCreateInfo bi;
    VkMemoryRequirements req;
    VkDeviceMemory memory;
    VkBufferDeviceAddressInfo ai;
    memset(&bi, 0, sizeof(bi));
    bi.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bi.size = size;
    bi.usage = usage;
    if (p_vkCreateBuffer(device, &bi, NULL, &b->buffer) != VK_SUCCESS)
        return 0;
    p_vkGetBufferMemoryRequirements(device, b->buffer, &req);
    memory = alloc(&req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                   addressed);
    if (!memory)
        return 0;
    p_vkBindBufferMemory(device, b->buffer, memory, 0);
    p_vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, &b->data);
    b->address = 0;
    if (addressed) {
        memset(&ai, 0, sizeof(ai));
        ai.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO;
        ai.buffer = b->buffer;
        b->address = p_vkGetBufferDeviceAddress(device, &ai);
    }
    return 1;
}

static VkImage make_image(VkFormat format, VkImageUsageFlags usage) {
    VkImageCreateInfo ii;
    VkMemoryRequirements req;
    VkDeviceMemory memory;
    VkImage image = VK_NULL_HANDLE;
    memset(&ii, 0, sizeof(ii));
    ii.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ii.imageType = VK_IMAGE_TYPE_2D;
    ii.format = format;
    ii.extent.width = SIZE;
    ii.extent.height = SIZE;
    ii.extent.depth = 1;
    ii.mipLevels = 1;
    ii.arrayLayers = 1;
    ii.samples = VK_SAMPLE_COUNT_1_BIT;
    ii.usage = usage;
    if (p_vkCreateImage(device, &ii, NULL, &image) != VK_SUCCESS)
        return VK_NULL_HANDLE;
    p_vkGetImageMemoryRequirements(device, image, &req);
    memory = alloc(&req, 0, 0);
    if (!memory)
        return VK_NULL_HANDLE;
    p_vkBindImageMemory(device, image, memory, 0);
    return image;
}

static VkImageView make_view(VkImage image, VkFormat format, VkImageAspectFlags aspect) {
    VkImageViewCreateInfo vi;
    VkImageView view = VK_NULL_HANDLE;
    memset(&vi, 0, sizeof(vi));
    vi.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    vi.image = image;
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vi.format = format;
    vi.subresourceRange.aspectMask = aspect;
    vi.subresourceRange.levelCount = 1;
    vi.subresourceRange.layerCount = 1;
    p_vkCreateImageView(device, &vi, NULL, &view);
    return view;
}

static VkShaderModule make_module(const uint32_t* words, size_t n) {
    VkShaderModuleCreateInfo mi;
    VkShaderModule module = VK_NULL_HANDLE;
    if (!words || !n)
        return VK_NULL_HANDLE;
    memset(&mi, 0, sizeof(mi));
    mi.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    mi.codeSize = n * 4;
    mi.pCode = words;
    p_vkCreateShaderModule(device, &mi, NULL, &module);
    return module;
}

/* -- the game's vertex shader ---------------------------------------------- */

static uint32_t decl2(spv_module_t* m, uint32_t op, uint32_t a, uint32_t b) {
    uint32_t w[2];
    w[0] = a;
    w[1] = b;
    return spv_module_decl(m, op, 0, w, 2);
}
static uint32_t res2(spv_module_t* m, uint32_t op, uint32_t type, uint32_t a, uint32_t b) {
    uint32_t w[2];
    w[0] = a;
    w[1] = b;
    return spv_module_result(m, op, type, w, 2);
}
static uint32_t decorated_var(spv_module_t* m, uint32_t storage, uint32_t type, int builtin) {
    const uint32_t pointer = decl2(m, SpvOpTypePointer, storage, type);
    const uint32_t var = spv_module_decl_new(m, SpvOpVariable, pointer, &storage, 1);
    uint32_t w[3];
    if (builtin >= 0) {
        w[0] = var;
        w[1] = SpvDecorationBuiltIn;
        w[2] = (uint32_t)builtin;
        spv_module_op(m, SPV_SEC_ANNOTATIONS, SpvOpDecorate, w, 3);
    }
    return var;
}
static uint32_t constant(spv_module_t* m, uint32_t type, float value, uint32_t bits, int is_float) {
    uint32_t w = bits;
    if (is_float)
        memcpy(&w, &value, 4);
    return spv_module_decl(m, SpvOpConstant, type, &w, 1);
}

/* A quad's corner by its vertex index, two of them side by side by the instance; w differs
 * from corner to corner, so depth and what is interpolated run in perspective */
static VkShaderModule game_shader(void) {
    static spv_module_t module;
    spv_module_t* m = &module;
    uint32_t t_void, t_bool, t_f32, t_u32, t_f32x4, types[4 + 14 + SPV_POSITIONS_PUSH_MEMBERS];
    uint32_t block_t, block, vertex_index, instance_index, position, main_fn, w[8], corner, inst;
    uint32_t right, low, x, y, z, cw, fields[4], i, n, offset;
    const uint32_t* words;
    size_t count = 0;
    VkShaderModule out;
    spv_module_init(m, spv_module_heap_grow, NULL);
    spv_module_reset(m, 1024);
    spv_module_capability(m, SpvCapabilityShader);
    spv_positions_enable(m);
    w[0] = SpvAddressingModelPhysicalStorageBuffer64;
    w[1] = SpvMemoryModelGLSL450;
    spv_module_op(m, SPV_SEC_MEMORY_MODEL, SpvOpMemoryModel, w, 2);
    t_void = spv_module_decl(m, SpvOpTypeVoid, 0, NULL, 0);
    t_bool = spv_module_decl(m, SpvOpTypeBool, 0, NULL, 0);
    w[0] = 32;
    t_f32 = spv_module_decl(m, SpvOpTypeFloat, 0, w, 1);
    t_u32 = decl2(m, SpvOpTypeInt, 32, 0);
    t_f32x4 = decl2(m, SpvOpTypeVector, t_f32, 4);
    n = 18;
    for (i = 0; i < n; i++)
        types[i] = t_f32;
    spv_positions_push_types(m, types + n);
    block_t = spv_module_decl_new(m, SpvOpTypeStruct, 0, types, n + SPV_POSITIONS_PUSH_MEMBERS);
    w[0] = block_t;
    w[1] = SpvDecorationBlock;
    spv_module_op(m, SPV_SEC_ANNOTATIONS, SpvOpDecorate, w, 2);
    offset = 0;
    for (i = 0; i < n + SPV_POSITIONS_PUSH_MEMBERS; i++) {
        w[0] = block_t;
        w[1] = i;
        w[2] = SpvDecorationOffset;
        w[3] = offset;
        spv_module_op(m, SPV_SEC_ANNOTATIONS, SpvOpMemberDecorate, w, 4);
        offset += i == n ? 8 : 4;
    }
    block = decorated_var(m, SpvStorageClassPushConstant, block_t, -1);
    vertex_index = decorated_var(m, SpvStorageClassInput, t_u32, SpvBuiltInVertexIndex);
    instance_index = decorated_var(m, SpvStorageClassInput, t_u32, SpvBuiltInInstanceIndex);
    position = decorated_var(m, SpvStorageClassOutput, t_f32x4, SpvBuiltInPosition);
    w[0] = SpvFunctionControlMaskNone;
    w[1] = spv_module_decl(m, SpvOpTypeFunction, 0, &t_void, 1);
    main_fn = spv_module_result(m, SpvOpFunction, t_void, w, 2);
    w[0] = spv_module_id(m);
    spv_module_op(m, SPV_SEC_CODE, SpvOpLabel, w, 1);
    for (i = 0; i < 4; i++) {
        w[0] = res2(m, SpvOpAccessChain,
                    decl2(m, SpvOpTypePointer, SpvStorageClassPushConstant, t_f32), block,
                    constant(m, t_u32, 0, i, 0));
        fields[i] = spv_module_result(m, SpvOpLoad, t_f32, w, 1);
    }
    corner = spv_module_result(m, SpvOpLoad, t_u32, &vertex_index, 1);
    corner = res2(m, SpvOpISub, t_u32, corner, constant(m, t_u32, 0, BASE_VERTEX, 0));
    inst = spv_module_result(m, SpvOpLoad, t_u32, &instance_index, 1);
    inst = res2(m, SpvOpISub, t_u32, inst, constant(m, t_u32, 0, BASE_INSTANCE, 0));
    right = res2(m, SpvOpBitwiseAnd, t_u32, corner, constant(m, t_u32, 0, 1, 0));
    low = res2(m, SpvOpShiftRightLogical, t_u32, corner, constant(m, t_u32, 0, 1, 0));
    right = spv_module_result(m, SpvOpConvertUToF, t_f32, &right, 1);
    low = spv_module_result(m, SpvOpConvertUToF, t_f32, &low, 1);
    inst = spv_module_result(m, SpvOpConvertUToF, t_f32, &inst, 1);
    /* x, y, z on the screen; then times w */
    x = res2(m, SpvOpFAdd, t_f32, fields[0],
             res2(m, SpvOpFAdd, t_f32,
                  res2(m, SpvOpFMul, t_f32, right, constant(m, t_f32, 0.53f, 0, 1)),
                  res2(m, SpvOpFMul, t_f32, inst, constant(m, t_f32, 0.7f, 0, 1))));
    y = res2(m, SpvOpFAdd, t_f32, fields[1],
             res2(m, SpvOpFMul, t_f32, low, constant(m, t_f32, 0.91f, 0, 1)));
    z = res2(m, SpvOpFAdd, t_f32, fields[2],
             res2(m, SpvOpFMul, t_f32, res2(m, SpvOpFAdd, t_f32, right, low), fields[3]));
    cw = res2(m, SpvOpFAdd, t_f32, constant(m, t_f32, 1.3f, 0, 1),
              res2(m, SpvOpFMul, t_f32, right, constant(m, t_f32, 2.1f, 0, 1)));
    w[0] = res2(m, SpvOpFMul, t_f32, x, cw);
    w[1] = res2(m, SpvOpFMul, t_f32, y, cw);
    w[2] = res2(m, SpvOpFMul, t_f32, z, cw);
    w[3] = cw;
    w[1] = spv_module_result(m, SpvOpCompositeConstruct, t_f32x4, w, 4);
    w[0] = position;
    spv_module_op(m, SPV_SEC_CODE, SpvOpStore, w, 2);
    spv_positions_store(m, block, n, vertex_index, instance_index, position);
    spv_module_op(m, SPV_SEC_CODE, SpvOpReturn, NULL, 0);
    spv_module_op(m, SPV_SEC_CODE, SpvOpFunctionEnd, NULL, 0);
    w[0] = SpvExecutionModelVertex;
    w[1] = main_fn;
    w[2] = vertex_index;
    w[3] = instance_index;
    w[4] = position;
    spv_module_op_str(m, SPV_SEC_ENTRY_POINTS, SpvOpEntryPoint, w, 2, "main", w + 2, 3);
    words = spv_module_finish(m, 0x00010300u, 0, &count);
    (void)t_bool;
    out = make_module(words, count);
    spv_module_free(m);
    return out;
}

/* -- passes ----------------------------------------------------------------- */

static VkRenderPass make_pass(VkFormat depth_format, VkFormat color_format, int motion) {
    VkAttachmentDescription att[2];
    VkAttachmentReference depth_ref, color_ref;
    VkSubpassDescription sub;
    VkRenderPassCreateInfo ri;
    VkRenderPass pass = VK_NULL_HANDLE;
    memset(att, 0, sizeof(att));
    att[0].format = depth_format;
    att[0].samples = VK_SAMPLE_COUNT_1_BIT;
    att[0].loadOp = motion ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_CLEAR;
    att[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    att[0].initialLayout =
        motion ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED;
    att[0].finalLayout = motion ? VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL
                                : VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
    att[1].format = color_format;
    att[1].samples = VK_SAMPLE_COUNT_1_BIT;
    att[1].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    att[1].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    att[1].finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    depth_ref.attachment = 0;
    depth_ref.layout = motion ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL
                              : VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    color_ref.attachment = 1;
    color_ref.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    memset(&sub, 0, sizeof(sub));
    sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sub.pDepthStencilAttachment = &depth_ref;
    sub.colorAttachmentCount = motion ? 1 : 0;
    sub.pColorAttachments = &color_ref;
    memset(&ri, 0, sizeof(ri));
    ri.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    ri.attachmentCount = motion ? 2 : 1;
    ri.pAttachments = att;
    ri.subpassCount = 1;
    ri.pSubpasses = &sub;
    p_vkCreateRenderPass(device, &ri, NULL, &pass);
    return pass;
}

static VkFramebuffer make_framebuffer(VkRenderPass pass, VkImageView depth, VkImageView color) {
    VkFramebufferCreateInfo fi;
    VkFramebuffer fb = VK_NULL_HANDLE;
    VkImageView views[2];
    views[0] = depth;
    views[1] = color;
    memset(&fi, 0, sizeof(fi));
    fi.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
    fi.renderPass = pass;
    fi.attachmentCount = color ? 2 : 1;
    fi.pAttachments = views;
    fi.width = SIZE;
    fi.height = SIZE;
    fi.layers = 1;
    p_vkCreateFramebuffer(device, &fi, NULL, &fb);
    return fb;
}

/* The game's pipeline without @frag, the motion pass's with */
static VkPipeline make_pipeline(VkRenderPass pass, VkShaderModule vert, VkShaderModule frag) {
    VkPipelineShaderStageCreateInfo stages[2];
    VkPipelineVertexInputStateCreateInfo vertex_input;
    VkPipelineInputAssemblyStateCreateInfo assembly;
    VkPipelineViewportStateCreateInfo viewport_state;
    VkPipelineRasterizationStateCreateInfo raster;
    VkPipelineMultisampleStateCreateInfo multisample;
    VkPipelineDepthStencilStateCreateInfo depth;
    VkPipelineColorBlendAttachmentState blend_att;
    VkPipelineColorBlendStateCreateInfo blend;
    VkGraphicsPipelineCreateInfo pi;
    VkViewport viewport;
    VkRect2D scissor;
    VkPipeline pipeline = VK_NULL_HANDLE;
    memset(stages, 0, sizeof(stages));
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vert;
    stages[0].pName = "main";
    stages[1] = stages[0];
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = frag;
    memset(&vertex_input, 0, sizeof(vertex_input));
    vertex_input.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    memset(&assembly, 0, sizeof(assembly));
    assembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    memset(&viewport, 0, sizeof(viewport));
    viewport.width = (float)SIZE;
    viewport.height = (float)SIZE;
    viewport.maxDepth = 1.0f;
    memset(&scissor, 0, sizeof(scissor));
    scissor.extent.width = SIZE;
    scissor.extent.height = SIZE;
    memset(&viewport_state, 0, sizeof(viewport_state));
    viewport_state.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    viewport_state.viewportCount = 1;
    viewport_state.pViewports = &viewport;
    viewport_state.scissorCount = 1;
    viewport_state.pScissors = &scissor;
    memset(&raster, 0, sizeof(raster));
    raster.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    raster.polygonMode = VK_POLYGON_MODE_FILL;
    raster.cullMode = VK_CULL_MODE_NONE;
    raster.lineWidth = 1.0f;
    memset(&multisample, 0, sizeof(multisample));
    multisample.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    memset(&depth, 0, sizeof(depth));
    depth.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    depth.depthTestEnable = VK_TRUE;
    depth.depthWriteEnable = frag ? VK_FALSE : VK_TRUE;
    depth.depthCompareOp = frag ? VK_COMPARE_OP_EQUAL : VK_COMPARE_OP_LESS;
    memset(&blend_att, 0, sizeof(blend_att));
    blend_att.colorWriteMask = 0xf;
    memset(&blend, 0, sizeof(blend));
    blend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    blend.attachmentCount = frag ? 1 : 0;
    blend.pAttachments = &blend_att;
    memset(&pi, 0, sizeof(pi));
    pi.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    pi.stageCount = frag ? 2 : 1;
    pi.pStages = stages;
    pi.pVertexInputState = &vertex_input;
    pi.pInputAssemblyState = &assembly;
    pi.pViewportState = &viewport_state;
    pi.pRasterizationState = &raster;
    pi.pMultisampleState = &multisample;
    pi.pDepthStencilState = &depth;
    pi.pColorBlendState = &blend;
    pi.layout = layout;
    pi.renderPass = pass;
    p_vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &pi, NULL, &pipeline);
    return pipeline;
}

static VkRenderPass game_pass, motion_pass;
static VkFramebuffer game_fb, motion_fb;
static VkPipeline game_pipeline, motion_pipeline;
static VkImage depth_image, motion_image;
static host_buffer_t positions, indices, readback;
static float* got_motion;
static float* got_depth;

#define RUN_PLACES (QUAD_VERTICES * INSTANCES + 1u)
#define GAP 7u /* places between runs, which stay as they were */

static uint32_t run_first(uint32_t run) {
    return GAP + run * (RUN_PLACES + GAP);
}
static uint64_t run_address(uint32_t run) {
    return positions.address + (uint64_t)run_first(run) * 16u;
}

static void begin_pass(VkRenderPass pass, VkFramebuffer fb) {
    VkRenderPassBeginInfo rb;
    VkClearValue clear[2];
    memset(clear, 0, sizeof(clear));
    clear[0].depthStencil.depth = 1.0f;
    memset(&rb, 0, sizeof(rb));
    rb.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    rb.renderPass = pass;
    rb.framebuffer = fb;
    rb.renderArea.extent.width = SIZE;
    rb.renderArea.extent.height = SIZE;
    rb.clearValueCount = 2;
    rb.pClearValues = clear;
    p_vkCmdBeginRenderPass(cb, &rb, VK_SUBPASS_CONTENTS_INLINE);
}

static void game_draw(float x, float y, float depth, float tilt, uint32_t run, uint32_t count,
                      uint32_t instances) {
    game_push_t push;
    memset(&push, 0, sizeof(push));
    push.x = x;
    push.y = y;
    push.depth = depth;
    push.tilt = tilt;
    push.positions.run = run_address(run);
    push.positions.base_vertex = BASE_VERTEX;
    push.positions.base_instance = BASE_INSTANCE;
    push.positions.count = count;
    p_vkCmdPushConstants(cb, layout, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(push), &push);
    p_vkCmdDrawIndexed(cb, INDICES, instances, 0, BASE_VERTEX, BASE_INSTANCE);
}

static void begin(void) {
    VkCommandBufferBeginInfo bi;
    memset(&bi, 0, sizeof(bi));
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    p_vkBeginCommandBuffer(cb, &bi);
    p_vkCmdBindIndexBuffer(cb, indices.buffer, 0, VK_INDEX_TYPE_UINT16);
}

static void barrier(VkPipelineStageFlags from, VkAccessFlags wrote, VkPipelineStageFlags to,
                    VkAccessFlags reads) {
    VkMemoryBarrier mb;
    memset(&mb, 0, sizeof(mb));
    mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    mb.srcAccessMask = wrote;
    mb.dstAccessMask = reads;
    p_vkCmdPipelineBarrier(cb, from, to, 0, 1, &mb, 0, NULL, 0, NULL);
}

/* Two frames, the second @dx, @dy (on the screen, from -1 to 1) further than the first, and
 * the motion between them, into got_motion and got_depth */
static void run_frames(float dx, float dy, uint32_t count, int matched, int covered) {
    VkBufferImageCopy region;
    VkSubmitInfo si;
    host_motion_push_t push;
    uint32_t i;
    for (i = 0; i < run_first(3) * 4; i++)
        ((uint32_t*)positions.data)[i] = CANARY;
    begin();
    begin_pass(game_pass, game_fb);
    p_vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, game_pipeline);
    game_draw(-0.8f, -0.6f, 0.3f, 0.17f, 0, count, INSTANCES);
    p_vkCmdEndRenderPass(cb);
    barrier(VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT, VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
            VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT,
            VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);
    begin_pass(game_pass, game_fb);
    p_vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, game_pipeline);
    game_draw(-0.8f + dx, -0.6f + dy, 0.3f, 0.17f, 1, count, INSTANCES);
    if (covered) /* a flat quad nearer than they are, over the left one's middle */
        game_draw(-0.5f, -0.4f, NEAR_QUAD, 0.0f, 2, count, 1);
    p_vkCmdEndRenderPass(cb);
    barrier(VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
            VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
            VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT,
            VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT);
    begin_pass(motion_pass, motion_fb);
    p_vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, motion_pipeline);
    memset(&push, 0, sizeof(push));
    push.now = run_address(1);
    push.before = matched ? run_address(0) : push.now;
    push.count = count;
    push.half_width = SIZE * 0.5f;
    push.half_height = SIZE * 0.5f;
    p_vkCmdPushConstants(cb, layout, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(push), &push);
    p_vkCmdDrawIndexed(cb, INDICES, INSTANCES, 0, 0, 0);
    p_vkCmdEndRenderPass(cb);
    barrier(VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT,
            VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
    memset(&region, 0, sizeof(region));
    region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    region.imageSubresource.layerCount = 1;
    region.imageExtent.width = SIZE;
    region.imageExtent.height = SIZE;
    region.imageExtent.depth = 1;
    p_vkCmdCopyImageToBuffer(cb, motion_image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                             readback.buffer, 1, &region);
    region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
    region.bufferOffset = SIZE * SIZE * 8;
    p_vkCmdCopyImageToBuffer(cb, depth_image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback.buffer,
                             1, &region);
    p_vkEndCommandBuffer(cb);
    memset(&si, 0, sizeof(si));
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cb;
    p_vkQueueSubmit(queue, 1, &si, VK_NULL_HANDLE);
    p_vkQueueWaitIdle(queue);
    got_motion = (float*)readback.data;
    got_depth = got_motion + SIZE * SIZE * 2;
}

/* Every pixel of the quads has @x, @y; what covers them and what is empty has nothing */
static void check_motion(float x, float y, int covered, const char* what) {
    uint32_t i, quads = 0, covers = 0, bad = 0, first = 0;
    for (i = 0; i < SIZE * SIZE; i++) {
        const int cover = got_depth[i] == NEAR_QUAD;
        const int quad = !cover && got_depth[i] < 1.0f;
        const float dx = got_motion[i * 2] - (quad ? x : 0.0f);
        const float dy = got_motion[i * 2 + 1] - (quad ? y : 0.0f);
        quads += (uint32_t)quad;
        covers += (uint32_t)cover;
        if (!(dx > -0.01f && dx < 0.01f && dy > -0.01f && dy < 0.01f)) {
            if (!bad)
                first = i;
            ++bad;
        }
    }
    if (bad)
        printf("  %s: %u wrong; at %u, %u: %f, %f, depth %f\n", what, bad, first % SIZE,
               first / SIZE, (double)got_motion[first * 2], (double)got_motion[first * 2 + 1],
               (double)got_depth[first]);
    CHECK(bad == 0, what);
    CHECK(quads > 400, "the quads are seen");
    CHECK(covered ? covers > 100 : covers == 0, "what covers them is seen");
}

static int is_canary(uint32_t place) {
    const uint32_t* p = (const uint32_t*)positions.data + place * 4;
    return p[0] == CANARY && p[1] == CANARY && p[2] == CANARY && p[3] == CANARY;
}

/* Which places of a run were written: @count positions an instance, the spare one or not,
 * nothing around it */
static void check_run(uint32_t run, uint32_t count, uint32_t instances, int spare) {
    const uint32_t first = run_first(run);
    uint32_t i;
    CHECK(is_canary(first) == !spare, "the spare place");
    for (i = 1; i < RUN_PLACES + GAP; i++)
        CHECK(is_canary(first + i) == (i > count * instances), "the run's places");
    for (i = 1; i <= GAP; i++)
        CHECK(is_canary(first - i), "nothing before the run");
}

int main(void) {
    static uint32_t words[HOST_SPIRV_MAX_WORDS];
    static const uint16_t quad[INDICES] = {0, 1, 2, 2, 1, 3};
    const VkFormat depth_format = VK_FORMAT_D32_SFLOAT;
    const VkFormat motion_format = VK_FORMAT_R32G32_SFLOAT;
    void* lib = dlopen("libvulkan.so.1", RTLD_NOW);
    VkApplicationInfo app;
    VkInstanceCreateInfo instance_info;
    VkInstance instance;
    VkPhysicalDevice physical;
    VkPhysicalDeviceProperties props;
    VkPhysicalDeviceFeatures2 features;
    VkPhysicalDeviceBufferDeviceAddressFeatures address;
    VkDeviceQueueCreateInfo queue_info;
    VkDeviceCreateInfo device_info;
    VkPushConstantRange range;
    VkPipelineLayoutCreateInfo pli;
    VkCommandPoolCreateInfo pool_info;
    VkCommandPool pool;
    VkCommandBufferAllocateInfo cb_info;
    VkImageView depth_view, motion_view;
    VkShaderModule game, vert, frag;
    float priority = 1.0f;
    uint32_t count = 1;
    size_t n;

    if (lib)
        *(void**)&get_instance_proc = dlsym(lib, "vkGetInstanceProcAddr");
    if (!lib || !get_instance_proc) {
        printf("motion_device: no Vulkan loader, skipped\n");
        return 0;
    }
    p_vkCreateInstance = (PFN_vkCreateInstance)get_instance_proc(NULL, "vkCreateInstance");
    memset(&app, 0, sizeof(app));
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.apiVersion = VK_API_VERSION_1_2;
    memset(&instance_info, 0, sizeof(instance_info));
    instance_info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    instance_info.pApplicationInfo = &app;
    if (p_vkCreateInstance(&instance_info, NULL, &instance) != VK_SUCCESS) {
        printf("motion_device: no Vulkan instance, skipped\n");
        return 0;
    }
#define LOADI(name) p_##name = (PFN_##name)get_instance_proc(instance, #name)
    LOADI(vkEnumeratePhysicalDevices);
    LOADI(vkGetPhysicalDeviceProperties);
    LOADI(vkGetPhysicalDeviceFeatures2);
    LOADI(vkGetPhysicalDeviceMemoryProperties);
    LOADI(vkCreateDevice);
    get_device_proc = (PFN_vkGetDeviceProcAddr)get_instance_proc(instance, "vkGetDeviceProcAddr");
    if (p_vkEnumeratePhysicalDevices(instance, &count, &physical) < 0 || !count) {
        printf("motion_device: no device, skipped\n");
        return 0;
    }
    p_vkGetPhysicalDeviceProperties(physical, &props);
    memset(&address, 0, sizeof(address));
    address.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES;
    memset(&features, 0, sizeof(features));
    features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    if (props.apiVersion >= VK_API_VERSION_1_2) {
        features.pNext = &address;
        p_vkGetPhysicalDeviceFeatures2(physical, &features);
    }
    if (!address.bufferDeviceAddress || !features.features.shaderInt64 ||
        !features.features.vertexPipelineStoresAndAtomics) {
        printf("motion_device: no buffer addresses in vertex shaders, skipped\n");
        return 0;
    }
    memset(&features.features, 0, sizeof(features.features));
    features.features.shaderInt64 = VK_TRUE;
    features.features.vertexPipelineStoresAndAtomics = VK_TRUE;
    address.bufferDeviceAddressCaptureReplay = VK_FALSE;
    address.bufferDeviceAddressMultiDevice = VK_FALSE;
    p_vkGetPhysicalDeviceMemoryProperties(physical, &mem);
    memset(&queue_info, 0, sizeof(queue_info));
    queue_info.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    queue_info.queueCount = 1;
    queue_info.pQueuePriorities = &priority;
    memset(&device_info, 0, sizeof(device_info));
    device_info.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    device_info.pNext = &features;
    device_info.queueCreateInfoCount = 1;
    device_info.pQueueCreateInfos = &queue_info;
    if (p_vkCreateDevice(physical, &device_info, NULL, &device) != VK_SUCCESS) {
        printf("motion_device: no device, skipped\n");
        return 0;
    }
#define LOADD(name) p_##name = (PFN_##name)get_device_proc(device, #name)
    LOADD(vkGetDeviceQueue);
    LOADD(vkAllocateMemory);
    LOADD(vkMapMemory);
    LOADD(vkCreateBuffer);
    LOADD(vkGetBufferMemoryRequirements);
    LOADD(vkBindBufferMemory);
    LOADD(vkGetBufferDeviceAddress);
    LOADD(vkCreateImage);
    LOADD(vkGetImageMemoryRequirements);
    LOADD(vkBindImageMemory);
    LOADD(vkCreateImageView);
    LOADD(vkCreateRenderPass);
    LOADD(vkCreateFramebuffer);
    LOADD(vkCreateShaderModule);
    LOADD(vkCreatePipelineLayout);
    LOADD(vkCreateGraphicsPipelines);
    LOADD(vkCreateCommandPool);
    LOADD(vkAllocateCommandBuffers);
    LOADD(vkBeginCommandBuffer);
    LOADD(vkEndCommandBuffer);
    LOADD(vkCmdBeginRenderPass);
    LOADD(vkCmdEndRenderPass);
    LOADD(vkCmdBindPipeline);
    LOADD(vkCmdBindIndexBuffer);
    LOADD(vkCmdPushConstants);
    LOADD(vkCmdPipelineBarrier);
    LOADD(vkCmdDrawIndexed);
    LOADD(vkCmdCopyImageToBuffer);
    LOADD(vkQueueSubmit);
    LOADD(vkQueueWaitIdle);
    p_vkGetDeviceQueue(device, 0, 0, &queue);

    memset(&range, 0, sizeof(range));
    range.stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
    range.size = sizeof(game_push_t);
    memset(&pli, 0, sizeof(pli));
    pli.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    pli.pushConstantRangeCount = 1;
    pli.pPushConstantRanges = &range;
    p_vkCreatePipelineLayout(device, &pli, NULL, &layout);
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

    if (sizeof(spv_positions_push_t) != 24 || sizeof(game_push_t) != 96 ||
        sizeof(host_motion_push_t) != 32 ||
        !make_buffer(&positions, run_first(3) * 16u,
                     VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                         VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT) ||
        !make_buffer(&indices, sizeof(quad), VK_BUFFER_USAGE_INDEX_BUFFER_BIT) ||
        !make_buffer(&readback, SIZE * SIZE * 12, VK_BUFFER_USAGE_TRANSFER_DST_BIT)) {
        printf("FAIL the buffers\n");
        return 1;
    }
    memcpy(indices.data, quad, sizeof(quad));
    depth_image = make_image(depth_format, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT |
                                               VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    motion_image = make_image(motion_format, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                                                 VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    depth_view = make_view(depth_image, depth_format, VK_IMAGE_ASPECT_DEPTH_BIT);
    motion_view = make_view(motion_image, motion_format, VK_IMAGE_ASPECT_COLOR_BIT);
    game_pass = make_pass(depth_format, motion_format, 0);
    motion_pass = make_pass(depth_format, motion_format, 1);
    game_fb = make_framebuffer(game_pass, depth_view, VK_NULL_HANDLE);
    motion_fb = make_framebuffer(motion_pass, depth_view, motion_view);
    game = game_shader();
    n = host_spirv_motion_vert(words, HOST_SPIRV_MAX_WORDS);
    vert = make_module(words, n);
    n = host_spirv_motion_frag(words, HOST_SPIRV_MAX_WORDS);
    frag = make_module(words, n);
    if (game && vert && frag && game_fb && motion_fb) {
        game_pipeline = make_pipeline(game_pass, game, VK_NULL_HANDLE);
        motion_pipeline = make_pipeline(motion_pass, vert, frag);
    }
    if (!game_pipeline || !motion_pipeline) {
        printf("FAIL the pipelines\n");
        return 1;
    }

    /* 8 pixels right, 4 up */
    run_frames(0.25f, -0.125f, QUAD_VERTICES, 1, 0);
    check_motion(8.0f, -4.0f, 0, "the quads' motion");
    check_run(0, QUAD_VERTICES, INSTANCES, 0);
    check_run(1, QUAD_VERTICES, INSTANCES, 0);
    /* The same behind another draw that covers part of them */
    run_frames(0.25f, -0.125f, QUAD_VERTICES, 1, 1);
    check_motion(8.0f, -4.0f, 1, "the quads' motion where they are seen");
    check_run(2, QUAD_VERTICES, 1, 0);
    /* No draw of the frame before to compare with */
    run_frames(0.25f, -0.125f, QUAD_VERTICES, 0, 0);
    check_motion(0.0f, 0.0f, 0, "a draw without a match stands still");
    /* Further than the screen is wide: another camera, not a movement */
    run_frames(-2.1f, 0.0f, QUAD_VERTICES, 1, 0);
    {
        uint32_t i, any = 0;
        for (i = 0; i < SIZE * SIZE * 2; i++)
            any |= got_motion[i] != 0.0f;
        CHECK(!any, "a cut is no motion");
    }
    /* An index past the count: the vertex goes to the spare place, and a triangle with it
     * writes no motion of its own */
    run_frames(0.25f, -0.125f, 3, 1, 0);
    check_run(0, 3, INSTANCES, 1);
    check_run(1, 3, INSTANCES, 1);
    {
        uint32_t i, moved = 0, wrong = 0;
        for (i = 0; i < SIZE * SIZE; i++) {
            const float x = got_motion[i * 2], y = got_motion[i * 2 + 1];
            if (x != 0.0f || y != 0.0f) {
                ++moved;
                wrong += !(x > 7.99f && x < 8.01f && y > -4.01f && y < -3.99f);
            }
        }
        CHECK(moved > 200 && wrong == 0, "the triangles that are whole have their motion");
    }

    if (failures) {
        printf("motion_device: %d failed\n", failures);
        return 1;
    }
    printf("motion_device: all passed (%s)\n", props.deviceName);
    return 0;
}
