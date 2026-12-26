// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <string.h>

#include "video_core/amdgpu/pixel_format.h"
#include "video_core/amdgpu/regs_color.h"
#include "video_core/amdgpu/regs_depth.h"
#include "video_core/amdgpu/regs_primitive.h"
#include "video_core/amdgpu/regs_vertex.h"
#include "video_core/amdgpu/resource.h"
#include "video_core/renderer_vulkan/liverpool_vk.h"
#include "video_core/renderer_vulkan/vk_common.h"

/// liverpool_vk.h for the registers' own types
namespace Vulkan::LiverpoolToVK {

inline VkStencilOp StencilOp(AmdGpu::StencilFunc op) {
    return liverpool_vk_stencil_op(static_cast<u32>(op));
}

inline VkCompareOp CompareOp(AmdGpu::CompareFunc func) {
    return liverpool_vk_compare(static_cast<u32>(func));
}

inline bool IsPrimitiveCulled(AmdGpu::PrimitiveType type) {
    return liverpool_vk_primitive_culled(static_cast<u32>(type));
}

inline VkPrimitiveTopology PrimitiveType(AmdGpu::PrimitiveType type) {
    return liverpool_vk_topology(static_cast<u32>(type));
}

inline VkPolygonMode PolygonMode(AmdGpu::PolygonMode mode) {
    return liverpool_vk_polygon_mode(static_cast<u32>(mode));
}

inline VkCullModeFlags CullMode(AmdGpu::CullMode mode) {
    return liverpool_vk_cull_mode(static_cast<u32>(mode));
}

inline VkFrontFace FrontFace(AmdGpu::FrontFace face) {
    return liverpool_vk_front_face(static_cast<u32>(face));
}

inline VkBlendFactor BlendFactor(AmdGpu::BlendControl::BlendFactor factor) {
    return liverpool_vk_blend_factor(static_cast<u32>(factor));
}

inline bool IsDualSourceBlendFactor(AmdGpu::BlendControl::BlendFactor factor) {
    return liverpool_vk_is_dual_source(static_cast<u32>(factor));
}

inline VkBlendOp BlendOp(AmdGpu::BlendControl::BlendFunc func) {
    return liverpool_vk_blend_op(static_cast<u32>(func));
}

inline VkLogicOp LogicOp(AmdGpu::ColorControl::LogicOp logic_op) {
    return liverpool_vk_logic_op(static_cast<u32>(logic_op));
}

inline VkSamplerAddressMode ClampMode(AmdGpu::ClampMode mode) {
    return liverpool_vk_address_mode(static_cast<u32>(mode));
}

inline VkCompareOp DepthCompare(AmdGpu::DepthCompare comp) {
    return liverpool_vk_compare(static_cast<u32>(comp));
}

inline VkFilter Filter(AmdGpu::Filter filter) {
    return liverpool_vk_filter(static_cast<u32>(filter));
}

inline VkSamplerReductionMode FilterMode(AmdGpu::FilterMode mode) {
    return liverpool_vk_reduction(static_cast<u32>(mode));
}

inline VkSamplerMipmapMode MipFilter(AmdGpu::MipFilter filter) {
    return liverpool_vk_mip_filter(static_cast<u32>(filter));
}

inline VkBorderColor BorderColor(AmdGpu::BorderColor color) {
    return liverpool_vk_border(static_cast<u32>(color));
}

inline VkFormat SurfaceFormat(AmdGpu::DataFormat data_format, AmdGpu::NumberFormat number_format) {
    return liverpool_vk_surface_format_or_near(static_cast<u32>(data_format),
                                               static_cast<u32>(number_format));
}

inline VkFormat DepthFormat(AmdGpu::DepthBuffer::ZFormat z_format,
                            AmdGpu::DepthBuffer::StencilFormat stencil_format) {
    return liverpool_vk_depth_format(static_cast<u32>(z_format), static_cast<u32>(stencil_format));
}

inline VkComponentMapping ComponentMapping(AmdGpu::CompMapping mapping) {
    return VkComponentMapping{
        .r = liverpool_vk_swizzle(static_cast<u32>(mapping.r)),
        .g = liverpool_vk_swizzle(static_cast<u32>(mapping.g)),
        .b = liverpool_vk_swizzle(static_cast<u32>(mapping.b)),
        .a = liverpool_vk_swizzle(static_cast<u32>(mapping.a)),
    };
}

inline VkClearValue ColorBufferClearValue(const AmdGpu::ColorBuffer& color_buffer) {
    amdgpu_clear_t clear;
    amdgpu_clear_colour(color_buffer.Words(), &clear);
    VkClearValue value;
    static_assert(sizeof(value.color) == sizeof(clear));
    memcpy(&value.color, &clear, sizeof(clear));
    return value;
}

} // namespace Vulkan::LiverpoolToVK
