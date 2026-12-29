/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* What the emulated GPU's registers and descriptors say, as Vulkan says it. The values are taken as
 * numbers (amdgpu/liverpool_values.h). Any number has an answer: a register the game never set, or
 * the descriptor of a binding its shader never reads, can hold what means nothing, and gets the
 * plainest there is. Nothing here touches a device. */

#ifndef SHADPS4_VIDEO_CORE_RENDERER_VULKAN_LIVERPOOL_VK_H
#define SHADPS4_VIDEO_CORE_RENDERER_VULKAN_LIVERPOOL_VK_H

#include <retro_common_api.h>
#include <stdint.h>
#include <vulkan/vulkan.h>

RETRO_BEGIN_DECLS

/* The bitwise operations are not Vulkan's: Keep. Ones: Replace. */
VkStencilOp liverpool_vk_stencil_op(uint32_t stencil_func);
VkCompareOp liverpool_vk_compare(uint32_t compare_func); /* a sampler's too */
int liverpool_vk_primitive_culled(uint32_t primitive_type);
VkPrimitiveTopology liverpool_vk_topology(uint32_t primitive_type);
/* Whether an index can restart the primitives of that type on a host: lists only where it
 * restarts lists (@lists_restart), and patches, which quads and rectangles are drawn as, only
 * where it restarts those (@patches_restart) */
int liverpool_vk_restarts(uint32_t primitive_type, int lists_restart, int patches_restart);
/* The first of the primitive types that a pipeline for @primitive_type is one for: which of them
 * is drawn is set for each draw */
uint32_t liverpool_vk_primitive_class(uint32_t primitive_type);
VkPolygonMode liverpool_vk_polygon_mode(uint32_t polygon_mode);
VkCullModeFlags liverpool_vk_cull_mode(uint32_t cull_mode);
VkFrontFace liverpool_vk_front_face(uint32_t front_face);
VkBlendFactor liverpool_vk_blend_factor(uint32_t blend_factor);
int liverpool_vk_is_dual_source(uint32_t blend_factor);
VkBlendOp liverpool_vk_blend_op(uint32_t blend_func);
/* Of what amdgpu_blend_of made of the register */
void liverpool_vk_blend(uint32_t blend, VkColorComponentFlags write_mask,
                        VkPipelineColorBlendAttachmentState* out);
VkLogicOp liverpool_vk_logic_op(uint32_t logic_op);
VkSamplerAddressMode liverpool_vk_address_mode(uint32_t clamp_mode);
VkFilter liverpool_vk_filter(uint32_t filter);
VkSamplerReductionMode liverpool_vk_reduction(uint32_t filter_mode);
VkSamplerMipmapMode liverpool_vk_mip_filter(uint32_t mip_filter);
VkBorderColor liverpool_vk_border(uint32_t border_color);
VkComponentSwizzle liverpool_vk_swizzle(uint32_t comp_swizzle);
/* As many as are asked for, or half of them until @supported has it */
VkSampleCountFlagBits liverpool_vk_samples(uint32_t samples, VkSampleCountFlags supported);

/* The pair's own, or VK_FORMAT_UNDEFINED, and what the console does with such images (0 then) */
VkFormat liverpool_vk_surface_format(uint32_t data_format, uint32_t number_format);
VkFormatFeatureFlags2 liverpool_vk_surface_features(uint32_t data_format, uint32_t number_format);
/* The same, with another number format of the data format where there is no such pair: the
 * descriptor of a binding the shader never uses can hold one no resource has */
VkFormat liverpool_vk_surface_format_or_near(uint32_t data_format, uint32_t number_format);
/* A stencil alone gets depth beside it. VK_FORMAT_UNDEFINED for neither. */
VkFormat liverpool_vk_depth_format(uint32_t z_format, uint32_t stencil_format);

/* Whether depth, or stencil, can be read as the format */
int liverpool_vk_is_like_depth(VkFormat format);
int liverpool_vk_is_like_stencil(VkFormat format);
/* The depth a texture of the format is, that a shader compares with */
VkFormat liverpool_vk_as_depth(VkFormat format);

RETRO_END_DECLS

#endif
