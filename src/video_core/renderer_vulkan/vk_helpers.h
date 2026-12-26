/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* The passes the Vulkan renderer has of its own over the game's images: tiling and untiling them on
 * the GPU, and draws of one triangle that turn one image into another where Vulkan copies none (one
 * sample a pixel and several, depth and colour).
 *
 * Each needs its pipeline, which is named by 64 bits that say all of it. The usual ones are made
 * before the game starts (vk_helpers_make_usual). Any other is made when it is first asked for, and
 * can be noted, so that the next time it too is there from the start (vk_helpers_note).
 *
 * One thread's: the one that records. */

#ifndef SHADPS4_VIDEO_CORE_RENDERER_VULKAN_VK_HELPERS_H
#define SHADPS4_VIDEO_CORE_RENDERER_VULKAN_VK_HELPERS_H

#include <retro_common_api.h>
#include <stddef.h>
#include <stdint.h>
#include <vulkan/vulkan.h>

#include "common/u64_map.h"
#include "video_core/amdgpu/image_layout.h"
#include "video_core/texture_cache/image_shape.h"

RETRO_BEGIN_DECLS

/* What a pipeline is for: the top four bits of its name */
#define VK_HELPERS_TILE 1u         /* rows in a buffer, into tiles in another */
#define VK_HELPERS_UNTILE 2u       /* and back */
#define VK_HELPERS_UNTILE_IMAGE 3u /* tiles in a buffer, straight into a level of an image */
#define VK_HELPERS_UNTILE_VOLUME 4u
#define VK_HELPERS_TO_DEPTH 5u /* a colour's components, as the samples of depth */
#define VK_HELPERS_SAMPLES 6u  /* a colour, between one sample a pixel and several */
#define VK_HELPERS_PLANE 7u    /* depth or stencil, of one of its samples, as a colour */

/* @way: one of the first four */
uint64_t vk_helpers_tiling_name(uint32_t way, uint32_t tile_mode, uint32_t bits, uint32_t samples);
/* @format and @samples are those of what is drawn into */
uint64_t vk_helpers_to_depth_name(VkFormat format, uint32_t samples);
uint64_t vk_helpers_samples_name(VkFormat format, uint32_t samples, int from_several);
typedef struct vk_helpers_plane {
    VkFormat format;
    uint32_t samples;
    VkColorComponentFlags write_mask;
    uint32_t from_sample;
    int from_several; /* samples a pixel */
    int is_stencil;
    int is_whole; /* the colour is of whole numbers */
} vk_helpers_plane_t;
uint64_t vk_helpers_plane_name(const vk_helpers_plane_t* plane);

/* A bit for texels of 8, 16, 32, 64 or 128 bits */
#define VK_HELPERS_TEXELS(bits) ((uint32_t)(bits) / 8u)

typedef struct vk_helpers_device {
    VkDevice device;
    int has_texels_8; /* shaders reach 8 bits of a buffer by themselves; 16 */
    int has_texels_16;
    uint32_t image_texels; /* VK_HELPERS_TEXELS of the widths images can be untiled into */
    uint32_t identity[2];  /* vendor and device: one GPU's notes are not another's */
} vk_helpers_device_t;

typedef struct vk_helpers {
    vk_helpers_device_t made_on;
    VkPipelineCache driver_cache; /* the owner's to set, and to take back before it goes */
    VkDescriptorSetLayout sets[3];
    VkPipelineLayout layouts[3];
    VkShaderModule triangle;
    u64_map_t pipelines; /* VkPipeline by name */
    uint32_t* words;     /* a shader's while it is made */
} vk_helpers_t;

/* Returns 0, with nothing made, when there is no memory or the device will not make it */
int vk_helpers_create(vk_helpers_t* helpers, const vk_helpers_device_t* device);
void vk_helpers_destroy(vk_helpers_t* helpers);

/* The pipeline of the name; *@is_made if it had to be made. VK_NULL_HANDLE for a name of none, or
 * one the device will not make. */
VkPipeline vk_helpers_get(vk_helpers_t* helpers, uint64_t name, int* is_made);

/* Those a game is likely to need: textures and targets of one sample in the common tilings, read
 * and written back, and depth as a colour. Returns how many were made. */
uint32_t vk_helpers_make_usual(vk_helpers_t* helpers);

#define VK_HELPERS_NOTE_WORDS 4u
/* What to keep of a name, and one that was kept made again: returns 1 if it is there now and was
 * not. Of what is no note, or another GPU's, nothing. */
void vk_helpers_note(const vk_helpers_t* helpers, uint64_t name,
                     uint32_t note[VK_HELPERS_NOTE_WORDS]);
int vk_helpers_make_noted(vk_helpers_t* helpers, const void* note, size_t bytes);

/* --- Tiling --- */

/* What a tiling shader reads of the image, beside what it was made with */
typedef struct vk_helpers_tiles {
    uint32_t bank_swizzle;
    uint32_t micro_tiled_mips;
    uint32_t num_mips;
    image_layout_level_t mips[IMAGE_LAYOUT_LEVELS];
} vk_helpers_tiles_t;
void vk_helpers_tiles_of(const image_shape_t* shape, uint32_t levels, vk_helpers_tiles_t* tiles);

typedef struct vk_helpers_bytes {
    VkBuffer buffer;
    VkDeviceSize offset;
} vk_helpers_bytes_t;

/* Tiles or untiles all of the image, by a pipeline of the first two ways. @tiles is where the
 * vk_helpers_tiles_t is. */
void vk_helpers_tile(const vk_helpers_t* helpers, VkCommandBuffer list, VkPipeline pipeline,
                     const image_shape_t* shape, const vk_helpers_bytes_t* tiled,
                     const vk_helpers_bytes_t* rows, const vk_helpers_bytes_t* tiles);

/* The format a view has to be of for an image of texels of @bits to be untiled into; none for one
 * there is no such view of */
VkFormat vk_helpers_texels(uint32_t bits);
/* Untiles into the levels of an image, by a pipeline of the last two ways. @views: one a level, of
 * all its layers, the image in VK_IMAGE_LAYOUT_GENERAL. */
void vk_helpers_untile_into(const vk_helpers_t* helpers, VkCommandBuffer list, VkPipeline pipeline,
                            const image_shape_t* shape, const VkImageView* views,
                            const vk_helpers_bytes_t* tiled, const vk_helpers_bytes_t* tiles);

/* --- Draws --- */

/* A view of one layer of an image, for one draw: the caller's to destroy */
VkResult vk_helpers_view(const vk_helpers_t* helpers, VkImage image, VkFormat format,
                         VkImageAspectFlags aspect, VkImageUsageFlags usage, uint32_t layer,
                         VkImageView* view);
/* The triangle, over all of what is being rendered into, from what @from shows (in
 * VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) */
void vk_helpers_draw(const vk_helpers_t* helpers, VkCommandBuffer list, VkPipeline pipeline,
                     VkImageView from, uint32_t width, uint32_t height);

RETRO_END_DECLS

#endif
