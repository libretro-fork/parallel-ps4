/* SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "video_core/amdgpu/blend.h"
#include "video_core/amdgpu/liverpool_values.h"
#include "video_core/renderer_vulkan/liverpool_vk.h"

VkStencilOp liverpool_vk_stencil_op(uint32_t stencil_func) {
    switch (stencil_func) {
    case LIVERPOOL_STENCIL_ZERO:
        return VK_STENCIL_OP_ZERO;
    case LIVERPOOL_STENCIL_ONES:
    case LIVERPOOL_STENCIL_REPLACE_TEST:
    case LIVERPOOL_STENCIL_REPLACE_OP:
        return VK_STENCIL_OP_REPLACE;
    case LIVERPOOL_STENCIL_ADD_CLAMP:
        return VK_STENCIL_OP_INCREMENT_AND_CLAMP;
    case LIVERPOOL_STENCIL_SUB_CLAMP:
        return VK_STENCIL_OP_DECREMENT_AND_CLAMP;
    case LIVERPOOL_STENCIL_INVERT:
        return VK_STENCIL_OP_INVERT;
    case LIVERPOOL_STENCIL_ADD_WRAP:
        return VK_STENCIL_OP_INCREMENT_AND_WRAP;
    case LIVERPOOL_STENCIL_SUB_WRAP:
        return VK_STENCIL_OP_DECREMENT_AND_WRAP;
    default:
        return VK_STENCIL_OP_KEEP;
    }
}

VkCompareOp liverpool_vk_compare(uint32_t compare_func) {
    /* In the same order */
    return (VkCompareOp)(compare_func & 7u);
}

int liverpool_vk_primitive_culled(uint32_t primitive_type) {
    switch (primitive_type) {
    case LIVERPOOL_PRIMITIVE_TRIANGLE_LIST:
    case LIVERPOOL_PRIMITIVE_TRIANGLE_FAN:
    case LIVERPOOL_PRIMITIVE_TRIANGLE_STRIP:
    case LIVERPOOL_PRIMITIVE_PATCH:
    case LIVERPOOL_PRIMITIVE_ADJ_TRIANGLE_LIST:
    case LIVERPOOL_PRIMITIVE_ADJ_TRIANGLE_STRIP:
    case LIVERPOOL_PRIMITIVE_QUAD_LIST:
    case LIVERPOOL_PRIMITIVE_QUAD_STRIP:
    case LIVERPOOL_PRIMITIVE_POLYGON:
        return 1;
    default:
        /* Points, lines, and rectangles, which face the screen */
        return 0;
    }
}

VkPrimitiveTopology liverpool_vk_topology(uint32_t primitive_type) {
    switch (primitive_type) {
    case LIVERPOOL_PRIMITIVE_POINT_LIST:
        return VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
    case LIVERPOOL_PRIMITIVE_LINE_LIST:
        return VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
    case LIVERPOOL_PRIMITIVE_LINE_STRIP:
    case LIVERPOOL_PRIMITIVE_LINE_LOOP: /* but for the line that closes it */
        return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;
    case LIVERPOOL_PRIMITIVE_TRIANGLE_FAN:
    case LIVERPOOL_PRIMITIVE_POLYGON:
        return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN;
    case LIVERPOOL_PRIMITIVE_TRIANGLE_STRIP:
    case LIVERPOOL_PRIMITIVE_QUAD_STRIP:
        return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
    case LIVERPOOL_PRIMITIVE_ADJ_LINE_LIST:
        return VK_PRIMITIVE_TOPOLOGY_LINE_LIST_WITH_ADJACENCY;
    case LIVERPOOL_PRIMITIVE_ADJ_LINE_STRIP:
        return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP_WITH_ADJACENCY;
    case LIVERPOOL_PRIMITIVE_ADJ_TRIANGLE_LIST:
        return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST_WITH_ADJACENCY;
    case LIVERPOOL_PRIMITIVE_ADJ_TRIANGLE_STRIP:
        return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP_WITH_ADJACENCY;
    case LIVERPOOL_PRIMITIVE_PATCH:
    case LIVERPOOL_PRIMITIVE_QUAD_LIST: /* made triangles of by stages of the renderer's own */
    case LIVERPOOL_PRIMITIVE_RECT_LIST:
        return VK_PRIMITIVE_TOPOLOGY_PATCH_LIST;
    default:
        return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    }
}

uint32_t liverpool_vk_primitive_class(uint32_t primitive_type) {
    switch (primitive_type) {
    case LIVERPOOL_PRIMITIVE_LINE_STRIP:
    case LIVERPOOL_PRIMITIVE_LINE_LOOP:
        return LIVERPOOL_PRIMITIVE_LINE_LIST;
    case LIVERPOOL_PRIMITIVE_TRIANGLE_FAN:
    case LIVERPOOL_PRIMITIVE_TRIANGLE_STRIP:
    case LIVERPOOL_PRIMITIVE_QUAD_STRIP:
    case LIVERPOOL_PRIMITIVE_POLYGON:
        return LIVERPOOL_PRIMITIVE_TRIANGLE_LIST;
    case LIVERPOOL_PRIMITIVE_ADJ_LINE_STRIP:
        return LIVERPOOL_PRIMITIVE_ADJ_LINE_LIST;
    case LIVERPOOL_PRIMITIVE_ADJ_TRIANGLE_STRIP:
        return LIVERPOOL_PRIMITIVE_ADJ_TRIANGLE_LIST;
    default:
        return primitive_type;
    }
}

VkPolygonMode liverpool_vk_polygon_mode(uint32_t polygon_mode) {
    switch (polygon_mode) {
    case LIVERPOOL_POLYGON_POINT:
        return VK_POLYGON_MODE_POINT;
    case LIVERPOOL_POLYGON_LINE:
        return VK_POLYGON_MODE_LINE;
    default:
        return VK_POLYGON_MODE_FILL;
    }
}

VkCullModeFlags liverpool_vk_cull_mode(uint32_t cull_mode) {
    switch (cull_mode) {
    case LIVERPOOL_CULL_FRONT:
        return VK_CULL_MODE_FRONT_BIT;
    case LIVERPOOL_CULL_BACK:
        return VK_CULL_MODE_BACK_BIT;
    case LIVERPOOL_CULL_FRONT_AND_BACK:
        return VK_CULL_MODE_FRONT_AND_BACK;
    default:
        return VK_CULL_MODE_NONE;
    }
}

VkFrontFace liverpool_vk_front_face(uint32_t front_face) {
    return front_face == LIVERPOOL_FRONT_CLOCKWISE ? VK_FRONT_FACE_CLOCKWISE
                                                   : VK_FRONT_FACE_COUNTER_CLOCKWISE;
}

VkBlendFactor liverpool_vk_blend_factor(uint32_t blend_factor) {
    switch (blend_factor) {
    case LIVERPOOL_BLEND_ZERO:
        return VK_BLEND_FACTOR_ZERO;
    case LIVERPOOL_BLEND_SRC_COLOR:
        return VK_BLEND_FACTOR_SRC_COLOR;
    case LIVERPOOL_BLEND_ONE_MINUS_SRC_COLOR:
        return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
    case LIVERPOOL_BLEND_SRC_ALPHA:
        return VK_BLEND_FACTOR_SRC_ALPHA;
    case LIVERPOOL_BLEND_ONE_MINUS_SRC_ALPHA:
        return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    case LIVERPOOL_BLEND_DST_ALPHA:
        return VK_BLEND_FACTOR_DST_ALPHA;
    case LIVERPOOL_BLEND_ONE_MINUS_DST_ALPHA:
        return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
    case LIVERPOOL_BLEND_DST_COLOR:
        return VK_BLEND_FACTOR_DST_COLOR;
    case LIVERPOOL_BLEND_ONE_MINUS_DST_COLOR:
        return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
    case LIVERPOOL_BLEND_SRC_ALPHA_SATURATE:
        return VK_BLEND_FACTOR_SRC_ALPHA_SATURATE;
    case LIVERPOOL_BLEND_CONSTANT_COLOR:
        return VK_BLEND_FACTOR_CONSTANT_COLOR;
    case LIVERPOOL_BLEND_ONE_MINUS_CONSTANT_COLOR:
        return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR;
    case LIVERPOOL_BLEND_SRC1_COLOR:
        return VK_BLEND_FACTOR_SRC1_COLOR;
    case LIVERPOOL_BLEND_INV_SRC1_COLOR:
        return VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR;
    case LIVERPOOL_BLEND_SRC1_ALPHA:
        return VK_BLEND_FACTOR_SRC1_ALPHA;
    case LIVERPOOL_BLEND_INV_SRC1_ALPHA:
        return VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA;
    case LIVERPOOL_BLEND_CONSTANT_ALPHA:
        return VK_BLEND_FACTOR_CONSTANT_ALPHA;
    case LIVERPOOL_BLEND_ONE_MINUS_CONSTANT_ALPHA:
        return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA;
    default:
        return VK_BLEND_FACTOR_ONE;
    }
}

int liverpool_vk_is_dual_source(uint32_t blend_factor) {
    return blend_factor >= LIVERPOOL_BLEND_SRC1_COLOR &&
           blend_factor <= LIVERPOOL_BLEND_INV_SRC1_ALPHA;
}

VkBlendOp liverpool_vk_blend_op(uint32_t blend_func) {
    switch (blend_func) {
    case LIVERPOOL_BLEND_FUNC_SUBTRACT:
        return VK_BLEND_OP_SUBTRACT;
    case LIVERPOOL_BLEND_FUNC_MIN:
        return VK_BLEND_OP_MIN;
    case LIVERPOOL_BLEND_FUNC_MAX:
        return VK_BLEND_OP_MAX;
    case LIVERPOOL_BLEND_FUNC_REVERSE_SUBTRACT:
        return VK_BLEND_OP_REVERSE_SUBTRACT;
    default:
        return VK_BLEND_OP_ADD;
    }
}

void liverpool_vk_blend(uint32_t blend, VkColorComponentFlags write_mask,
                        VkPipelineColorBlendAttachmentState* out) {
    out->blendEnable = AMDGPU_BLEND_IS_ON(blend) ? VK_TRUE : VK_FALSE;
    out->srcColorBlendFactor = liverpool_vk_blend_factor(AMDGPU_BLEND_SOURCE(blend));
    out->dstColorBlendFactor = liverpool_vk_blend_factor(AMDGPU_BLEND_TARGET(blend));
    out->colorBlendOp = liverpool_vk_blend_op(AMDGPU_BLEND_FUNC(blend));
    out->srcAlphaBlendFactor = liverpool_vk_blend_factor(AMDGPU_BLEND_ALPHA_SOURCE(blend));
    out->dstAlphaBlendFactor = liverpool_vk_blend_factor(AMDGPU_BLEND_ALPHA_TARGET(blend));
    out->alphaBlendOp = liverpool_vk_blend_op(AMDGPU_BLEND_ALPHA_FUNC(blend));
    out->colorWriteMask = write_mask;
}

VkLogicOp liverpool_vk_logic_op(uint32_t logic_op) {
    /* The register's value is the operation's truth table twice over */
    static const uint8_t by_table[16] = {VK_LOGIC_OP_CLEAR,        VK_LOGIC_OP_NOR,
                                         VK_LOGIC_OP_AND_INVERTED, VK_LOGIC_OP_COPY_INVERTED,
                                         VK_LOGIC_OP_AND_REVERSE,  VK_LOGIC_OP_INVERT,
                                         VK_LOGIC_OP_XOR,          VK_LOGIC_OP_NAND,
                                         VK_LOGIC_OP_AND,          VK_LOGIC_OP_EQUIVALENT,
                                         VK_LOGIC_OP_NO_OP,        VK_LOGIC_OP_OR_INVERTED,
                                         VK_LOGIC_OP_COPY,         VK_LOGIC_OP_OR_REVERSE,
                                         VK_LOGIC_OP_OR,           VK_LOGIC_OP_SET};
    if (logic_op == LIVERPOOL_LOGIC_BRUSH_XOR) {
        logic_op = LIVERPOOL_LOGIC_XOR; /* the nearest there is */
    }
    return (VkLogicOp)by_table[logic_op >> 4 & 15u];
}

/* As radv_sampler.c has them; half a border is a whole one, or none */
VkSamplerAddressMode liverpool_vk_address_mode(uint32_t clamp_mode) {
    switch (clamp_mode) {
    case LIVERPOOL_CLAMP_MIRROR:
        return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
    case LIVERPOOL_CLAMP_LAST_TEXEL:
        return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    case LIVERPOOL_CLAMP_MIRROR_ONCE_LAST_TEXEL:
    case LIVERPOOL_CLAMP_MIRROR_ONCE_HALF_BORDER:
    case LIVERPOOL_CLAMP_MIRROR_ONCE_BORDER:
        return VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE;
    case LIVERPOOL_CLAMP_HALF_BORDER:
    case LIVERPOOL_CLAMP_BORDER:
        return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
    default:
        return VK_SAMPLER_ADDRESS_MODE_REPEAT;
    }
}

VkFilter liverpool_vk_filter(uint32_t filter) {
    return filter == LIVERPOOL_FILTER_BILINEAR || filter == LIVERPOOL_FILTER_ANISO_LINEAR
               ? VK_FILTER_LINEAR
               : VK_FILTER_NEAREST;
}

VkSamplerReductionMode liverpool_vk_reduction(uint32_t filter_mode) {
    return filter_mode == 1u   ? VK_SAMPLER_REDUCTION_MODE_MIN
           : filter_mode == 2u ? VK_SAMPLER_REDUCTION_MODE_MAX
                               : VK_SAMPLER_REDUCTION_MODE_WEIGHTED_AVERAGE;
}

VkSamplerMipmapMode liverpool_vk_mip_filter(uint32_t mip_filter) {
    return mip_filter == LIVERPOOL_MIP_FILTER_LINEAR ? VK_SAMPLER_MIPMAP_MODE_LINEAR
                                                     : VK_SAMPLER_MIPMAP_MODE_NEAREST;
}

VkBorderColor liverpool_vk_border(uint32_t border_color) {
    switch (border_color) {
    case LIVERPOOL_BORDER_OPAQUE_BLACK:
        return VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK;
    case LIVERPOOL_BORDER_WHITE:
        return VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE;
    case LIVERPOOL_BORDER_CUSTOM:
        return VK_BORDER_COLOR_FLOAT_CUSTOM_EXT;
    default:
        return VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
    }
}

VkComponentSwizzle liverpool_vk_swizzle(uint32_t comp_swizzle) {
    switch (comp_swizzle) {
    case LIVERPOOL_SWIZZLE_ZERO:
        return VK_COMPONENT_SWIZZLE_ZERO;
    case LIVERPOOL_SWIZZLE_ONE:
        return VK_COMPONENT_SWIZZLE_ONE;
    case LIVERPOOL_SWIZZLE_RED:
        return VK_COMPONENT_SWIZZLE_R;
    case LIVERPOOL_SWIZZLE_GREEN:
        return VK_COMPONENT_SWIZZLE_G;
    case LIVERPOOL_SWIZZLE_BLUE:
        return VK_COMPONENT_SWIZZLE_B;
    case LIVERPOOL_SWIZZLE_ALPHA:
        return VK_COMPONENT_SWIZZLE_A;
    default:
        return VK_COMPONENT_SWIZZLE_IDENTITY;
    }
}

VkSampleCountFlagBits liverpool_vk_samples(uint32_t samples, VkSampleCountFlags supported) {
    /* (Vulkan's bit for a number of samples is that number) */
    uint32_t bit = 16;
    while (bit > 1u && (bit > samples || !(supported & bit))) {
        bit >>= 1;
    }
    return (VkSampleCountFlagBits)bit;
}

/* --- Formats: Sea Islands' instruction set, table 8.13 --- */

typedef struct vk_surface_entry {
    uint8_t data_format;
    uint8_t number_format;
    VkFormat format;
} vk_surface_entry_t;

#define SURFACE(data, number, format)                                                              \
    {(uint8_t)LIVERPOOL_FORMAT_##data, (uint8_t)LIVERPOOL_NUMBER_##number, VK_FORMAT_##format}

/* By data format. The scaled numbers and the like are another format here and made of it in the
 * shader (gcn_map_number_format). */
static const vk_surface_entry_t vk_surfaces[] = {
    SURFACE(8, UNORM, R8_UNORM),
    SURFACE(8, SNORM, R8_SNORM),
    SURFACE(8, UINT, R8_UINT),
    SURFACE(8, SINT, R8_SINT),
    SURFACE(8, SRGB, R8_SRGB),
    SURFACE(16, UNORM, R16_UNORM),
    SURFACE(16, SNORM, R16_SNORM),
    SURFACE(16, UINT, R16_UINT),
    SURFACE(16, SINT, R16_SINT),
    SURFACE(16, FLOAT, R16_SFLOAT),
    SURFACE(8_8, UNORM, R8G8_UNORM),
    SURFACE(8_8, SNORM, R8G8_SNORM),
    SURFACE(8_8, UINT, R8G8_UINT),
    SURFACE(8_8, SINT, R8G8_SINT),
    SURFACE(8_8, SRGB, R8G8_SRGB),
    SURFACE(32, UINT, R32_UINT),
    SURFACE(32, SINT, R32_SINT),
    SURFACE(32, FLOAT, R32_SFLOAT),
    SURFACE(16_16, UNORM, R16G16_UNORM),
    SURFACE(16_16, SNORM, R16G16_SNORM),
    SURFACE(16_16, UINT, R16G16_UINT),
    SURFACE(16_16, SINT, R16G16_SINT),
    SURFACE(16_16, FLOAT, R16G16_SFLOAT),
    SURFACE(10_11_11, FLOAT, B10G11R11_UFLOAT_PACK32),
    SURFACE(2_10_10_10, UNORM, A2B10G10R10_UNORM_PACK32),
    SURFACE(2_10_10_10, SNORM, A2B10G10R10_SNORM_PACK32),
    SURFACE(2_10_10_10, UINT, A2B10G10R10_UINT_PACK32),
    SURFACE(2_10_10_10, SINT, A2B10G10R10_SINT_PACK32),
    SURFACE(8_8_8_8, UNORM, R8G8B8A8_UNORM),
    SURFACE(8_8_8_8, SNORM, R8G8B8A8_SNORM),
    SURFACE(8_8_8_8, UINT, R8G8B8A8_UINT),
    SURFACE(8_8_8_8, SINT, R8G8B8A8_SINT),
    SURFACE(8_8_8_8, SRGB, R8G8B8A8_SRGB),
    SURFACE(32_32, UINT, R32G32_UINT),
    SURFACE(32_32, SINT, R32G32_SINT),
    SURFACE(32_32, FLOAT, R32G32_SFLOAT),
    SURFACE(16_16_16_16, UNORM, R16G16B16A16_UNORM),
    SURFACE(16_16_16_16, SNORM, R16G16B16A16_SNORM),
    SURFACE(16_16_16_16, UINT, R16G16B16A16_UINT),
    SURFACE(16_16_16_16, SINT, R16G16B16A16_SINT),
    SURFACE(16_16_16_16, SNORM_NZ, R16G16B16A16_SNORM),
    SURFACE(16_16_16_16, FLOAT, R16G16B16A16_SFLOAT),
    SURFACE(32_32_32, UINT, R32G32B32_UINT),
    SURFACE(32_32_32, SINT, R32G32B32_SINT),
    SURFACE(32_32_32, FLOAT, R32G32B32_SFLOAT),
    SURFACE(32_32_32_32, UINT, R32G32B32A32_UINT),
    SURFACE(32_32_32_32, SINT, R32G32B32A32_SINT),
    SURFACE(32_32_32_32, FLOAT, R32G32B32A32_SFLOAT),
    SURFACE(5_6_5, UNORM, R5G6B5_UNORM_PACK16),
    SURFACE(1_5_5_5, UNORM, A1R5G5B5_UNORM_PACK16),
    SURFACE(5_5_5_1, UNORM, R5G5B5A1_UNORM_PACK16),
    SURFACE(4_4_4_4, UNORM, A4R4G4B4_UNORM_PACK16),
    SURFACE(5_9_9_9, FLOAT, E5B9G9R9_UFLOAT_PACK32),
    SURFACE(BC1, UNORM, BC1_RGBA_UNORM_BLOCK),
    SURFACE(BC1, SRGB, BC1_RGBA_SRGB_BLOCK),
    SURFACE(BC2, UNORM, BC2_UNORM_BLOCK),
    SURFACE(BC2, SRGB, BC2_SRGB_BLOCK),
    SURFACE(BC3, UNORM, BC3_UNORM_BLOCK),
    SURFACE(BC3, SRGB, BC3_SRGB_BLOCK),
    SURFACE(BC4, UNORM, BC4_UNORM_BLOCK),
    SURFACE(BC4, SNORM, BC4_SNORM_BLOCK),
    SURFACE(BC5, UNORM, BC5_UNORM_BLOCK),
    SURFACE(BC5, SNORM, BC5_SNORM_BLOCK),
    SURFACE(BC6, UNORM, BC6H_UFLOAT_BLOCK),
    SURFACE(BC6, SNORM, BC6H_SFLOAT_BLOCK),
    SURFACE(BC7, UNORM, BC7_UNORM_BLOCK),
    SURFACE(BC7, SRGB, BC7_SRGB_BLOCK),
};

#undef SURFACE

/* Where each data format's begin in it */
static const uint8_t vk_surface_first[LIVERPOOL_FORMAT_COUNT + 1] = {
    0,  0,  5,  10, 15, 18, 23, 24, 24, 24, 28, 33, 36, 42, 45, 48, 48, 49, 50, 51, 52, 52,
    52, 52, 52, 52, 52, 52, 52, 52, 52, 52, 52, 52, 52, 53, 55, 57, 59, 61, 63, 65, 67, 67,
    67, 67, 67, 67, 67, 67, 67, 67, 67, 67, 67, 67, 67, 67, 67, 67, 67, 67, 67, 67, 67};

VkFormat liverpool_vk_surface_format(uint32_t data_format, uint32_t number_format) {
    const uint32_t data = data_format % LIVERPOOL_FORMAT_COUNT;
    uint32_t i;
    for (i = vk_surface_first[data]; i < vk_surface_first[data + 1u]; i++) {
        if (vk_surfaces[i].number_format == number_format) {
            return vk_surfaces[i].format;
        }
    }
    return VK_FORMAT_UNDEFINED;
}

VkFormat liverpool_vk_surface_format_or_near(uint32_t data_format, uint32_t number_format) {
    static const uint8_t other_numbers[3] = {LIVERPOOL_NUMBER_UNORM, LIVERPOOL_NUMBER_UINT,
                                             LIVERPOOL_NUMBER_FLOAT};
    VkFormat format = liverpool_vk_surface_format(data_format, number_format);
    uint32_t i;
    if (data_format == LIVERPOOL_FORMAT_INVALID) {
        return format;
    }
    for (i = 0; i < 3u && format == VK_FORMAT_UNDEFINED; i++) {
        format = liverpool_vk_surface_format(data_format, other_numbers[i]);
    }
    return format != VK_FORMAT_UNDEFINED ? format : VK_FORMAT_R8G8B8A8_UNORM;
}

VkFormatFeatureFlags2 liverpool_vk_surface_features(uint32_t data_format, uint32_t number_format) {
    /* (texel buffers are looked at as bytes in the shader) */
    const VkFormatFeatureFlags2 vertices = VK_FORMAT_FEATURE_2_VERTEX_BUFFER_BIT;
    const VkFormatFeatureFlags2 sampled = VK_FORMAT_FEATURE_2_TRANSFER_SRC_BIT |
                                          VK_FORMAT_FEATURE_2_TRANSFER_DST_BIT |
                                          VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_BIT;
    const VkFormatFeatureFlags2 written = VK_FORMAT_FEATURE_2_STORAGE_IMAGE_BIT |
                                          VK_FORMAT_FEATURE_2_STORAGE_READ_WITHOUT_FORMAT_BIT |
                                          VK_FORMAT_FEATURE_2_STORAGE_WRITE_WITHOUT_FORMAT_BIT;
    const VkFormatFeatureFlags2 drawn = VK_FORMAT_FEATURE_2_COLOR_ATTACHMENT_BIT;
    VkFormatFeatureFlags2 features = sampled;
    if (liverpool_vk_surface_format(data_format, number_format) == VK_FORMAT_UNDEFINED) {
        return 0;
    }
    if (data_format <= LIVERPOOL_FORMAT_32_32_32_32) {
        features |= vertices;
    }
    if (data_format <= LIVERPOOL_FORMAT_4_4_4_4 && data_format != LIVERPOOL_FORMAT_32_32_32) {
        features |= written | drawn;
    }
    switch (number_format) {
    case LIVERPOOL_NUMBER_SRGB:
        return features & (sampled | drawn);
    case LIVERPOOL_NUMBER_SNORM_NZ:
        return features & (sampled | vertices);
    default:
        return features;
    }
}

VkFormat liverpool_vk_depth_format(uint32_t z_format, uint32_t stencil_format) {
    const int has_stencil = stencil_format == LIVERPOOL_STENCIL_FORMAT_8;
    switch (z_format) {
    case LIVERPOOL_Z_16:
        return has_stencil ? VK_FORMAT_D16_UNORM_S8_UINT : VK_FORMAT_D16_UNORM;
    case LIVERPOOL_Z_32_FLOAT:
        return has_stencil ? VK_FORMAT_D32_SFLOAT_S8_UINT : VK_FORMAT_D32_SFLOAT;
    default:
        return has_stencil ? VK_FORMAT_D32_SFLOAT_S8_UINT : VK_FORMAT_UNDEFINED;
    }
}

int liverpool_vk_is_like_depth(VkFormat format) {
    return format == VK_FORMAT_D32_SFLOAT || format == VK_FORMAT_R32_SFLOAT ||
           format == VK_FORMAT_R32_UINT || format == VK_FORMAT_D16_UNORM ||
           format == VK_FORMAT_R16_UNORM;
}

int liverpool_vk_is_like_stencil(VkFormat format) {
    return format == VK_FORMAT_S8_UINT || format == VK_FORMAT_R8_UINT ||
           format == VK_FORMAT_R8_UNORM;
}

VkFormat liverpool_vk_as_depth(VkFormat format) {
    switch (format) {
    case VK_FORMAT_R16_UNORM:
    case VK_FORMAT_R16_UINT:
    case VK_FORMAT_R16_SFLOAT:
        return VK_FORMAT_D16_UNORM;
    default:
        return VK_FORMAT_D32_SFLOAT;
    }
}

int liverpool_vk_restarts(uint32_t primitive_type, int lists_restart, int patches_restart) {
    switch (liverpool_vk_topology(primitive_type)) {
    case VK_PRIMITIVE_TOPOLOGY_POINT_LIST:
    case VK_PRIMITIVE_TOPOLOGY_LINE_LIST:
    case VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST:
    case VK_PRIMITIVE_TOPOLOGY_LINE_LIST_WITH_ADJACENCY:
    case VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST_WITH_ADJACENCY:
        return lists_restart != 0;
    case VK_PRIMITIVE_TOPOLOGY_PATCH_LIST:
        return patches_restart != 0;
    default:
        return 1;
    }
}
