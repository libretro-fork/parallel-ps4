/* SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "video_core/renderer_d3d12/liverpool_to_d3d12.h"

/* Direct3D 12's values that older headers of it lack (vkd3d's, which the tests build
 * with) */
#define LIVERPOOL_D3D12_BLEND_ALPHA_FACTOR ((D3D12_BLEND)20)
#define LIVERPOOL_D3D12_BLEND_INV_ALPHA_FACTOR ((D3D12_BLEND)21)

D3D12_STENCIL_OP liverpool_d3d12_stencil_op(uint32_t stencil_func) {
    switch (stencil_func) {
    case LIVERPOOL_STENCIL_ZERO:
        return D3D12_STENCIL_OP_ZERO;
    case LIVERPOOL_STENCIL_ONES:
    case LIVERPOOL_STENCIL_REPLACE_TEST:
    case LIVERPOOL_STENCIL_REPLACE_OP:
        return D3D12_STENCIL_OP_REPLACE;
    case LIVERPOOL_STENCIL_ADD_CLAMP:
        return D3D12_STENCIL_OP_INCR_SAT;
    case LIVERPOOL_STENCIL_SUB_CLAMP:
        return D3D12_STENCIL_OP_DECR_SAT;
    case LIVERPOOL_STENCIL_INVERT:
        return D3D12_STENCIL_OP_INVERT;
    case LIVERPOOL_STENCIL_ADD_WRAP:
        return D3D12_STENCIL_OP_INCR;
    case LIVERPOOL_STENCIL_SUB_WRAP:
        return D3D12_STENCIL_OP_DECR;
    default:
        /* Keep, and the bitwise ones */
        return D3D12_STENCIL_OP_KEEP;
    }
}

D3D12_COMPARISON_FUNC liverpool_d3d12_compare(uint32_t compare_func) {
    /* The same order in both, Direct3D 12's counted from one */
    return (D3D12_COMPARISON_FUNC)((compare_func & 7u) + 1u);
}

int liverpool_d3d12_primitive_culled(uint32_t primitive_type) {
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

D3D12_PRIMITIVE_TOPOLOGY liverpool_d3d12_topology(uint32_t primitive_type,
                                                  uint32_t patch_control_points, int* rewrite) {
    *rewrite = LIVERPOOL_D3D12_REWRITE_NONE;
    switch (primitive_type) {
    case LIVERPOOL_PRIMITIVE_POINT_LIST:
        return D3D_PRIMITIVE_TOPOLOGY_POINTLIST;
    case LIVERPOOL_PRIMITIVE_LINE_LIST:
        return D3D_PRIMITIVE_TOPOLOGY_LINELIST;
    case LIVERPOOL_PRIMITIVE_LINE_STRIP:
        return D3D_PRIMITIVE_TOPOLOGY_LINESTRIP;
    case LIVERPOOL_PRIMITIVE_LINE_LOOP:
        *rewrite = LIVERPOOL_D3D12_REWRITE_LINE_LOOP;
        return D3D_PRIMITIVE_TOPOLOGY_LINESTRIP;
    case LIVERPOOL_PRIMITIVE_TRIANGLE_LIST:
        return D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
    case LIVERPOOL_PRIMITIVE_TRIANGLE_FAN:
    case LIVERPOOL_PRIMITIVE_POLYGON:
        *rewrite = LIVERPOOL_D3D12_REWRITE_FAN;
        return D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
    case LIVERPOOL_PRIMITIVE_TRIANGLE_STRIP:
    case LIVERPOOL_PRIMITIVE_QUAD_STRIP:
        return D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP;
    case LIVERPOOL_PRIMITIVE_ADJ_LINE_LIST:
        return D3D_PRIMITIVE_TOPOLOGY_LINELIST_ADJ;
    case LIVERPOOL_PRIMITIVE_ADJ_LINE_STRIP:
        return D3D_PRIMITIVE_TOPOLOGY_LINESTRIP_ADJ;
    case LIVERPOOL_PRIMITIVE_ADJ_TRIANGLE_LIST:
        return D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST_ADJ;
    case LIVERPOOL_PRIMITIVE_ADJ_TRIANGLE_STRIP:
        return D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP_ADJ;
    case LIVERPOOL_PRIMITIVE_PATCH:
        if (patch_control_points < 1 || patch_control_points > 32) {
            return D3D_PRIMITIVE_TOPOLOGY_UNDEFINED;
        }
        return (D3D12_PRIMITIVE_TOPOLOGY)(
            (uint32_t)D3D_PRIMITIVE_TOPOLOGY_1_CONTROL_POINT_PATCHLIST + patch_control_points - 1u);
    case LIVERPOOL_PRIMITIVE_QUAD_LIST:
        *rewrite = LIVERPOOL_D3D12_REWRITE_QUAD_LIST;
        return D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
    case LIVERPOOL_PRIMITIVE_RECT_LIST:
        *rewrite = LIVERPOOL_D3D12_REWRITE_RECT_LIST;
        return D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
    default:
        return D3D_PRIMITIVE_TOPOLOGY_UNDEFINED;
    }
}

uint32_t liverpool_d3d12_rewrite_count(int rewrite, uint32_t count) {
    switch (rewrite) {
    case LIVERPOOL_D3D12_REWRITE_FAN:
        return count < 3 ? 0 : (count - 2u) * 3u;
    case LIVERPOOL_D3D12_REWRITE_QUAD_LIST:
        return count / 4u * 6u;
    case LIVERPOOL_D3D12_REWRITE_LINE_LOOP:
        return count < 2 ? 0 : count + 1u;
    default:
        return count;
    }
}

static uint32_t liverpool_d3d12_index_at(const void* indices, uint32_t index_size,
                                         uint32_t position) {
    if (!indices) {
        return position;
    }
    switch (index_size) {
    case 1:
        return ((const uint8_t*)indices)[position];
    case 2: {
        uint16_t index;
        memcpy(&index, (const uint8_t*)indices + (size_t)position * 2u, sizeof(index));
        return index;
    }
    default: {
        uint32_t index;
        memcpy(&index, (const uint8_t*)indices + (size_t)position * 4u, sizeof(index));
        return index;
    }
    }
}

uint32_t liverpool_d3d12_rewrite_indices(int rewrite, const void* indices, uint32_t index_size,
                                         uint32_t count, uint32_t* out) {
    const uint32_t written = liverpool_d3d12_rewrite_count(rewrite, count);
    uint32_t i;
    if (written == 0) {
        return 0;
    }
    switch (rewrite) {
    case LIVERPOOL_D3D12_REWRITE_FAN: {
        const uint32_t first = liverpool_d3d12_index_at(indices, index_size, 0);
        uint32_t previous = liverpool_d3d12_index_at(indices, index_size, 1);
        for (i = 2; i < count; i++) {
            const uint32_t next = liverpool_d3d12_index_at(indices, index_size, i);
            *out++ = previous;
            *out++ = next;
            *out++ = first;
            previous = next;
        }
        break;
    }
    case LIVERPOOL_D3D12_REWRITE_QUAD_LIST:
        for (i = 0; i + 3 < count; i += 4) {
            const uint32_t corner0 = liverpool_d3d12_index_at(indices, index_size, i);
            const uint32_t corner2 = liverpool_d3d12_index_at(indices, index_size, i + 2);
            *out++ = corner0;
            *out++ = liverpool_d3d12_index_at(indices, index_size, i + 1);
            *out++ = corner2;
            *out++ = corner0;
            *out++ = corner2;
            *out++ = liverpool_d3d12_index_at(indices, index_size, i + 3);
        }
        break;
    case LIVERPOOL_D3D12_REWRITE_LINE_LOOP:
        for (i = 0; i < count; i++) {
            *out++ = liverpool_d3d12_index_at(indices, index_size, i);
        }
        *out = liverpool_d3d12_index_at(indices, index_size, 0);
        break;
    default:
        for (i = 0; i < count; i++) {
            *out++ = liverpool_d3d12_index_at(indices, index_size, i);
        }
        break;
    }
    return written;
}

D3D12_PRIMITIVE_TOPOLOGY_TYPE liverpool_d3d12_topology_type(uint32_t primitive_type) {
    switch (primitive_type) {
    case LIVERPOOL_PRIMITIVE_POINT_LIST:
        return D3D12_PRIMITIVE_TOPOLOGY_TYPE_POINT;
    case LIVERPOOL_PRIMITIVE_LINE_LIST:
    case LIVERPOOL_PRIMITIVE_LINE_STRIP:
    case LIVERPOOL_PRIMITIVE_LINE_LOOP:
    case LIVERPOOL_PRIMITIVE_ADJ_LINE_LIST:
    case LIVERPOOL_PRIMITIVE_ADJ_LINE_STRIP:
        return D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE;
    case LIVERPOOL_PRIMITIVE_TRIANGLE_LIST:
    case LIVERPOOL_PRIMITIVE_TRIANGLE_FAN:
    case LIVERPOOL_PRIMITIVE_TRIANGLE_STRIP:
    case LIVERPOOL_PRIMITIVE_ADJ_TRIANGLE_LIST:
    case LIVERPOOL_PRIMITIVE_ADJ_TRIANGLE_STRIP:
    case LIVERPOOL_PRIMITIVE_RECT_LIST:
    case LIVERPOOL_PRIMITIVE_QUAD_LIST:
    case LIVERPOOL_PRIMITIVE_QUAD_STRIP:
    case LIVERPOOL_PRIMITIVE_POLYGON:
        return D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    case LIVERPOOL_PRIMITIVE_PATCH:
        return D3D12_PRIMITIVE_TOPOLOGY_TYPE_PATCH;
    default:
        return D3D12_PRIMITIVE_TOPOLOGY_TYPE_UNDEFINED;
    }
}

uint32_t liverpool_d3d12_primitive_class(uint32_t primitive_type) {
    switch (primitive_type) {
    case LIVERPOOL_PRIMITIVE_LINE_STRIP:
    case LIVERPOOL_PRIMITIVE_LINE_LOOP:
        return LIVERPOOL_PRIMITIVE_LINE_LIST;
    case LIVERPOOL_PRIMITIVE_TRIANGLE_FAN:
    case LIVERPOOL_PRIMITIVE_TRIANGLE_STRIP:
    case LIVERPOOL_PRIMITIVE_QUAD_LIST:
    case LIVERPOOL_PRIMITIVE_QUAD_STRIP:
    case LIVERPOOL_PRIMITIVE_POLYGON:
        return LIVERPOOL_PRIMITIVE_TRIANGLE_LIST;
    case LIVERPOOL_PRIMITIVE_ADJ_LINE_STRIP:
        return LIVERPOOL_PRIMITIVE_ADJ_LINE_LIST;
    case LIVERPOOL_PRIMITIVE_ADJ_TRIANGLE_STRIP:
        return LIVERPOOL_PRIMITIVE_ADJ_TRIANGLE_LIST;
    default:
        return primitive_type; /* a rectangle's fourth vertex is made by a stage of its own */
    }
}

D3D12_FILL_MODE liverpool_d3d12_fill_mode(uint32_t polygon_mode) {
    return polygon_mode == LIVERPOOL_POLYGON_FILL ? D3D12_FILL_MODE_SOLID
                                                  : D3D12_FILL_MODE_WIREFRAME;
}

D3D12_CULL_MODE liverpool_d3d12_cull_mode(uint32_t cull_mode, int* culls_everything) {
    *culls_everything = cull_mode == LIVERPOOL_CULL_FRONT_AND_BACK;
    switch (cull_mode) {
    case LIVERPOOL_CULL_FRONT:
        return D3D12_CULL_MODE_FRONT;
    case LIVERPOOL_CULL_BACK:
        return D3D12_CULL_MODE_BACK;
    default:
        return D3D12_CULL_MODE_NONE;
    }
}

D3D12_BLEND liverpool_d3d12_blend_factor(uint32_t blend_factor, int for_alpha,
                                         int has_alpha_factor, int* wants_alpha_constant) {
    switch (blend_factor) {
    case LIVERPOOL_BLEND_ZERO:
        return D3D12_BLEND_ZERO;
    case LIVERPOOL_BLEND_ONE:
        return D3D12_BLEND_ONE;
    case LIVERPOOL_BLEND_SRC_COLOR:
        return for_alpha ? D3D12_BLEND_SRC_ALPHA : D3D12_BLEND_SRC_COLOR;
    case LIVERPOOL_BLEND_ONE_MINUS_SRC_COLOR:
        return for_alpha ? D3D12_BLEND_INV_SRC_ALPHA : D3D12_BLEND_INV_SRC_COLOR;
    case LIVERPOOL_BLEND_SRC_ALPHA:
        return D3D12_BLEND_SRC_ALPHA;
    case LIVERPOOL_BLEND_ONE_MINUS_SRC_ALPHA:
        return D3D12_BLEND_INV_SRC_ALPHA;
    case LIVERPOOL_BLEND_DST_ALPHA:
        return D3D12_BLEND_DEST_ALPHA;
    case LIVERPOOL_BLEND_ONE_MINUS_DST_ALPHA:
        return D3D12_BLEND_INV_DEST_ALPHA;
    case LIVERPOOL_BLEND_DST_COLOR:
        return for_alpha ? D3D12_BLEND_DEST_ALPHA : D3D12_BLEND_DEST_COLOR;
    case LIVERPOOL_BLEND_ONE_MINUS_DST_COLOR:
        return for_alpha ? D3D12_BLEND_INV_DEST_ALPHA : D3D12_BLEND_INV_DEST_COLOR;
    case LIVERPOOL_BLEND_SRC_ALPHA_SATURATE:
        /* Its alpha is one */
        return for_alpha ? D3D12_BLEND_ONE : D3D12_BLEND_SRC_ALPHA_SAT;
    case LIVERPOOL_BLEND_CONSTANT_COLOR:
        return D3D12_BLEND_BLEND_FACTOR;
    case LIVERPOOL_BLEND_ONE_MINUS_CONSTANT_COLOR:
        return D3D12_BLEND_INV_BLEND_FACTOR;
    case LIVERPOOL_BLEND_SRC1_COLOR:
        return for_alpha ? D3D12_BLEND_SRC1_ALPHA : D3D12_BLEND_SRC1_COLOR;
    case LIVERPOOL_BLEND_INV_SRC1_COLOR:
        return for_alpha ? D3D12_BLEND_INV_SRC1_ALPHA : D3D12_BLEND_INV_SRC1_COLOR;
    case LIVERPOOL_BLEND_SRC1_ALPHA:
        return D3D12_BLEND_SRC1_ALPHA;
    case LIVERPOOL_BLEND_INV_SRC1_ALPHA:
        return D3D12_BLEND_INV_SRC1_ALPHA;
    case LIVERPOOL_BLEND_CONSTANT_ALPHA:
    case LIVERPOOL_BLEND_ONE_MINUS_CONSTANT_ALPHA: {
        const int inverse = blend_factor == LIVERPOOL_BLEND_ONE_MINUS_CONSTANT_ALPHA;
        if (for_alpha) {
            /* In the alpha's place the constant is its alpha */
            return inverse ? D3D12_BLEND_INV_BLEND_FACTOR : D3D12_BLEND_BLEND_FACTOR;
        }
        if (has_alpha_factor) {
            return inverse ? LIVERPOOL_D3D12_BLEND_INV_ALPHA_FACTOR
                           : LIVERPOOL_D3D12_BLEND_ALPHA_FACTOR;
        }
        if (wants_alpha_constant) {
            *wants_alpha_constant = 1;
        }
        return inverse ? D3D12_BLEND_INV_BLEND_FACTOR : D3D12_BLEND_BLEND_FACTOR;
    }
    default:
        return D3D12_BLEND_ONE;
    }
}

int liverpool_d3d12_blend_factor_is_dual_source(uint32_t blend_factor) {
    return blend_factor == LIVERPOOL_BLEND_SRC1_COLOR ||
           blend_factor == LIVERPOOL_BLEND_SRC1_ALPHA ||
           blend_factor == LIVERPOOL_BLEND_INV_SRC1_COLOR ||
           blend_factor == LIVERPOOL_BLEND_INV_SRC1_ALPHA;
}

D3D12_BLEND_OP liverpool_d3d12_blend_op(uint32_t blend_func) {
    switch (blend_func) {
    case LIVERPOOL_BLEND_FUNC_SUBTRACT:
        return D3D12_BLEND_OP_SUBTRACT;
    case LIVERPOOL_BLEND_FUNC_MIN:
        return D3D12_BLEND_OP_MIN;
    case LIVERPOOL_BLEND_FUNC_MAX:
        return D3D12_BLEND_OP_MAX;
    case LIVERPOOL_BLEND_FUNC_REVERSE_SUBTRACT:
        return D3D12_BLEND_OP_REV_SUBTRACT;
    default:
        return D3D12_BLEND_OP_ADD;
    }
}

D3D12_LOGIC_OP liverpool_d3d12_logic_op(uint32_t logic_op) {
    /* The register's value is the operation's truth table twice over; the brush's xor is
     * drawn as the plain one, as the Vulkan renderer draws it */
    /* Direct3D 12's numbers (older headers name only some of them): clear, nor, and
     * inverted, copy inverted, and reverse, invert, xor, nand, and, equivalent, no-op, or
     * inverted, copy, or reverse, or, set */
    static const uint8_t by_table[16] = {0, 9, 13, 3, 12, 5, 10, 7, 6, 11, 4, 15, 2, 14, 8, 1};
    if (logic_op == LIVERPOOL_LOGIC_BRUSH_XOR) {
        logic_op = LIVERPOOL_LOGIC_XOR;
    }
    return (D3D12_LOGIC_OP)by_table[(logic_op >> 4) & 15u];
}

D3D12_TEXTURE_ADDRESS_MODE liverpool_d3d12_address_mode(uint32_t clamp_mode) {
    switch (clamp_mode) {
    case LIVERPOOL_CLAMP_WRAP:
        return D3D12_TEXTURE_ADDRESS_MODE_WRAP;
    case LIVERPOOL_CLAMP_MIRROR:
        return D3D12_TEXTURE_ADDRESS_MODE_MIRROR;
    case LIVERPOOL_CLAMP_MIRROR_ONCE_LAST_TEXEL:
    case LIVERPOOL_CLAMP_MIRROR_ONCE_HALF_BORDER:
    case LIVERPOOL_CLAMP_MIRROR_ONCE_BORDER:
        return D3D12_TEXTURE_ADDRESS_MODE_MIRROR_ONCE;
    case LIVERPOOL_CLAMP_HALF_BORDER:
    case LIVERPOOL_CLAMP_BORDER:
        return D3D12_TEXTURE_ADDRESS_MODE_BORDER;
    default:
        return D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    }
}

UINT liverpool_d3d12_component_mapping(const uint8_t* comp_swizzle, const uint8_t* view_order) {
    uint32_t source[4];
    uint32_t i;
    for (i = 0; i < 4; i++) {
        uint32_t component;
        switch (comp_swizzle[i]) {
        case LIVERPOOL_SWIZZLE_ZERO:
            source[i] = 4; /* forced to zero */
            continue;
        case LIVERPOOL_SWIZZLE_ONE:
            source[i] = 5; /* forced to one */
            continue;
        case LIVERPOOL_SWIZZLE_RED:
        case LIVERPOOL_SWIZZLE_GREEN:
        case LIVERPOOL_SWIZZLE_BLUE:
        case LIVERPOOL_SWIZZLE_ALPHA:
            component = (uint32_t)comp_swizzle[i] - LIVERPOOL_SWIZZLE_RED;
            break;
        default:
            component = i;
            break;
        }
        source[i] = view_order ? view_order[component] : component;
    }
    return D3D12_ENCODE_SHADER_4_COMPONENT_MAPPING(source[0], source[1], source[2], source[3]);
}

/* The surface formats: the Vulkan renderer's table (liverpool_vk.c), pair for pair */
typedef struct liverpool_d3d12_surface_entry {
    uint8_t data_format;
    uint8_t number_format;
    uint16_t format;
} liverpool_d3d12_surface_entry_t;

#define SURFACE(data, number, dxgi)                                                            \
    { (uint8_t)LIVERPOOL_FORMAT_##data, (uint8_t)LIVERPOOL_NUMBER_##number,                    \
      (uint16_t)DXGI_FORMAT_##dxgi }

static const liverpool_d3d12_surface_entry_t liverpool_d3d12_surfaces[] = {
    SURFACE(8, UNORM, R8_UNORM), SURFACE(8, SNORM, R8_SNORM), SURFACE(8, UINT, R8_UINT),
    SURFACE(8, SINT, R8_SINT),
    /* 8 and 8_8 sRGB: no such format in DXGI */
    SURFACE(16, UNORM, R16_UNORM), SURFACE(16, SNORM, R16_SNORM), SURFACE(16, UINT, R16_UINT),
    SURFACE(16, SINT, R16_SINT), SURFACE(16, FLOAT, R16_FLOAT), SURFACE(8_8, UNORM, R8G8_UNORM),
    SURFACE(8_8, SNORM, R8G8_SNORM), SURFACE(8_8, UINT, R8G8_UINT), SURFACE(8_8, SINT, R8G8_SINT),
    SURFACE(32, UINT, R32_UINT), SURFACE(32, SINT, R32_SINT), SURFACE(32, FLOAT, R32_FLOAT),
    SURFACE(16_16, UNORM, R16G16_UNORM), SURFACE(16_16, SNORM, R16G16_SNORM),
    SURFACE(16_16, UINT, R16G16_UINT), SURFACE(16_16, SINT, R16G16_SINT),
    SURFACE(16_16, FLOAT, R16G16_FLOAT),
    /* Red lowest, as Vulkan's B10G11R11 pack has it */
    SURFACE(10_11_11, FLOAT, R11G11B10_FLOAT),
    /* Red lowest and alpha highest, as Vulkan's A2B10G10R10 pack; signed ones: none in
     * DXGI */
    SURFACE(2_10_10_10, UNORM, R10G10B10A2_UNORM), SURFACE(2_10_10_10, UINT, R10G10B10A2_UINT),
    SURFACE(8_8_8_8, UNORM, R8G8B8A8_UNORM), SURFACE(8_8_8_8, SNORM, R8G8B8A8_SNORM),
    SURFACE(8_8_8_8, UINT, R8G8B8A8_UINT), SURFACE(8_8_8_8, SINT, R8G8B8A8_SINT),
    SURFACE(8_8_8_8, SRGB, R8G8B8A8_UNORM_SRGB), SURFACE(32_32, UINT, R32G32_UINT),
    SURFACE(32_32, SINT, R32G32_SINT), SURFACE(32_32, FLOAT, R32G32_FLOAT),
    SURFACE(16_16_16_16, UNORM, R16G16B16A16_UNORM),
    SURFACE(16_16_16_16, SNORM, R16G16B16A16_SNORM), SURFACE(16_16_16_16, UINT, R16G16B16A16_UINT),
    SURFACE(16_16_16_16, SINT, R16G16B16A16_SINT),
    SURFACE(16_16_16_16, SNORM_NZ, R16G16B16A16_SNORM),
    SURFACE(16_16_16_16, FLOAT, R16G16B16A16_FLOAT), SURFACE(32_32_32, UINT, R32G32B32_UINT),
    SURFACE(32_32_32, SINT, R32G32B32_SINT), SURFACE(32_32_32, FLOAT, R32G32B32_FLOAT),
    SURFACE(32_32_32_32, UINT, R32G32B32A32_UINT), SURFACE(32_32_32_32, SINT, R32G32B32A32_SINT),
    SURFACE(32_32_32_32, FLOAT, R32G32B32A32_FLOAT),
    /* Red highest: DXGI names the 16-bit packs from the low bits up */
    SURFACE(5_6_5, UNORM, B5G6R5_UNORM), SURFACE(1_5_5_5, UNORM, B5G5R5A1_UNORM),
    SURFACE(5_5_5_1, UNORM, B5G5R5A1_UNORM), /* turned: below */
    SURFACE(4_4_4_4, UNORM, B4G4R4A4_UNORM), SURFACE(5_9_9_9, FLOAT, R9G9B9E5_SHAREDEXP),
    SURFACE(BC1, UNORM, BC1_UNORM), SURFACE(BC1, SRGB, BC1_UNORM_SRGB),
    SURFACE(BC2, UNORM, BC2_UNORM), SURFACE(BC2, SRGB, BC2_UNORM_SRGB),
    SURFACE(BC3, UNORM, BC3_UNORM), SURFACE(BC3, SRGB, BC3_UNORM_SRGB),
    SURFACE(BC4, UNORM, BC4_UNORM), SURFACE(BC4, SNORM, BC4_SNORM), SURFACE(BC5, UNORM, BC5_UNORM),
    SURFACE(BC5, SNORM, BC5_SNORM), SURFACE(BC6, UNORM, BC6H_UF16), SURFACE(BC6, SNORM, BC6H_SF16),
    SURFACE(BC7, UNORM, BC7_UNORM), SURFACE(BC7, SRGB, BC7_UNORM_SRGB)};

#undef SURFACE

/* Where each data format's begin in it */
static const uint8_t liverpool_d3d12_surface_first[LIVERPOOL_FORMAT_COUNT + 1] = {
    0,  0,  4,  9,  13, 16, 21, 22, 22, 22, 24, 29, 32, 38, 41, 44, 44, 45, 46, 47, 48, 48,
    48, 48, 48, 48, 48, 48, 48, 48, 48, 48, 48, 48, 48, 49, 51, 53, 55, 57, 59, 61, 63, 63,
    63, 63, 63, 63, 63, 63, 63, 63, 63, 63, 63, 63, 63, 63, 63, 63, 63, 63, 63, 63, 63};

int liverpool_d3d12_surface_format(uint32_t data_format, uint32_t number_format,
                                   liverpool_d3d12_format_t* out) {
    const uint32_t data = data_format % LIVERPOOL_FORMAT_COUNT; /* (6 bits of a descriptor) */
    uint32_t i;
    out->format = DXGI_FORMAT_UNKNOWN;
    out->is_turned = 0;
    for (i = liverpool_d3d12_surface_first[data]; i < liverpool_d3d12_surface_first[data + 1u];
         i++) {
        const liverpool_d3d12_surface_entry_t* const entry = &liverpool_d3d12_surfaces[i];
        if (entry->number_format == number_format) {
            out->format = (DXGI_FORMAT)entry->format;
            out->is_turned = data_format == LIVERPOOL_FORMAT_5_5_5_1;
            return 1;
        }
    }
    return 0;
}

DXGI_FORMAT liverpool_d3d12_surface_format_or_near(uint32_t data_format, uint32_t number_format) {
    static const uint8_t other_numbers[3] = {LIVERPOOL_NUMBER_UNORM, LIVERPOOL_NUMBER_UINT,
                                             LIVERPOOL_NUMBER_FLOAT};
    liverpool_d3d12_format_t found;
    uint32_t i;
    if (liverpool_d3d12_surface_format(data_format, number_format, &found) ||
        data_format == LIVERPOOL_FORMAT_INVALID) {
        return found.format;
    }
    for (i = 0; i < 3; i++) {
        if (liverpool_d3d12_surface_format(data_format, other_numbers[i], &found)) {
            return found.format;
        }
    }
    return DXGI_FORMAT_R8G8B8A8_UNORM;
}

DXGI_FORMAT liverpool_d3d12_depth_format(uint32_t z_format, uint32_t stencil_format) {
    const int stencil = stencil_format == LIVERPOOL_STENCIL_FORMAT_8;
    switch (z_format) {
    case LIVERPOOL_Z_16:
        return stencil ? DXGI_FORMAT_D24_UNORM_S8_UINT : DXGI_FORMAT_D16_UNORM;
    case LIVERPOOL_Z_32_FLOAT:
        return stencil ? DXGI_FORMAT_D32_FLOAT_S8X24_UINT : DXGI_FORMAT_D32_FLOAT;
    default:
        /* Stencil alone: with the depth the Vulkan renderer gives it */
        return stencil ? DXGI_FORMAT_D32_FLOAT_S8X24_UINT : DXGI_FORMAT_UNKNOWN;
    }
}

DXGI_FORMAT liverpool_d3d12_depth_resource_format(DXGI_FORMAT depth_format) {
    switch (depth_format) {
    case DXGI_FORMAT_D16_UNORM:
        return DXGI_FORMAT_R16_TYPELESS;
    case DXGI_FORMAT_D24_UNORM_S8_UINT:
        return DXGI_FORMAT_R24G8_TYPELESS;
    case DXGI_FORMAT_D32_FLOAT:
        return DXGI_FORMAT_R32_TYPELESS;
    case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
        return DXGI_FORMAT_R32G8X24_TYPELESS;
    default:
        return DXGI_FORMAT_UNKNOWN;
    }
}

DXGI_FORMAT liverpool_d3d12_depth_view_format(DXGI_FORMAT depth_format) {
    switch (depth_format) {
    case DXGI_FORMAT_D16_UNORM:
        return DXGI_FORMAT_R16_UNORM;
    case DXGI_FORMAT_D24_UNORM_S8_UINT:
        return DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
    case DXGI_FORMAT_D32_FLOAT:
        return DXGI_FORMAT_R32_FLOAT;
    case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
        return DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
    default:
        return DXGI_FORMAT_UNKNOWN;
    }
}

DXGI_FORMAT liverpool_d3d12_stencil_view_format(DXGI_FORMAT depth_format) {
    switch (depth_format) {
    case DXGI_FORMAT_D24_UNORM_S8_UINT:
        return DXGI_FORMAT_X24_TYPELESS_G8_UINT;
    case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
        return DXGI_FORMAT_X32_TYPELESS_G8X24_UINT;
    default:
        return DXGI_FORMAT_UNKNOWN;
    }
}

DXGI_FORMAT liverpool_d3d12_typeless_format(DXGI_FORMAT format) {
    switch (format) {
    case DXGI_FORMAT_R8_UNORM:
    case DXGI_FORMAT_R8_SNORM:
    case DXGI_FORMAT_R8_UINT:
    case DXGI_FORMAT_R8_SINT:
        return DXGI_FORMAT_R8_TYPELESS;
    case DXGI_FORMAT_R16_UNORM:
    case DXGI_FORMAT_R16_SNORM:
    case DXGI_FORMAT_R16_UINT:
    case DXGI_FORMAT_R16_SINT:
    case DXGI_FORMAT_R16_FLOAT:
        return DXGI_FORMAT_R16_TYPELESS;
    case DXGI_FORMAT_R8G8_UNORM:
    case DXGI_FORMAT_R8G8_SNORM:
    case DXGI_FORMAT_R8G8_UINT:
    case DXGI_FORMAT_R8G8_SINT:
        return DXGI_FORMAT_R8G8_TYPELESS;
    case DXGI_FORMAT_R32_UINT:
    case DXGI_FORMAT_R32_SINT:
    case DXGI_FORMAT_R32_FLOAT:
        return DXGI_FORMAT_R32_TYPELESS;
    case DXGI_FORMAT_R16G16_UNORM:
    case DXGI_FORMAT_R16G16_SNORM:
    case DXGI_FORMAT_R16G16_UINT:
    case DXGI_FORMAT_R16G16_SINT:
    case DXGI_FORMAT_R16G16_FLOAT:
        return DXGI_FORMAT_R16G16_TYPELESS;
    case DXGI_FORMAT_R10G10B10A2_UNORM:
    case DXGI_FORMAT_R10G10B10A2_UINT:
        return DXGI_FORMAT_R10G10B10A2_TYPELESS;
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
    case DXGI_FORMAT_R8G8B8A8_SNORM:
    case DXGI_FORMAT_R8G8B8A8_UINT:
    case DXGI_FORMAT_R8G8B8A8_SINT:
        return DXGI_FORMAT_R8G8B8A8_TYPELESS;
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
        return DXGI_FORMAT_B8G8R8A8_TYPELESS;
    case DXGI_FORMAT_R32G32_UINT:
    case DXGI_FORMAT_R32G32_SINT:
    case DXGI_FORMAT_R32G32_FLOAT:
        return DXGI_FORMAT_R32G32_TYPELESS;
    case DXGI_FORMAT_R16G16B16A16_UNORM:
    case DXGI_FORMAT_R16G16B16A16_SNORM:
    case DXGI_FORMAT_R16G16B16A16_UINT:
    case DXGI_FORMAT_R16G16B16A16_SINT:
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
        return DXGI_FORMAT_R16G16B16A16_TYPELESS;
    case DXGI_FORMAT_R32G32B32_UINT:
    case DXGI_FORMAT_R32G32B32_SINT:
    case DXGI_FORMAT_R32G32B32_FLOAT:
        return DXGI_FORMAT_R32G32B32_TYPELESS;
    case DXGI_FORMAT_R32G32B32A32_UINT:
    case DXGI_FORMAT_R32G32B32A32_SINT:
    case DXGI_FORMAT_R32G32B32A32_FLOAT:
        return DXGI_FORMAT_R32G32B32A32_TYPELESS;
    case DXGI_FORMAT_BC1_UNORM:
    case DXGI_FORMAT_BC1_UNORM_SRGB:
        return DXGI_FORMAT_BC1_TYPELESS;
    case DXGI_FORMAT_BC2_UNORM:
    case DXGI_FORMAT_BC2_UNORM_SRGB:
        return DXGI_FORMAT_BC2_TYPELESS;
    case DXGI_FORMAT_BC3_UNORM:
    case DXGI_FORMAT_BC3_UNORM_SRGB:
        return DXGI_FORMAT_BC3_TYPELESS;
    case DXGI_FORMAT_BC4_UNORM:
    case DXGI_FORMAT_BC4_SNORM:
        return DXGI_FORMAT_BC4_TYPELESS;
    case DXGI_FORMAT_BC5_UNORM:
    case DXGI_FORMAT_BC5_SNORM:
        return DXGI_FORMAT_BC5_TYPELESS;
    case DXGI_FORMAT_BC6H_UF16:
    case DXGI_FORMAT_BC6H_SF16:
        return DXGI_FORMAT_BC6H_TYPELESS;
    case DXGI_FORMAT_BC7_UNORM:
    case DXGI_FORMAT_BC7_UNORM_SRGB:
        return DXGI_FORMAT_BC7_TYPELESS;
    default:
        return format;
    }
}

uint32_t liverpool_d3d12_texel_bits(DXGI_FORMAT format) {
    switch (liverpool_d3d12_typeless_format(format)) {
    case DXGI_FORMAT_R8_TYPELESS:
        return 8;
    case DXGI_FORMAT_R16_TYPELESS:
    case DXGI_FORMAT_R8G8_TYPELESS:
    case DXGI_FORMAT_B5G6R5_UNORM:
    case DXGI_FORMAT_B5G5R5A1_UNORM:
    case DXGI_FORMAT_B4G4R4A4_UNORM:
    case DXGI_FORMAT_D16_UNORM:
    case DXGI_FORMAT_D24_UNORM_S8_UINT: /* (16 there, and a stencil elsewhere) */
        return 16;
    case DXGI_FORMAT_R32_TYPELESS:
    case DXGI_FORMAT_R16G16_TYPELESS:
    case DXGI_FORMAT_R10G10B10A2_TYPELESS:
    case DXGI_FORMAT_R8G8B8A8_TYPELESS:
    case DXGI_FORMAT_B8G8R8A8_TYPELESS:
    case DXGI_FORMAT_R11G11B10_FLOAT:
    case DXGI_FORMAT_D32_FLOAT:
    case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
        return 32;
    case DXGI_FORMAT_R32G32_TYPELESS:
    case DXGI_FORMAT_R16G16B16A16_TYPELESS:
        return 64;
    case DXGI_FORMAT_R32G32B32A32_TYPELESS:
        return 128;
    default:
        return 0;
    }
}

uint32_t liverpool_d3d12_sample_count(uint32_t num_samples, uint32_t supported_mask) {
    uint32_t bit = 4; /* 16 samples at most */
    for (;;) {
        const uint32_t count = 1u << bit;
        if (count <= num_samples && (supported_mask & (1u << bit))) {
            return count;
        }
        if (bit == 0) {
            return 1;
        }
        bit--;
    }
}

static uint32_t liverpool_d3d12_bits(uint64_t word, uint32_t first, uint32_t count) {
    return (uint32_t)(word >> first) & ((1u << count) - 1u);
}

void liverpool_d3d12_sampler(uint64_t raw0, uint64_t raw1, const float* custom_border,
                             int is_depth, D3D12_SAMPLER_DESC* desc) {
    const uint32_t max_aniso = liverpool_d3d12_bits(raw0, 9, 3);
    const uint32_t lod_bias = liverpool_d3d12_bits(raw1, 0, 14);
    const uint32_t mag_filter = liverpool_d3d12_bits(raw1, 20, 2);
    const uint32_t min_filter = liverpool_d3d12_bits(raw1, 22, 2);
    const uint32_t mip_filter = liverpool_d3d12_bits(raw1, 26, 2);
    const uint32_t border_type = liverpool_d3d12_bits(raw1, 62, 2);
    const int anisotropic = mag_filter == LIVERPOOL_FILTER_ANISO_POINT ||
                            mag_filter == LIVERPOOL_FILTER_ANISO_LINEAR ||
                            min_filter == LIVERPOOL_FILTER_ANISO_POINT ||
                            min_filter == LIVERPOOL_FILTER_ANISO_LINEAR;
    uint32_t filter;
    float bias;
    memset(desc, 0, sizeof(*desc));
    if (anisotropic) {
        filter = 0x55; /* D3D12_FILTER_ANISOTROPIC */
        desc->MaxAnisotropy = max_aniso >= 4 ? 16u : 1u << max_aniso;
    } else {
        /* Two bits each for min, mag and mip, linear being one */
        filter = (min_filter == LIVERPOOL_FILTER_BILINEAR ? 0x10u : 0u) |
                 (mag_filter == LIVERPOOL_FILTER_BILINEAR ? 0x4u : 0u) |
                 (mip_filter == LIVERPOOL_MIP_FILTER_LINEAR ? 0x1u : 0u);
        desc->MaxAnisotropy = 1;
    }
    /* The emulated GPU compares per instruction, with whatever sampler; Direct3D 12 with
     * a sampler made to compare */
    if (is_depth) {
        filter |= 0x80u;
    }
    desc->Filter = (D3D12_FILTER)filter;
    desc->AddressU = liverpool_d3d12_address_mode(liverpool_d3d12_bits(raw0, 0, 3));
    desc->AddressV = liverpool_d3d12_address_mode(liverpool_d3d12_bits(raw0, 3, 3));
    desc->AddressW = liverpool_d3d12_address_mode(liverpool_d3d12_bits(raw0, 6, 3));
    /* 14 bits, signed, in 256ths */
    bias = (float)((int32_t)(lod_bias ^ 0x2000u) - 0x2000) / 256.0f;
    if (bias > 15.99f) {
        bias = 15.99f;
    } else if (bias < -16.0f) {
        bias = -16.0f;
    }
    desc->MipLODBias = bias;
    desc->ComparisonFunc = liverpool_d3d12_compare(liverpool_d3d12_bits(raw0, 12, 3));
    desc->MinLOD = (float)liverpool_d3d12_bits(raw0, 32, 12) / 256.0f;
    desc->MaxLOD = (float)liverpool_d3d12_bits(raw0, 44, 12) / 256.0f;
    switch (border_type) {
    case LIVERPOOL_BORDER_OPAQUE_BLACK:
        desc->BorderColor[3] = 1.0f;
        break;
    case LIVERPOOL_BORDER_WHITE:
        desc->BorderColor[0] = 1.0f;
        desc->BorderColor[1] = 1.0f;
        desc->BorderColor[2] = 1.0f;
        desc->BorderColor[3] = 1.0f;
        break;
    case LIVERPOOL_BORDER_CUSTOM:
        if (custom_border) {
            memcpy(desc->BorderColor, custom_border, sizeof(desc->BorderColor));
        } else {
            desc->BorderColor[3] = 1.0f;
        }
        break;
    default:
        break;
    }
}

/* A min or max of a target whose values lie between nought and one, against nought or one:
 * what it comes to, said as a sum, so that no factor is left for the blend to ignore. As
 * LiverpoolToVK::NormalizeMinMaxBlend. */
static void liverpool_d3d12_normalize_min_max(uint32_t* blend_func, uint32_t* src_factor,
                                              uint32_t* dst_factor, uint32_t number_format) {
    if (number_format != LIVERPOOL_NUMBER_UNORM && number_format != LIVERPOOL_NUMBER_SRGB) {
        return;
    }
    if (*blend_func != LIVERPOOL_BLEND_FUNC_MIN && *blend_func != LIVERPOOL_BLEND_FUNC_MAX) {
        return;
    }
    if ((*src_factor != LIVERPOOL_BLEND_ZERO && *src_factor != LIVERPOOL_BLEND_ONE) ||
        (*dst_factor != LIVERPOOL_BLEND_ZERO && *dst_factor != LIVERPOOL_BLEND_ONE) ||
        (*src_factor != LIVERPOOL_BLEND_ZERO && *dst_factor != LIVERPOOL_BLEND_ZERO)) {
        return;
    }
    if (*blend_func == LIVERPOOL_BLEND_FUNC_MIN) {
        *src_factor = LIVERPOOL_BLEND_ZERO;
        *dst_factor = LIVERPOOL_BLEND_ZERO;
    }
    *blend_func = LIVERPOOL_BLEND_FUNC_ADD;
}

static uint32_t liverpool_d3d12_without_src_alpha(uint32_t blend_factor) {
    /* The alpha the shader lets out is one */
    if (blend_factor == LIVERPOOL_BLEND_SRC_ALPHA) {
        return LIVERPOOL_BLEND_ONE;
    }
    if (blend_factor == LIVERPOOL_BLEND_ONE_MINUS_SRC_ALPHA) {
        return LIVERPOOL_BLEND_ZERO;
    }
    return blend_factor;
}

void liverpool_d3d12_blend_target(uint32_t blend_control, uint32_t number_format,
                                  uint32_t write_mask, int alpha_masked_out, int self_scale,
                                  int has_alpha_factor, D3D12_RENDER_TARGET_BLEND_DESC* desc,
                                  int* wants_alpha_constant) {
    uint32_t color_src = blend_control & 31u;
    uint32_t color_func = (blend_control >> 5) & 7u;
    uint32_t color_dst = (blend_control >> 8) & 31u;
    const int separate_alpha = (blend_control >> 29) & 1u;
    uint32_t alpha_src = separate_alpha ? (blend_control >> 16) & 31u : color_src;
    uint32_t alpha_func = separate_alpha ? (blend_control >> 21) & 7u : color_func;
    uint32_t alpha_dst = separate_alpha ? (blend_control >> 24) & 31u : color_dst;
    memset(desc, 0, sizeof(*desc));
    if (wants_alpha_constant) {
        *wants_alpha_constant = 0;
    }
    desc->LogicOp = D3D12_LOGIC_OP_NOOP;
    desc->RenderTargetWriteMask = (UINT8)(write_mask & 15u);
    desc->BlendEnable = (blend_control >> 30) & 1u;
    if (!desc->BlendEnable) {
        /* One state for every way of saying no blend */
        desc->SrcBlend = D3D12_BLEND_ONE;
        desc->DestBlend = D3D12_BLEND_ZERO;
        desc->BlendOp = D3D12_BLEND_OP_ADD;
        desc->SrcBlendAlpha = D3D12_BLEND_ONE;
        desc->DestBlendAlpha = D3D12_BLEND_ZERO;
        desc->BlendOpAlpha = D3D12_BLEND_OP_ADD;
        return;
    }
    if (self_scale) {
        color_src = LIVERPOOL_BLEND_ONE;
        color_dst = LIVERPOOL_BLEND_ONE;
    }
    if (alpha_masked_out) {
        color_src = liverpool_d3d12_without_src_alpha(color_src);
        color_dst = liverpool_d3d12_without_src_alpha(color_dst);
    }
    liverpool_d3d12_normalize_min_max(&color_func, &color_src, &color_dst, number_format);
    liverpool_d3d12_normalize_min_max(&alpha_func, &alpha_src, &alpha_dst, number_format);
    /* What is left a min or a max takes no factor (neither Direct3D 12 nor Vulkan scales
     * the two it compares): one, so that equal blends are equal states */
    if (color_func == LIVERPOOL_BLEND_FUNC_MIN || color_func == LIVERPOOL_BLEND_FUNC_MAX) {
        color_src = LIVERPOOL_BLEND_ONE;
        color_dst = LIVERPOOL_BLEND_ONE;
    }
    if (alpha_func == LIVERPOOL_BLEND_FUNC_MIN || alpha_func == LIVERPOOL_BLEND_FUNC_MAX) {
        alpha_src = LIVERPOOL_BLEND_ONE;
        alpha_dst = LIVERPOOL_BLEND_ONE;
    }
    desc->SrcBlend =
        liverpool_d3d12_blend_factor(color_src, 0, has_alpha_factor, wants_alpha_constant);
    desc->DestBlend =
        liverpool_d3d12_blend_factor(color_dst, 0, has_alpha_factor, wants_alpha_constant);
    desc->BlendOp = liverpool_d3d12_blend_op(color_func);
    desc->SrcBlendAlpha = liverpool_d3d12_blend_factor(alpha_src, 1, has_alpha_factor, NULL);
    desc->DestBlendAlpha = liverpool_d3d12_blend_factor(alpha_dst, 1, has_alpha_factor, NULL);
    desc->BlendOpAlpha = liverpool_d3d12_blend_op(alpha_func);
}

void liverpool_d3d12_depth_stencil(uint32_t depth_control, uint32_t stencil_control,
                                   uint32_t stencil_ref_mask_front, int has_depth,
                                   int has_stencil, D3D12_DEPTH_STENCIL_DESC* desc) {
    const int backface = (depth_control >> 7) & 1u;
    memset(desc, 0, sizeof(*desc));
    desc->DepthEnable = has_depth && ((depth_control >> 1) & 1u);
    desc->DepthWriteMask = desc->DepthEnable && ((depth_control >> 2) & 1u)
                               ? D3D12_DEPTH_WRITE_MASK_ALL
                               : D3D12_DEPTH_WRITE_MASK_ZERO;
    desc->DepthFunc = desc->DepthEnable ? liverpool_d3d12_compare((depth_control >> 4) & 7u)
                                        : D3D12_COMPARISON_FUNC_ALWAYS;
    desc->StencilEnable = has_stencil && (depth_control & 1u);
    desc->FrontFace.StencilFailOp = D3D12_STENCIL_OP_KEEP;
    desc->FrontFace.StencilDepthFailOp = D3D12_STENCIL_OP_KEEP;
    desc->FrontFace.StencilPassOp = D3D12_STENCIL_OP_KEEP;
    desc->FrontFace.StencilFunc = D3D12_COMPARISON_FUNC_ALWAYS;
    desc->BackFace = desc->FrontFace;
    if (!desc->StencilEnable) {
        return;
    }
    desc->StencilReadMask = (UINT8)(stencil_ref_mask_front >> 8);
    desc->StencilWriteMask = (UINT8)(stencil_ref_mask_front >> 16);
    desc->FrontFace.StencilFailOp = liverpool_d3d12_stencil_op(stencil_control & 15u);
    desc->FrontFace.StencilPassOp = liverpool_d3d12_stencil_op((stencil_control >> 4) & 15u);
    desc->FrontFace.StencilDepthFailOp =
        liverpool_d3d12_stencil_op((stencil_control >> 8) & 15u);
    desc->FrontFace.StencilFunc = liverpool_d3d12_compare((depth_control >> 8) & 7u);
    if (backface) {
        desc->BackFace.StencilFailOp = liverpool_d3d12_stencil_op((stencil_control >> 12) & 15u);
        desc->BackFace.StencilPassOp = liverpool_d3d12_stencil_op((stencil_control >> 16) & 15u);
        desc->BackFace.StencilDepthFailOp =
            liverpool_d3d12_stencil_op((stencil_control >> 20) & 15u);
        desc->BackFace.StencilFunc = liverpool_d3d12_compare((depth_control >> 20) & 7u);
    } else {
        /* One test for both faces */
        desc->BackFace = desc->FrontFace;
    }
}

void liverpool_d3d12_rasterizer(uint32_t polygon_control, uint32_t primitive_type,
                                int depth_clip_enable, D3D12_RASTERIZER_DESC* desc,
                                int* culls_everything) {
    const uint32_t cull_mode = polygon_control & 3u; /* front, then back */
    const uint32_t front_face = (polygon_control >> 2) & 1u;
    const uint32_t polygon_mode =
        ((polygon_control >> 3) & 3u) ? (polygon_control >> 5) & 7u : LIVERPOOL_POLYGON_FILL;
    memset(desc, 0, sizeof(*desc));
    *culls_everything = 0;
    desc->FillMode = liverpool_d3d12_fill_mode(polygon_mode);
    desc->CullMode = liverpool_d3d12_primitive_culled(primitive_type)
                         ? liverpool_d3d12_cull_mode(cull_mode, culls_everything)
                         : D3D12_CULL_MODE_NONE;
    desc->FrontCounterClockwise = front_face == LIVERPOOL_FRONT_COUNTER_CLOCKWISE;
    desc->DepthClipEnable = depth_clip_enable != 0;
    desc->ConservativeRaster = D3D12_CONSERVATIVE_RASTERIZATION_MODE_OFF;
}
