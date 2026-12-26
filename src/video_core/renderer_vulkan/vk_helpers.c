/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <stdlib.h>
#include <string.h>

#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include <vulkan/vulkan_symbol_wrapper.h>

#include "video_core/amdgpu/tiling.h"
#include "video_core/host_shaders/host_spirv.h"
#include "video_core/renderer_vulkan/vk_format_traits.h"
#include "video_core/renderer_vulkan/vk_helpers.h"

/* --- Names --- */

/* A name's parts: where each begins, and its bits */
#define NAME_KIND 60 /* 4 */
#define NAME_SAMPLES 52
#define NAME_TILE_MODE 8
#define NAME_BITS 0
#define NAME_FORMAT 0 /* 32 */
#define NAME_MASK 32  /* 4 */
#define NAME_SAMPLE 36
#define NAME_SEVERAL 40
#define NAME_STENCIL 41
#define NAME_WHOLE 42
#define NAME_PART(name, at, bits) ((uint32_t)((name) >> (at)) & ((1u << (bits)) - 1u))

static uint64_t helpers_name(uint32_t kind, uint32_t samples) {
    return (uint64_t)kind << NAME_KIND | (uint64_t)samples << NAME_SAMPLES;
}

uint64_t vk_helpers_tiling_name(uint32_t way, uint32_t tile_mode, uint32_t bits, uint32_t samples) {
    return helpers_name(way, samples) | (uint64_t)tile_mode << NAME_TILE_MODE |
           (uint64_t)bits << NAME_BITS;
}

uint64_t vk_helpers_to_depth_name(VkFormat format, uint32_t samples) {
    return helpers_name(VK_HELPERS_TO_DEPTH, samples) | (uint32_t)format;
}

uint64_t vk_helpers_samples_name(VkFormat format, uint32_t samples, int from_several) {
    return helpers_name(VK_HELPERS_SAMPLES, samples) | (uint32_t)format |
           (uint64_t)(from_several != 0) << NAME_SEVERAL;
}

uint64_t vk_helpers_plane_name(const vk_helpers_plane_t* plane) {
    return helpers_name(VK_HELPERS_PLANE, plane->samples) | (uint32_t)plane->format |
           (uint64_t)(plane->write_mask & 15u) << NAME_MASK |
           (uint64_t)(plane->from_sample & 15u) << NAME_SAMPLE |
           (uint64_t)(plane->from_several != 0) << NAME_SEVERAL |
           (uint64_t)(plane->is_stencil != 0) << NAME_STENCIL |
           (uint64_t)(plane->is_whole != 0) << NAME_WHOLE;
}

static int helpers_is_tiling(uint32_t kind) {
    return kind >= VK_HELPERS_TILE && kind <= VK_HELPERS_UNTILE_VOLUME;
}

static int helpers_is_into_image(uint32_t kind) {
    return kind == VK_HELPERS_UNTILE_IMAGE || kind == VK_HELPERS_UNTILE_VOLUME;
}

/* Whether a name, which can have been read from a file, is one there is a shader for */
static int helpers_is_name(uint64_t name) {
    const uint32_t kind = NAME_PART(name, NAME_KIND, 4);
    const uint32_t samples = NAME_PART(name, NAME_SAMPLES, 8);
    if (samples == 0 || samples > 16u || (samples & (samples - 1u)) != 0) {
        return 0;
    }
    if (helpers_is_tiling(kind)) {
        const uint32_t mode = NAME_PART(name, NAME_TILE_MODE, 8);
        const uint32_t bits = NAME_PART(name, NAME_BITS, 8);
        return mode < AMDGPU_TILE_MODES && samples <= 8u &&
               name == vk_helpers_tiling_name(kind, mode, bits, samples) &&
               (helpers_is_into_image(kind)
                    ? samples == 1u && vk_helpers_texels(bits) != VK_FORMAT_UNDEFINED
                    : bits == 8u || bits == 16u || bits == 32u || bits == 64u || bits == 96u ||
                          bits == 128u);
    }
    return kind >= VK_HELPERS_TO_DEPTH && kind <= VK_HELPERS_PLANE &&
           (name & ~((uint64_t)15 << NAME_KIND | (uint64_t)255 << NAME_SAMPLES |
                     (((uint64_t)1 << (NAME_WHOLE + 1)) - 1u))) == 0 &&
           vk_format_block_size((VkFormat)(uint32_t)name) != 0;
}

/* --- Made and let go --- */

/* Three buffers; a buffer, an image and a buffer; a texture */
#define LAYOUT_BUFFERS 0
#define LAYOUT_IMAGE 1
#define LAYOUT_TEXTURE 2

/* What is pushed for each level untiled into: which, and its size in the image */
typedef struct helpers_level_push {
    uint32_t level;
    uint32_t width;
    uint32_t height;
    uint32_t depth;
} helpers_level_push_t;

static VkDescriptorType helpers_type(uint32_t layout, uint32_t binding) {
    if (layout == LAYOUT_TEXTURE) {
        return VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    }
    return binding == 2u                             ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER
           : binding == 1u && layout == LAYOUT_IMAGE ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE
                                                     : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
}

static int helpers_make_layout(vk_helpers_t* helpers, uint32_t number) {
    const VkDevice device = helpers->made_on.device;
    VkDescriptorSetLayoutBinding bindings[3];
    VkDescriptorSetLayoutCreateInfo set;
    VkPipelineLayoutCreateInfo layout;
    VkPushConstantRange pushed;
    uint32_t i;
    memset(bindings, 0, sizeof(bindings));
    for (i = 0; i < 3u; i++) {
        bindings[i].binding = i;
        bindings[i].descriptorType = helpers_type(number, i);
        bindings[i].descriptorCount = 1;
        bindings[i].stageFlags =
            number == LAYOUT_TEXTURE ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_COMPUTE_BIT;
    }
    memset(&set, 0, sizeof(set));
    set.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    set.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR;
    set.bindingCount = number == LAYOUT_TEXTURE ? 1u : 3u;
    set.pBindings = bindings;
    memset(&pushed, 0, sizeof(pushed));
    pushed.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    pushed.size = sizeof(helpers_level_push_t);
    memset(&layout, 0, sizeof(layout));
    layout.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    layout.setLayoutCount = 1;
    layout.pSetLayouts = &helpers->sets[number];
    layout.pushConstantRangeCount = number == LAYOUT_IMAGE ? 1u : 0u;
    layout.pPushConstantRanges = &pushed;
    return vkCreateDescriptorSetLayout(device, &set, NULL, &helpers->sets[number]) == VK_SUCCESS &&
           vkCreatePipelineLayout(device, &layout, NULL, &helpers->layouts[number]) == VK_SUCCESS;
}

/* Of the @count words that were made: none for 0 */
static VkShaderModule helpers_module(const vk_helpers_t* helpers, size_t count) {
    VkShaderModuleCreateInfo info;
    VkShaderModule module = VK_NULL_HANDLE;
    memset(&info, 0, sizeof(info));
    info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    info.codeSize = count * sizeof(uint32_t);
    info.pCode = helpers->words;
    if (count == 0 ||
        vkCreateShaderModule(helpers->made_on.device, &info, NULL, &module) != VK_SUCCESS) {
        return VK_NULL_HANDLE;
    }
    return module;
}

int vk_helpers_create(vk_helpers_t* helpers, const vk_helpers_device_t* device) {
    memset(helpers, 0, sizeof(*helpers));
    helpers->made_on = *device;
    helpers->words = (uint32_t*)malloc(HOST_SPIRV_MAX_WORDS * sizeof(uint32_t));
    /* A game uses a few dozen */
    if (!helpers->words || !u64_map_init(&helpers->pipelines, sizeof(VkPipeline), 128) ||
        !helpers_make_layout(helpers, LAYOUT_BUFFERS) ||
        !helpers_make_layout(helpers, LAYOUT_IMAGE) ||
        !helpers_make_layout(helpers, LAYOUT_TEXTURE) ||
        !(helpers->triangle = helpers_module(
              helpers, host_spirv_fs_tri_vert(helpers->words, HOST_SPIRV_MAX_WORDS)))) {
        vk_helpers_destroy(helpers);
        return 0;
    }
    return 1;
}

void vk_helpers_destroy(vk_helpers_t* helpers) {
    const VkDevice device = helpers->made_on.device;
    uint32_t i;
    if (!device) {
        return;
    }
    if (helpers->pipelines.keys) {
        const VkPipeline* pipeline;
        size_t at = 0;
        while ((pipeline = (const VkPipeline*)u64_map_next(&helpers->pipelines, &at, NULL))) {
            vkDestroyPipeline(device, *pipeline, NULL);
        }
        u64_map_free(&helpers->pipelines);
    }
    for (i = 0; i < 3u; i++) {
        vkDestroyPipelineLayout(device, helpers->layouts[i], NULL);
        vkDestroyDescriptorSetLayout(device, helpers->sets[i], NULL);
    }
    vkDestroyShaderModule(device, helpers->triangle, NULL);
    free(helpers->words);
    memset(helpers, 0, sizeof(*helpers));
}

/* --- Pipelines --- */

static VkPipeline helpers_make_tiling(vk_helpers_t* helpers, uint64_t name) {
    const uint32_t kind = NAME_PART(name, NAME_KIND, 4);
    const uint32_t mode = NAME_PART(name, NAME_TILE_MODE, 8);
    const uint32_t bits = NAME_PART(name, NAME_BITS, 8);
    const int is_macro = amdgpu_tile_mode(mode)->is_macro != 0;
    const size_t param_count = is_macro ? 12u : 4u;
    uint32_t params[12];
    VkComputePipelineCreateInfo info;
    VkPipeline pipeline = VK_NULL_HANDLE;
    size_t words;
    image_layout_tiling(mode, bits, NAME_PART(name, NAME_SAMPLES, 8), kind == VK_HELPERS_TILE,
                        params);
    if (helpers_is_into_image(kind)) {
        words = host_spirv_detile_image_comp(helpers->words, HOST_SPIRV_MAX_WORDS, bits, is_macro,
                                             kind == VK_HELPERS_UNTILE_VOLUME, params, param_count);
    } else {
        /* A device whose shaders reach no less than a word of a buffer reads and writes others with
         * less (text and some textures in stripes on an Adreno 618): those texels are moved inside
         * their words */
        const int in_words = (bits == 8u && !helpers->made_on.has_texels_8) ||
                             (bits == 16u && !helpers->made_on.has_texels_16);
        words = host_spirv_tiling_comp(helpers->words, HOST_SPIRV_MAX_WORDS, bits, is_macro,
                                       in_words, params, param_count);
    }
    memset(&info, 0, sizeof(info));
    info.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    info.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    info.stage.module = helpers_module(helpers, words);
    info.stage.pName = "main";
    info.layout = helpers->layouts[helpers_is_into_image(kind) ? LAYOUT_IMAGE : LAYOUT_BUFFERS];
    if (!info.stage.module) {
        return VK_NULL_HANDLE;
    }
    if (vkCreateComputePipelines(helpers->made_on.device, helpers->driver_cache, 1, &info, NULL,
                                 &pipeline) != VK_SUCCESS) {
        pipeline = VK_NULL_HANDLE;
    }
    vkDestroyShaderModule(helpers->made_on.device, info.stage.module, NULL);
    return pipeline;
}

/* The triangle with @pixels, which is let go */
static VkPipeline helpers_make_draw(vk_helpers_t* helpers, uint64_t name, VkShaderModule pixels) {
    static const VkDynamicState dynamic_states[2] = {VK_DYNAMIC_STATE_VIEWPORT_WITH_COUNT,
                                                     VK_DYNAMIC_STATE_SCISSOR_WITH_COUNT};
    const uint32_t kind = NAME_PART(name, NAME_KIND, 4);
    const VkFormat format = (VkFormat)(uint32_t)name;
    const int is_depth = kind == VK_HELPERS_TO_DEPTH;
    VkPipelineShaderStageCreateInfo stages[2];
    VkPipelineVertexInputStateCreateInfo vertices;
    VkPipelineInputAssemblyStateCreateInfo assembly;
    VkPipelineViewportStateCreateInfo viewport;
    VkPipelineRasterizationStateCreateInfo raster;
    VkPipelineMultisampleStateCreateInfo samples;
    VkPipelineDepthStencilStateCreateInfo depth;
    VkPipelineColorBlendAttachmentState written;
    VkPipelineColorBlendStateCreateInfo blend;
    VkPipelineDynamicStateCreateInfo dynamic;
    VkPipelineRenderingCreateInfo rendering;
    VkGraphicsPipelineCreateInfo info;
    VkPipeline pipeline = VK_NULL_HANDLE;
    if (!pixels) {
        return VK_NULL_HANDLE;
    }
    memset(stages, 0, sizeof(stages));
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = helpers->triangle;
    stages[0].pName = "main";
    stages[1] = stages[0];
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = pixels;
    memset(&vertices, 0, sizeof(vertices));
    vertices.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    memset(&assembly, 0, sizeof(assembly));
    assembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    memset(&viewport, 0, sizeof(viewport));
    viewport.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    memset(&raster, 0, sizeof(raster));
    raster.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    raster.lineWidth = 1.0f;
    memset(&samples, 0, sizeof(samples));
    samples.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    samples.rasterizationSamples = (VkSampleCountFlagBits)NAME_PART(name, NAME_SAMPLES, 8);
    memset(&depth, 0, sizeof(depth));
    depth.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    depth.depthTestEnable = is_depth ? VK_TRUE : VK_FALSE;
    depth.depthWriteEnable = is_depth ? VK_TRUE : VK_FALSE;
    depth.depthCompareOp = VK_COMPARE_OP_ALWAYS;
    memset(&written, 0, sizeof(written));
    written.colorWriteMask = kind == VK_HELPERS_PLANE ? NAME_PART(name, NAME_MASK, 4) : 15u;
    memset(&blend, 0, sizeof(blend));
    blend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    blend.logicOp = VK_LOGIC_OP_COPY;
    blend.attachmentCount = is_depth ? 0u : 1u;
    blend.pAttachments = &written;
    memset(&dynamic, 0, sizeof(dynamic));
    dynamic.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dynamic.dynamicStateCount = 2;
    dynamic.pDynamicStates = dynamic_states;
    memset(&rendering, 0, sizeof(rendering));
    rendering.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
    rendering.colorAttachmentCount = is_depth ? 0u : 1u;
    rendering.pColorAttachmentFormats = &format;
    rendering.depthAttachmentFormat = is_depth ? format : VK_FORMAT_UNDEFINED;
    memset(&info, 0, sizeof(info));
    info.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    info.pNext = &rendering;
    info.stageCount = 2;
    info.pStages = stages;
    info.pVertexInputState = &vertices;
    info.pInputAssemblyState = &assembly;
    info.pViewportState = &viewport;
    info.pRasterizationState = &raster;
    info.pMultisampleState = &samples;
    info.pDepthStencilState = &depth;
    info.pColorBlendState = &blend;
    info.pDynamicState = &dynamic;
    info.layout = helpers->layouts[LAYOUT_TEXTURE];
    if (vkCreateGraphicsPipelines(helpers->made_on.device, helpers->driver_cache, 1, &info, NULL,
                                  &pipeline) != VK_SUCCESS) {
        pipeline = VK_NULL_HANDLE;
    }
    vkDestroyShaderModule(helpers->made_on.device, pixels, NULL);
    return pipeline;
}

VkPipeline vk_helpers_get(vk_helpers_t* helpers, uint64_t name, int* is_made) {
    const VkPipeline* const found = (const VkPipeline*)u64_map_find(&helpers->pipelines, name);
    uint32_t* const words = helpers->words;
    VkPipeline pipeline;
    VkPipeline* kept;
    size_t count = 0;
    *is_made = 0;
    if (found) {
        return *found;
    }
    if (!helpers_is_name(name)) {
        return VK_NULL_HANDLE;
    }
    if (helpers_is_tiling(NAME_PART(name, NAME_KIND, 4))) {
        pipeline = helpers_make_tiling(helpers, name);
    } else {
        const int from_several = (int)NAME_PART(name, NAME_SEVERAL, 1);
        switch (NAME_PART(name, NAME_KIND, 4)) {
        case VK_HELPERS_TO_DEPTH:
            count = host_spirv_color_to_ms_depth_frag(words, HOST_SPIRV_MAX_WORDS);
            break;
        case VK_HELPERS_SAMPLES:
            count = host_spirv_ms_image_blit_frag(words, HOST_SPIRV_MAX_WORDS, from_several);
            break;
        default:
            count = host_spirv_depth_to_color_frag(
                words, HOST_SPIRV_MAX_WORDS, from_several, (int)NAME_PART(name, NAME_STENCIL, 1),
                (int)NAME_PART(name, NAME_WHOLE, 1), NAME_PART(name, NAME_SAMPLE, 4));
            break;
        }
        pipeline = helpers_make_draw(helpers, name, helpers_module(helpers, count));
    }
    if (!pipeline) {
        return VK_NULL_HANDLE;
    }
    kept = (VkPipeline*)u64_map_insert(&helpers->pipelines, name, NULL);
    if (!kept) {
        vkDestroyPipeline(helpers->made_on.device, pipeline, NULL);
        return VK_NULL_HANDLE;
    }
    *kept = pipeline;
    *is_made = 1;
    return pipeline;
}

/* --- Before the game --- */

/* A tiling the console's games use, the widths of texels they use it with, and what for */
#define USUAL(kind) (1u << (kind))
#define USUAL_READ (USUAL(VK_HELPERS_UNTILE) | USUAL(VK_HELPERS_UNTILE_IMAGE))
#define USUAL_TARGET (USUAL_READ | USUAL(VK_HELPERS_TILE))
typedef struct helpers_usual {
    uint8_t tile_mode;
    uint8_t texels; /* VK_HELPERS_TEXELS */
    uint8_t kinds;
} helpers_usual_t;

static const helpers_usual_t usual_tilings[] = {
    {AMDGPU_TILE_THIN_1D_THIN, 31, USUAL_READ},
    {AMDGPU_TILE_THIN_2D_THIN, 31, USUAL_TARGET},
    {AMDGPU_TILE_DISPLAY_1D_THIN, 4, USUAL_READ},
    {AMDGPU_TILE_DISPLAY_2D_THIN, 12, USUAL_TARGET},
    {AMDGPU_TILE_DEPTH_1D_THIN, 6, USUAL(VK_HELPERS_UNTILE)},
    {AMDGPU_TILE_DEPTH_2D_THIN_64, 6, USUAL(VK_HELPERS_UNTILE)},
    {AMDGPU_TILE_DEPTH_2D_THIN_256, 6, USUAL(VK_HELPERS_UNTILE)},
    {AMDGPU_TILE_THICK_1D_THICK, 31, USUAL(VK_HELPERS_UNTILE_VOLUME)},
    {AMDGPU_TILE_THICK_2D_THICK, 31, USUAL(VK_HELPERS_UNTILE_VOLUME)},
};

uint32_t vk_helpers_make_usual(vk_helpers_t* helpers) {
    uint32_t made = 0;
    uint32_t i;
    uint32_t bits;
    uint32_t kind;
    int is_made;
    for (i = 0; i < sizeof(usual_tilings) / sizeof(usual_tilings[0]); i++) {
        const helpers_usual_t* const usual = &usual_tilings[i];
        for (bits = 8; bits <= 128u; bits *= 2u) {
            for (kind = VK_HELPERS_TILE; kind <= VK_HELPERS_UNTILE_VOLUME; kind++) {
                if ((usual->texels & VK_HELPERS_TEXELS(bits)) == 0 ||
                    (usual->kinds & USUAL(kind)) == 0 ||
                    (helpers_is_into_image(kind) &&
                     (helpers->made_on.image_texels & VK_HELPERS_TEXELS(bits)) == 0)) {
                    continue;
                }
                vk_helpers_get(helpers, vk_helpers_tiling_name(kind, usual->tile_mode, bits, 1),
                               &is_made);
                made += (uint32_t)is_made;
            }
        }
    }
    {
        /* The depth the upscaler is given */
        vk_helpers_plane_t plane;
        memset(&plane, 0, sizeof(plane));
        plane.format = VK_FORMAT_R32_SFLOAT;
        plane.samples = 1;
        plane.write_mask = VK_COLOR_COMPONENT_R_BIT;
        vk_helpers_get(helpers, vk_helpers_plane_name(&plane), &is_made);
        made += (uint32_t)is_made;
    }
    return made;
}

void vk_helpers_note(const vk_helpers_t* helpers, uint64_t name,
                     uint32_t note[VK_HELPERS_NOTE_WORDS]) {
    note[0] = (uint32_t)name;
    note[1] = (uint32_t)(name >> 32);
    note[2] = helpers->made_on.identity[0];
    note[3] = helpers->made_on.identity[1];
}

int vk_helpers_make_noted(vk_helpers_t* helpers, const void* note, size_t bytes) {
    uint32_t words[VK_HELPERS_NOTE_WORDS];
    int is_made = 0;
    if (bytes != sizeof(words)) {
        return 0;
    }
    memcpy(words, note, sizeof(words));
    if (words[2] == helpers->made_on.identity[0] && words[3] == helpers->made_on.identity[1]) {
        vk_helpers_get(helpers, (uint64_t)words[1] << 32 | words[0], &is_made);
    }
    return is_made;
}

/* --- Tiling --- */

void vk_helpers_tiles_of(const image_shape_t* shape, uint32_t levels, vk_helpers_tiles_t* tiles) {
    uint32_t i;
    tiles->bank_swizzle = shape->bank_swizzle;
    tiles->micro_tiled_mips = shape->micro_tiled_mips;
    tiles->num_mips = levels;
    for (i = 0; i < levels; i++) {
        image_layout_level_t level = shape->mips_layout[i];
        if (shape->props.is_block) {
            /* In blocks */
            level.pitch = (uint16_t)((level.pitch + 3u) / 4u);
            level.height = (uint16_t)((level.height + 3u) / 4u);
            level.pitch = level.pitch ? level.pitch : 1u;
            level.height = level.height ? level.height : 1u;
        }
        tiles->mips[i] = level;
    }
    memset(&tiles->mips[levels], 0, (IMAGE_LAYOUT_LEVELS - levels) * sizeof(tiles->mips[0]));
}

static void helpers_buffer(VkDescriptorBufferInfo* info, const vk_helpers_bytes_t* bytes,
                           VkDeviceSize size) {
    info->buffer = bytes->buffer;
    info->offset = bytes->offset;
    info->range = size;
}

static void helpers_writes(VkWriteDescriptorSet* writes, uint32_t count, uint32_t layout) {
    uint32_t i;
    memset(writes, 0, count * sizeof(writes[0]));
    for (i = 0; i < count; i++) {
        writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[i].dstBinding = i;
        writes[i].descriptorCount = 1;
        writes[i].descriptorType = helpers_type(layout, i);
    }
}

void vk_helpers_tile(const vk_helpers_t* helpers, VkCommandBuffer list, VkPipeline pipeline,
                     const image_shape_t* shape, const vk_helpers_bytes_t* tiled,
                     const vk_helpers_bytes_t* rows, const vk_helpers_bytes_t* tiles) {
    VkDescriptorBufferInfo buffers[3];
    VkWriteDescriptorSet writes[3];
    uint32_t i;
    helpers_buffer(&buffers[0], tiled, shape->guest_size);
    helpers_buffer(&buffers[1], rows, shape->guest_size);
    helpers_buffer(&buffers[2], tiles, sizeof(vk_helpers_tiles_t));
    helpers_writes(writes, 3, LAYOUT_BUFFERS);
    for (i = 0; i < 3u; i++) {
        writes[i].pBufferInfo = &buffers[i];
    }
    vkCmdBindPipeline(list, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
    vkCmdPushDescriptorSetKHR(list, VK_PIPELINE_BIND_POINT_COMPUTE,
                              helpers->layouts[LAYOUT_BUFFERS], 0, 3, writes);
    vkCmdDispatch(list, shape->guest_size / (shape->num_bits / 8u) / 64u, 1, 1);
}

VkFormat vk_helpers_texels(uint32_t bits) {
    switch (bits) {
    case 8:
        return VK_FORMAT_R8_UINT;
    case 16:
        return VK_FORMAT_R16_UINT;
    case 32:
        return VK_FORMAT_R32_UINT;
    case 64:
        return VK_FORMAT_R32G32_UINT;
    case 128:
        return VK_FORMAT_R32G32B32A32_UINT;
    default:
        return VK_FORMAT_UNDEFINED;
    }
}

static uint32_t helpers_level_size(uint32_t size, uint32_t level) {
    return size >> level ? size >> level : 1u;
}

void vk_helpers_untile_into(const vk_helpers_t* helpers, VkCommandBuffer list, VkPipeline pipeline,
                            const image_shape_t* shape, const VkImageView* views,
                            const vk_helpers_bytes_t* tiled, const vk_helpers_bytes_t* tiles) {
    const VkPipelineLayout layout = helpers->layouts[LAYOUT_IMAGE];
    VkDescriptorBufferInfo buffers[2];
    VkDescriptorImageInfo image;
    VkWriteDescriptorSet writes[3];
    uint32_t level;
    helpers_buffer(&buffers[0], tiled, shape->guest_size);
    helpers_buffer(&buffers[1], tiles, sizeof(vk_helpers_tiles_t));
    memset(&image, 0, sizeof(image));
    image.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
    helpers_writes(writes, 3, LAYOUT_IMAGE);
    writes[0].pBufferInfo = &buffers[0];
    writes[1].pImageInfo = &image;
    writes[2].pBufferInfo = &buffers[1];
    vkCmdBindPipeline(list, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
    for (level = 0; level < shape->resources.levels; level++) {
        const uint32_t texels = shape->mips_layout[level].size / (shape->num_bits / 8u);
        helpers_level_push_t push;
        if (texels == 0) {
            continue;
        }
        image.imageView = views[level];
        vkCmdPushDescriptorSetKHR(list, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 3, writes);
        push.level = level;
        push.width = helpers_level_size(shape->size.width, level);
        push.height = helpers_level_size(shape->size.height, level);
        push.depth = shape->image_type == IMAGE_SHAPE_3D
                         ? helpers_level_size(shape->size.depth, level)
                         : shape->resources.layers;
        vkCmdPushConstants(list, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
        vkCmdDispatch(list, (texels + 63u) / 64u, 1, 1);
    }
}

/* --- Draws --- */

VkResult vk_helpers_view(const vk_helpers_t* helpers, VkImage image, VkFormat format,
                         VkImageAspectFlags aspect, VkImageUsageFlags usage, uint32_t layer,
                         VkImageView* view) {
    VkImageViewUsageCreateInfo used;
    VkImageViewCreateInfo info;
    memset(&used, 0, sizeof(used));
    used.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO;
    used.usage = usage;
    memset(&info, 0, sizeof(info));
    info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    info.pNext = &used;
    info.image = image;
    info.viewType = VK_IMAGE_VIEW_TYPE_2D;
    info.format = format;
    info.subresourceRange.aspectMask = aspect;
    info.subresourceRange.levelCount = 1;
    info.subresourceRange.baseArrayLayer = layer;
    info.subresourceRange.layerCount = 1;
    *view = VK_NULL_HANDLE;
    return vkCreateImageView(helpers->made_on.device, &info, NULL, view);
}

void vk_helpers_draw(const vk_helpers_t* helpers, VkCommandBuffer list, VkPipeline pipeline,
                     VkImageView from, uint32_t width, uint32_t height) {
    VkDescriptorImageInfo image;
    VkWriteDescriptorSet write;
    VkViewport viewport;
    VkRect2D scissor;
    memset(&image, 0, sizeof(image));
    image.imageView = from;
    image.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    helpers_writes(&write, 1, LAYOUT_TEXTURE);
    write.pImageInfo = &image;
    vkCmdPushDescriptorSetKHR(list, VK_PIPELINE_BIND_POINT_GRAPHICS,
                              helpers->layouts[LAYOUT_TEXTURE], 0, 1, &write);
    vkCmdBindPipeline(list, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    memset(&viewport, 0, sizeof(viewport));
    viewport.width = (float)width;
    viewport.height = (float)height;
    viewport.maxDepth = 1.0f;
    vkCmdSetViewportWithCount(list, 1, &viewport);
    memset(&scissor, 0, sizeof(scissor));
    scissor.extent.width = width;
    scissor.extent.height = height;
    vkCmdSetScissorWithCount(list, 1, &scissor);
    vkCmdDraw(list, 3, 1, 0, 0);
}
