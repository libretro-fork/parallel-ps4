/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* Motion vectors from stored positions, on a device: a vertex shader made to keep where its
 * vertices landed (spv_positions.c), as the recompiler has a game's do it, draws two
 * instances of a tilted quad in two frames, the second further on; then the renderer's motion
 * pass (vk_motion.c) draws from the two runs over the second frame's depth.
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
#include <vulkan/vulkan_symbol_wrapper.h>

#include <spirv/unified1/spirv.h>

#include "shader_recompiler/backend/spirv/spv_positions.h"
#include "video_core/renderer_vulkan/vk_motion.h"

static int failures = 0;

#define CHECK(cond, what)                                                                          \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            printf("FAIL %s (line %d)\n", what, __LINE__);                                         \
            ++failures;                                                                            \
        }                                                                                          \
    } while (0)

#define SIZE 64u
#define BASE_VERTEX 5
#define BASE_INSTANCE 3u
#define QUAD_VERTICES 4u
#define INSTANCES 2u
#define INDICES 6u
#define LOWEST 2u        /* the lowest of the draws' indices */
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
    if (i == mem.memoryTypeCount || vkAllocateMemory(device, &ai, NULL, &memory) != VK_SUCCESS)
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
    if (vkCreateBuffer(device, &bi, NULL, &b->buffer) != VK_SUCCESS)
        return 0;
    vkGetBufferMemoryRequirements(device, b->buffer, &req);
    memory = alloc(&req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                   addressed);
    if (!memory)
        return 0;
    vkBindBufferMemory(device, b->buffer, memory, 0);
    vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, &b->data);
    b->address = 0;
    if (addressed) {
        memset(&ai, 0, sizeof(ai));
        ai.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO;
        ai.buffer = b->buffer;
        b->address = vkGetBufferDeviceAddress(device, &ai);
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
    if (vkCreateImage(device, &ii, NULL, &image) != VK_SUCCESS)
        return VK_NULL_HANDLE;
    vkGetImageMemoryRequirements(device, image, &req);
    memory = alloc(&req, 0, 0);
    if (!memory)
        return VK_NULL_HANDLE;
    vkBindImageMemory(device, image, memory, 0);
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
    vkCreateImageView(device, &vi, NULL, &view);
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
    vkCreateShaderModule(device, &mi, NULL, &module);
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

static VkRenderPass make_pass(VkFormat depth_format) {
    VkAttachmentDescription att;
    VkAttachmentReference depth_ref;
    VkSubpassDescription sub;
    VkSubpassDependency dependency;
    VkRenderPassCreateInfo ri;
    VkRenderPass pass = VK_NULL_HANDLE;
    memset(&att, 0, sizeof(att));
    att.format = depth_format;
    att.samples = VK_SAMPLE_COUNT_1_BIT;
    att.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    att.finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    depth_ref.attachment = 0;
    depth_ref.layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    memset(&sub, 0, sizeof(sub));
    sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sub.pDepthStencilAttachment = &depth_ref;
    memset(&dependency, 0, sizeof(dependency));
    dependency.srcSubpass = VK_SUBPASS_EXTERNAL;
    dependency.srcStageMask = VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    dependency.dstStageMask = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT;
    dependency.srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    dependency.dstAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    memset(&ri, 0, sizeof(ri));
    ri.dependencyCount = 1;
    ri.pDependencies = &dependency;
    ri.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    ri.attachmentCount = 1;
    ri.pAttachments = &att;
    ri.subpassCount = 1;
    ri.pSubpasses = &sub;
    vkCreateRenderPass(device, &ri, NULL, &pass);
    return pass;
}

static VkFramebuffer make_framebuffer(VkRenderPass pass, VkImageView depth) {
    VkFramebufferCreateInfo fi;
    VkFramebuffer fb = VK_NULL_HANDLE;
    memset(&fi, 0, sizeof(fi));
    fi.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
    fi.renderPass = pass;
    fi.attachmentCount = 1;
    fi.pAttachments = &depth;
    fi.width = SIZE;
    fi.height = SIZE;
    fi.layers = 1;
    vkCreateFramebuffer(device, &fi, NULL, &fb);
    return fb;
}

/* The screen, the right way up or turned over as most of the games' are */
static VkViewport screen(int turned) {
    VkViewport viewport;
    memset(&viewport, 0, sizeof(viewport));
    viewport.y = turned ? (float)SIZE : 0.0f;
    viewport.width = (float)SIZE;
    viewport.height = turned ? -(float)SIZE : (float)SIZE;
    viewport.maxDepth = 1.0f;
    return viewport;
}

/* The game's pipeline */
static VkPipeline make_pipeline(VkRenderPass pass, VkShaderModule vert, int turned) {
    VkPipelineShaderStageCreateInfo stage;
    VkPipelineVertexInputStateCreateInfo vertex_input;
    VkPipelineInputAssemblyStateCreateInfo assembly;
    VkPipelineViewportStateCreateInfo viewport_state;
    VkPipelineRasterizationStateCreateInfo raster;
    VkPipelineMultisampleStateCreateInfo multisample;
    VkPipelineDepthStencilStateCreateInfo depth;
    VkGraphicsPipelineCreateInfo pi;
    VkViewport viewport;
    VkRect2D scissor;
    VkPipeline pipeline = VK_NULL_HANDLE;
    memset(&stage, 0, sizeof(stage));
    stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stage.stage = VK_SHADER_STAGE_VERTEX_BIT;
    stage.module = vert;
    stage.pName = "main";
    memset(&vertex_input, 0, sizeof(vertex_input));
    vertex_input.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    memset(&assembly, 0, sizeof(assembly));
    assembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    viewport = screen(turned);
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
    depth.depthWriteEnable = VK_TRUE;
    depth.depthCompareOp = VK_COMPARE_OP_LESS;
    memset(&pi, 0, sizeof(pi));
    pi.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    pi.stageCount = 1;
    pi.pStages = &stage;
    pi.pVertexInputState = &vertex_input;
    pi.pInputAssemblyState = &assembly;
    pi.pViewportState = &viewport_state;
    pi.pRasterizationState = &raster;
    pi.pMultisampleState = &multisample;
    pi.pDepthStencilState = &depth;
    pi.layout = layout;
    pi.renderPass = pass;
    vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &pi, NULL, &pipeline);
    return pipeline;
}

static VkRenderPass game_pass;
static VkFramebuffer game_fb;
static VkPipeline game_pipelines[2]; /* the second's screen is turned over */
static vk_motion_t motion;
static VkImageView depth_view, motion_view;
static VkImage depth_image, motion_image;
static host_buffer_t positions, indices, readback;
static float got_motion[SIZE * SIZE * 2];
static float* got_depth;

#define RUN_PLACES (QUAD_VERTICES * INSTANCES + 1u)
#define GAP 7u /* places between runs, which stay as they were */

static uint32_t run_first(uint32_t run) {
    return GAP + run * (RUN_PLACES + GAP);
}
static uint64_t run_address(uint32_t run) {
    return positions.address + (uint64_t)run_first(run) * 16u;
}

/* A half float */
static float half(uint16_t h) {
    const uint32_t exponent = (h >> 10) & 31u;
    float v = (float)(h & 1023u) / 1024.0f;
    int shift = (int)exponent - 15;
    v = exponent ? v + 1.0f : v * 2.0f;
    for (; shift > 0; shift--)
        v *= 2.0f;
    for (; shift < 0; shift++)
        v *= 0.5f;
    return (h & 0x8000u) ? -v : v;
}

static void begin_pass(int turned) {
    VkRenderPassBeginInfo rb;
    VkClearValue clear;
    memset(&clear, 0, sizeof(clear));
    clear.depthStencil.depth = 1.0f;
    memset(&rb, 0, sizeof(rb));
    rb.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    rb.renderPass = game_pass;
    rb.framebuffer = game_fb;
    rb.renderArea.extent.width = SIZE;
    rb.renderArea.extent.height = SIZE;
    rb.clearValueCount = 1;
    rb.pClearValues = &clear;
    vkCmdBeginRenderPass(cb, &rb, VK_SUBPASS_CONTENTS_INLINE);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, game_pipelines[turned]);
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
    vkCmdPushConstants(cb, layout, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(push), &push);
    vkCmdDrawIndexed(cb, INDICES, instances, 0, BASE_VERTEX - (int32_t)LOWEST, BASE_INSTANCE);
}

static void begin(void) {
    VkCommandBufferBeginInfo bi;
    memset(&bi, 0, sizeof(bi));
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    vkBeginCommandBuffer(cb, &bi);
    vkCmdBindIndexBuffer(cb, indices.buffer, 0, VK_INDEX_TYPE_UINT16);
}

static void barrier(VkImage image, VkImageAspectFlags aspect, VkImageLayout from_layout,
                    VkImageLayout to_layout, VkPipelineStageFlags from, VkAccessFlags wrote,
                    VkPipelineStageFlags to, VkAccessFlags reads) {
    VkImageMemoryBarrier ib;
    memset(&ib, 0, sizeof(ib));
    ib.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    ib.srcAccessMask = wrote;
    ib.dstAccessMask = reads;
    ib.oldLayout = from_layout;
    ib.newLayout = to_layout;
    ib.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    ib.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    ib.image = image;
    ib.subresourceRange.aspectMask = aspect;
    ib.subresourceRange.levelCount = 1;
    ib.subresourceRange.layerCount = 1;
    vkCmdPipelineBarrier(cb, from, to, 0, 0, NULL, 0, NULL, 1, &ib);
}

/* Two frames, the second @dx, @dy (on the screen, from -1 to 1) further than the first, and
 * the motion between them, into got_motion and got_depth */
static void run_frames(float dx, float dy, uint32_t count, int matched, int covered, int turned) {
    VkBufferImageCopy region;
    VkSubmitInfo si;
    vk_motion_target_t target;
    vk_motion_draw_t* draw;
    uint32_t i;
    for (i = 0; i < run_first(3) * 4; i++)
        ((uint32_t*)positions.data)[i] = CANARY;
    begin();
    begin_pass(turned);
    game_draw(-0.8f, -0.6f, 0.3f, 0.17f, 0, count, INSTANCES);
    vkCmdEndRenderPass(cb);
    barrier(
        depth_image, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
        VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
        VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT,
        VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);
    begin_pass(turned);
    game_draw(-0.8f + dx, -0.6f + dy, 0.3f, 0.17f, 1, count, INSTANCES);
    if (covered) /* a flat quad nearer than they are, over the left one's middle */
        game_draw(-0.5f, -0.4f, NEAR_QUAD, 0.0f, 2, count, 1);
    vkCmdEndRenderPass(cb);
    barrier(
        depth_image, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
        VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
        VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT,
        VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT);
    vk_motion_clear(&motion);
    draw = vk_motion_add(&motion);
    draw->push.now = run_address(1);
    draw->push.before = matched ? run_address(0) : draw->push.now;
    draw->push.count = count;
    draw->viewport = screen(turned);
    draw->scissor.extent.width = SIZE;
    draw->scissor.extent.height = SIZE;
    draw->index_buffer = indices.buffer;
    draw->index_type = VK_INDEX_TYPE_UINT16;
    draw->count = INDICES;
    draw->instances = INSTANCES;
    draw->lowest_index = LOWEST;
    draw->topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    draw->cull_mode = VK_CULL_MODE_NONE;
    draw->depth_clip = 1;
    memset(&target, 0, sizeof(target));
    target.depth_view = depth_view;
    target.depth_layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
    target.depth_format = VK_FORMAT_D32_SFLOAT;
    target.motion_image = motion_image;
    target.motion_view = motion_view;
    target.width = SIZE;
    target.height = SIZE;
    CHECK(vk_motion_record(&motion, cb, &target), "the pass has its pipelines");
    barrier(depth_image, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL,
            VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
            VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_ACCESS_TRANSFER_READ_BIT);
    memset(&region, 0, sizeof(region));
    region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    region.imageSubresource.layerCount = 1;
    region.imageExtent.width = SIZE;
    region.imageExtent.height = SIZE;
    region.imageExtent.depth = 1;
    vkCmdCopyImageToBuffer(cb, motion_image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback.buffer,
                           1, &region);
    region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
    region.bufferOffset = SIZE * SIZE * 4;
    vkCmdCopyImageToBuffer(cb, depth_image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback.buffer,
                           1, &region);
    vkEndCommandBuffer(cb);
    memset(&si, 0, sizeof(si));
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cb;
    vkQueueSubmit(queue, 1, &si, VK_NULL_HANDLE);
    vkQueueWaitIdle(queue);
    for (i = 0; i < SIZE * SIZE * 2; i++)
        got_motion[i] = half(((const uint16_t*)readback.data)[i]);
    got_depth = (float*)readback.data + SIZE * SIZE;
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
    static const uint16_t quad[INDICES] = {LOWEST,     LOWEST + 1, LOWEST + 2,
                                           LOWEST + 2, LOWEST + 1, LOWEST + 3};
    const VkFormat depth_format = VK_FORMAT_D32_SFLOAT;
    const VkFormat motion_format = VK_MOTION_FORMAT;
    void* lib = dlopen("libvulkan.so.1", RTLD_NOW);
    PFN_vkGetInstanceProcAddr get_instance_proc = NULL;
    VkApplicationInfo app;
    VkInstanceCreateInfo instance_info;
    VkInstance instance;
    VkPhysicalDevice physical;
    VkPhysicalDeviceProperties props;
    VkPhysicalDeviceFeatures2 features;
    VkPhysicalDeviceBufferDeviceAddressFeatures address;
    VkPhysicalDeviceVulkan13Features vulkan13;
    VkDeviceQueueCreateInfo queue_info;
    VkDeviceCreateInfo device_info;
    VkPushConstantRange range;
    VkPipelineLayoutCreateInfo pli;
    VkCommandPoolCreateInfo pool_info;
    VkCommandPool pool;
    VkCommandBufferAllocateInfo cb_info;
    VkShaderModule game;
    float priority = 1.0f;
    uint32_t count = 1;

    if (lib)
        *(void**)&get_instance_proc = dlsym(lib, "vkGetInstanceProcAddr");
    if (!lib || !get_instance_proc) {
        printf("motion_device: no Vulkan loader, skipped\n");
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
        printf("motion_device: no Vulkan instance, skipped\n");
        return 0;
    }
    vulkan_symbol_wrapper_load_core_instance_symbols(instance);
    vulkan_symbol_wrapper_load_extended_symbols(instance, VK_NULL_HANDLE);
    if (vkEnumeratePhysicalDevices(instance, &count, &physical) < 0 || !count) {
        printf("motion_device: no device, skipped\n");
        return 0;
    }
    vkGetPhysicalDeviceProperties(physical, &props);
    memset(&address, 0, sizeof(address));
    address.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES;
    memset(&vulkan13, 0, sizeof(vulkan13));
    vulkan13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
    vulkan13.dynamicRendering = VK_TRUE;
    vulkan13.synchronization2 = VK_TRUE;
    memset(&features, 0, sizeof(features));
    features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    if (props.apiVersion >= VK_API_VERSION_1_3) {
        features.pNext = &address;
        vkGetPhysicalDeviceFeatures2(physical, &features);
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
    address.pNext = &vulkan13;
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
        printf("motion_device: no device, skipped\n");
        return 0;
    }
    vulkan_symbol_wrapper_load_core_device_symbols(device);
    vulkan_symbol_wrapper_load_extended_symbols(instance, device);
    vkGetDeviceQueue(device, 0, 0, &queue);

    memset(&range, 0, sizeof(range));
    range.stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
    range.size = sizeof(game_push_t);
    memset(&pli, 0, sizeof(pli));
    pli.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    pli.pushConstantRangeCount = 1;
    pli.pPushConstantRanges = &range;
    vkCreatePipelineLayout(device, &pli, NULL, &layout);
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

    if (sizeof(spv_positions_push_t) != 24 || sizeof(game_push_t) != 96 ||
        sizeof(host_motion_push_t) != 32 ||
        !make_buffer(&positions, run_first(3) * 16u,
                     VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                         VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT) ||
        !make_buffer(&indices, sizeof(quad), VK_BUFFER_USAGE_INDEX_BUFFER_BIT) ||
        !make_buffer(&readback, SIZE * SIZE * 8, VK_BUFFER_USAGE_TRANSFER_DST_BIT)) {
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
    game_pass = make_pass(depth_format);
    game_fb = make_framebuffer(game_pass, depth_view);
    game = game_shader();
    if (game && game_fb) {
        game_pipelines[0] = make_pipeline(game_pass, game, 0);
        game_pipelines[1] = make_pipeline(game_pass, game, 1);
    }
    if (!game_pipelines[0] || !game_pipelines[1] || !vk_motion_create(&motion, device, 0, 0, 4)) {
        printf("FAIL the pipelines\n");
        return 1;
    }

    /* 8 pixels right, 4 up */
    run_frames(0.25f, -0.125f, QUAD_VERTICES, 1, 0, 0);
    check_motion(-8.0f, 4.0f, 0, "the quads' motion");
    check_run(0, QUAD_VERTICES, INSTANCES, 0);
    check_run(1, QUAD_VERTICES, INSTANCES, 0);
    /* On a screen turned over, down is up */
    run_frames(0.25f, -0.125f, QUAD_VERTICES, 1, 0, 1);
    check_motion(-8.0f, -4.0f, 0, "the quads' motion on a turned screen");
    /* The same behind another draw that covers part of them */
    run_frames(0.25f, -0.125f, QUAD_VERTICES, 1, 1, 0);
    check_motion(-8.0f, 4.0f, 1, "the quads' motion where they are seen");
    check_run(2, QUAD_VERTICES, 1, 0);
    /* No draw of the frame before to compare with */
    run_frames(0.25f, -0.125f, QUAD_VERTICES, 0, 0, 0);
    check_motion(0.0f, 0.0f, 0, "a draw without a match stands still");
    /* Further than the screen is wide: another camera, not a movement */
    run_frames(-2.1f, 0.0f, QUAD_VERTICES, 1, 0, 0);
    {
        uint32_t i, any = 0;
        for (i = 0; i < SIZE * SIZE * 2; i++)
            any |= got_motion[i] != 0.0f;
        CHECK(!any, "a cut is no motion");
    }
    /* An index past the count: the vertex goes to the spare place, and a triangle with it
     * writes no motion of its own */
    run_frames(0.25f, -0.125f, 3, 1, 0, 0);
    check_run(0, 3, INSTANCES, 1);
    check_run(1, 3, INSTANCES, 1);
    {
        uint32_t i, moved = 0, wrong = 0;
        for (i = 0; i < SIZE * SIZE; i++) {
            const float x = got_motion[i * 2], y = got_motion[i * 2 + 1];
            if (x != 0.0f || y != 0.0f) {
                ++moved;
                wrong += !(x < -7.99f && x > -8.01f && y < 4.01f && y > 3.99f);
            }
        }
        CHECK(moved > 200 && wrong == 0, "the triangles that are whole have their motion");
    }

    CHECK(motion.num_pipelines == 1, "one pipeline did for all of it");
    vk_motion_destroy(&motion);
    if (failures) {
        printf("motion_device: %d failed\n", failures);
        return 1;
    }
    printf("motion_device: all passed (%s)\n", props.deviceName);
    return 0;
}
